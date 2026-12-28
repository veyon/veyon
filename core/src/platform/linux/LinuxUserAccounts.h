// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcessEnvironment>

#include "VeyonCore.h"

#include <optional>
#include <sys/types.h>

// user and group accounts of the password and group database
class VEYON_CORE_EXPORT LinuxUserAccounts
{
public:
	using UserId = uid_t;
	using GroupId = gid_t;

	static constexpr UserId InvalidUserId = -1;
	static constexpr GroupId InvalidGroupId = -1;

	struct UserEntry
	{
		QByteArray name;
		UserId userId = InvalidUserId;
		GroupId groupId = InvalidGroupId;
		QByteArray fullName; // GECOS field
		QByteArray homeDirectory;
		QByteArray shell;
	};

	struct GroupEntry
	{
		QByteArray name;
		GroupId groupId = InvalidGroupId;
	};

	// Lookups in the user and group database with the reentrant functions: getpwnam(), getpwuid(),
	// getgrnam() and getgrgid() return pointers to static storage that a lookup in another thread
	// (e.g. the connection threads, which query the name of the current user) overwrites.
	static std::optional<UserEntry> userEntry(const QByteArray& username);
	static std::optional<UserEntry> userEntry(UserId userId);
	// lookupFailed: the database could not answer (as opposed to "no such group"), see the log
	static std::optional<GroupEntry> groupEntry(const QByteArray& groupName, bool* lookupFailed = nullptr);
	static std::optional<GroupEntry> groupEntry(GroupId groupId, bool* lookupFailed = nullptr);

	// for tests: the buffer size the lookups start with instead of the one the system suggests (0)
	static void setInitialLookupBufferSize(int size);

	static UserId userIdFromName(const QString& username);
	static GroupId userGroupIdFromName(const QString& username);

	// HOME, USER, LOGNAME and SHELL of the user from the password database
	static bool setUserEnvironment(QProcessEnvironment& environment, UserId userId);
};
