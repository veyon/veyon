// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QRecursiveMutex>
#include <QStringList>

#include "IpcAuthenticationRequest.h"
#include "IpcClient.h"
#include "MacOSSessionControl.h"
#include "MacOSSessions.h"
#include "MacOSUserNative.h"
#include "UserFunctions.h"

#include <SystemConfiguration/SystemConfiguration.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <grp.h>
#include <pwd.h>
#include <sys/param.h>
#include <unistd.h>
#include <vector>

namespace {

// getgrent() returns a pointer to static storage and has no reentrant variant on macOS, while the functions of
// this class are called from several threads. Single entries are looked up with the reentrant functions.
Q_GLOBAL_STATIC(QRecursiveMutex, directoryLookupMutex)

constexpr size_t DefaultLookupBufferSize = 4096;
constexpr size_t MaxLookupBufferSize = 1024 * 1024;

// buffer for the strings of an entry returned by getpw*_r() (_SC_GETPW_R_SIZE_MAX) or getgr*_r()
// (_SC_GETGR_R_SIZE_MAX)
std::vector<char> lookupBuffer(int sizeLimitName)
{
	const auto suggestedBufferSize = sysconf(sizeLimitName);
	return std::vector<char>(suggestedBufferSize > 0 ? size_t(suggestedBufferSize) : DefaultLookupBufferSize);
}

// Runs lookup(storage, buffer, bufferSize, result), i.e. one of the get*_r() functions with its key bound, and
// enlarges the buffer as long as it is too small. On success the strings of the entry point into the buffer.
template<typename Entry, typename Lookup>
bool reentrantLookup(Entry& entry, std::vector<char>& buffer, Lookup lookup)
{
	Entry* found = nullptr;
	int result = 0;
	while ((result = lookup(&entry, buffer.data(), buffer.size(), &found)) == ERANGE &&
		   buffer.size() < MaxLookupBufferSize)
	{
		buffer.resize(buffer.size() * 2);
	}

	return result == 0 && found != nullptr;
}



constexpr size_t DefaultGroupBufferSize = 64;



// names of the groups the user is a member of (getgrouplist(), grows the buffer starting at initialBufferSize)
QStringList groupMembershipsOf(const QByteArray& user, size_t initialBufferSize)
{
	auto pwBuffer = lookupBuffer(_SC_GETPW_R_SIZE_MAX);
	struct passwd pwEntry{};
	if (user.isEmpty() ||
		reentrantLookup(pwEntry, pwBuffer, [&user](struct passwd* storage, char* data, size_t size, struct passwd** result) {
		return getpwnam_r(user.constData(), storage, data, size, result);
	}) == false)
	{
		return {};
	}

	// the lookup also matches aliases, the full name and differently cased names, which are different users for
	// access control (compared as plain strings)
	if (pwEntry.pw_name == nullptr || user != pwEntry.pw_name)
	{
		vWarning() << "not resolving groups of" << user << "- not the account name as stored";
		return {};
	}

	static constexpr int MaxGroupCount = 65536;
	const auto primaryGroupId = int(pwEntry.pw_gid);
	std::vector<int> groupIds(std::max<size_t>(initialBufferSize, 1));
	auto groupCount = int(groupIds.size());
	while (getgrouplist(user.constData(), primaryGroupId, groupIds.data(), &groupCount) < 0)
	{
		// macOS does not report the required size
		groupCount = std::max(groupCount, int(groupIds.size()) * 2);
		if (groupCount > MaxGroupCount)
		{
			vWarning() << "too many groups for user" << user;
			return {};
		}
		groupIds.resize(size_t(groupCount));
	}

	QStringList groupList;
	groupList.reserve(groupCount);

	auto groupBuffer = lookupBuffer(_SC_GETGR_R_SIZE_MAX);
	for (int i = 0; i < groupCount; ++i)
	{
		const auto groupId = gid_t(groupIds[size_t(i)]);
		struct group groupEntry{};
		if (reentrantLookup(groupEntry, groupBuffer, [groupId](struct group* storage, char* data, size_t size, struct group** result) {
			return getgrgid_r(groupId, storage, data, size, result);
		}) &&
			groupEntry.gr_name && groupEntry.gr_name[0] != '\0')
		{
			groupList.append(QString::fromUtf8(groupEntry.gr_name));
		}
	}

	groupList.removeDuplicates();

	return groupList;
}



// system groups that are not offered for access control rules (analogue of the ignore list on Linux)
bool isIgnoredGroup(const QString& groupName)
{
	// names starting with "_" are macOS service groups; the others are BSD system and device groups.
	// Groups describing people (staff, admin, wheel, everyone, localaccounts, service access lists ...) stay.
	static const QStringList ignoredGroups{
		QStringLiteral("bin"),
		QStringLiteral("certusers"),
		QStringLiteral("daemon"),
		QStringLiteral("dialer"),
		QStringLiteral("group"),
		QStringLiteral("kmem"),
		QStringLiteral("mail"),
		QStringLiteral("nobody"),
		QStringLiteral("nogroup"),
		QStringLiteral("operator"),
		QStringLiteral("owner"),
		QStringLiteral("procmod"),
		QStringLiteral("procview"),
		QStringLiteral("sys"),
		QStringLiteral("tty"),
		QStringLiteral("utmp"),
	};

	return groupName.isEmpty() || groupName.startsWith(QLatin1Char('_')) || ignoredGroups.contains(groupName);
}

}


namespace Veyon::Platform {

// no state on macOS, so d stays null; defined only for the destructor of std::unique_ptr
class UserFunctionsPrivate
{
};



UserFunctions::UserFunctions() = default;



UserFunctions::~UserFunctions() = default;



QString UserFunctions::queryCurrentUserProperty(UserProperty property)
{
	// never use $USER: a user can change it for the whole GUI session (launchctl setenv) and thereby
	// make the server report a different logged-on user to access control
	auto buffer = lookupBuffer(_SC_GETPW_R_SIZE_MAX);
	struct passwd pwEntry{};
	if (reentrantLookup(pwEntry, buffer, [](struct passwd* storage, char* data, size_t size, struct passwd** result) {
		return getpwuid_r(getuid(), storage, data, size, result);
	}) == false)
	{
		return {};
	}

	switch (property)
	{
	case UserProperty::LoginName:
		return QString::fromUtf8(pwEntry.pw_name);
	case UserProperty::FullName:
		return QString::fromUtf8(pwEntry.pw_gecos ? pwEntry.pw_gecos : "").section(QLatin1Char(','), 0, 0);
	case UserProperty::None:
		break;
	}

	return {};
}



QStringList UserFunctions::userGroups(bool queryDomainGroups)
{
	const QMutexLocker locker(directoryLookupMutex());

	QStringList groupList;

	if (queryDomainGroups)
	{
		// getgrent() enumerates the OpenDirectory search policy, i.e. local and (if bound) directory groups
		setgrent();
		while (const auto group = getgrent())
		{
			if (group->gr_name)
			{
				groupList.append(QString::fromUtf8(group->gr_name)); // clazy:exclude=reserve-candidates
			}
		}
		endgrent();
	}
	else
	{
		// like on Windows: without the option only the groups of this computer (the local directory node)
		groupList = MacOSUserNative::localGroupNames();
	}

	groupList.removeIf(isIgnoredGroup);

	// getgrent() returns some groups more than once
	groupList.removeDuplicates();

	return groupList;
}



QStringList UserFunctions::groupsOfUser(const QString& username, bool queryDomainGroups)
{
	if (username.isEmpty())
	{
		return {};
	}

	// Like authenticate(): access control compares user names as plain strings, so a name with a domain prefix
	// (even an empty one or the name of this computer) is a different user everywhere else and must not get the
	// groups of the local account behind it. With key file authentication the name is supplied by the client
	// and never passes authenticate().
	if (username.contains(QLatin1Char('\\')))
	{
		vWarning() << "not resolving groups of" << username << "- only account names without domain are supported";
		return {};
	}

	// memberships (including nested groups) are resolved by opendirectoryd for local and directory accounts
	auto groupList = groupMembershipsOf(username.toUtf8(), DefaultGroupBufferSize);

	if (queryDomainGroups == false)
	{
		// like on Windows: without the option only groups of this computer (the local directory node)
		const auto localGroups = MacOSUserNative::localGroupNames();
		groupList.removeIf([&localGroups](const QString& group) { return localGroups.contains(group) == false; });
	}

	return groupList;
}



QString UserFunctions::userGroupSecurityIdentifier(const QString& groupName)
{
	// like on Linux the numeric group ID (no macOS caller needs the group's UUID)
	const auto groupNameUtf8 = groupName.toUtf8();
	auto buffer = lookupBuffer(_SC_GETGR_R_SIZE_MAX);
	struct group groupEntry{};
	if (reentrantLookup(groupEntry, buffer, [&groupNameUtf8](struct group* storage, char* data, size_t size, struct group** result) {
		return getgrnam_r(groupNameUtf8.constData(), storage, data, size, result);
	}))
	{
		return QString::number(groupEntry.gr_gid);
	}

	return {};
}



bool UserFunctions::isAnyUserLoggedOn()
{
	// GUI login sessions only (SSH or other tty logins do not count, like on Linux)
	const auto sessions = MacOSSessions::guiSessions();
	return std::any_of(sessions.cbegin(), sessions.cend(), [](const MacOSSessions::GuiSession& session) {
		return session.loginDone && session.uid > 0;
	});
}



bool UserFunctions::prepareLogon(const QString& username, const Password& password)
{
	Q_UNUSED(username)
	Q_UNUSED(password)

	// there is no supported way to log a user in at loginwindow (synthetic input is blocked by
	// Secure Event Input, auto login would require storing the password in /etc/kcpassword)
	vWarning() << "user logon is not supported on macOS";
	return false;
}



bool UserFunctions::performLogon(const QString& username, const Password& password)
{
	Q_UNUSED(username)
	Q_UNUSED(password)

	vWarning() << "user logon is not supported on macOS";
	return false;
}



void UserFunctions::logoff()
{
	if (MacOSSessionControl::requestLogoff() == false)
	{
		vCritical() << "could not log off the current user";
	}
}



bool UserFunctions::authenticate(const QString& username, const Password& password)
{
	// a session server connected to veyon-service has the credentials of remote masters checked by the
	// service through the authenticated service IPC (02-ipc.md §6b)
	if (const auto ipcClient = VeyonCore::serviceIpcClient(); ipcClient != nullptr)
	{
		const auto authenticated = IpcAuthenticationRequest::authenticate(*ipcClient, username, password.constData(),
																		  password.size());
		vDebug() << "authentication via service IPC" << (authenticated ? "succeeded" : "failed");
		return authenticated;
	}

	// passwords are never checked in the session server itself (no limit of failed attempts there)
	vWarning() << "Logon authentication requires a server connected to veyon-service";
	return false;
}



UserFunctions::UserIdentity UserFunctions::queryUserIdentity(const QString& username)
{
	const auto usernameUtf8 = username.toUtf8();
	auto buffer = lookupBuffer(_SC_GETPW_R_SIZE_MAX);
	struct passwd pwEntry{};
	if (username.isEmpty() ||
		reentrantLookup(pwEntry, buffer, [&usernameUtf8](struct passwd* storage, char* data, size_t size, struct passwd** result) {
		return getpwnam_r(usernameUtf8.constData(), storage, data, size, result);
	}) == false)
	{
		return {};
	}

	return {qint64(pwEntry.pw_uid), {}};
}

} // namespace Veyon::Platform
