// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>

#include "IpcAuthenticationRequest.h"
#include "IpcClient.h"
#include "LinuxCoreFunctions.h"
#include "LinuxDBusInterfaces.h"
#include "LinuxKeyboardInput.h"
#include "LinuxLogind.h"
#include "LinuxPlatformConfiguration.h"
#include "LinuxSessionControl.h"
#include "LinuxUserAccounts.h"
#include "LogonHelper.h"
#include "UserFunctions.h"
#include "VeyonConfiguration.h"

#define XK_MISCELLANY

#include <X11/Xlib.h>
#include <X11/keysymdef.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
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
	QString queryCurrentUserProperty(UserFunctions::UserProperty property);

	QStringList userGroups(bool queryDomainGroups);
	QStringList groupsOfUser(const QString& username, bool queryDomainGroups);
	QString userGroupSecurityIdentifier(const QString& groupName);

	bool isAnyUserLoggedOn();

	UserFunctions::UserIdentity queryUserIdentity(const QString& username);

	bool prepareLogon(const QString& username, const UserFunctions::Password& password);
	bool performLogon(const QString& username, const UserFunctions::Password& password);
	void logoff();

	bool authenticate(const QString& username, const UserFunctions::Password& password);

private:
	QString currentUserLoginName() const;
	QString currentUserFullName() const;

	QDBusConnection m_systemBus = QDBusConnection::systemBus();

	LogonHelper m_logonHelper{};
};



QString UserFunctionsPrivate::queryCurrentUserProperty(UserFunctions::UserProperty property)
{
	switch (property)
	{
	case UserFunctions::UserProperty::LoginName: return currentUserLoginName();
	case UserFunctions::UserProperty::FullName: return currentUserFullName();
	case UserFunctions::UserProperty::None: break;
	}
	return {};
}



QStringList UserFunctionsPrivate::userGroups(bool queryDomainGroups)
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



QStringList UserFunctionsPrivate::groupsOfUser(const QString& username, bool queryDomainGroups)
{
	Q_UNUSED(queryDomainGroups)

	QStringList groupList;

	// query group memberships through NSS first - this also works with directory services
	// (SSSD, winbind, nslcd) which do not enumerate all groups (e.g. SSSD with enumerate=false)
	const auto user = username.toUtf8();
	const auto pw_entry = getpwnam(user.constData());
	if (pw_entry)
	{
		static constexpr int MaxGroupCount = 65536;
		const auto primaryGroupId = pw_entry->pw_gid;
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

		for (int i = 0; i < groupCount; ++i)
		{
			const auto gr_entry = getgrgid(groupIds[i]);
			if (gr_entry && gr_entry->gr_name)
			{
				groupList.append(QString::fromUtf8(gr_entry->gr_name)); // clazy:exclude=reserve-candidates
			}
		}

		groupList.removeDuplicates();
		groupList.removeAll(QString());

		if (groupList.isEmpty() == false)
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

	groupList.removeAll(QString());

	return groupList;
}



QString UserFunctionsPrivate::userGroupSecurityIdentifier(const QString& groupName)
{
	const auto group = getgrnam(groupName.toUtf8().constData());
	if (group)
	{
		return QString::number(group->gr_gid);
	}

	return {};
}



bool UserFunctionsPrivate::isAnyUserLoggedOn()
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



bool UserFunctionsPrivate::prepareLogon(const QString& username, const UserFunctions::Password& password)
{
	if (m_logonHelper.prepare(username, password))
	{
		LinuxCoreFunctions::restartDisplayManagers();
		return true;
	}

	return false;
}



bool UserFunctionsPrivate::performLogon(const QString& username, const UserFunctions::Password& password)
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
			input.sendString(QString::fromUtf8(password.toByteArray()), textInputKeyPressInterval);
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



void UserFunctionsPrivate::logoff()
{
	LinuxCoreFunctions::sessionControl().requestLogout();
}



bool UserFunctionsPrivate::authenticate(const QString& username, const UserFunctions::Password& password)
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



UserFunctions::UserIdentity UserFunctionsPrivate::queryUserIdentity(const QString& username)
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

	struct passwd* pw_entry = nullptr;
	if (envUser.isEmpty() == false)
	{
		pw_entry = getpwnam(envUser.constData());
	}

	if (pw_entry == nullptr)
	{
		pw_entry = getpwuid(getuid());
	}

	if (pw_entry)
	{
		const auto shell = QString::fromUtf8(pw_entry->pw_shell);

		// Skip not real users
		if (!(shell.endsWith(QLatin1String("/false")) ||
			  shell.endsWith(QLatin1String("/true")) ||
			  shell.endsWith(QLatin1String("/null")) ||
			  shell.endsWith(QLatin1String("/nologin"))))
		{
			username = QString::fromUtf8(pw_entry->pw_name);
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
	const auto pw_entry = getpwnam(username.toUtf8().constData());

	if (pw_entry)
	{
		auto shell = QString::fromUtf8(pw_entry->pw_shell);

		// Skip not real users
		if (!(shell.endsWith(QLatin1String("/false")) ||
			  shell.endsWith(QLatin1String("/true")) ||
			  shell.endsWith(QLatin1String("/null")) ||
			  shell.endsWith(QLatin1String("/nologin"))))
		{
			return QString::fromUtf8(pw_entry->pw_gecos).split(QLatin1Char(',')).first();
		}
	}

	return {};
}



UserFunctions::UserFunctions() :
	d(std::make_unique<UserFunctionsPrivate>())
{
}



UserFunctions::~UserFunctions() = default;



QString UserFunctions::queryCurrentUserProperty(UserProperty property)
{
	return d->queryCurrentUserProperty(property);
}



QStringList UserFunctions::userGroups(bool queryDomainGroups)
{
	return d->userGroups(queryDomainGroups);
}



QStringList UserFunctions::groupsOfUser(const QString& username, bool queryDomainGroups)
{
	return d->groupsOfUser(username, queryDomainGroups);
}



QString UserFunctions::userGroupSecurityIdentifier(const QString& groupName)
{
	return d->userGroupSecurityIdentifier(groupName);
}



bool UserFunctions::isAnyUserLoggedOn()
{
	return d->isAnyUserLoggedOn();
}



UserFunctions::UserIdentity UserFunctions::queryUserIdentity(const QString& username)
{
	return d->queryUserIdentity(username);
}



bool UserFunctions::prepareLogon(const QString& username, const Password& password)
{
	return d->prepareLogon(username, password);
}



bool UserFunctions::performLogon(const QString& username, const Password& password)
{
	return d->performLogon(username, password);
}



void UserFunctions::logoff()
{
	d->logoff();
}



bool UserFunctions::authenticate(const QString& username, const Password& password)
{
	return d->authenticate(username, password);
}

} // namespace Veyon::Platform
