// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QRegularExpression>
#include <QStandardPaths>

#include "Filesystem.h"
#include "PlatformFilesystemFunctions.h"
#include "PlatformUserFunctions.h"
#include "VeyonConfiguration.h"

#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

namespace {

// %TEMP% etc.: on macOS the per-user temporary directory is located below /var which is a symlink
// to /private/var, so resolve it (Logger refuses paths containing symlinks). The service (root) uses
// the global temporary directory like the services on Linux and Windows do, which on macOS is a
// root-owned directory as there is no protection against hard links in world-writable directories.
QString temporaryPath()
{
#ifdef Q_OS_MACOS
	if (geteuid() == 0)
	{
		return VeyonCore::platform().filesystemFunctions().globalTempPath();
	}

	const auto canonicalPath = QFileInfo(QDir::tempPath()).canonicalFilePath();
	if (canonicalPath.isEmpty() == false)
	{
		return canonicalPath;
	}
#endif
	return QDir::tempPath();
}

QString resolveBundledExecutable(const QString& baseName)
{
	const auto executableName = baseName + VeyonCore::executableSuffix();
	const auto localPath = QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + QDir::separator() +
													executableName);

#ifdef Q_OS_MACOS
	// Every application bundle ships the helper programs it starts itself next to its main executable
	// (<name>.app/Contents/MacOS). Programs of other bundles are looked up in the sibling bundles:
	// the main executables in the bundle of the same name, veyon-service in the bundle of veyon-server.
	// veyon-server.app (with the service and the command line tool) is installed apart from the applications in
	// <prefix>/Library/Application Support/Veyon, a location only root can modify, the applications in
	// <prefix>/Applications/Veyon.
	// The service and the command line tool run with elevated privileges: nothing placed in another bundle or in
	// the applications directory may take their place, so the location only root can modify always comes first.
	const auto runsElevated = baseName == QLatin1String("veyon-cli") || baseName == QLatin1String("veyon-service");

	QDir bundlesDir(QCoreApplication::applicationDirPath());
	if ((runsElevated || QFile::exists(localPath) == false) && bundlesDir.cdUp() && bundlesDir.cdUp() && bundlesDir.cdUp())
	{
		const QStringList bundleLocations{
			QDir::cleanPath(bundlesDir.absoluteFilePath(QStringLiteral("../../Library/Application Support/Veyon"))),
			bundlesDir.absolutePath()};

		for (const auto& bundleLocation : bundleLocations)
		{
			for (const auto& bundleName : {baseName, QStringLiteral("veyon-server")})
			{
				const auto candidate = QStringLiteral("%1/%2.app/Contents/MacOS/%3")
										   .arg(bundleLocation, bundleName, executableName);
				if (QFile::exists(candidate))
				{
					return QDir::toNativeSeparators(candidate);
				}
			}
		}
	}
#endif

	return localPath;
}

}


namespace {

bool hasUnsafeCharacters(const QString& value)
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

bool isPathWithinBase(const QString& path, const QString& base)
{
#ifdef Q_OS_WIN
	return path.startsWith(base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/'), Qt::CaseInsensitive);
#else
	return path.startsWith(base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/'));
#endif
}

}



bool Filesystem::isSafePathComponent(const QString& name)
{
	// Windows device names (incl. COM0/LPT0, superscript digits and CONIN$/CONOUT$) are reserved
	// regardless of extension; trailing spaces before the extension are ignored by Windows
	static const QRegularExpression reservedName(
		QStringLiteral("^(CON|PRN|AUX|NUL|CONIN\\$|CONOUT\\$|COM[0-9\\x{00B9}\\x{00B2}\\x{00B3}]|LPT[0-9\\x{00B9}\\x{00B2}\\x{00B3}]) *(\\..*)?$"),
		QRegularExpression::CaseInsensitiveOption);

	return name.isEmpty() == false &&
		name.toUtf8().size() <= 255 &&
		hasUnsafeCharacters(name) == false &&
		name.contains(QLatin1Char('/')) == false &&
		name.contains(QLatin1Char('\\')) == false &&
		name.contains(QLatin1Char(':')) == false &&
		name != QStringLiteral(".") &&
		name != QStringLiteral("..") &&
		name.endsWith(QLatin1Char('.')) == false &&
		name.endsWith(QLatin1Char(' ')) == false &&
		reservedName.match(name).hasMatch() == false;
}



QString Filesystem::safeJoin(const QString& baseDir, const QString& relativePath)
{
	if (baseDir.isEmpty() || relativePath.isEmpty() || relativePath.size() > 4096 || hasUnsafeCharacters(relativePath))
	{
		vWarning() << "rejecting unsafe relative path";
		return {};
	}

	auto normalizedPath = relativePath;
	normalizedPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
	if (normalizedPath.startsWith(QLatin1Char('/')) ||
		normalizedPath.endsWith(QLatin1Char('/')) ||
		normalizedPath.contains(QLatin1Char(':')))
	{
		vWarning() << "rejecting unsafe relative path";
		return {};
	}

	const auto basePath = QDir(baseDir).absolutePath();
	if (QDir().mkpath(basePath) == false)
	{
		vWarning() << "failed to create base directory for safe path join";
		return {};
	}

	const auto canonicalBase = QDir(basePath).canonicalPath();
	if (canonicalBase.isEmpty())
	{
		vWarning() << "failed to canonicalize base directory for safe path join";
		return {};
	}

	QStringList components;
	for (const auto& component : normalizedPath.split(QLatin1Char('/'), Qt::SkipEmptyParts))
	{
		if (component == QStringLiteral("."))
		{
			continue;
		}

		if (isSafePathComponent(component) == false)
		{
			vWarning() << "rejecting unsafe relative path component";
			return {};
		}

		components.append(component);
	}

	if (components.isEmpty())
	{
		vWarning() << "rejecting unsafe relative path";
		return {};
	}

	const auto result = QDir::cleanPath(canonicalBase + QLatin1Char('/') + components.join(QLatin1Char('/')));
	if (isPathWithinBase(result, canonicalBase) == false)
	{
		vWarning() << "safe path join escaped base directory";
		return {};
	}

	auto existingPath = result;
	while (existingPath.isEmpty() == false && QFileInfo::exists(existingPath) == false)
	{
		const auto parentPath = QFileInfo(existingPath).dir().absolutePath();
		if (parentPath == existingPath)
		{
			vWarning() << "failed to find an existing parent directory for safe path join";
			return {};
		}

		existingPath = parentPath;
	}

	const auto canonicalExistingPath = QDir(existingPath).canonicalPath();
	if (canonicalExistingPath.isEmpty() || (canonicalExistingPath != canonicalBase && isPathWithinBase(canonicalExistingPath, canonicalBase) == false))
	{
		vWarning() << "safe path join resolved outside base directory";
		return {};
	}

	return result;
}



QString Filesystem::expandPath(QString path) const
{
	const auto p = QDir::toNativeSeparators(path.replace(QStringLiteral("%HOME%"), QDir::homePath()).replace(QStringLiteral("$HOME"), QDir::homePath()).replace(QStringLiteral("%HOSTNAME%"), QHostInfo::localHostName()).replace(QStringLiteral("$HOSTNAME"), QHostInfo::localHostName()).replace(QStringLiteral("%PROFILE%"), QDir::homePath()).replace(QStringLiteral("$PROFILE"), QDir::homePath()).replace(QStringLiteral("%USER%"), VeyonCore::platform().userFunctions().queryCurrentUserProperty(PlatformUserFunctions::UserProperty::LoginName)).replace(QStringLiteral("%DESKTOP%"), QStandardPaths::writableLocation(QStandardPaths::DesktopLocation)).replace(QStringLiteral("%DOCUMENTS%"), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).replace(QStringLiteral("%DOWNLOADS%"), QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).replace(QStringLiteral("%PICTURES%"), QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).replace(QStringLiteral("%VIDEOS%"), QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)).replace(QStringLiteral("%APPDATA%"), VeyonCore::platform().filesystemFunctions().personalAppDataPath()).replace(QStringLiteral("$APPDATA"), VeyonCore::platform().filesystemFunctions().personalAppDataPath()).replace(QStringLiteral("%GLOBALAPPDATA%"), VeyonCore::platform().filesystemFunctions().globalAppDataPath()).replace(QStringLiteral("$GLOBALAPPDATA"), VeyonCore::platform().filesystemFunctions().globalAppDataPath()).replace(QStringLiteral("%TMP%"), temporaryPath()).replace(QStringLiteral("$TMP"), temporaryPath()).replace(QStringLiteral("%TEMP%"), temporaryPath()).replace(QStringLiteral("$TEMP"), temporaryPath()));

	// remove duplicate directory separators - however skip the first two chars
	// as they might specify an UNC path on Windows
	if (p.length() > 3)
	{
		return p.left(2) + p.mid(2).replace(QString(QStringLiteral("%1%1")).arg(QDir::separator()), QDir::separator());
	}

	return p;
}



QString Filesystem::shrinkPath(QString path) const
{
	path = QDir::toNativeSeparators(path);

	const auto tempPath = QDir::toNativeSeparators(temporaryPath());
	const auto personalAppDataPath = VeyonCore::platform().filesystemFunctions().personalAppDataPath();
	const auto globalAppDataPath = VeyonCore::platform().filesystemFunctions().globalAppDataPath();
	const auto desktopPath = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
	const auto documentsPath = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
	const auto downloadsPath = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
	const auto picturesPath = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
	const auto videosPath = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
	const auto homePath = QDir::toNativeSeparators(QDir::homePath());

	for (const auto& mapping : {
			 qMakePair(tempPath, QStringLiteral("TEMP")),
			 qMakePair(personalAppDataPath, QStringLiteral("APPDATA")),
			 qMakePair(globalAppDataPath, QStringLiteral("GLOBALAPPDATA")),
			 qMakePair(desktopPath, QStringLiteral("DESKTOP")),
			 qMakePair(documentsPath, QStringLiteral("DOCUMENTS")),
			 qMakePair(downloadsPath, QStringLiteral("DOWNLOADS")),
			 qMakePair(picturesPath, QStringLiteral("PICTURES")),
			 qMakePair(videosPath, QStringLiteral("VIDEOS")),
			 qMakePair(homePath, QStringLiteral("HOME")),
		 })
	{
		if (path.startsWith(mapping.first))
		{
			path.replace(mapping.first, QStringLiteral("%%1%").arg(mapping.second));
			break;
		}
	}

	// remove duplicate directory separators - however skip the first two chars
	// as they might specify an UNC path on Windows
	if (path.length() > 3)
	{
		return QDir::toNativeSeparators(path.left(2) + path.mid(2).replace(QString(QStringLiteral("%1%1")).arg(QDir::separator()), QDir::separator()));
	}

	return QDir::toNativeSeparators(path);
}



bool Filesystem::ensurePathExists(const QString& path) const
{
	const QString expandedPath = VeyonCore::filesystem().expandPath(path);

	if (path.isEmpty() || QDir(expandedPath).exists())
	{
		return true;
	}

	vDebug() << "creating " << path << "=>" << expandedPath;

	QString p = expandedPath;

	QStringList dirs;
	while (!QDir(p).exists() && !p.isEmpty())
	{
		dirs.push_front(QDir(p).dirName());
		p.chop(dirs.front().size() + 1);
	}

	if (!p.isEmpty())
	{
		return QDir(p).mkpath(dirs.join(QDir::separator()));
	}

	return false;
}



QString Filesystem::privateKeyPath(const QString& name) const
{
	const QString d = VeyonCore::filesystem().expandPath(VeyonCore::config().privateKeyBaseDir()) +
		QDir::separator() + name + QDir::separator() + QStringLiteral("key");

	return QDir::toNativeSeparators(d);
}



QString Filesystem::publicKeyPath(const QString& name) const
{
	const QString d = VeyonCore::filesystem().expandPath(VeyonCore::config().publicKeyBaseDir()) +
		QDir::separator() + name + QDir::separator() + QStringLiteral("key");

	return QDir::toNativeSeparators(d);
}



QString Filesystem::screenshotDirectoryPath() const
{
	return expandPath(VeyonCore::config().screenshotDirectory());
}



QString Filesystem::serverFilePath() const
{
	return resolveExecutable(QStringLiteral("veyon-server"));
}



QString Filesystem::workerFilePath() const
{
	return resolveExecutable(QStringLiteral("veyon-worker"));
}



QString Filesystem::resolveExecutable(const QString& baseName) const
{
	return resolveBundledExecutable(baseName);
}
