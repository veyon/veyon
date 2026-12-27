// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <windows.h>

#include <QObject>

class VEYON_CORE_EXPORT WtsSessionManager
{
	Q_GADGET
public:
	using SessionId = DWORD;
	using SessionList = QList<DWORD>;
	using ProcessId = DWORD;

	enum class SessionInfo {
		UserName,
		DomainName,
		SessionUptime,
		ClientAddress,
		ClientName
	};

	Q_ENUM(SessionInfo)

	static constexpr SessionId InvalidSession = static_cast<SessionId>(-1);
	static constexpr ProcessId InvalidProcess = static_cast<ProcessId>(-1);

	static SessionId currentSession();

	static SessionId activeConsoleSession();

	static SessionList activeSessions();

	static QString querySessionInformation(SessionId sessionId, SessionInfo sessionInfo);
	static QString queryUserSid(SessionId sessionId);

	// process of the given user, preferably its shell, in the given session (InvalidSession: any)
	static ProcessId findUserProcessId(const QString& userName, SessionId sessionId = InvalidSession);
	static ProcessId findProcessId(const QString& processName, SessionId sessionId = InvalidSession);
	// only a process running as SYSTEM: users can start programs with any name in their sessions
	static ProcessId findSystemProcessId(const QString& processName, SessionId sessionId);
};
