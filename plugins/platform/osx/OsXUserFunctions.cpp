/*
 * OsXUserFunctions.cpp - implementation of OsXUserFunctions class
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

#include <QRecursiveMutex>
#include <QStringList>

#include "Logger.h"
#include "OsXCoreNative.h"
#include "OsXSessionFunctions.h"
#include "OsXUserFunctions.h"
#include "OsXUserNative.h"
#include "VeyonCore.h"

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

}


QString OsXUserFunctions::queryCurrentUserProperty(UserProperty property)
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



QStringList OsXUserFunctions::userGroups(bool queryDomainGroups)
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
		groupList = OsXUserNative::localGroupNames();
	}

	groupList.removeIf(isIgnoredGroup);

	// getgrent() returns some groups more than once
	groupList.removeDuplicates();

	return groupList;
}



QStringList OsXUserFunctions::groupsOfUser(const QString& username, bool queryDomainGroups)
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
		const auto localGroups = OsXUserNative::localGroupNames();
		groupList.removeIf([&localGroups](const QString& group) { return localGroups.contains(group) == false; });
	}

	return groupList;
}



QString OsXUserFunctions::userGroupSecurityIdentifier(const QString& groupName)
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



bool OsXUserFunctions::isAnyUserLoggedOn()
{
	// GUI login sessions only (SSH or other tty logins do not count, like on Linux)
	const auto sessions = OsXSessionFunctions::guiSessions();
	return std::any_of(sessions.cbegin(), sessions.cend(), [](const OsXSessionFunctions::GuiSession& session) {
		return session.loginDone && session.uid > 0;
	});
}



bool OsXUserFunctions::prepareLogon(const QString& username, const Password& password)
{
	Q_UNUSED(username)
	Q_UNUSED(password)

	// there is no supported way to log a user in at loginwindow (synthetic input is blocked by
	// Secure Event Input, auto login would require storing the password in /etc/kcpassword)
	vWarning() << "user logon is not supported on macOS";
	return false;
}



bool OsXUserFunctions::performLogon(const QString& username, const Password& password)
{
	Q_UNUSED(username)
	Q_UNUSED(password)

	vWarning() << "user logon is not supported on macOS";
	return false;
}



void OsXUserFunctions::logoff()
{
	if (requestLogoff() == false)
	{
		vCritical() << "could not log off the current user";
	}
}



bool OsXUserFunctions::authenticate(const QString& username, const Password& password)
{
	// The server keeps the received name as the authenticated user name and access control compares it as a
	// plain string with the names macOS reports (e.g. the logged-on user). A name with a domain prefix, even an
	// empty one or the name of this computer ("\\user", "HOST\\user"), would therefore authenticate a local
	// account under a name which access control treats as a different user, so no domain prefix is accepted.
	const auto start = OsXUserNative::AuthenticationClock::now();
	if (username.isEmpty() || username.contains(QLatin1Char('\\')))
	{
		vWarning() << "rejecting authentication of" << username
				   << "- only account names without domain are supported";
		// takes as long as every other failed authentication
		OsXUserNative::delayFailedAuthentication(start);
		return false;
	}

	// verified in-process through OpenDirectory; no retries and no caching (every failed attempt
	// counts against the account's password policy), never log the password. A failed verification
	// returns after OsXUserNative::failedAuthenticationDelay() at the earliest.
	return OsXUserNative::verifyPassword(username, password);
}



QStringList OsXUserFunctions::localHostNames()
{
	QStringList names;

	if (const auto localHostName = SCDynamicStoreCopyLocalHostName(nullptr))
	{
		const auto name = QString::fromCFString(localHostName);
		CFRelease(localHostName);
		names.append({name, name + QStringLiteral(".local")});
	}

	if (const auto computerName = SCDynamicStoreCopyComputerName(nullptr, nullptr))
	{
		names.append(QString::fromCFString(computerName));
		CFRelease(computerName);
	}

	std::array<char, MAXHOSTNAMELEN + 1> hostName{};
	if (gethostname(hostName.data(), hostName.size() - 1) == 0)
	{
		const auto name = QString::fromUtf8(hostName.data());
		names.append({name, name.section(QLatin1Char('.'), 0, 0)});
	}

	names.removeAll(QString());
	names.removeDuplicates();

	return names;
}



QStringList OsXUserFunctions::groupMembershipsOf(const QByteArray& user, size_t initialBufferSize)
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
	// access control (see OsXUserNative::canonicalUserRecord())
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



bool OsXUserFunctions::isIgnoredGroup(const QString& groupName)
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



bool OsXUserFunctions::requestLogoff()
{
	// sends kAEReallyLogOut to loginwindow only if this process holds the Automation grant for it
	return OsXCoreNative::sendLoginWindowEvent(OsXCoreNative::PowerAction::LogOut);
}
