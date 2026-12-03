// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "MacOSLaunchd.h"
#include "VeyonCore.h"

#include <sys/stat.h>

// Trust rule for everything which is executed or loaded with elevated privileges (the service as root, the
// command line tool through the administrator dialog) or with the TCC grants of a session (the server)
class VEYON_CORE_EXPORT MacOSFileTrust
{
public:
	using UntrustedImage = MacOSLaunchdJob::UntrustedImage;

	// owned by root and writable by root only (group-writable only for wheel), no extended ACL granting
	// write/append/delete/ownership changes, on a local volume of the boot disk's container; returns an empty
	// string or the reason
	static QString untrustedNodeReason(const QString& path, const struct stat& st);

	// applies untrustedNodeReason() to the file and every ancestor directory up to "/"; returns the canonical
	// path or an empty string (reason in *reason) if the path must not be executed with elevated privileges
	static QString trustedCanonicalPath(const QString& path, QString* reason = nullptr);

	// description of the first extended ACL entry of path (not following a symbolic link) which allows
	// somebody to modify, delete, add/delete entries or change ownership/permissions, empty if there is none
	static QString writableAclEntry(const QString& path);

	// for an executable: the executable, every image dyld maps for it and every plugin (and its images) in the
	// Veyon plugin directory next to it must be trusted
	static QList<UntrustedImage> untrustedExecutableImages(const QString& filePath);
	static bool isTrustedExecutable(const QString& filePath, QString* reason = nullptr);

	// everything a program of an application bundle loads before its own code can check anything:
	// untrustedExecutableImages() plus the Qt, QCA and OpenSSL plugins of the bundle
	static QList<UntrustedImage> untrustedBundleImages(const QString& filePath);

	// everything the Veyon Service loads as root: untrustedExecutableImages() plus the Qt, QCA and OpenSSL plugin
	// search paths, and the server executable it starts in every session
	static QList<UntrustedImage> untrustedServiceImages(const QString& filePath);

	// the veyon-server the service at this path would start
	static QString serverFilePath(const QString& serviceExecutable);

private:
	// files of a plugin directory (two levels deep): libraries are returned, everything else must be trusted
	static void collectPluginDirectory(const QString& path, int depth, QStringList* libraries,
									   QList<UntrustedImage>* untrusted);
};
