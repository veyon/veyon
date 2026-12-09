// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QVector>

#include "FilesystemFunctions.h"
#include "MacOSPaths.h"
#include "UnixLogFileDirectory.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <libproc.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>


namespace Veyon::Platform {

QString FilesystemFunctions::personalAppDataPath() const
{
	// the same location for all Veyon programs (QStandardPaths would add the application name)
	return MacOSPaths::canonicalPath(QDir::homePath() + QStringLiteral("/Library/Application Support/Veyon"));
}



QString FilesystemFunctions::globalAppDataPath() const
{
	// system-wide location shared by the service (root), the configurator and the CLI (authentication keys etc.)
	return QStringLiteral("/Library/Application Support/Veyon");
}



QString FilesystemFunctions::globalTempPath() const
{
	// What %TEMP% expands to for root (the service). A world-writable directory such as /private/tmp must not
	// be used: macOS has no protected_hardlinks, so any user could hard-link e.g. /private/etc/sudoers to the
	// name of a file written by root. The log file directory of root is owned by root and not writable by
	// others (UnixLogFileDirectory::prepareSystemDirectory()).
	return UnixLogFileDirectory::systemDirectory();
}



QString FilesystemFunctions::fileOwnerGroup(const QString& filePath)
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



bool FilesystemFunctions::setFileOwnerGroup(const QString& filePath, const QString& ownerGroup)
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



bool FilesystemFunctions::setFileOwnerGroupPermissions(const QString& filePath, QFile::Permissions permissions)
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



bool FilesystemFunctions::openFileSafely(QFile* file, QFile::OpenMode openMode, QFile::Permissions permissions)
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

	// never an existing file (with O_EXCL not even through a link)
	if (openMode.testFlag(QFile::WriteOnly) && openMode.testFlag(QFile::NewOnly))
	{
		flags |= O_CREAT | O_EXCL;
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



QString FilesystemFunctions::systemLogFileDirectory() const
{
	return UnixLogFileDirectory::systemDirectory();
}



QString FilesystemFunctions::userLogFileDirectory(const QString& baseDirectory, const QString& loginName) const
{
	return UnixLogFileDirectory::userDirectory(MacOSPaths::canonicalPath(baseDirectory), loginName, geteuid());
}



bool FilesystemFunctions::usesSystemLogFileDirectory() const
{
	return geteuid() == 0;
}



FilesystemFunctions::LogFileDirectory FilesystemFunctions::prepareLogFileDirectory(const QString& baseDirectory)
{
	if (usesSystemLogFileDirectory())
	{
		return UnixLogFileDirectory::prepareSystemDirectory(systemLogFileDirectory());
	}

	// the per-user temporary directory is below /var, a symlink to /private/var, and symlinks are refused
	const auto userId = geteuid();
	return UnixLogFileDirectory::prepareUserDirectory(MacOSPaths::canonicalPath(baseDirectory),
													  UnixLogFileDirectory::loginName(userId), userId);
}



CoreFunctions::ProcessId FilesystemFunctions::findFileLockingProcess(const QString& filePath) const
{
	const auto targetCanonicalFilePath = QFileInfo(filePath).canonicalFilePath();
	if (targetCanonicalFilePath.isEmpty())
	{
		return CoreFunctions::InvalidProcessId;
	}

	const auto nativePath = QFile::encodeName(targetCanonicalFilePath);

	// without buffer proc_listpidspath() returns the buffer size (in bytes) needed to hold the matching PIDs
	auto bufferSize = proc_listpidspath(PROC_ALL_PIDS, 0, nativePath.constData(), PROC_LISTPIDSPATH_EXCLUDE_EVTONLY,
										nullptr, 0);
	if (bufferSize <= 0)
	{
		return CoreFunctions::InvalidProcessId;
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

	return CoreFunctions::InvalidProcessId;
}

} // namespace Veyon::Platform
