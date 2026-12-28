// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>

#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <memory>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include "Logger.h"
#include "Paths.h"
#include "SasEventListener.h"
#include "VeyonConfiguration.h"
#include "WindowsInterception.h"
#include "WindowsProcesses.h"
#include "WindowsSecurity.h"
#include "WindowsServerProcess.h"
#include "WindowsServiceCore.h"
#include "WindowsStrings.h"
#include "WindowsTrustedDirectory.h"
#include "WtsSessionManager.h"
#include "CoreFunctions.h"
#include "Platform.h"

#include <aclapi.h>


WindowsServiceCore* WindowsServiceCore::s_instance = nullptr;


WindowsServiceCore::WindowsServiceCore(const QString& name,
									   const Veyon::Platform::ServiceFunctions::ServiceEntryPoint& serviceEntryPoint) :
	m_name(WindowsStrings::toWCharArray(name)),
	m_serviceEntryPoint(serviceEntryPoint)
{
	s_instance = this;

	// allocate session 0 (Veyon::Platform::SessionFunctions::DefaultSessionId) so we can always assign it to the console session
	if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Active ||
		(WtsSessionManager::activeSessions().size() <= 1 &&
		 WtsSessionManager::activeConsoleSession() != WtsSessionManager::InvalidSession))
	{
		m_sessionManager.openSession(QStringLiteral("0 (console)"));
	}

	// enable privileges required to create process with access token from other process
	WindowsSecurity::enablePrivilege(SE_ASSIGNPRIMARYTOKEN_NAME, true);
	WindowsSecurity::enablePrivilege(SE_INCREASE_QUOTA_NAME, true);
}



WindowsServiceCore* WindowsServiceCore::instance()
{
	if (s_instance == nullptr)
	{
		vCritical() << "invalid instance!";
	}

	return s_instance;
}



bool WindowsServiceCore::runAsService()
{
	static const std::array<SERVICE_TABLE_ENTRY, 2> dispatchTable = {{{m_name.get(), serviceMainStatic},
																	  {nullptr, nullptr}}};

	// do not perform any potentially long-running tasks here (e.g. checking the interception
	// driver installation) as the service control manager kills the service if it does not call
	// StartServiceCtrlDispatcher() within ServicesPipeTimeout (30 s by default) - the
	// interception driver check is therefore deferred to manageServerInstances()
	if (!StartServiceCtrlDispatcher(dispatchTable.data()))
	{
		vCritical() << "StartServiceCtrlDispatcher failed.";
		return false;
	}

	return true;
}



void WindowsServiceCore::manageServerInstances()
{
	// the service is fully up and running at this point so we can perform potentially
	// long-running tasks such as checking and (re)installing the interception driver
	WindowsInterception::checkInstallation();

	terminateOrphanedServers();

	std::unique_ptr<QThread> publicKeyReportThread(reportUntrustedPublicKeys());

	// without the event (e.g. created by someone else before) the servers are shut down through
	// their IPC endpoints only
	m_serverShutdownEvent = WindowsSecurity::createProtectedEvent(L"Global\\SessionEventVeyon");
	if (m_serverShutdownEvent)
	{
		ResetEvent(m_serverShutdownEvent);
	}

	if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Local)
	{
		manageServersForAllSessions();
	}
	else
	{
		manageServerForConsoleSession();
	}

	if (m_serverShutdownEvent)
	{
		CloseHandle(m_serverShutdownEvent);
		m_serverShutdownEvent = nullptr;
	}

	if (publicKeyReportThread && publicKeyReportThread->wait(PublicKeyReportWaitTime) == false)
	{
		// still busy with the file system: never hold up the service
		(void)publicKeyReportThread.release();
	}
}



QThread* WindowsServiceCore::reportUntrustedPublicKeys()
{
	// Everybody whose public key is found in the key directory may access this computer. Before
	// Veyon 4.12 the directory inherited its permissions from %ProgramData%, where users may create
	// files and directories, so point out keys which have not been stored by an administrator.
	if (VeyonCore::config().authenticationMethod() != VeyonCore::AuthenticationMethod::KeyFileAuthentication)
	{
		return nullptr;
	}

	// only on local disks: the owner of files on a network share says nothing about who may write
	// there, and a share which is not reachable would block for a long time
	const auto keyDirectoryPath = QDir::toNativeSeparators(
		QDir::cleanPath(VeyonCore::paths().expandPath(VeyonCore::config().publicKeyBaseDir())));
	if (keyDirectoryPath.size() < 3 || keyDirectoryPath.at(1) != QLatin1Char(':') || keyDirectoryPath.at(2) != QLatin1Char('\\') ||
		GetDriveTypeW(WindowsStrings::toConstWCharArray(keyDirectoryPath.left(3))) != DRIVE_FIXED)
	{
		return nullptr;
	}

	// in a thread of its own, so that the servers are started without waiting for the file system
	auto thread = QThread::create([keyDirectoryPath]() {
		static constexpr auto MaximumReportedKeys = 10;

		const QDir keyDirectory(keyDirectoryPath);
		const auto keyNames = keyDirectory.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);

		QStringList untrustedKeys;
		for (const auto& keyName : keyNames)
		{
			for (const auto& path : {keyDirectory.filePath(keyName), keyDirectory.filePath(keyName + QStringLiteral("/key"))})
			{
				PSID owner = nullptr;
				SmartSecurityDescriptor securityDescriptor;
				// no key file: nothing to report
				if (GetNamedSecurityInfoW(WindowsStrings::toConstWCharArray(QDir::toNativeSeparators(path)), SE_FILE_OBJECT,
										  OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr,
										  securityDescriptor.put()) == ERROR_SUCCESS &&
					WindowsTrustedDirectory::isTrustedSid(owner) == false)
				{
					untrustedKeys.append(keyName);
					break;
				}
			}
		}

		if (untrustedKeys.isEmpty())
		{
			return;
		}

		const auto furtherKeys = untrustedKeys.size() - MaximumReportedKeys;
		const auto message = QStringLiteral("%1 public key(s) for key file authentication in %2 not owned by SYSTEM or the "
											"Administrators group: %3%4 - remove every key which has not been stored there "
											"by an administrator")
								 .arg(untrustedKeys.size())
								 .arg(keyDirectoryPath, untrustedKeys.mid(0, MaximumReportedKeys).join(QStringLiteral(", ")),
									  furtherKeys > 0 ? QStringLiteral(" and %1 more").arg(furtherKeys) : QString());
		vCritical() << qUtf8Printable(message);
		VeyonCore::platform().coreFunctions().writeToNativeLoggingSystem(message, Logger::LogLevel::Warning);
	});
	thread->start();

	return thread;
}



void WindowsServiceCore::terminateOrphanedServers()
{
	// server instances still running at this point have been started by a previous service instance which
	// terminated abnormally (e.g. crashed or got killed) - they still occupy resources such as the
	// FeatureWorkerManager port, causing each server started by this service instance to fail immediately
	const auto serverFilePath = QDir::toNativeSeparators(VeyonCore::paths().serverFilePath());
	const auto serverFileName = QFileInfo(serverFilePath).fileName();

	PWTS_PROCESS_INFO processInfo = nullptr;
	DWORD processCount = 0;

	if (WTSEnumerateProcesses(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processInfo, &processCount) == false)
	{
		vWarning() << "failed to enumerate processes" << GetLastError();
		return;
	}

	QList<DWORD> orphanedServerProcessIds;

	for (DWORD i = 0; i < processCount; ++i)
	{
		const auto processId = processInfo[i].ProcessId;
		if (processId == 0 || processId == GetCurrentProcessId() ||
			serverFileName.compare(QString::fromWCharArray(processInfo[i].pProcessName), Qt::CaseInsensitive) != 0)
		{
			continue;
		}

		SmartHandle processHandle{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, processId)};
		if (!processHandle)
		{
			continue;
		}

		std::array<wchar_t, MAX_PATH + 1> imageFilePath{};
		auto imageFilePathLength = DWORD(imageFilePath.size());
		if (QueryFullProcessImageNameW(processHandle.get(), 0, imageFilePath.data(), &imageFilePathLength) &&
			serverFilePath.compare(QString::fromWCharArray(imageFilePath.data(), int(imageFilePathLength)),
								   Qt::CaseInsensitive) == 0)
		{
			orphanedServerProcessIds.append(processId);
		}
	}

	WTSFreeMemory(processInfo);

	for (const auto processId : std::as_const(orphanedServerProcessIds))
	{
		vWarning() << "terminating orphaned server process" << processId;
		WindowsProcesses::terminateProcess(processId);
	}
}



void WindowsServiceCore::manageServersForAllSessions()
{
	QMap<WtsSessionManager::SessionId, VeyonServerProcess*> serverProcesses;

	const auto activeSessionOnly = m_sessionManager.mode() == Veyon::Platform::SessionManager::Mode::Active;

	do
	{
		auto wtsSessionIds = WtsSessionManager::activeSessions();

		const auto consoleSessionId = WtsSessionManager::activeConsoleSession();
		if (consoleSessionId != WtsSessionManager::InvalidSession &&
			wtsSessionIds.contains(consoleSessionId) == false)
		{
			wtsSessionIds.append(consoleSessionId);
		}

		const auto includeConsoleSession = activeSessionOnly &&
			wtsSessionIds.size() == 1 &&
			wtsSessionIds.first() == consoleSessionId;
		const auto excludeConsoleSession = activeSessionOnly &&
			wtsSessionIds.size() > 1;

		if (excludeConsoleSession)
		{
			wtsSessionIds.removeAll(consoleSessionId);
		}

		for (auto it = serverProcesses.begin(); it != serverProcesses.end();)
		{
			if (wtsSessionIds.contains(it.key()) == false)
			{
				delete it.value();
				if (it.key() != consoleSessionId || excludeConsoleSession)
				{
					m_sessionManager.closeSession(QString::number(it.key()));
				}
				it = serverProcesses.erase(it);
			}
			else
			{
				it.value()->restartIfNotRunning();
				++it;
			}
		}

		for (auto wtsSessionId : std::as_const(wtsSessionIds))
		{
			if (serverProcesses.contains(wtsSessionId) == false)
			{
				if (wtsSessionId != consoleSessionId || includeConsoleSession)
				{
					m_sessionManager.openSession(QString::number(wtsSessionId));
				}

				serverProcesses[wtsSessionId] = new VeyonServerProcess(wtsSessionId, serverSessionId(wtsSessionId),
																	   m_dataManager);
			}
		}

		std::array<HANDLE, 2> events{m_sessionChangeEvent, m_stopServiceEvent};
		WaitForMultipleObjects(events.size(), events.data(), FALSE, SessionPollingInterval);

	} while (m_serviceStopRequested == 0);

	vInfo() << "Service shutdown";

	// the shutdown event is an auto-reset event which releases only one waiting server at a time,
	// so signal it repeatedly until all servers have exited or the grace period is over - like in
	// console session mode, keep signaling servers which are still starting up as they reset the event
	const auto anyServerRunning = [&serverProcesses](bool startingUpOnly) {
		return std::any_of(serverProcesses.cbegin(), serverProcesses.cend(),
						   [startingUpOnly](const VeyonServerProcess* serverProcess) {
							   return serverProcess->isRunning() &&
									  (startingUpOnly == false || serverProcess->uptime() < MinimumServerUptimeTime);
						   });
	};

	for (auto serverProcess : std::as_const(serverProcesses))
	{
		serverProcess->requestShutdown();
	}

	QElapsedTimer shutdownTimer;
	shutdownTimer.start();
	while (anyServerRunning(false) &&
		   (shutdownTimer.elapsed() < AllServersShutdownTimeout || anyServerRunning(true)))
	{
		SetEvent(m_serverShutdownEvent);
		Sleep(AllServersShutdownSignalInterval);
	}

	// don't wait for servers again which did not react within the grace period
	for (auto serverProcess : std::as_const(serverProcesses))
	{
		if (serverProcess->isRunning())
		{
			serverProcess->terminate();
		}
	}

	qDeleteAll(serverProcesses);
}



void WindowsServiceCore::manageServerForConsoleSession()
{
	VeyonServerProcess* serverProcess = nullptr;

	const auto stopServer = [this, &serverProcess]() {
		if (serverProcess)
		{
			serverProcess->requestShutdown();

			// the server resets the shutdown event while it is still starting up, so signal it
			// repeatedly until the server has exited or has been running long enough
			do
			{
				SetEvent(m_serverShutdownEvent);
			} while (serverProcess->waitForFinished(ServerShutdownSignalInterval) == false &&
					 serverProcess->uptime() < MinimumServerUptimeTime);

			delete serverProcess;
			serverProcess = nullptr;
		}
	};

	const auto startServer = [this, &serverProcess](WtsSessionManager::SessionId wtsSessionId) {
		if (m_serviceStopRequested == 0 &&
			wtsSessionId != WtsSessionManager::InvalidSession)
		{
			serverProcess = new VeyonServerProcess(wtsSessionId, Veyon::Platform::SessionFunctions::DefaultSessionId,
												   m_dataManager);
		}
	};

	auto oldWtsSessionId = WtsSessionManager::InvalidSession;

	do
	{
		const auto consoleSessionUserChanged = m_consoleSessionUserChanged.testAndSetOrdered(1, 0);
		const auto wtsSessionId = WtsSessionManager::activeConsoleSession();

		// only restart the server if the console session or its user actually changed - session change
		// events are also received for other sessions (e.g. RDP sessions) and come in bursts
		if (oldWtsSessionId != wtsSessionId || consoleSessionUserChanged)
		{
			if (oldWtsSessionId != wtsSessionId)
			{
				vInfo() << "Session ID changed from" << oldWtsSessionId << "to" << wtsSessionId;
			}
			else
			{
				vInfo() << "User of console session" << wtsSessionId << "changed";
			}

			stopServer();
			startServer(wtsSessionId);

			oldWtsSessionId = wtsSessionId;
		}
		else if (serverProcess && serverProcess->hasServerEndpointFailed())
		{
			// the server may still be running but can't use its IPC endpoint any longer (02 §1: too many
			// failed handshakes), so shut it down gracefully and start a new one with a new endpoint
			vCritical() << "IPC endpoint of server for WTS session" << wtsSessionId << "failed - restarting server";
			stopServer();
			startServer(wtsSessionId);
		}
		else if (serverProcess && serverProcess->isRunning() == false)
		{
			vDebug() << "server not running - (re)starting";
			if (wtsSessionId != WtsSessionManager::InvalidSession)
			{
				serverProcess->restartIfNotRunning();
			}
		}

		std::array<HANDLE, 2> events{m_sessionChangeEvent, m_stopServiceEvent};
		if (WaitForMultipleObjects(events.size(), events.data(), FALSE, SessionPollingInterval) == WAIT_OBJECT_0)
		{
			// act on a change to another valid console session immediately, otherwise (unchanged or
			// temporarily invalid console session) wait for further events
			const auto newWtsSessionId = WtsSessionManager::activeConsoleSession();
			if (newWtsSessionId == oldWtsSessionId || newWtsSessionId == WtsSessionManager::InvalidSession)
			{
				waitForSessionChangesToSettle();
			}
		}

	} while (m_serviceStopRequested == 0);

	vInfo() << "Service shutdown";

	stopServer();
}



void WindowsServiceCore::waitForSessionChangesToSettle()
{
	// wait until no further session change events have been received for SessionChangeSettleTime
	// so that a burst of events (e.g. when connecting or disconnecting an RDP session) is handled
	// at once after the session state has been settled
	QElapsedTimer settleTimer;
	settleTimer.start();

	std::array<HANDLE, 2> events{m_sessionChangeEvent, m_stopServiceEvent};
	while (m_serviceStopRequested == 0 &&
		   settleTimer.elapsed() < SessionChangeMaximumSettleTime &&
		   WaitForMultipleObjects(events.size(), events.data(), FALSE, SessionChangeSettleTime) == WAIT_OBJECT_0)
	{
	}
}



int WindowsServiceCore::serverSessionId(WtsSessionManager::SessionId wtsSessionId)
{
	if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Multi ||
		wtsSessionId == WtsSessionManager::activeConsoleSession())
	{
		return Veyon::Platform::SessionFunctions::DefaultSessionId;
	}

	const auto sessionId = m_sessionManager.sessionId(QString::number(wtsSessionId));
	return sessionId == Veyon::Platform::SessionFunctions::InvalidSessionId ? Veyon::Platform::SessionFunctions::DefaultSessionId : sessionId;
}



void WindowsServiceCore::serviceMainStatic(DWORD argc, LPWSTR* argv)
{
	Q_UNUSED(argc)
	Q_UNUSED(argv)

	instance()->serviceMain();
}



DWORD WindowsServiceCore::serviceCtrlStatic(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context)
{
	return instance()->serviceCtrl(ctrlCode, eventType, eventData, context);
}



void WindowsServiceCore::serviceMain()
{
	DWORD context = 1;

	m_statusHandle = RegisterServiceCtrlHandlerEx(m_name.get(), serviceCtrlStatic, &context);

	if (m_statusHandle == nullptr)
	{
		vCritical() << "Invalid service status handle";
		return;
	}

	memset(&m_status, 0, sizeof(m_status));
	m_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;

	if (reportStatus(SERVICE_START_PENDING, NO_ERROR, ServiceStartTimeout) == false)
	{
		vCritical() << "Service start timed out";
		reportStatus(SERVICE_STOPPED, 0, 0);
		return;
	}

	m_stopServiceEvent = CreateEvent(nullptr, false, false, nullptr);
	m_sessionChangeEvent = CreateEvent(nullptr, false, false, nullptr);

	if (reportStatus(SERVICE_RUNNING, NO_ERROR, 0) == false)
	{
		vCritical() << "Could not report service as running";
		return;
	}

	SasEventListener sasEventListener;
	sasEventListener.start();

	m_serviceEntryPoint();

	CloseHandle(m_sessionChangeEvent);
	CloseHandle(m_stopServiceEvent);

	sasEventListener.stop();
	sasEventListener.wait(SasEventListener::WaitPeriod);

	// Tell the service manager that we've stopped.
	reportStatus(SERVICE_STOPPED, 0, 0);
}



DWORD WindowsServiceCore::serviceCtrl(DWORD ctrlCode, DWORD eventType, LPVOID eventData, LPVOID context)
{
	Q_UNUSED(context);

	static const QMap<DWORD, const char*> controlMessages{
		{SERVICE_CONTROL_SHUTDOWN, "SHUTDOWN"},
		{SERVICE_CONTROL_STOP, "STOP"},
		{SERVICE_CONTROL_PAUSE, "PAUSE"},
		{SERVICE_CONTROL_CONTINUE, "CONTINUE"},
		{SERVICE_CONTROL_INTERROGATE, "INTERROGATE"},
		{SERVICE_CONTROL_PARAMCHANGE, "PARAM CHANGE"},
		{SERVICE_CONTROL_DEVICEEVENT, "DEVICE EVENT"},
		{SERVICE_CONTROL_HARDWAREPROFILECHANGE, "HARDWARE PROFILE CHANGE"},
		{SERVICE_CONTROL_POWEREVENT, "POWER EVENT"},
		{SERVICE_CONTROL_SESSIONCHANGE, "SESSION CHANGE"}};

	static const QMap<DWORD, const char*> sessionChangeEventTypes{
		{WTS_CONSOLE_CONNECT, "CONSOLE CONNECT"},
		{WTS_CONSOLE_DISCONNECT, "CONSOLE DISCONNECT"},
		{WTS_REMOTE_CONNECT, "REMOTE CONNECT"},
		{WTS_REMOTE_DISCONNECT, "REMOTE DISCONNECT"},
		{WTS_SESSION_LOGON, "LOGON"},
		{WTS_SESSION_LOGOFF, "LOGOFF"},
		{WTS_SESSION_LOCK, "LOCK"},
		{WTS_SESSION_UNLOCK, "UNLOCK"},
		{WTS_SESSION_REMOTE_CONTROL, "REMOTE CONTROL"},
		{WTS_SESSION_CREATE, "CREATE"},
		{WTS_SESSION_TERMINATE, "TERMINATE"}};

	if (ctrlCode != SERVICE_CONTROL_SESSIONCHANGE &&
		controlMessages.contains(ctrlCode))
	{
		vDebug() << "control code:" << controlMessages[ctrlCode] << "event type:" << eventType;
	}

	// What control code have we been sent?
	switch (ctrlCode)
	{
	case SERVICE_CONTROL_SHUTDOWN:
	case SERVICE_CONTROL_STOP:
		m_status.dwCurrentState = SERVICE_STOP_PENDING;
		m_serviceStopRequested = 1;
		SetEvent(m_stopServiceEvent);
		break;

	case SERVICE_CONTROL_INTERROGATE:
		// Service control manager just wants to know our state
		break;

	case SERVICE_CONTROL_SESSIONCHANGE:
	{
		const auto notification = reinterpret_cast<WTSSESSION_NOTIFICATION*>(eventData);
		if (sessionChangeEventTypes.contains(eventType))
		{
			vDebug() << "session change event:" << sessionChangeEventTypes[eventType]
					 << "for session" << (notification ? notification->dwSessionId : -1);
		}
		switch (eventType)
		{
		case WTS_SESSION_LOGON:
		case WTS_SESSION_LOGOFF:
			// the console session ID does not change when a user logs on or off in the console
			// session, but the server has to be restarted then (e.g. for the tray icon)
			if (notification && notification->dwSessionId == WtsSessionManager::activeConsoleSession())
			{
				m_consoleSessionUserChanged = 1;
			}
			SetEvent(m_sessionChangeEvent);
			break;
		case WTS_CONSOLE_CONNECT:
		case WTS_CONSOLE_DISCONNECT:
		case WTS_REMOTE_CONNECT:
		case WTS_REMOTE_DISCONNECT:
			SetEvent(m_sessionChangeEvent);
			break;
		}
		break;
	}

	default:
		// Control code not recognised
		break;
	}

	// Tell the control manager what we're up to.
	reportStatus(m_status.dwCurrentState, NO_ERROR, 0);

	return NO_ERROR;
}



// Service manager status reporting
bool WindowsServiceCore::reportStatus(DWORD state, DWORD exitCode, DWORD waitHint)
{
	static DWORD checkpoint = 1;
	bool result = true;

	// If we're in the start state then we don't want the control manager
	// sending us control messages because they'll confuse us.
	if (state == SERVICE_START_PENDING)
	{
		m_status.dwControlsAccepted = 0;
	}
	else
	{
		m_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
	}

	// Save the new status we've been given
	m_status.dwCurrentState = state;
	m_status.dwWin32ExitCode = exitCode;
	m_status.dwWaitHint = waitHint;

	// Update the checkpoint variable to let the SCM know that we
	// haven't died if requests take a long time
	if ((state == SERVICE_RUNNING) || (state == SERVICE_STOPPED))
	{
		m_status.dwCheckPoint = 0;
	}
	else
	{
		m_status.dwCheckPoint = checkpoint++;
	}

	// Tell the SCM our new status
	if (!(result = SetServiceStatus(m_statusHandle, &m_status)))
	{
		vCritical() << "SetServiceStatus failed.";
	}

	return result;
}
