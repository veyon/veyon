// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <windows.h>

#include "PlatformServiceFunctions.h"
#include "PlatformSessionManager.h"
#include "ServiceDataManager.h"
#include "WindowsSmartObjects.h"

class WindowsServiceCore
{
public:
	// auto-reset event signaled to request servers to shut down (also evaluated by UltraVNC)
	static constexpr auto ServerShutdownEventName = L"Global\\SessionEventVeyon";

	WindowsServiceCore(const QString& name, const PlatformServiceFunctions::ServiceEntryPoint& serviceEntryPoint);
	~WindowsServiceCore() = default;

	static WindowsServiceCore* instance();

	bool runAsService();

	void manageServerInstances();

private:
	void terminateOrphanedServers();
	void manageServersForAllSessions();
	void manageServerForConsoleSession();
	void waitForSessionChangesToSettle();

	static void WINAPI serviceMainStatic(DWORD argc, LPWSTR* argv);
	static DWORD WINAPI serviceCtrlStatic(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context);

	void serviceMain();
	DWORD serviceCtrl(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context);
	bool reportStatus(DWORD state, DWORD exitCode, DWORD waitHint);

	SmartWCharPtr m_name;
	const PlatformServiceFunctions::ServiceEntryPoint& m_serviceEntryPoint;

	static WindowsServiceCore* s_instance;
	SERVICE_STATUS m_status{};
	SERVICE_STATUS_HANDLE m_statusHandle{nullptr};
	HANDLE m_sessionChangeEvent{nullptr};
	HANDLE m_stopServiceEvent{nullptr};
	HANDLE m_serverShutdownEvent{nullptr};
	QAtomicInt m_serviceStopRequested{0};
	QAtomicInt m_consoleSessionUserChanged{0};

	ServiceDataManager m_dataManager{};
	PlatformSessionManager m_sessionManager{};

	static constexpr auto SessionPollingInterval = 5000;
	static constexpr auto MinimumServerUptimeTime = 10000;
	static constexpr auto ServerShutdownSignalInterval = 100;
	static constexpr auto AllServersShutdownSignalInterval = 10;
	static constexpr auto AllServersShutdownTimeout = 5000;
	static constexpr auto SessionChangeSettleTime = 2000;
	static constexpr auto SessionChangeMaximumSettleTime = 10000;
	static constexpr auto ServiceStartTimeout = 15000;
};
