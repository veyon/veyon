// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QRegularExpression>
#include <QSet>
#include <QtCrypto>

#include "MacOSFileTrust.h"
#include "Paths.h"

#include <cerrno>
#include <sys/acl.h>
#include <sys/mount.h>
#include <sys/stat.h>


namespace {

// "/dev/disk3s" for a boot volume "/dev/disk3s1s1": every volume of the APFS container of the boot disk
// (system, data, preboot with the cryptexes) is mounted from a slice with this prefix
QString bootContainerDevicePrefix()
{
	struct statfs fs{};
	if (statfs("/", &fs) != 0)
	{
		return {};
	}

	static const QRegularExpression devicePattern(QStringLiteral("^(/dev/disk[0-9]+s)"));
	return devicePattern.match(QString::fromUtf8(fs.f_mntfromname)).captured(1);
}

}



QString MacOSFileTrust::untrustedNodeReason(const QString& path, const struct stat& st)
{
	static constexpr gid_t WheelGroupId = 0;

	if (st.st_uid != 0)
	{
		return QStringLiteral("%1 is not owned by root").arg(path);
	}
	if (st.st_mode & S_IWOTH)
	{
		return QStringLiteral("%1 is writable by others").arg(path);
	}

	if ((st.st_mode & S_IWGRP) && st.st_gid != WheelGroupId)
	{
		return QStringLiteral("%1 is writable by group %2").arg(path).arg(st.st_gid);
	}

	const auto aclEntry = writableAclEntry(path);
	if (aclEntry.isEmpty() == false)
	{
		return QStringLiteral("%1 has an ACL entry granting write access (%2)").arg(path, aclEntry);
	}

	struct statfs fs{};
	if (statfs(QFile::encodeName(path).constData(), &fs) != 0)
	{
		return QStringLiteral("cannot determine the volume of %1").arg(path);
	}
	if ((fs.f_flags & MNT_LOCAL) == 0 || (fs.f_flags & MNT_IGNORE_OWNERSHIP))
	{
		return QStringLiteral("%1 is on a non-local volume or one which ignores ownership (%2)")
			.arg(path, QString::fromUtf8(fs.f_mntonname));
	}
	static const auto bootPrefix = bootContainerDevicePrefix();
	if (bootPrefix.isEmpty())
	{
		// fail closed: without the boot disk nothing can be attributed to it
		return QStringLiteral("cannot determine the boot disk to check the volume of %1").arg(path);
	}
	if (QString::fromUtf8(fs.f_mntfromname).startsWith(bootPrefix) == false)
	{
		return QStringLiteral("%1 is not on a volume of the boot disk (%2)").arg(path, QString::fromUtf8(fs.f_mntfromname));
	}

	return {};
}



QString MacOSFileTrust::trustedCanonicalPath(const QString& path, QString* reason)
{
	const auto fail = [reason](const QString& message) {
		if (reason)
		{
			*reason = message;
		}
		return QString();
	};

	if (QFileInfo(path).isAbsolute() == false)
	{
		return fail(QStringLiteral("path is not absolute"));
	}

	// resolves symbolic links and ".." so that exactly the checked file is executed
	const auto canonicalPath = QFileInfo(path).canonicalFilePath();
	if (canonicalPath.isEmpty())
	{
		return fail(QStringLiteral("path does not exist"));
	}

	auto current = canonicalPath;
	while (true)
	{
		struct stat st{};
		if (lstat(QFile::encodeName(current).constData(), &st) != 0)
		{
			return fail(QStringLiteral("cannot stat %1").arg(current));
		}
		const auto nodeReason = untrustedNodeReason(current, st);
		if (nodeReason.isEmpty() == false)
		{
			return fail(nodeReason);
		}
		if (current == canonicalPath && S_ISREG(st.st_mode) == false)
		{
			return fail(QStringLiteral("%1 is not a regular file").arg(current));
		}

		if (current == QDir::rootPath())
		{
			break;
		}
		current = QFileInfo(current).path();
	}

	return canonicalPath;
}



QString MacOSFileTrust::writableAclEntry(const QString& path)
{
	errno = 0;
	const auto acl = acl_get_link_np(QFile::encodeName(path).constData(), ACL_TYPE_EXTENDED);
	if (acl == nullptr)
	{
		const auto error = errno;
		if (error == ENOENT)
		{
			// no extended ACL
			return {};
		}
		// fail closed: an ACL which cannot be read may grant anything
		return QStringLiteral("unreadable ACL, error %1").arg(error);
	}

	static constexpr std::pair<acl_perm_t, const char*> WritePermissions[] = {
		{ACL_WRITE_DATA, "write/add_file"},
		{ACL_APPEND_DATA, "append/add_subdirectory"},
		{ACL_DELETE, "delete"},
		{ACL_DELETE_CHILD, "delete_child"},
		{ACL_WRITE_SECURITY, "writesecurity"},
		{ACL_CHANGE_OWNER, "chown"},
	};

	QString result;
	acl_entry_t entry = nullptr;
	for (int entryId = ACL_FIRST_ENTRY; result.isEmpty() && acl_get_entry(acl, entryId, &entry) == 0; entryId = ACL_NEXT_ENTRY)
	{
		acl_tag_t tag{};
		acl_permset_t permissions = nullptr;
		if (acl_get_tag_type(entry, &tag) != 0 || acl_get_permset(entry, &permissions) != 0)
		{
			result = QStringLiteral("unreadable entry");
			break;
		}
		if (tag != ACL_EXTENDED_ALLOW)
		{
			continue;
		}
		for (const auto& permission : WritePermissions)
		{
			if (acl_get_perm_np(permissions, permission.first) == 1)
			{
				result = QStringLiteral("allow %1").arg(QLatin1String(permission.second));
				break;
			}
		}
	}

	acl_free(acl);

	return result;
}



QList<MacOSFileTrust::UntrustedImage> MacOSFileTrust::untrustedExecutableImages(const QString& filePath)
{
	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return {{filePath, QStringLiteral("\"%1\" does not exist").arg(filePath)}};
	}

	// the executable loads every plugin from this directory
	QList<UntrustedImage> pluginDirectoryEntries;
	QStringList plugins;
	const QString pluginDirectory = QFileInfo(executable).absolutePath() + QLatin1Char('/') + VeyonCore::pluginDir();
	collectPluginDirectory(pluginDirectory, 1, &plugins, &pluginDirectoryEntries);

	return MacOSLaunchdJob::untrustedImages(executable, plugins) + pluginDirectoryEntries;
}



bool MacOSFileTrust::isTrustedExecutable(const QString& filePath, QString* reason)
{
	const auto untrusted = untrustedExecutableImages(filePath);
	if (untrusted.isEmpty())
	{
		return true;
	}

	if (reason)
	{
		*reason = QStringLiteral("%1: %2").arg(untrusted.first().path, untrusted.first().reason);
	}

	return false;
}



QList<MacOSFileTrust::UntrustedImage> MacOSFileTrust::untrustedBundleImages(const QString& filePath)
{
	auto untrusted = untrustedExecutableImages(filePath);

	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return untrusted;
	}

	const auto executableDirectory = QFileInfo(executable).absolutePath();

	// Qt reads the plugin directory from qt.conf in the resources of the bundle (also in its *.lproj directories)
	// or next to the executable before VeyonCore restricts the plugin paths (QLibraryInfo, findConfiguration())
	const QStringList directories{
		executableDirectory + QStringLiteral("/../PlugIns"),
		executableDirectory + QStringLiteral("/../Frameworks/ossl-modules"),
		executableDirectory + QStringLiteral("/../Resources"),
	};

	QStringList plugins;
	for (const auto& directory : directories)
	{
		collectPluginDirectory(directory, 0, &plugins, &untrusted);
	}

	for (const auto& configuration : {QStringLiteral("/qt6.conf"), QStringLiteral("/qt.conf")})
	{
		bool exists = false;
		QString reason;
		if (MacOSLaunchdJob::isTrustedOrUncreatablePath(executableDirectory + configuration, &exists, nullptr, &reason) == false)
		{
			untrusted.append({executableDirectory + configuration, reason});
		}
	}
	untrusted.append(MacOSLaunchdJob::untrustedImages(executable, plugins));

	return untrusted;
}



QList<MacOSFileTrust::UntrustedImage> MacOSFileTrust::untrustedServiceImages(const QString& filePath)
{
	auto untrusted = untrustedExecutableImages(filePath);

	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return untrusted;
	}

	// plugin search paths of Qt (QCoreApplication::libraryPaths() of the same Qt installation incl. the PlugIns
	// directory of a bundle), QCA and OpenSSL. A bundle which ships the QCA plugin never scans QCA's plugin
	// paths (CryptoCore) and only loads OpenSSL providers from its own directory (VeyonCore). The directory of the
	// executable and the resources of the bundle are the places Qt reads qt.conf from.
	const auto executableDirectory = QFileInfo(executable).absolutePath();
	QStringList directories = QCoreApplication::libraryPaths();
	if (QFileInfo::exists(executableDirectory + QStringLiteral("/../PlugIns/crypto/libqca-ossl.dylib")) == false)
	{
		directories += QCA::pluginPaths();
	}
	directories += {
		executableDirectory,
		executableDirectory + QStringLiteral("/../PlugIns"),
		executableDirectory + QStringLiteral("/../Frameworks/ossl-modules"),
		executableDirectory + QStringLiteral("/../Resources"),
	};
	directories.removeDuplicates();

	QStringList plugins;
	for (const auto& directory : std::as_const(directories))
	{
		collectPluginDirectory(directory, 0, &plugins, &untrusted);
	}
	untrusted.append(MacOSLaunchdJob::untrustedImages(executable, plugins));

	// the server executable the service starts in every GUI session
	untrusted.append(untrustedExecutableImages(serverFilePath(executable)));

	QList<UntrustedImage> result;
	QSet<QString> paths;
	for (const auto& image : std::as_const(untrusted))
	{
		if (paths.contains(image.path) == false)
		{
			paths.insert(image.path);
			result.append(image);
		}
	}

	return result;
}



QString MacOSFileTrust::serverFilePath(const QString& serviceExecutable)
{
	// what Paths::serverFilePath() resolves to in veyon-service at this location: both are installed into the
	// same directory
	const QDir directory(QFileInfo(serviceExecutable).absolutePath());
	const auto serverName = QStringLiteral("veyon-server");

	const auto local = directory.absoluteFilePath(serverName);
	if (QFileInfo::exists(local))
	{
		return local;
	}

	return VeyonCore::instance() ? VeyonCore::paths().serverFilePath() : serverName;
}



void MacOSFileTrust::collectPluginDirectory(const QString& path, int depth, QStringList* libraries,
											QList<UntrustedImage>* untrusted)
{
	static constexpr auto MaximumDepth = 2;

	bool exists = false;
	QString reason;
	if (MacOSLaunchdJob::isTrustedOrUncreatablePath(path, &exists, nullptr, &reason) == false)
	{
		untrusted->append({QDir::cleanPath(path), reason});
	}

	if (exists == false)
	{
		return;
	}

	const auto entries = QDir(path).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
	for (const auto& entry : entries)
	{
		if (entry.isDir())
		{
			if (depth < MaximumDepth)
			{
				collectPluginDirectory(entry.absoluteFilePath(), depth + 1, libraries, untrusted);
			}
		}
		else if (QLibrary::isLibrary(entry.fileName()))
		{
			libraries->append(entry.absoluteFilePath());
		}
		else if (MacOSLaunchdJob::isTrustedPath(entry.absoluteFilePath(), &reason) == false)
		{
			untrusted->append({QDir::cleanPath(entry.absoluteFilePath()), reason});
		}
	}
}
