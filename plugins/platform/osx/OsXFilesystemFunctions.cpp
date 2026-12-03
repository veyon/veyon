/*
 * OsXFilesystemFunctions.cpp - implementation of OsXFilesystemFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QVector>

#include "Logger.h"
#include "OsXFilesystemFunctions.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <libproc.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>


// Resolves all symlinks of the existing part of the path (e.g. /var -> /private/var, /tmp -> /private/tmp)
// as Veyon refuses to log into directories which contain symlinks. The not yet existing remainder is kept.
QString OsXFilesystemFunctions::canonicalPath(const QString& path)
{
	QString existingPath = QDir::cleanPath(path);
	QStringList missingParts;

	while (existingPath.isEmpty() == false && existingPath != QLatin1String("/") && QFileInfo::exists(existingPath) == false)
	{
		const QFileInfo info(existingPath);
		missingParts.prepend(info.fileName());
		existingPath = info.path();
	}

	const auto canonical = QFileInfo(existingPath).canonicalFilePath();
	if (canonical.isEmpty())
	{
		return QDir::cleanPath(path);
	}

	return missingParts.isEmpty() ? canonical : QDir::cleanPath(canonical + QLatin1Char('/') + missingParts.join(QLatin1Char('/')));
}



QString OsXFilesystemFunctions::personalAppDataPath() const
{
	// the same location for all Veyon programs (QStandardPaths would add the application name)
	return canonicalPath(QDir::homePath() + QStringLiteral("/Library/Application Support/Veyon"));
}



QString OsXFilesystemFunctions::globalAppDataPath() const
{
	// system-wide location shared by the service (root), the configurator and the CLI (authentication keys etc.)
	return QStringLiteral("/Library/Application Support/Veyon");
}



QString OsXFilesystemFunctions::globalTempPath() const
{
	// Location for the temporary/log files of root (the service), i.e. what %TEMP% expands to for root.
	// A world-writable directory such as /private/tmp must not be used: macOS has no protected_hardlinks,
	// so any user could hard-link e.g. /private/etc/sudoers to the name of a log file written by root.
	// /Library/Logs/Veyon is root-owned and not writable by others. It is created/fixed up on demand
	// before the Logger sees it (the Logger itself would create a missing directory with mode 0777).
	const auto path = QStringLiteral("/Library/Logs/Veyon");

	if (geteuid() == 0 && ensureRootOnlyDirectory(path, 0) == false)
	{
		vCritical() << "failed to set up directory" << path;
	}

	return path;
}



bool OsXFilesystemFunctions::ensureRootOnlyDirectory(const QString& path, uid_t owner)
{
	const auto nativePath = QFile::encodeName(path);

	if (mkdir(nativePath.constData(), S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH) != 0 && errno != EEXIST)
	{
		return false;
	}

	// O_NOFOLLOW: refuse a symlink in place of the directory
	const int fd = ::open(nativePath.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd == -1)
	{
		return false;
	}

	struct stat statBuffer{};
	bool success = fstat(fd, &statBuffer) == 0 && S_ISDIR(statBuffer.st_mode);

	if (success && statBuffer.st_uid != owner)
	{
		// root:wheel for root, other owners keep their group
		success = fchown(fd, owner, owner == 0 ? 0 : gid_t(-1)) == 0;
	}

	// 0755 - neither group nor others may create, rename or (hard) link files in it
	if (success && (statBuffer.st_mode & 07777) != 0755)
	{
		success = fchmod(fd, 0755) == 0;
	}

	::close(fd);

	return success;
}



QString OsXFilesystemFunctions::fileOwnerGroup(const QString& filePath)
{
	return QFileInfo(filePath).group();
}



// Opens an existing regular file without following symlinks so that ownership and permissions can be changed
// through the descriptor (no TOCTOU between check and change). Requires read access, which callers (owners
// of key files with mode 0440/0444, root) have. O_NONBLOCK prevents blocking on FIFOs.
static int openRegularFileForAttributeChange(const QString& filePath, struct stat* statBuffer)
{
	const int fd = ::open(QFile::encodeName(filePath).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd == -1)
	{
		return -1;
	}

	if (fstat(fd, statBuffer) != 0 || S_ISREG(statBuffer->st_mode) == false)
	{
		::close(fd);
		return -1;
	}

	return fd;
}



bool OsXFilesystemFunctions::setFileOwnerGroup(const QString& filePath, const QString& ownerGroup)
{
	struct group groupEntry{};
	struct group* groupResult = nullptr;
	std::vector<char> groupBuffer(16384);
	if (getgrnam_r(ownerGroup.toUtf8().constData(), &groupEntry, groupBuffer.data(), groupBuffer.size(), &groupResult) != 0 ||
		groupResult == nullptr)
	{
		vCritical() << "failed to resolve group" << ownerGroup;
		return false;
	}

	struct stat statBuffer{};
	const int fd = openRegularFileForAttributeChange(filePath, &statBuffer);
	if (fd == -1)
	{
		vCritical() << "refusing to change group of missing, non-regular or symlinked file" << filePath;
		return false;
	}

	// owner stays unchanged, non-root users may only assign groups they are member of (EPERM otherwise)
	const auto success = fchown(fd, uid_t(-1), groupResult->gr_gid) == 0;
	::close(fd);

	if (success == false)
	{
		vCritical() << "failed to change group ownership for" << filePath;
	}

	return success;
}



bool OsXFilesystemFunctions::setFileOwnerGroupPermissions(const QString& filePath, QFile::Permissions permissions)
{
	struct stat statBuffer{};
	const int fd = openRegularFileForAttributeChange(filePath, &statBuffer);
	if (fd == -1)
	{
		vCritical() << "refusing to change permissions of missing, non-regular or symlinked file" << filePath;
		return false;
	}

	// same meaning as on Linux (0440 for key files) and Windows (ACL for owner and group only):
	// owner bits are kept, group bits are set exactly as requested and others lose all access
	const mode_t mode = (statBuffer.st_mode & S_IRWXU) |
		(permissions.testFlag(QFile::ReadGroup) ? S_IRGRP : 0) |
		(permissions.testFlag(QFile::WriteGroup) ? S_IWGRP : 0) |
		(permissions.testFlag(QFile::ExeGroup) ? S_IXGRP : 0);

	const auto success = fchmod(fd, mode) == 0;
	::close(fd);

	return success;
}



bool OsXFilesystemFunctions::openFileSafely(QFile* file, QFile::OpenMode openMode, QFile::Permissions permissions)
{
	if (file == nullptr)
	{
		return false;
	}

	// O_NONBLOCK: do not block on FIFOs, which are refused below anyway (cleared again before handing over)
	int flags = O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
	if (openMode.testFlag(QFile::ReadOnly) && openMode.testFlag(QFile::WriteOnly))
	{
		flags |= O_RDWR;
	}
	else if (openMode.testFlag(QFile::WriteOnly))
	{
		flags |= O_WRONLY;
	}
	else
	{
		flags |= O_RDONLY;
	}

	if (openMode.testFlag(QFile::WriteOnly) && permissions)
	{
		flags |= O_CREAT;
	}

	if (openMode.testFlag(QFile::Append))
	{
		flags |= O_APPEND;
	}

	// O_TRUNC is not used as it would truncate files which are about to be refused below
	const auto truncate = openMode.testFlag(QFile::WriteOnly) && openMode.testFlag(QFile::Append) == false &&
		openMode.testFlag(QFile::Truncate);

	const auto fileMode =
		(permissions.testFlag(QFile::ReadOwner) || permissions.testFlag(QFile::ReadUser) ? S_IRUSR : 0) |
		(permissions.testFlag(QFile::WriteOwner) || permissions.testFlag(QFile::WriteUser) ? S_IWUSR : 0) |
		(permissions.testFlag(QFile::ExeOwner) || permissions.testFlag(QFile::ExeUser) ? S_IXUSR : 0) |
		(permissions.testFlag(QFile::ReadGroup) ? S_IRGRP : 0) |
		(permissions.testFlag(QFile::WriteGroup) ? S_IWGRP : 0) |
		(permissions.testFlag(QFile::ExeGroup) ? S_IXGRP : 0) |
		(permissions.testFlag(QFile::ReadOther) ? S_IROTH : 0) |
		(permissions.testFlag(QFile::WriteOther) ? S_IWOTH : 0) |
		(permissions.testFlag(QFile::ExeOther) ? S_IXOTH : 0);

	const int fd = ::open(QFile::encodeName(file->fileName()).constData(), flags, fileMode);
	if (fd == -1)
	{
		return false;
	}

	// all checks happen before anything is modified (fchmod, ftruncate, writes):
	// - only regular files (no directories, FIFOs, devices)
	// - no hard links: macOS has no protected_hardlinks, so a user can hard-link a root-owned file
	//   (e.g. /private/etc/sudoers) into a directory root writes to, which would pass the owner check
	// - only files owned by us
	struct stat statBuffer{};
	if (fstat(fd, &statBuffer) != 0 ||
		S_ISREG(statBuffer.st_mode) == false ||
		statBuffer.st_nlink != 1 ||
		statBuffer.st_uid != getuid())
	{
		::close(fd);
		return false;
	}

	if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK) == -1)
	{
		::close(fd);
		return false;
	}

	if (fileMode != 0)
	{
		(void)fchmod(fd, fileMode);
	}

	if (truncate && ftruncate(fd, 0) != 0)
	{
		::close(fd);
		return false;
	}

	if (file->open(fd, openMode, QFileDevice::AutoCloseHandle) == false)
	{
		::close(fd);
		return false;
	}

	return true;
}



PlatformCoreFunctions::ProcessId OsXFilesystemFunctions::findFileLockingProcess(const QString& filePath) const
{
	const auto targetCanonicalFilePath = QFileInfo(filePath).canonicalFilePath();
	if (targetCanonicalFilePath.isEmpty())
	{
		return PlatformCoreFunctions::InvalidProcessId;
	}

	const auto nativePath = QFile::encodeName(targetCanonicalFilePath);

	// without buffer proc_listpidspath() returns the buffer size (in bytes) needed to hold the matching PIDs
	auto bufferSize = proc_listpidspath(PROC_ALL_PIDS, 0, nativePath.constData(), PROC_LISTPIDSPATH_EXCLUDE_EVTONLY,
										nullptr, 0);
	if (bufferSize <= 0)
	{
		return PlatformCoreFunctions::InvalidProcessId;
	}

	// processes might have opened the file in the meantime
	bufferSize += 16 * int(sizeof(pid_t));

	QVector<pid_t> pids(bufferSize / int(sizeof(pid_t)));

	// only processes we are allowed to inspect (i.e. of the same user unless running as root) are reported
	const auto bytesReturned = proc_listpidspath(PROC_ALL_PIDS, 0, nativePath.constData(),
												 PROC_LISTPIDSPATH_EXCLUDE_EVTONLY,
												 pids.data(), int(pids.size() * int(sizeof(pid_t))));
	const auto pidCount = bytesReturned > 0 ? bytesReturned / int(sizeof(pid_t)) : 0;

	for (int i = 0; i < pidCount; ++i)
	{
		// ignore ourselves like the Windows implementation does - we are interested in other applications
		if (pids[i] > 0 && pids[i] != getpid())
		{
			return pids[i];
		}
	}

	return PlatformCoreFunctions::InvalidProcessId;
}
