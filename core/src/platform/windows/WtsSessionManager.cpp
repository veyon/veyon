// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <sddl.h>
#include <windows.h>
#include <wtsapi32.h>

#include "WindowsSecurity.h"
#include "WindowsStrings.h"
#include "WtsSessionManager.h"


WtsSessionManager::SessionId WtsSessionManager::currentSession()
{
	auto sessionId = InvalidSession;
	if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) == 0)
	{
		vWarning() << GetLastError();
		return InvalidSession;
	}

	return sessionId;
}



WtsSessionManager::SessionId WtsSessionManager::activeConsoleSession()
{
	return WTSGetActiveConsoleSessionId();
}



WtsSessionManager::SessionList WtsSessionManager::activeSessions()
{
	PWTS_SESSION_INFO sessions;
	DWORD sessionCount = 0;

	const auto result = WTSEnumerateSessions(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &sessionCount);
	if (result == false)
	{
		return {};
	}

	SessionList sessionList;
	sessionList.reserve(sessionCount);

	for (DWORD sessionIndex = 0; sessionIndex < sessionCount; ++sessionIndex)
	{
		const auto session = &sessions[sessionIndex];
		if (session->State == WTSActive ||
			QString::fromWCharArray(session->pWinStationName)
					.compare(QLatin1String("multiseat"), Qt::CaseInsensitive) == 0)
		{
			sessionList.append(session->SessionId);
		}
	}

	WTSFreeMemory(sessions);

	return sessionList;
}



QString WtsSessionManager::querySessionInformation(SessionId sessionId, SessionInfo sessionInfo)
{
	if (sessionId == InvalidSession)
	{
		vCritical() << "called with invalid session ID";
		return {};
	}

	WTS_INFO_CLASS infoClass{};

	switch (sessionInfo)
	{
	case SessionInfo::UserName: infoClass = WTSUserName; break;
	case SessionInfo::DomainName: infoClass = WTSDomainName; break;
	case SessionInfo::SessionUptime: infoClass = WTSSessionInfo; break;
	case SessionInfo::ClientAddress: infoClass = WTSClientAddress; break;
	case SessionInfo::ClientName: infoClass = WTSClientName; break;
	default:
		vCritical() << "invalid session info" << sessionInfo << "requested";
		return {};
	}

	QString result;
	LPWSTR queryBuffer = nullptr;
	DWORD bufferLen;

	if (WTSQuerySessionInformation(WTS_CURRENT_SERVER_HANDLE, sessionId, infoClass, &queryBuffer, &bufferLen))
	{
		switch (infoClass)
		{
		case WTSClientAddress:
		{
			const auto clientAddress = PWTS_CLIENT_ADDRESS(queryBuffer);
			switch (clientAddress->AddressFamily)
			{
			case AF_UNSPEC:
				result = QString::fromLatin1(reinterpret_cast<const char*>(clientAddress->Address));
				break;
			case AF_INET:
				result = QStringLiteral("%1.%2.%3.%4")
							 .arg(int(clientAddress->Address[2]))
							 .arg(int(clientAddress->Address[3]))
							 .arg(int(clientAddress->Address[4]))
							 .arg(int(clientAddress->Address[5]));
				break;
			case AF_INET6:
				for (int i = 2; i < 18; i++)
				{
					if (i != 2 && i % 2 == 0)
					{
						result.append(QLatin1Char(':'));
					}
					result.append(QStringLiteral("%1").arg(int(clientAddress->Address[i]), 16, 2, QLatin1Char('0')));
				}
				break;
			}
			break;
		}
		case WTSSessionInfo:
		{
			const auto sessionInfoData = PWTSINFO(queryBuffer);
			switch (sessionInfo)
			{
			case SessionInfo::SessionUptime:
				result = QString::number((sessionInfoData->CurrentTime.QuadPart -
										  qMax(sessionInfoData->ConnectTime.QuadPart, sessionInfoData->LogonTime.QuadPart)) /
										 (1000 * 1000 * 10));
				break;
			default:
				vCritical() << "unhandled session info" << sessionInfo;
				break;
			}
			break;
		}
		default:
			result = QString::fromWCharArray(queryBuffer);
			break;
		}
	}
	else
	{
		const auto lastError = GetLastError();
		vCritical() << lastError;
	}

	WTSFreeMemory(queryBuffer);

	return result;
}



QString WtsSessionManager::queryUserSid(SessionId sessionId)
{
	SmartToken userToken;
	if (WTSQueryUserToken(sessionId, userToken.put()) == false)
	{
		vCritical() << "could not query user token for session" << sessionId;
		return {};
	}

	DWORD tokenSize = 0;
	if (GetTokenInformation(userToken.get(), TokenUser, nullptr, 0, &tokenSize) ||
		tokenSize == 0 ||
		GetLastError() != ERROR_INSUFFICIENT_BUFFER)
	{
		return {};
	}

	std::vector<std::byte> userInfoBuffer(tokenSize);
	const auto userInfo = reinterpret_cast<PTOKEN_USER>(userInfoBuffer.data());
	if (!userInfo)
	{
		return {};
	}

	if (!GetTokenInformation(userToken.get(), TokenUser, userInfo, tokenSize, &tokenSize))
	{
		vCritical() << "failed to obtain information about user token for session" << sessionId;
		return {};
	}

	QString sid;
	SmartStringSID stringSid;
	if (ConvertSidToStringSid(userInfo->User.Sid, stringSid.put()) && stringSid)
	{
		sid = QString::fromWCharArray(stringSid.get());
	}

	return sid;
}



WtsSessionManager::ProcessId WtsSessionManager::findUserProcessId(const QString& userName, SessionId sessionId)
{
	WindowsSecurity::SecurityIdentifierBuffer userSIDBuffer{};
	const auto userSID = reinterpret_cast<PSID>(userSIDBuffer.data());
	DWORD sidLen = userSIDBuffer.size();
	std::array<wchar_t, DOMAIN_LENGTH> domainName{};
	DWORD domainLen = domainName.size();
	SID_NAME_USE sidNameUse;

	if (LookupAccountName(nullptr, // system name
						  WindowsStrings::toConstWCharArray(userName),
						  userSID,
						  &sidLen,
						  domainName.data(),
						  &domainLen,
						  &sidNameUse) == false)
	{
		const auto error = GetLastError();
		vCritical() << "could not look up SID structure:" << error;
		return InvalidProcess;
	}

	PWTS_PROCESS_INFO processInfo;
	DWORD processCount = 0;

	if (WTSEnumerateProcesses(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processInfo, &processCount) == false)
	{
		const auto error = GetLastError();
		vWarning() << "WTSEnumerateProcesses() failed:" << error;
		return InvalidProcess;
	}

	auto pid = InvalidProcess;

	const auto isExplorerProcess = [](LPCWSTR processName) {
		if (processName == nullptr)
		{
			return false;
		}
		return _wcsicmp(processName, L"explorer.exe") == 0;
	};

	// the same user may be logged on in several sessions
	const auto isInSession = [sessionId](const WTS_PROCESS_INFO& process) {
		return sessionId == InvalidSession || process.SessionId == sessionId;
	};

	const auto isProcessAccessible = [](DWORD processId) {
		if (processId == 0)
		{
			return false;
		}

		SmartHandle processHandle{OpenProcess(PROCESS_ALL_ACCESS, FALSE, processId)};
		return processHandle.isValid();
	};

	for (DWORD i = 0; i < processCount; ++i)
	{
		if (processInfo[i].ProcessId > 0 &&
			isInSession(processInfo[i]) &&
			processInfo[i].pUserSid != nullptr &&
			EqualSid(processInfo[i].pUserSid, userSID) &&
			isExplorerProcess(processInfo[i].pProcessName) &&
			isProcessAccessible(processInfo[i].ProcessId))
		{
			pid = processInfo[i].ProcessId;
			break;
		}
	}

	if (pid == InvalidProcess)
	{
		for (DWORD i = 0; i < processCount; ++i)
		{
			if (processInfo[i].ProcessId > 0 &&
				isInSession(processInfo[i]) &&
				processInfo[i].pUserSid != nullptr &&
				EqualSid(processInfo[i].pUserSid, userSID) &&
				isProcessAccessible(processInfo[i].ProcessId))
			{
				pid = processInfo[i].ProcessId;
				break;
			}
		}
	}

	WTSFreeMemory(processInfo);

	return pid;
}



WtsSessionManager::ProcessId WtsSessionManager::findSystemProcessId(const QString& processName, SessionId sessionId)
{
	PWTS_PROCESS_INFO processInfo = nullptr;
	DWORD processCount = 0;

	if (WTSEnumerateProcesses(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processInfo, &processCount) == false)
	{
		return InvalidProcess;
	}

	const auto isSystemProcess = [](const WTS_PROCESS_INFO& process) {
		if (process.pUserSid)
		{
			return IsWellKnownSid(process.pUserSid, WinLocalSystemSid) != FALSE;
		}

		// no SID reported: ask the process itself
		SmartHandle processHandle{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, process.ProcessId)};
		SmartToken processToken;
		std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> tokenUserBuffer{};
		DWORD tokenUserSize = 0;
		return processHandle.isValid() &&
			OpenProcessToken(processHandle.get(), TOKEN_QUERY, processToken.put()) &&
			GetTokenInformation(processToken.get(), TokenUser, tokenUserBuffer.data(), DWORD(tokenUserBuffer.size()),
								&tokenUserSize) &&
			IsWellKnownSid(reinterpret_cast<const TOKEN_USER*>(tokenUserBuffer.data())->User.Sid, WinLocalSystemSid);
	};

	auto pid = InvalidProcess;

	for (DWORD proc = 0; proc < processCount; ++proc)
	{
		if (processInfo[proc].ProcessId != 0 &&
			processInfo[proc].SessionId == sessionId &&
			isSystemProcess(processInfo[proc]) &&
			processName.compare(QString::fromWCharArray(processInfo[proc].pProcessName), Qt::CaseInsensitive) == 0)
		{
			pid = processInfo[proc].ProcessId;
			break;
		}
	}

	WTSFreeMemory(processInfo);

	return pid;
}



WtsSessionManager::ProcessId WtsSessionManager::findProcessId(const QString& processName, SessionId sessionId)
{
	PWTS_PROCESS_INFO processInfo = nullptr;
	DWORD processCount = 0;

	if (WTSEnumerateProcesses(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processInfo, &processCount) == false)
	{
		return InvalidProcess;
	}

	auto pid = InvalidProcess;

	for (DWORD proc = 0; proc < processCount; ++proc)
	{
		if (processInfo[proc].ProcessId == 0)
		{
			continue;
		}

		if (sessionId != InvalidSession && processInfo[proc].SessionId != sessionId)
		{
			continue;
		}

		if (processName.compare(QString::fromWCharArray(processInfo[proc].pProcessName), Qt::CaseInsensitive) == 0)
		{
			pid = processInfo[proc].ProcessId;
			break;
		}
	}

	WTSFreeMemory(processInfo);

	return pid;
}
