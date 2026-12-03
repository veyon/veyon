// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <wtsapi32.h>
#include <QCoreApplication>
#include <QHostInfo>
#include <QSettings>
#include "WindowsCoreFunctions.h"
#include "PlatformSessionManager.h"
#include "PlatformUserFunctions.h"
#include "VeyonConfiguration.h"
#include "WindowsPlatformConfiguration.h"
#include "SessionFunctions.h"
#include "WtsSessionManager.h"
#include "WindowsInterferingWindows.h"

namespace Veyon::Platform {

class SessionFunctionsPrivate
{
public:
	WindowsInterferingWindows interferingWindows;
};



SessionFunctions::SessionFunctions() :
	d(std::make_unique<SessionFunctionsPrivate>())
{
}



SessionFunctions::~SessionFunctions() = default;



SessionFunctions::SessionId SessionFunctions::currentSessionId()
{
	const auto currentSession = WtsSessionManager::currentSession();

	if (currentSession == WtsSessionManager::activeConsoleSession())
	{
		return DefaultSessionId;
	}

	return PlatformSessionManager::resolveSessionId(QString::number(currentSession));
}



SessionFunctions::SessionUptime SessionFunctions::currentSessionUptime() const
{
	return WtsSessionManager::querySessionInformation(WtsSessionManager::currentSession(),
													  WtsSessionManager::SessionInfo::SessionUptime)
		.toInt();
}



QString SessionFunctions::currentSessionClientAddress() const
{
	return WtsSessionManager::querySessionInformation(WtsSessionManager::currentSession(),
													  WtsSessionManager::SessionInfo::ClientAddress);
}



QString SessionFunctions::currentSessionClientName() const
{
	return WtsSessionManager::querySessionInformation(WtsSessionManager::currentSession(),
													  WtsSessionManager::SessionInfo::ClientName);
}



QString SessionFunctions::currentSessionHostName() const
{
	return QHostInfo::localHostName();
}



QString SessionFunctions::currentSessionType() const
{
	if (WtsSessionManager::currentSession() == WtsSessionManager::activeConsoleSession())
	{
		return QStringLiteral("console");
	}

	return QStringLiteral("rdp");
}



bool SessionFunctions::currentSessionHasUser() const
{
	return WtsSessionManager::querySessionInformation(WtsSessionManager::currentSession(),
													  WtsSessionManager::SessionInfo::UserName)
			   .isEmpty() == false;
}



SessionFunctions::EnvironmentVariables SessionFunctions::currentSessionEnvironmentVariables() const
{
	const auto processId = WtsSessionManager::findProcessId(QStringLiteral("explorer.exe"), WtsSessionManager::currentSession());
	const auto envStrings = WindowsCoreFunctions::queryProcessEnvironmentVariables(processId);

	EnvironmentVariables environmentVariables;
	for (const auto& envString : envStrings)
	{
		const auto envStringParts = envString.split(QLatin1Char('='));
		if (envStringParts.size() >= 2)
		{
			environmentVariables[envStringParts.at(0)] = envStringParts.mid(1).join(QLatin1Char('='));
		}
	}

	return environmentVariables;
}



QVariant SessionFunctions::querySettingsValueInCurrentSession(const QString& key) const
{
	if (key.startsWith(QLatin1String("HKEY")))
	{
		const auto sessionId = WtsSessionManager::currentSession();
		SmartToken userToken;
		if (WTSQueryUserToken(sessionId, userToken.put()) == false)
		{
			vCritical() << "could not query user token for session" << sessionId;
			return {};
		}

		auto keyParts = key.split(QLatin1Char('\\'));
		if (keyParts.constFirst() == QStringLiteral("HKEY_CURRENT_USER"))
		{
			keyParts[0] = WtsSessionManager::queryUserSid(sessionId);
			keyParts.prepend(QStringLiteral("HKEY_USERS"));
		}

		if (ImpersonateLoggedOnUser(userToken.get()) == false) // Flawfinder: ignore
		{
			vCritical() << "could not impersonate session user";
			return {};
		}

		const auto value = QSettings(keyParts.mid(0, keyParts.length() - 1).join(QLatin1Char('\\')), QSettings::NativeFormat)
							   .value(keyParts.constLast());

		RevertToSelf();

		return value;
	}

	return QSettings(QSettings::UserScope, QCoreApplication::organizationName(), QCoreApplication::applicationName()).value(key);
}

} // namespace Veyon::Platform
