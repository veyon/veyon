// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDBusReply>
#include <QDateTime>
#include <QHostInfo>
#include <QProcessEnvironment>
#include <QSettings>

#include "LinuxCoreFunctions.h"
#include "LinuxLogind.h"
#include "PlatformSessionManager.h"
#include "SessionFunctions.h"

namespace Veyon::Platform {

class SessionFunctionsPrivate
{
};



SessionFunctions::SessionFunctions() :
	d(std::make_unique<SessionFunctionsPrivate>())
{
}



SessionFunctions::~SessionFunctions() = default;



SessionFunctions::SessionId SessionFunctions::currentSessionId()
{
	return PlatformSessionManager::resolveSessionId(LinuxLogind::currentSessionPath());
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



QString SessionFunctions::currentSessionHostName() const
{
	return QHostInfo::localHostName();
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
	return QSettings(QSettings::UserScope, QCoreApplication::organizationName(), QCoreApplication::applicationName()).value(key);
}

} // namespace Veyon::Platform
