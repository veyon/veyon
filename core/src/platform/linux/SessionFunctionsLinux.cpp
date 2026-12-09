// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSettings>

#include "LinuxLogind.h"
#include "LinuxServerHostKeyPolicy.h"
#include "Platform.h"
#include "SessionFunctions.h"
#include "SessionManager.h"
#include "UserFunctions.h"
#include "VeyonCore.h"

#include <pwd.h>
#include <unistd.h>

namespace Veyon::Platform {

// no state on Linux, so d stays null; defined only for the destructor of std::unique_ptr
class SessionFunctionsPrivate
{
};



SessionFunctions::SessionFunctions() = default;



SessionFunctions::~SessionFunctions() = default;



SessionFunctions::SessionId SessionFunctions::currentSessionId()
{
	return SessionManager::resolveSessionId(LinuxLogind::currentSessionPath());
}



SessionFunctions::SessionUptime SessionFunctions::currentSessionUptime() const
{
	return LinuxLogind::getSessionUptimeSeconds(LinuxLogind::currentSessionPath());
}



QString SessionFunctions::currentSessionClientAddress() const
{
	return LinuxLogind::getSessionProperty(LinuxLogind::currentSessionPath(), QStringLiteral("RemoteHost")).toString();
}



QString SessionFunctions::currentSessionClientName() const
{
	return currentSessionClientAddress();
}



QString SessionFunctions::currentSessionType() const
{
	const auto env = QProcessEnvironment::systemEnvironment();

	if (env.contains(QStringLiteral("WAYLAND_DISPLAY")))
	{
		return QStringLiteral("wayland");
	}
	else if (env.contains(QStringLiteral("DISPLAY")))
	{
		return QStringLiteral("x11");
	}

	return LinuxLogind::getSessionProperty(LinuxLogind::currentSessionPath(), QStringLiteral("Type")).toString();
}



bool SessionFunctions::currentSessionHasUser() const
{
	return LinuxLogind::getSessionClass(LinuxLogind::currentSessionPath()) == LinuxLogind::Class::User;
}



bool SessionFunctions::isServerTlsHostKeyPossiblyWithheld() const
{
	// the session type as veyon-service sees it (logind), not the display variables of this process
	// (e.g. a master without WAYLAND_DISPLAY, veyon-cli over SSH, the WebAPI in the service)
	const auto sessionPath = LinuxLogind::currentSessionPath(true);
	const auto sessionType = sessionPath.isEmpty() ?
		QString{} :
		LinuxLogind::getSessionProperty(sessionPath, QStringLiteral("Type"), false).toString();
	return LinuxServerHostKeyPolicy::isPossiblyWithheld(sessionType, LinuxServerHostKeyPolicy::isPtraceRestricted());
}



SessionFunctions::EnvironmentVariables SessionFunctions::currentSessionEnvironmentVariables() const
{
	const auto sessionLeader = LinuxLogind::getSessionLeaderPid(LinuxLogind::currentSessionPath());
	auto sessionEnv = LinuxLogind::getSessionEnvironment(sessionLeader);
	if (sessionEnv.isEmpty())
	{
		sessionEnv = QProcessEnvironment::systemEnvironment();
	}
	const auto sessionEnvVars = sessionEnv.keys();

	EnvironmentVariables envVars;
	for (const auto& sessionEnvVar : sessionEnvVars)
	{
		envVars[sessionEnvVar] = sessionEnv.value(sessionEnvVar);
	}

	return envVars;
}



QVariant SessionFunctions::querySettingsValueInCurrentSession(const QString& key) const
{
	if (geteuid() != 0)
	{
		return QSettings(QSettings::UserScope, QCoreApplication::organizationName(), QCoreApplication::applicationName()).value(key);
	}

	// a root server runs with root's HOME (02-ipc.md §1a.8): the settings file of the session user
	// in the home directory from the password database, only if it is a regular file of that user
	const auto loginName = VeyonCore::platform().userFunctions().queryCurrentUserProperty(UserFunctions::UserProperty::LoginName);
	const auto* account = loginName.isEmpty() ? nullptr : getpwnam(loginName.toLocal8Bit().constData());
	if (account == nullptr || account->pw_uid == 0 || account->pw_dir == nullptr)
	{
		return {};
	}

	const auto homeDirectory = QDir(QString::fromLocal8Bit(account->pw_dir)).canonicalPath();
	const QFileInfo settingsFile(QStringLiteral("%1/.config/%2/%3.conf")
									 .arg(homeDirectory, QCoreApplication::organizationName(), QCoreApplication::applicationName()));
	if (homeDirectory.isEmpty() || settingsFile.isSymLink() || settingsFile.isFile() == false ||
		settingsFile.ownerId() != account->pw_uid ||
		settingsFile.canonicalFilePath().startsWith(homeDirectory + QLatin1Char('/')) == false)
	{
		return {};
	}

	return QSettings(settingsFile.canonicalFilePath(), QSettings::IniFormat).value(key);
}

} // namespace Veyon::Platform
