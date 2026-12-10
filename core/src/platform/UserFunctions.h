// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "SecureBuffer.h"
#include "VeyonCore.h"

#include <memory>

namespace Veyon::Platform {

class UserFunctionsPrivate;

// users of the platform (UserFunctionsLinux.cpp, UserFunctionsWindows.cpp)
class VEYON_CORE_EXPORT UserFunctions
{
	Q_GADGET
public:
	enum class UserProperty {
		None,
		LoginName,
		FullName,
	};
	Q_ENUM(UserProperty)

	using Password = Veyon::Crypto::SecureBuffer;

	// identity of a user for the peer checks of local IPC endpoints (02-ipc.md §6a)
	struct UserIdentity
	{
		qint64 userId = -1;			  // Linux: uid
		QString securityIdentifier{}; // Windows: SID string
	};

	UserFunctions();
	~UserFunctions();

	QString queryCurrentUserProperty(UserProperty property);

	QStringList userGroups(bool queryDomainGroups);
	QStringList groupsOfUser(const QString& username, bool queryDomainGroups);
	QString userGroupSecurityIdentifier(const QString& groupName);

	bool isAnyUserLoggedOn();

	// empty identity if the user is unknown
	UserIdentity queryUserIdentity(const QString& username);

	bool prepareLogon(const QString& username, const Password& password);
	bool performLogon(const QString& username, const Password& password);
	void logoff();

	bool authenticate(const QString& username, const Password& password);

private:
	std::unique_ptr<UserFunctionsPrivate> d;
};

} // namespace Veyon::Platform
