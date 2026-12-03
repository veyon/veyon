// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QFile>

#include "CoreFunctions.h"

namespace Veyon::Platform {

// file system functions of the platform (FilesystemFunctionsLinux.cpp, FilesystemFunctionsWindows.cpp)
class VEYON_CORE_EXPORT FilesystemFunctions
{
public:
	// result of prepareLogFileDirectory(): the directory to create log files in or, if it can't be
	// used safely, an empty path and the reason
	struct LogFileDirectory
	{
		QString path;
		QString error;
	};

	QString personalAppDataPath() const;
	QString globalAppDataPath() const;
	QString globalTempPath() const;

	QString fileOwnerGroup(const QString& filePath);
	bool setFileOwnerGroup(const QString& filePath, const QString& ownerGroup);
	bool setFileOwnerGroupPermissions(const QString& filePath, QFile::Permissions permissions);

	// opens the file through a native descriptor and refuses symlinks and non-regular files (on Linux also
	// files of other users); QFile::fileName() is empty afterwards, so callers have to keep the path
	// themselves and must not use fileName(), remove() or rename() on the QFile object
	bool openFileSafely(QFile* file, QFile::OpenMode openMode, QFile::Permissions permissions);

	// directory for log files of privileged processes (Linux: /var/log/veyon, Windows:
	// %ProgramData%\Veyon\logs)
	QString systemLogFileDirectory() const;

	// directory for log files of unprivileged processes of the given user below the configured
	// (expanded) log file directory (Linux: <base>/veyon-<login name>, Windows: <base>); with "*" as
	// login name, the result is a pattern matching the directories of all users
	QString userLogFileDirectory(const QString& baseDirectory, const QString& loginName) const;

	// whether this process logs to systemLogFileDirectory() instead of a user log file directory,
	// decided by the effective uid (Linux) or the token (Windows: SYSTEM or elevated)
	bool usesSystemLogFileDirectory() const;

	// creates or validates the log file directory of this process; fails closed with the reason
	[[nodiscard]] LogFileDirectory prepareLogFileDirectory(const QString& baseDirectory);

	Veyon::Platform::CoreFunctions::ProcessId findFileLockingProcess(const QString& filePath) const;
};

} // namespace Veyon::Platform
