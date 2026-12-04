// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QProcessEnvironment>
#include <QSettings>

#include "LinuxLogind.h"
#include "LinuxServerHostKeyPolicy.h"
#include "SessionFunctions.h"
#include "SessionManager.h"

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
	// a server running as the session user (Wayland) gets the host key with Yama's ptrace restriction;
	// without it only under conditions of its launch that are not known here (LinuxServerHostKeyPolicy)
	return currentSessionType() == QLatin1String("wayland") && LinuxServerHostKeyPolicy::isPtraceRestricted() == false;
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
