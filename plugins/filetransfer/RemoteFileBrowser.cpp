// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include "RemoteFileBrowser.h"
#include "VariantStream.h"

namespace {

constexpr auto MaxSerializedEntriesBytes = VariantStream::MaxByteArraySize - 65536;

QJsonObject entryToJsonObject(const RemoteFileEntry& entry)
{
	QJsonObject obj;
	obj.insert(QStringLiteral("n"), entry.name);
	obj.insert(QStringLiteral("s"), entry.size);
	obj.insert(QStringLiteral("d"), entry.isDir);
	if (entry.modified.isValid())
	{
		obj.insert(QStringLiteral("m"), entry.modified.toUTC().toString(Qt::ISODate));
	}
	return obj;
}

}

QString RemoteFileBrowser::drivesRootToken()
{
	return QStringLiteral("::drives::");
}



bool RemoteFileBrowser::hasControlCharacters(const QString& value)
{
	for (const auto character : value)
	{
		if (character.unicode() < 0x20 || character.unicode() == 0x7f)
		{
			return true;
		}
	}

	return false;
}



QString RemoteFileBrowser::resolveBrowsePath(const QString& requestedPath, const QString& homePath)
{
	const auto effectiveHome = homePath.isEmpty() ? QDir::homePath() : QDir::cleanPath(homePath);
	const auto trimmed = requestedPath.trimmed();

	if (hasControlCharacters(trimmed))
	{
		return {};
	}

	if (trimmed == drivesRootToken())
	{
		return drivesRootToken();
	}

	if (trimmed.isEmpty() || trimmed == QStringLiteral("~"))
	{
		return effectiveHome;
	}

	if (trimmed.startsWith(QStringLiteral("~/")) || trimmed.startsWith(QStringLiteral("~\\")))
	{
		return QDir::cleanPath(effectiveHome + QLatin1Char('/') + trimmed.mid(2));
	}

	auto normalized = trimmed;
	normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));

	if (QDir::isAbsolutePath(normalized))
	{
		return QDir::cleanPath(normalized);
	}

	return QDir::cleanPath(QDir(effectiveHome).filePath(normalized));
}



QString RemoteFileBrowser::joinRemotePath(const QString& directoryPath, const QString& entryName)
{
	if (directoryPath.isEmpty() || directoryPath == drivesRootToken() || entryName.isEmpty())
	{
		return {};
	}

	auto cleanDir = directoryPath;
	cleanDir.replace(QLatin1Char('\\'), QLatin1Char('/'));
	if (cleanDir.endsWith(QLatin1Char('/')) == false)
	{
		cleanDir.append(QLatin1Char('/'));
	}

	return QDir::cleanPath(cleanDir + entryName);
}



QString RemoteFileBrowser::remoteFileName(const QString& remotePath)
{
	auto normalized = remotePath.trimmed();
	normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
	while (normalized.size() > 1 && normalized.endsWith(QLatin1Char('/')))
	{
		normalized.chop(1);
	}
	const int slashIdx = normalized.lastIndexOf(QLatin1Char('/'));
	if (slashIdx < 0)
	{
		return normalized;
	}
	return normalized.mid(slashIdx + 1);
}



QString RemoteFileBrowser::remoteParentDirectory(const QString& remotePath)
{
	auto normalized = remotePath.trimmed();
	normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
	while (normalized.size() > 1 && normalized.endsWith(QLatin1Char('/')))
	{
		normalized.chop(1);
	}
	const int slashIdx = normalized.lastIndexOf(QLatin1Char('/'));
	if (slashIdx < 0)
	{
		return {};
	}
	if (slashIdx == 0)
	{
		return QStringLiteral("/");
	}
	const auto parent = normalized.left(slashIdx);
	if (parent.size() == 2 && parent.at(1) == QLatin1Char(':'))
	{
		return parent + QLatin1Char('/');
	}
	return parent;
}



QList<RemoteRootEntry> RemoteFileBrowser::queryRoots(const QString& homePath)
{
	QList<RemoteRootEntry> roots;

	if (homePath.isEmpty() == false)
	{
		const auto cleanHome = QDir::toNativeSeparators(QDir::cleanPath(homePath));
		if (QDir(cleanHome).exists())
		{
			roots.append({QStringLiteral("Home"), cleanHome, QStringLiteral("special")});
		}
	}
	else
	{
		const struct StandardFolder
		{
			QStandardPaths::StandardLocation location;
			const char* label;
		} standardFolders[] = {
			{QStandardPaths::HomeLocation, "Home"},
			{QStandardPaths::DesktopLocation, "Desktop"},
			{QStandardPaths::DocumentsLocation, "Documents"},
			{QStandardPaths::DownloadLocation, "Downloads"},
			{QStandardPaths::PicturesLocation, "Pictures"},
			{QStandardPaths::MoviesLocation, "Videos"},
			{QStandardPaths::MusicLocation, "Music"},
		};

		for (const auto& folder : standardFolders)
		{
			const auto path = QDir::toNativeSeparators(QStandardPaths::writableLocation(folder.location));
			if (path.isEmpty() == false && QDir(path).exists())
			{
				roots.append({QString::fromUtf8(folder.label), path, QStringLiteral("special")});
			}
		}
	}

	const auto drives = QDir::drives();
	for (const auto& drive : drives)
	{
		const auto drivePath = QDir::toNativeSeparators(drive.absoluteFilePath());
		roots.append({drivePath, drivePath, QStringLiteral("drive")});
	}

	return roots;
}



QByteArray RemoteFileBrowser::serializeRoots(const QList<RemoteRootEntry>& roots)
{
	QJsonArray array;
	for (const auto& root : roots)
	{
		QJsonObject obj;
		obj.insert(QStringLiteral("n"), root.name);
		obj.insert(QStringLiteral("p"), root.path);
		obj.insert(QStringLiteral("t"), root.type);
		array.append(obj);
	}
	return QJsonDocument(array).toJson(QJsonDocument::Compact);
}



bool RemoteFileBrowser::deserializeRoots(const QByteArray& data, QList<RemoteRootEntry>& roots)
{
	roots.clear();
	if (data.isEmpty())
	{
		return true;
	}

	QJsonParseError parseError{};
	const auto doc = QJsonDocument::fromJson(data, &parseError);
	if (parseError.error != QJsonParseError::NoError || doc.isArray() == false)
	{
		return false;
	}

	const auto array = doc.array();
	roots.reserve(array.size());
	for (const auto& value : array)
	{
		if (value.isObject() == false)
		{
			return false;
		}
		const auto obj = value.toObject();
		RemoteRootEntry root;
		root.name = obj.value(QStringLiteral("n")).toString();
		root.path = obj.value(QStringLiteral("p")).toString();
		root.type = obj.value(QStringLiteral("t")).toString();
		roots.append(root);
	}

	return true;
}



bool RemoteFileBrowser::listDirectory(const QString& requestedPath,
									  bool includeHidden,
									  QString& resolvedPath,
									  QString& parentPath,
									  QList<RemoteFileEntry>& entries,
									  QString& errorMessage,
									  const QString& homePath)
{
	entries.clear();
	resolvedPath.clear();
	parentPath.clear();
	errorMessage.clear();

	const auto targetPath = resolveBrowsePath(requestedPath, homePath);
	if (targetPath.isEmpty())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "The requested directory path is invalid.");
		return false;
	}

	if (targetPath == drivesRootToken())
	{
		resolvedPath = drivesRootToken();
		const auto drives = QDir::drives();
		entries.reserve(drives.size());
		for (const auto& drive : drives)
		{
			RemoteFileEntry entry;
			entry.name = QDir::toNativeSeparators(drive.absoluteFilePath());
			entry.isDir = true;
			entry.size = 0;
			entries.append(entry);
		}
		return true;
	}

	const QFileInfo targetInfo(targetPath);
	if (targetInfo.exists() == false || targetInfo.isDir() == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Directory \"%1\" does not exist.")
						   .arg(QDir::toNativeSeparators(targetPath));
		return false;
	}

	QDir dir(targetInfo.absoluteFilePath());
	if (dir.isReadable() == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Directory \"%1\" is not readable.")
						   .arg(QDir::toNativeSeparators(dir.absolutePath()));
		return false;
	}

	resolvedPath = QDir::toNativeSeparators(QDir::cleanPath(dir.absolutePath()));

	QDir parentDir(dir.absolutePath());
	if (parentDir.cdUp())
	{
		parentPath = QDir::toNativeSeparators(QDir::cleanPath(parentDir.absolutePath()));
	}
#ifdef Q_OS_WIN
	else
	{
		parentPath = drivesRootToken();
	}
#endif

	QDir::Filters filters = QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot;
	if (includeHidden)
	{
		filters |= QDir::Hidden;
	}

	const auto fileInfos = dir.entryInfoList(filters, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
	entries.reserve(fileInfos.size());
	for (const auto& info : fileInfos)
	{
		RemoteFileEntry entry;
		entry.name = info.fileName();
		entry.isDir = info.isDir();
		entry.size = entry.isDir ? 0 : info.size();
		entry.modified = info.lastModified().toUTC();
		entries.append(entry);
	}

	return true;
}



QByteArray RemoteFileBrowser::serializeEntries(const QList<RemoteFileEntry>& entries)
{
	QJsonArray array;
	for (const auto& entry : entries)
	{
		array.append(entryToJsonObject(entry));
	}

	auto bytes = QJsonDocument(array).toJson(QJsonDocument::Compact);
	if (bytes.size() > MaxSerializedEntriesBytes)
	{
		// Truncate gracefully so a massive directory cannot exceed VariantStream limits
		while (array.isEmpty() == false && bytes.size() > MaxSerializedEntriesBytes)
		{
			array.removeLast();
			bytes = QJsonDocument(array).toJson(QJsonDocument::Compact);
		}
	}

	return bytes;
}



QByteArray RemoteFileBrowser::serializeEntriesPage(const QList<RemoteFileEntry>& entries,
												   int offset,
												   int maxEntries,
												   int& nextOffset,
												   bool& isLastPage)
{
	if (offset < 0)
	{
		offset = 0;
	}

	if (offset >= entries.size())
	{
		nextOffset = entries.size();
		isLastPage = true;
		return QByteArrayLiteral("[]");
	}

	const int effectiveLimit = (maxEntries > 0) ? maxEntries : DefaultEntriesPerPage;
	const int maxIndex = qMin(entries.size(), offset + effectiveLimit);

	QJsonArray array;
	for (int i = offset; i < maxIndex; ++i)
	{
		array.append(entryToJsonObject(entries.at(i)));
	}

	auto bytes = QJsonDocument(array).toJson(QJsonDocument::Compact);
	while (array.size() > 1 && bytes.size() > MaxSerializedEntriesBytes)
	{
		array.removeLast();
		bytes = QJsonDocument(array).toJson(QJsonDocument::Compact);
	}

	nextOffset = offset + array.size();
	isLastPage = (nextOffset >= entries.size());
	return bytes;
}



bool RemoteFileBrowser::deserializeEntries(const QByteArray& data, QList<RemoteFileEntry>& entries)
{
	entries.clear();
	if (data.isEmpty())
	{
		return true;
	}

	QJsonParseError parseError{};
	const auto doc = QJsonDocument::fromJson(data, &parseError);
	if (parseError.error != QJsonParseError::NoError || doc.isArray() == false)
	{
		return false;
	}

	const auto array = doc.array();
	entries.reserve(array.size());
	for (const auto& value : array)
	{
		if (value.isObject() == false)
		{
			return false;
		}
		const auto obj = value.toObject();
		RemoteFileEntry entry;
		entry.name = obj.value(QStringLiteral("n")).toString();
		entry.size = obj.value(QStringLiteral("s")).toVariant().toLongLong();
		entry.isDir = obj.value(QStringLiteral("d")).toBool();
		const auto modifiedStr = obj.value(QStringLiteral("m")).toString();
		if (modifiedStr.isEmpty() == false)
		{
			entry.modified = QDateTime::fromString(modifiedStr, Qt::ISODate);
		}
		entries.append(entry);
	}

	return true;
}



bool RemoteFileBrowser::readFilePreview(const QString& requestedPath,
										qint64 maxBytes,
										QString& resolvedPath,
										QByteArray& data,
										qint64& totalSize,
										bool& isTruncated,
										QString& errorMessage,
										const QString& homePath)
{
	resolvedPath.clear();
	data.clear();
	totalSize = 0;
	isTruncated = false;
	errorMessage.clear();

	if (requestedPath.trimmed().isEmpty())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "The requested file path is invalid.");
		return false;
	}

	const auto targetPath = resolveBrowsePath(requestedPath, homePath);
	if (targetPath.isEmpty() || targetPath == drivesRootToken())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "The requested file path is invalid.");
		return false;
	}

	const QFileInfo fi(targetPath);
	if (fi.exists() == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "File \"%1\" does not exist.")
						   .arg(QDir::toNativeSeparators(targetPath));
		return false;
	}

	if (fi.isDir())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "\"%1\" is a directory.")
						   .arg(QDir::toNativeSeparators(targetPath));
		return false;
	}

	if (fi.isFile() == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot read special file \"%1\".")
						   .arg(QDir::toNativeSeparators(targetPath));
		return false;
	}

	QFile file(targetPath);
	if (file.open(QIODevice::ReadOnly) == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Could not open file \"%1\": %2")
						   .arg(QDir::toNativeSeparators(targetPath), file.errorString());
		return false;
	}

	if (file.isSequential())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot read sequential file \"%1\".")
						   .arg(QDir::toNativeSeparators(targetPath));
		return false;
	}

	const qint64 maxAllowed = qMin(MaxSafePreviewBytes, static_cast<qint64>(MaxSerializedEntriesBytes));
	const qint64 effectiveMaxBytes = (maxBytes > 0) ? qMin(maxBytes, maxAllowed) : qMin(DefaultMaxPreviewBytes, maxAllowed);

	data = file.read(effectiveMaxBytes + 1);
	if (data.isEmpty() && file.error() != QFileDevice::NoError)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Failed to read file \"%1\": %2")
						   .arg(QDir::toNativeSeparators(targetPath), file.errorString());
		return false;
	}

	isTruncated = (data.size() > effectiveMaxBytes);
	if (isTruncated)
	{
		data.truncate(effectiveMaxBytes);
	}

	totalSize = qMax(file.size(), static_cast<qint64>(data.size()));
	resolvedPath = QDir::toNativeSeparators(QDir::cleanPath(targetPath));
	return true;
}



bool RemoteFileBrowser::deletePath(const QString& requestedPath,
								   QString& errorMessage,
								   const QString& homePath)
{
	errorMessage.clear();

	const auto trimmed = requestedPath.trimmed();
	if (trimmed.isEmpty() ||
		trimmed == QStringLiteral(".") ||
		trimmed == QStringLiteral("..") ||
		trimmed == drivesRootToken() ||
		hasControlCharacters(trimmed))
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot delete an empty or invalid path.");
		return false;
	}

	const auto normalizedPath = resolveBrowsePath(trimmed, homePath);
	if (normalizedPath.isEmpty() ||
		normalizedPath == drivesRootToken() ||
		normalizedPath == QStringLiteral(".") ||
		normalizedPath == QStringLiteral("..") ||
		QDir(normalizedPath).isRoot())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot delete a root directory.");
		return false;
	}

	const QFileInfo fi(normalizedPath);
	const QString cleanedAbsPath = QDir::cleanPath(fi.absoluteFilePath());
	if (QDir(cleanedAbsPath).isRoot())
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot delete a root directory.");
		return false;
	}

	if (fi.isSymLink() == false)
	{
		const QString canonical = fi.canonicalFilePath();
		if (canonical.isEmpty() == false && QDir(canonical).isRoot())
		{
			errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Cannot delete a root directory.");
			return false;
		}
	}

	if (fi.exists() == false && fi.isSymLink() == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Path \"%1\" does not exist.")
						   .arg(QDir::toNativeSeparators(trimmed));
		return false;
	}

	bool success = false;
	if (fi.isSymLink())
	{
		success = QFile::remove(normalizedPath);
	}
	else if (fi.isDir())
	{
		QDir dir(normalizedPath);
		success = dir.removeRecursively();
	}
	else
	{
		success = QFile::remove(normalizedPath);
	}

	if (success == false)
	{
		errorMessage = QCoreApplication::translate("RemoteFileBrowser", "Could not delete \"%1\" (check permissions).")
						   .arg(QDir::toNativeSeparators(trimmed));
	}

	return success;
}
