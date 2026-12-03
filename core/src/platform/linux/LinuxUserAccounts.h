// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcessEnvironment>

#include "VeyonCore.h"

#include <sys/types.h>

// user and group accounts of the password and group database
class VEYON_CORE_EXPORT LinuxUserAccounts
{
public:
	using UserId = uid_t;
	using GroupId = gid_t;

	static constexpr UserId InvalidUserId = -1;
	static constexpr GroupId InvalidGroupId = -1;

	static UserId userIdFromName(const QString& username);
	static GroupId userGroupIdFromName(const QString& username);

	// HOME, USER, LOGNAME and SHELL of the user from the password database
	static bool setUserEnvironment(QProcessEnvironment& environment, UserId userId);
};
