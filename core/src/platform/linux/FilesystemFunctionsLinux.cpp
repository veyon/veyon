// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>

#include "FilesystemFunctions.h"
#include "LinuxUserAccounts.h"
#include "UnixLogFileDirectory.h"

#include <fcntl.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace Veyon::Platform {

QString FilesystemFunctions::personalAppDataPath() const
{
	return QDir::homePath() + QDir::separator() + QStringLiteral(".veyon");
}



QString FilesystemFunctions::globalAppDataPath() const
{
	return QStringLiteral("/etc/veyon");
}



QString FilesystemFunctions::globalTempPath() const
{
	return QStringLiteral("/tmp");
}



QString FilesystemFunctions::fileOwnerGroup(const QString& filePath)
{
	return QFileInfo(filePath).group();
}



bool FilesystemFunctions::setFileOwnerGroup(const QString& filePath, const QString& ownerGroup)
{
	struct stat statBuffer{};
	if (stat(filePath.toUtf8().constData(), &statBuffer) != 0)
	{
		vCritical() << "failed to stat file" << filePath;
		return false;
	}

	const auto group = LinuxUserAccounts::groupEntry(ownerGroup.toUtf8());
	if (group.has_value() == false)
	{
		vCritical() << "failed to get gid for" << ownerGroup;
		return false;
	}

	const auto gid = group->groupId;

	if (chown(filePath.toUtf8().constData(), statBuffer.st_uid, gid) != 0) // Flawfinder:ignore
	{
		vCritical() << "failed to change owner group of file" << filePath;
		return false;
	}

	return true;
}



bool FilesystemFunctions::setFileOwnerGroupPermissions(const QString& filePath, QFile::Permissions permissions)
{
	QFile file(filePath);

	auto currentPermissions = file.permissions();

	for (auto permissionFlag : {QFile::ReadGroup, QFile::WriteGroup, QFile::ExeGroup})
	{
		if (permissions & permissionFlag)
		{
			currentPermissions |= permissionFlag;
		}
		else
		{
			currentPermissions &= ~permissionFlag;
		}
	}

	return QFile(filePath).setPermissions(permissions);
}



bool FilesystemFunctions::openFileSafely(QFile* file, QIODevice::OpenMode openMode, QFile::Permissions permissions)
{
	if (file == nullptr)
	{
		return false;
	}

	int flags = O_NOFOLLOW | O_CLOEXEC;
	if (openMode & QFile::ReadOnly)
	{
		flags |= O_RDONLY;
	}

	if (openMode & QFile::WriteOnly)
	{
		flags |= O_WRONLY;

		if (permissions)
		{
			flags |= O_CREAT;
		}

		// never an existing file (with O_EXCL not even through a link)
		if (openMode & QFile::NewOnly)
		{
			flags |= O_CREAT | O_EXCL;
		}
	}

	if (openMode & QFile::Append)
	{
		flags |= O_APPEND;
	}
	int fileMode =
		(permissions.testFlag(QFile::ReadOwner) || permissions.testFlag(QFile::ReadUser) ? S_IRUSR : 0) |
		(permissions.testFlag(QFile::WriteOwner) || permissions.testFlag(QFile::WriteUser) ? S_IWUSR : 0) |
		(permissions.testFlag(QFile::ExeOwner) || permissions.testFlag(QFile::ExeUser) ? S_IXUSR : 0) |
		(permissions.testFlag(QFile::ReadGroup) ? S_IRGRP : 0) |
		(permissions.testFlag(QFile::WriteGroup) ? S_IWGRP : 0) |
		(permissions.testFlag(QFile::ExeGroup) ? S_IXGRP : 0) |
		(permissions.testFlag(QFile::ReadOther) ? S_IROTH : 0) |
		(permissions.testFlag(QFile::WriteOther) ? S_IWOTH : 0) |
		(permissions.testFlag(QFile::ExeOther) ? S_IXOTH : 0);

	int fd = open(file->fileName().toUtf8().constData(), flags, fileMode);
	if (fd == -1)
	{
		return false;
	}

	struct stat s{};
	if (fstat(fd, &s) != 0)
	{
		close(fd);
		return false;
	}

	if (s.st_uid != getuid() || S_ISREG(s.st_mode) == 0)
	{
		close(fd);
		return false;
	}

	if (openMode & QFile::Truncate)
	{
		if (ftruncate(fd, 0) != 0)
		{
			close(fd);
			return false;
		}
	}

	if (fileMode)
	{
		(void)fchmod(fd, fileMode);
	}

	return file->open(fd, openMode, QFileDevice::AutoCloseHandle);
}



QString FilesystemFunctions::systemLogFileDirectory() const
{
	return UnixLogFileDirectory::systemDirectory();
}



QString FilesystemFunctions::userLogFileDirectory(const QString& baseDirectory, const QString& loginName) const
{
	return UnixLogFileDirectory::userDirectory(baseDirectory, loginName, geteuid());
}



bool FilesystemFunctions::usesSystemLogFileDirectory() const
{
	return geteuid() == 0;
}



FilesystemFunctions::LogFileDirectory FilesystemFunctions::prepareLogFileDirectory(
	const QString& baseDirectory)
{
	if (usesSystemLogFileDirectory())
	{
		return UnixLogFileDirectory::prepareSystemDirectory(systemLogFileDirectory());
	}

	const auto userId = geteuid();
	return UnixLogFileDirectory::prepareUserDirectory(baseDirectory, UnixLogFileDirectory::loginName(userId),
													  userId);
}



CoreFunctions::ProcessId FilesystemFunctions::findFileLockingProcess(const QString& filePath) const
{
	QStringList pidsWithOpenFile;
	QDir procDir(QStringLiteral("/proc"));
	const auto targetCanonicalFilePath = QFileInfo(filePath).canonicalFilePath();

	for (const auto& entry : procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
	{
		bool ok;
		qint64 pid = entry.toLong(&ok);
		if (!ok) continue;

		const auto fdDirPath = QStringLiteral("/proc/%1/fd").arg(entry);
		QDir fdDir(fdDirPath);

		if (!fdDir.exists() || !fdDir.isReadable())
		{
			continue;
		}

		for (const auto& fdEntryInfo : fdDir.entryInfoList(QDir::Files))
		{
			if (fdEntryInfo.isSymLink() &&
				fdEntryInfo.canonicalFilePath() == targetCanonicalFilePath)
			{
				return pid;
			}
		}
	}

	return CoreFunctions::InvalidProcessId;
}

} // namespace Veyon::Platform
