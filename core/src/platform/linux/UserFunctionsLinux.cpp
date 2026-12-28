// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusConnection>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>

#include "IpcAuthenticationRequest.h"
#include "IpcClient.h"
#include "LinuxKeyboardInput.h"
#include "LinuxLogind.h"
#include "LinuxPlatformConfiguration.h"
#include "LinuxSessionControl.h"
#include "LinuxSystemd.h"
#include "LinuxUserAccounts.h"
#include "LogonHelper.h"
#include "UserFunctions.h"
#include "VeyonConfiguration.h"

#define XK_MISCELLANY

#include <X11/Xlib.h>
#include <X11/keysymdef.h>
#include <algorithm>
#include <grp.h>
#include <pwd.h>
#include <unistd.h>
#include <vector>

#ifdef None
#undef None
#endif

namespace Veyon::Platform {

class UserFunctionsPrivate
{
public:
	QString currentUserLoginName() const;
	QString currentUserFullName() const;

	QDBusConnection m_systemBus = QDBusConnection::systemBus();

	LogonHelper m_logonHelper{};
};



UserFunctions::UserFunctions() :
	d(std::make_unique<UserFunctionsPrivate>())
{
}



UserFunctions::~UserFunctions() = default;



QString UserFunctions::queryCurrentUserProperty(UserProperty property)
{
	switch (property)
	{
	case UserProperty::LoginName: return d->currentUserLoginName();
	case UserProperty::FullName: return d->currentUserFullName();
	case UserProperty::None: break;
	}
	return {};
}



QStringList UserFunctions::userGroups(bool queryDomainGroups)
{
	Q_UNUSED(queryDomainGroups)

	QStringList groupList;

	QProcess getentProcess;
	getentProcess.start(QStringLiteral("/usr/bin/getent"), {QStringLiteral("group")});
	getentProcess.waitForFinished();

	const auto groups = QString::fromUtf8(getentProcess.readAll()).split(QLatin1Char('\n'));

	groupList.reserve(groups.size());

	for (const auto& group : groups)
	{
		groupList += group.split(QLatin1Char(':')).first();
	}

	const QStringList ignoredGroups({
		QStringLiteral("daemon"),
		QStringLiteral("bin"),
		QStringLiteral("tty"),
		QStringLiteral("disk"),
		QStringLiteral("lp"),
		QStringLiteral("mail"),
		QStringLiteral("news"),
		QStringLiteral("uucp"),
		QStringLiteral("man"),
		QStringLiteral("proxy"),
		QStringLiteral("kmem"),
		QStringLiteral("dialout"),
		QStringLiteral("fax"),
		QStringLiteral("voice"),
		QStringLiteral("cdrom"),
		QStringLiteral("tape"),
		QStringLiteral("audio"),
		QStringLiteral("dip"),
		QStringLiteral("www-data"),
		QStringLiteral("backup"),
		QStringLiteral("list"),
		QStringLiteral("irc"),
		QStringLiteral("src"),
		QStringLiteral("gnats"),
		QStringLiteral("shadow"),
		QStringLiteral("utmp"),
		QStringLiteral("video"),
		QStringLiteral("sasl"),
		QStringLiteral("plugdev"),
		QStringLiteral("games"),
		QStringLiteral("nogroup"),
		QStringLiteral("libuuid"),
		QStringLiteral("syslog"),
		QStringLiteral("fuse"),
		QStringLiteral("lpadmin"),
		QStringLiteral("ssl-cert"),
		QStringLiteral("messagebus"),
		QStringLiteral("crontab"),
		QStringLiteral("mlocate"),
		QStringLiteral("avahi-autoipd"),
		QStringLiteral("netdev"),
		QStringLiteral("saned"),
		QStringLiteral("sambashare"),
		QStringLiteral("haldaemon"),
		QStringLiteral("polkituser"),
		QStringLiteral("mysql"),
		QStringLiteral("avahi"),
		QStringLiteral("klog"),
		QStringLiteral("floppy"),
		QStringLiteral("oprofile"),
		QStringLiteral("netdev"),
		QStringLiteral("dirmngr"),
		QStringLiteral("vboxusers"),
		QStringLiteral("bluetooth"),
		QStringLiteral("colord"),
		QStringLiteral("libvirtd"),
		QStringLiteral("nm-openvpn"),
		QStringLiteral("input"),
		QStringLiteral("kvm"),
		QStringLiteral("pulse"),
		QStringLiteral("pulse-access"),
		QStringLiteral("rtkit"),
		QStringLiteral("scanner"),
		QStringLiteral("sddm"),
		QStringLiteral("systemd-bus-proxy"),
		QStringLiteral("systemd-journal"),
		QStringLiteral("systemd-network"),
		QStringLiteral("systemd-resolve"),
		QStringLiteral("systemd-timesync"),
		QStringLiteral("utempter"),
		QStringLiteral("uuidd"),
	});

	for (const auto& ignoredGroup : ignoredGroups)
	{
		groupList.removeAll(ignoredGroup);
	}

	// remove all empty entries
	groupList.removeAll(QString());

	return groupList;
}



QStringList UserFunctions::groupsOfUser(const QString& username, bool queryDomainGroups)
{
	Q_UNUSED(queryDomainGroups)

	QStringList groupList;

	// query group memberships through NSS first - this also works with directory services
	// (SSSD, winbind, nslcd) which do not enumerate all groups (e.g. SSSD with enumerate=false)
	const auto user = username.toUtf8();
	const auto userEntry = LinuxUserAccounts::userEntry(user);
	if (userEntry)
	{
		static constexpr int MaxGroupCount = 65536;
		const auto primaryGroupId = userEntry->groupId;
		std::vector<gid_t> groupIds(64);
		auto groupCount = int(groupIds.size());
		while (getgrouplist(user.constData(), primaryGroupId, groupIds.data(), &groupCount) < 0)
		{
			// not all implementations report the required size
			groupCount = std::max(groupCount, int(groupIds.size()) * 2);
			if (groupCount > MaxGroupCount)
			{
				groupCount = 0;
				break;
			}
			groupIds.resize(groupCount);
		}

		// a group whose name could not be looked up must not be left out silently (a rule denying
		// access to its members would no longer match): the enumeration below completes the list then
		auto complete = true;
		for (int i = 0; i < groupCount; ++i)
		{
			auto lookupFailed = false;
			const auto groupEntry = LinuxUserAccounts::groupEntry(groupIds[i], &lookupFailed);
			if (groupEntry)
			{
				groupList.append(QString::fromUtf8(groupEntry->name)); // clazy:exclude=reserve-candidates
			}
			else if (lookupFailed)
			{
				vWarning() << "could not look up the name of group" << groupIds[i] << "of user" << username;
				complete = false;
			}
		}

		groupList.removeDuplicates();
		groupList.removeAll(QString());

		if (groupList.isEmpty() == false && complete)
		{
			return groupList;
		}
	}

	// fall back to enumerating all groups
	QProcess getentProcess;
	getentProcess.start(QStringLiteral("/usr/bin/getent"), {QStringLiteral("group")});
	getentProcess.waitForFinished();

	const auto groups = QString::fromUtf8(getentProcess.readAll()).split(QLatin1Char('\n'));
	for (const auto& group : groups)
	{
		const auto groupComponents = group.split(QLatin1Char(':'));
		if (groupComponents.size() == 4 &&
			groupComponents.last().split(QLatin1Char(',')).contains(username))
		{
			groupList += groupComponents.first(); // clazy:exclude=reserve-candidates
		}
	}

	groupList.removeDuplicates();
	groupList.removeAll(QString());

	return groupList;
}



QString UserFunctions::userGroupSecurityIdentifier(const QString& groupName)
{
	const auto group = LinuxUserAccounts::groupEntry(groupName.toUtf8());
	if (group)
	{
		return QString::number(group->groupId);
	}

	return {};
}



bool UserFunctions::isAnyUserLoggedOn()
{
	const auto sessions = LinuxLogind::listSessions();
	for (const auto& session : sessions)
	{
		if (LinuxLogind::isOpen(session) &&
			LinuxLogind::isGraphical(session) &&
			LinuxLogind::getSessionClass(session) == LinuxLogind::Class::User)
		{
			return true;
		}
	}

	return false;
}



bool UserFunctions::prepareLogon(const QString& username, const Password& password)
{
	if (d->m_logonHelper.prepare(username, password))
	{
		LinuxSystemd::restartDisplayManagers();
		return true;
	}

	return false;
}



bool UserFunctions::performLogon(const QString& username, const Password& password)
{
	LinuxKeyboardInput input;

	const LinuxPlatformConfiguration config(&VeyonCore::config());
	const auto textInputKeyPressInterval = config.userLoginTextInputKeyPressInterval();
	const auto controlKeyPressInterval = config.userLoginControlKeyPressInterval();

	auto sequence = config.userLoginKeySequence();

	if (sequence.isEmpty() == true)
	{
		sequence = QStringLiteral("%username%<Tab>%password%<Return>");
	}

	static const QRegularExpression keySequenceRX(QStringLiteral("(<[\\w\\d_]+>|%username%|%password%|[\\w\\d]+)"));
	auto matchIterator = keySequenceRX.globalMatch(sequence);
	if (matchIterator.hasNext() == false)
	{
		vCritical() << "invalid user login key sequence";
		return false;
	}

	QThread::msleep(config.userLoginInputStartDelay());

	while (matchIterator.hasNext())
	{
		const auto token = matchIterator.next().captured(0);
		if (token == QStringLiteral("%username%"))
		{
			input.sendString(username, textInputKeyPressInterval);
		}
		else if (token == QStringLiteral("%password%"))
		{
			input.sendString(QString::fromUtf8(password.constData(), password.size()), textInputKeyPressInterval);
		}
		else if (token.startsWith(QLatin1Char('<')) && token.endsWith(QLatin1Char('>')))
		{
			const auto keysymString = token.mid(1, token.length() - 2);
			const auto keysym = XStringToKeysym(keysymString.toLatin1().constData());
			if (keysym != NoSymbol)
			{
				input.pressAndReleaseKey(keysym);
				QThread::msleep(controlKeyPressInterval);
			}
			else
			{
				vCritical() << "unresolved keysym" << keysymString;
				return false;
			}
		}
		else if (token.isEmpty() == false)
		{
			input.sendString(token, textInputKeyPressInterval);
		}
	}

	return true;
}



void UserFunctions::logoff()
{
	LinuxSessionControl::create().requestLogout();
}



bool UserFunctions::authenticate(const QString& username, const Password& password)
{
	// a session server started by veyon-service has the credentials of remote masters checked by
	// the service through the authenticated service IPC (02-ipc.md §6b)
	if (const auto ipcClient = VeyonCore::serviceIpcClient(); ipcClient != nullptr)
	{
		const auto authenticated = IpcAuthenticationRequest::authenticate(*ipcClient, username, password.constData(),
																		  password.size());
		vDebug() << "authentication via service IPC" << (authenticated ? "succeeded" : "failed");
		return authenticated;
	}

	// only session servers check credentials (for remote masters); master and configurator verify
	// them through the local server (LocalCredentialsVerifier)
	vWarning() << "Logon authentication requires a server started by veyon-service";
	return false;
}



UserFunctions::UserIdentity UserFunctions::queryUserIdentity(const QString& username)
{
	const auto userId = LinuxUserAccounts::userIdFromName(username);
	if (userId == LinuxUserAccounts::InvalidUserId)
	{
		return {};
	}

	return {qint64(userId), {}};
}



QString UserFunctionsPrivate::currentUserLoginName() const
{
	QString username;

	if (VeyonCore::component() != VeyonCore::Component::CLI && m_systemBus.isConnected())
	{
		const auto sessionPath = LinuxLogind::currentSessionPath(true);
		if (sessionPath.isEmpty() == false)
		{
			const auto sessionUserPath = LinuxLogind::getSessionUser(sessionPath);
			if (sessionUserPath.isEmpty() == false)
			{
				username = LinuxLogind::getUserProperty(sessionUserPath, QStringLiteral("Name")).toString();
				if (username.isEmpty() == false)
				{
					return username;
				}
			}
		}
	}

	const auto envUser = qgetenv("USER");

	std::optional<LinuxUserAccounts::UserEntry> userEntry;
	if (envUser.isEmpty() == false)
	{
		userEntry = LinuxUserAccounts::userEntry(envUser);
	}

	if (userEntry.has_value() == false)
	{
		userEntry = LinuxUserAccounts::userEntry(getuid());
	}

	if (userEntry)
	{
		const auto shell = QString::fromUtf8(userEntry->shell);

		// Skip not real users
		if (!(shell.endsWith(QLatin1String("/false")) ||
			  shell.endsWith(QLatin1String("/true")) ||
			  shell.endsWith(QLatin1String("/null")) ||
			  shell.endsWith(QLatin1String("/nologin"))))
		{
			username = QString::fromUtf8(userEntry->name);
		}
	}

	if (username.isEmpty())
	{
		return QString::fromUtf8(envUser);
	}

	return username;
}



QString UserFunctionsPrivate::currentUserFullName() const
{
	const auto username = currentUserLoginName();
	const auto userEntry = LinuxUserAccounts::userEntry(username.toUtf8());

	if (userEntry)
	{
		auto shell = QString::fromUtf8(userEntry->shell);

		// Skip not real users
		if (!(shell.endsWith(QLatin1String("/false")) ||
			  shell.endsWith(QLatin1String("/true")) ||
			  shell.endsWith(QLatin1String("/null")) ||
			  shell.endsWith(QLatin1String("/nologin"))))
		{
			return QString::fromUtf8(userEntry->fullName).split(QLatin1Char(',')).first();
		}
	}

	return {};
}

} // namespace Veyon::Platform
