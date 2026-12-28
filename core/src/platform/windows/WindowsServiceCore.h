// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <windows.h>

#include "ServiceFunctions.h"
#include "SessionManager.h"
#include "ServiceDataManager.h"
#include "WindowsSmartObjects.h"
#include "WtsSessionManager.h"

class QThread;

class VEYON_CORE_EXPORT WindowsServiceCore
{
public:
	WindowsServiceCore(const QString& name, const Veyon::Platform::ServiceFunctions::ServiceEntryPoint& serviceEntryPoint);
	~WindowsServiceCore() = default;

	static WindowsServiceCore* instance();

	bool runAsService();

	void manageServerInstances();

private:
	void terminateOrphanedServers();
	// returns the thread doing the work, if any
	QThread* reportUntrustedPublicKeys();
	void manageServersForAllSessions();
	void manageServerForConsoleSession();
	void waitForSessionChangesToSettle();

	// session ID the server's VeyonCore resolves for itself (VeyonCore::initSession())
	int serverSessionId(WtsSessionManager::SessionId wtsSessionId);

	static void WINAPI serviceMainStatic(DWORD argc, LPWSTR* argv);
	static DWORD WINAPI serviceCtrlStatic(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context);

	void serviceMain();
	DWORD serviceCtrl(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context);
	bool reportStatus(DWORD state, DWORD exitCode, DWORD waitHint);

	SmartWCharPtr m_name;
	const Veyon::Platform::ServiceFunctions::ServiceEntryPoint& m_serviceEntryPoint;

	static WindowsServiceCore* s_instance;
	SERVICE_STATUS m_status{};
	SERVICE_STATUS_HANDLE m_statusHandle{nullptr};
	HANDLE m_sessionChangeEvent{nullptr};
	HANDLE m_stopServiceEvent{nullptr};
	HANDLE m_serverShutdownEvent{nullptr};
	QAtomicInt m_serviceStopRequested{0};
	QAtomicInt m_consoleSessionUserChanged{0};

	ServiceDataManager m_dataManager{};
	Veyon::Platform::SessionManager m_sessionManager{};

	static constexpr auto SessionPollingInterval = 5000;
	static constexpr auto MinimumServerUptimeTime = 10000;
	static constexpr auto ServerShutdownSignalInterval = 100;
	static constexpr auto AllServersShutdownSignalInterval = 10;
	static constexpr auto AllServersShutdownTimeout = 5000;
	static constexpr auto SessionChangeSettleTime = 2000;
	static constexpr auto SessionChangeMaximumSettleTime = 10000;
	static constexpr auto ServiceStartTimeout = 15000;
	static constexpr auto PublicKeyReportWaitTime = 5000;
};
