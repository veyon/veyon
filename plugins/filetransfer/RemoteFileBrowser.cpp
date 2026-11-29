// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "RemoteFileBrowser.h"
#include "VariantStream.h"

namespace {

constexpr auto MaxSerializedEntriesBytes = VariantStream::MaxByteArraySize - 65536;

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
		QJsonObject obj;
		obj.insert(QStringLiteral("n"), entry.name);
		obj.insert(QStringLiteral("s"), entry.size);
		obj.insert(QStringLiteral("d"), entry.isDir);
		if (entry.modified.isValid())
		{
			obj.insert(QStringLiteral("m"), entry.modified.toUTC().toString(Qt::ISODate));
		}
		array.append(obj);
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
