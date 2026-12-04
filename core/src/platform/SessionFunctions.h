// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <memory>

namespace Veyon::Platform {

class SessionFunctionsPrivate;

// sessions of the platform (SessionFunctions.cpp, SessionFunctionsLinux.cpp, SessionFunctionsWindows.cpp)
class VEYON_CORE_EXPORT SessionFunctions
{
	Q_GADGET
public:
	using SessionId = int;
	using SessionUptime = int;
	using EnvironmentVariables = QMap<QString, QString>;

	struct SessionInfo
	{
		SessionId id = InvalidSessionId;
		SessionUptime uptime = 0;
		QString clientAddress;
		QString clientName;
		QString hostName;
		QString metaData;
		bool operator==(const SessionInfo& other) const
		{
			return other.id == id &&
				other.uptime == uptime &&
				other.clientAddress == clientAddress &&
				other.clientName == clientName &&
				other.hostName == hostName &&
				other.metaData == metaData;
		}
		bool operator!=(const SessionInfo& other) const
		{
			return !(other == *this);
		}
	};

	static constexpr SessionId DefaultSessionId = 0;
	static constexpr SessionId InvalidSessionId = -1;
	static constexpr SessionUptime InvalidSessionUptime = -1;

	enum class SessionMetaDataContent {
		None,
		EnvironmentVariable,
		RegistryKey,
	};
	Q_ENUM(SessionMetaDataContent)

	SessionFunctions();
	~SessionFunctions();

	SessionId currentSessionId();

	SessionUptime currentSessionUptime() const;
	QString currentSessionClientAddress() const;
	QString currentSessionClientName() const;
	QString currentSessionHostName() const;

	QString currentSessionType() const;
	bool currentSessionHasUser() const;

	// veyon-service may withhold the TLS host key from the Veyon Server of the current session
	// (threat model T-PROC-02), which then speaks plain RFB only; true if unsure
	bool isServerTlsHostKeyPossiblyWithheld() const;

	EnvironmentVariables currentSessionEnvironmentVariables() const;
	QVariant querySettingsValueInCurrentSession(const QString& key) const;

private:
	// OS-specific state, null on OSes without state
	std::unique_ptr<SessionFunctionsPrivate> d;
};

} // namespace Veyon::Platform
