// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <dsgetdc.h>
#include <lm.h>
#include <wtsapi32.h>
#include <sddl.h>
#define SECURITY_WIN32
#include <security.h>

#include <QBuffer>

#include "LogonHelper.h"
#include "UserFunctions.h"
#include "VeyonConfiguration.h"
#include "WindowsOnScreenKeyboard.h"
#include "WindowsPlatformConfiguration.h"
#include "WindowsSecurity.h"
#include "WindowsStrings.h"
#include "WtsSessionManager.h"

#ifdef VEYON_WITH_ULTRAVNC
#include "DesktopInputController.h"
#include "authSSP.h"

#define XK_MISCELLANY

#include "keysymdef.h"
#endif

#include <vector>

namespace Veyon::Platform {

class UserFunctionsPrivate
{
public:
	LogonHelper m_logonHelper{};
};



UserFunctions::UserFunctions() :
	d(std::make_unique<UserFunctionsPrivate>())
{
}



UserFunctions::~UserFunctions() = default;



static std::optional<QByteArray> tokenUserSid(HANDLE token)
{
	DWORD needed = 0;
	GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
	if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0)
	{
		return std::nullopt;
	}

	QByteArray buffer(static_cast<int>(needed), Qt::Uninitialized);
	if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed))
	{
		return std::nullopt;
	}

	return buffer;
}



static HANDLE openCurrentEffectiveToken()
{
	HANDLE token = nullptr;

	if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token))
	{
		return token;
	}

	if (GetLastError() == ERROR_NO_TOKEN &&
		OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
	{
		return token;
	}

	return nullptr;
}



static bool isCurrentEffectiveUser(const SmartToken& sessionToken)
{
	SmartToken currentToken{openCurrentEffectiveToken()};
	if (!currentToken)
	{
		return false;
	}


	const auto currentUserBuffer = tokenUserSid(currentToken.get());
	const auto sessionUserBuffer = tokenUserSid(sessionToken.get());
	if (!currentUserBuffer || !sessionUserBuffer)
	{
		return false;
	}

	const auto currentUser = reinterpret_cast<const TOKEN_USER*>(currentUserBuffer->constData());
	const auto sessionUser = reinterpret_cast<const TOKEN_USER*>(sessionUserBuffer->constData());

	return EqualSid(currentUser->User.Sid, sessionUser->User.Sid);
}



static QString currentUserLoginName()
{
	const auto sessionId = WtsSessionManager::currentSession();

	auto username = WtsSessionManager::querySessionInformation(sessionId, WtsSessionManager::SessionInfo::UserName);
	auto domainName = WtsSessionManager::querySessionInformation(sessionId, WtsSessionManager::SessionInfo::DomainName);

	// check whether we just got the name of the local computer
	if (!domainName.isEmpty())
	{
		std::array<wchar_t, MAX_COMPUTERNAME_LENGTH + 1> computerName{}; // Flawfinder: ignore
		DWORD size = computerName.size();
		GetComputerName(computerName.data(), &size);

		if (domainName == QString::fromWCharArray(computerName.data()))
		{
			// reset domain name as we do not need to store local computer name
			domainName.clear();
		}
	}

	if (domainName.isEmpty())
	{
		return username;
	}

	return domainName + QLatin1Char('\\') + username;
}



static QString currentUserFullName()
{
	HANDLE sessionTokenRaw = nullptr;
	const auto sessionId = WtsSessionManager::currentSession();

	if (!WTSQueryUserToken(sessionId, &sessionTokenRaw))
	{
		vCritical() << "could not query user token for session" << sessionId;
		return {};
	}
	SmartToken sessionToken(sessionTokenRaw);

	const bool needImpersonation = !isCurrentEffectiveUser(sessionToken);

	bool impersonating = false;
	if (needImpersonation)
	{
		if (!ImpersonateLoggedOnUser(sessionToken.get())) // Flawfinder: ignore
		{
			vCritical() << "could not impersonate session user";
			return {};
		}
		impersonating = true;
	}

	std::array<wchar_t, 256> nameBuffer{};
	auto nameLength = DWORD(nameBuffer.size());

	QString fullName;
	if (GetUserNameExW(NameDisplay, nameBuffer.data(), &nameLength))
	{
		if (nameLength > 0)
		{
			fullName = QString::fromWCharArray(nameBuffer.data(), nameLength);
		}
	}
	else
	{
		const auto error = GetLastError();
		vWarning() << "GetUserNameExW failed:" << error;
	}

	if (impersonating)
	{
		RevertToSelf();
	}

	return fullName;
}



static QString domainFromUsername(const QString& username)
{
	const auto nameParts = username.split(QLatin1Char('\\'));
	if (nameParts.size() > 1)
	{
		return nameParts[0];
	}

	return {};
}



static QString domainController(const QString& domainName = {})
{
	const auto domainNamePointer = domainName.isEmpty() ? nullptr : WindowsStrings::toConstWCharArray(domainName);

	PDOMAIN_CONTROLLER_INFO dcInfo;

	const auto dsResult = DsGetDcName(nullptr, domainNamePointer, nullptr, nullptr, DS_DIRECTORY_SERVICE_REQUIRED, &dcInfo);
	if (dsResult == ERROR_SUCCESS)
	{
		const auto dcName = QString::fromUtf16(reinterpret_cast<const char16_t*>(dcInfo->DomainControllerName)).replace(QLatin1Char('\\'), QString());

		NetApiBufferFree(dcInfo);

		return dcName;
	}

	vWarning() << "DsGetDcName() failed with" << dsResult << "falling back to NetGetDCName()";

	LPBYTE outBuffer = nullptr;
	const auto netResult = NetGetDCName(nullptr, domainNamePointer, &outBuffer);
	if (netResult == NERR_Success)
	{
		const auto dcName = QString::fromUtf16(reinterpret_cast<const char16_t*>(outBuffer));

		NetApiBufferFree(outBuffer);

		return dcName;
	}

	vWarning() << "querying domain controller for domain" << domainName << "failed with:" << netResult;

	return {};
}



static QStringList domainUserGroups()
{
	const auto dc = domainController();

	LPBYTE outBuffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;

	const auto status = NetGroupEnum(WindowsStrings::toConstWCharArray(dc), 0, &outBuffer, MAX_PREFERRED_LENGTH,
									 &entriesRead, &totalEntries, nullptr);
	if (status == NERR_Success)
	{
		const auto* groupInfos = reinterpret_cast<GROUP_INFO_0*>(outBuffer);

		QStringList groupList;
		groupList.reserve(static_cast<int>(entriesRead));

		for (DWORD i = 0; i < entriesRead; ++i)
		{
			groupList += QString::fromUtf16(reinterpret_cast<const char16_t*>(groupInfos[i].grpi0_name));
		}

		if (entriesRead < totalEntries)
		{
			vWarning() << "not all domain groups fetched from DC" << dc << entriesRead << totalEntries;
		}

		NetApiBufferFree(outBuffer);

		return groupList;
	}
	else
	{
		vWarning() << "failed to fetch domain groups from DC" << dc << status;
	}

	return {};
}



static QStringList domainGroupsOfUser(const QString& username)
{
	const auto dc = domainController(domainFromUsername(username));
	const auto usernameWithoutDomain = VeyonCore::stripDomain(username);

	LPBYTE outBuffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;

	const auto status = NetUserGetGroups(WindowsStrings::toConstWCharArray(dc),
										 WindowsStrings::toConstWCharArray(usernameWithoutDomain),
										 0, &outBuffer, MAX_PREFERRED_LENGTH,
										 &entriesRead, &totalEntries);
	if (status == NERR_Success)
	{
		const auto* groupUsersInfo = reinterpret_cast<GROUP_USERS_INFO_0*>(outBuffer);

		QStringList groupList;
		groupList.reserve(static_cast<int>(entriesRead));

		for (DWORD i = 0; i < entriesRead; ++i)
		{
			groupList += QString::fromUtf16(reinterpret_cast<const char16_t*>(groupUsersInfo[i].grui0_name));
		}

		if (entriesRead < totalEntries)
		{
			vWarning() << "not all domain groups fetched for user" << username << "from DC" << dc
					   << entriesRead << totalEntries;
		}

		NetApiBufferFree(outBuffer);

		return groupList;
	}
	else
	{
		vWarning() << "failed to fetch domain groups for user" << username << "from DC" << dc << status;
	}

	return {};
}



static QStringList localUserGroups()
{
	LPBYTE outBuffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;

	const auto result = NetLocalGroupEnum(nullptr, 0, &outBuffer, MAX_PREFERRED_LENGTH,
										  &entriesRead, &totalEntries, nullptr);
	if (result == NERR_Success)
	{
		const auto* groupInfos = reinterpret_cast<LOCALGROUP_INFO_0*>(outBuffer);

		QStringList groupList;
		groupList.reserve(static_cast<int>(entriesRead));

		for (DWORD i = 0; i < entriesRead; ++i)
		{
			groupList += QString::fromUtf16(reinterpret_cast<const char16_t*>(groupInfos[i].lgrpi0_name));
		}

		if (entriesRead < totalEntries)
		{
			vWarning() << "not all local groups fetched" << entriesRead << totalEntries;
		}

		NetApiBufferFree(outBuffer);

		return groupList;
	}
	else
	{
		vWarning() << "failed to fetch local groups:" << result;
	}

	return {};
}



static QStringList localGroupsOfUser(const QString& username)
{
	LPBYTE outBuffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;

	const auto result = NetUserGetLocalGroups(nullptr, WindowsStrings::toConstWCharArray(username),
											  0, 0, &outBuffer, MAX_PREFERRED_LENGTH,
											  &entriesRead, &totalEntries);
	if (result == NERR_Success)
	{
		const auto* localGroupUsersInfo = reinterpret_cast<LOCALGROUP_USERS_INFO_0*>(outBuffer);

		QStringList groupList;
		groupList.reserve(static_cast<int>(entriesRead));

		for (DWORD i = 0; i < entriesRead; ++i)
		{
			groupList += QString::fromUtf16(reinterpret_cast<const char16_t*>(localGroupUsersInfo[i].lgrui0_name));
		}

		if (entriesRead < totalEntries)
		{
			vWarning() << "not all local groups fetched for user" << username << entriesRead << totalEntries;
		}

		NetApiBufferFree(outBuffer);

		return groupList;
	}
	else
	{
		vWarning() << "failed to fetch local groups for user" << username << result;
	}

	return {};
}



QString UserFunctions::queryCurrentUserProperty(UserProperty property)
{
	switch (property)
	{
	case UserProperty::LoginName: return currentUserLoginName();
	case UserProperty::FullName: return currentUserFullName();
	case UserProperty::None: break;
	}
	return {};
}



QStringList UserFunctions::userGroups(bool queryDomainGroups)
{
	auto groupList = localUserGroups();

	if (queryDomainGroups)
	{
		groupList.append(domainUserGroups());
	}

	groupList.removeDuplicates();
	groupList.removeAll({});

	return groupList;
}



QStringList UserFunctions::groupsOfUser(const QString& username, bool queryDomainGroups)
{
	auto groupList = localGroupsOfUser(username);

	if (queryDomainGroups)
	{
		groupList.append(domainGroupsOfUser(username));
	}

	groupList.removeDuplicates();
	groupList.removeAll({});

	return groupList;
}



QString UserFunctions::userGroupSecurityIdentifier(const QString& groupName)
{
	WindowsSecurity::SecurityIdentifierBuffer groupSid{};
	DWORD sidLen = groupSid.size();
	std::array<wchar_t, DOMAIN_LENGTH> domain{};

	DWORD domainLen = domain.size();

	SID_NAME_USE sidNameUse;

	if (LookupAccountName(nullptr, WindowsStrings::toConstWCharArray(groupName),
						  groupSid.data(), &sidLen,
						  domain.data(), &domainLen, &sidNameUse) == false)
	{
		vCritical() << "Could not look up SID structure:" << GetLastError();
		return {};
	}

	return WindowsSecurity::securityIdentifierToString(groupSid);
}



bool UserFunctions::isAnyUserLoggedOn()
{
	const auto sessions = WtsSessionManager::activeSessions();
	for (const auto session : sessions)
	{
		if (WtsSessionManager::querySessionInformation(session, WtsSessionManager::SessionInfo::UserName).isEmpty() == false)
		{
			return true;
		}
	}

	return false;
}



UserFunctions::UserIdentity UserFunctions::queryUserIdentity(const QString& username)
{
	const auto accountName = WindowsStrings::toWCharArray(username);

	DWORD sidSize = 0;
	DWORD domainSize = 0;
	SID_NAME_USE sidType{};
	LookupAccountNameW(nullptr, accountName.get(), nullptr, &sidSize, nullptr, &domainSize, &sidType);
	if (sidSize == 0)
	{
		vWarning() << "could not look up SID of user" << username << GetLastError();
		return {};
	}

	std::vector<BYTE> sid(sidSize);
	std::vector<wchar_t> domain(domainSize + 1);
	if (LookupAccountNameW(nullptr, accountName.get(), sid.data(), &sidSize, domain.data(), &domainSize, &sidType) == FALSE ||
		sidType != SidTypeUser)
	{
		vWarning() << "could not look up SID of user" << username << GetLastError();
		return {};
	}

	LPWSTR sidString = nullptr;
	if (ConvertSidToStringSidW(sid.data(), &sidString) == FALSE)
	{
		return {};
	}

	const auto securityIdentifier = QString::fromWCharArray(sidString);
	LocalFree(sidString);

	return {-1, securityIdentifier};
}



bool UserFunctions::prepareLogon(const QString& username, const Password& password)
{
#ifndef VEYON_WITH_ULTRAVNC
	Q_UNUSED(username)
	Q_UNUSED(password)
	vCritical() << "user logon is not supported as Veyon has been built without UltraVNC";
	return false;
#else
	if (d->m_logonHelper.prepare(username, password))
	{
		logoff();
		return true;
	}

	return false;
#endif
}



bool UserFunctions::performLogon(const QString& username, const Password& password)
{
#ifndef VEYON_WITH_ULTRAVNC
	Q_UNUSED(username)
	Q_UNUSED(password)
	vCritical() << "user logon is not supported as Veyon has been built without UltraVNC";
	return false;
#else
	WindowsPlatformConfiguration config(&VeyonCore::config());

	DesktopInputController input(config.logonKeyPressInterval());

	const auto ctrlAltDel = []() {
		SmartHandle sasEvent{OpenEvent(EVENT_MODIFY_STATE, false, L"Global\\VeyonServiceSasEvent")};
		if (sasEvent.isValid())
		{
			SetEvent(sasEvent.get());
		}
	};

	const auto sendString = [&input](const QString& string) {
		for (const auto& character : string)
		{
			input.pressAndReleaseKey(character);
		}
	};

	WindowsOnScreenKeyboard::stop();

	ctrlAltDel();

	QThread::msleep(static_cast<unsigned long>(config.logonInputStartDelay()));

	if (config.logonConfirmLegalNotice())
	{
		input.pressAndReleaseKey(XK_Return);
		QThread::msleep(static_cast<unsigned long>(config.logonInputStartDelay()));
	}

	input.pressAndReleaseKey(XK_Delete);

	sendString(username);

	input.pressAndReleaseKey(XK_Tab);

	sendString(QString::fromUtf8(password.constData(), password.size()));

	input.pressAndReleaseKey(XK_Return);

	return true;
#endif
}



void UserFunctions::logoff()
{
	ExitWindowsEx(EWX_LOGOFF | (EWX_FORCE | EWX_FORCEIFHUNG), SHTDN_REASON_MAJOR_OTHER);
}



bool UserFunctions::authenticate(const QString& username, const Password& password)
{
	QString domain;
	QString user;

	const auto userNameParts = username.split(QLatin1Char('\\'));
	if (userNameParts.count() == 2)
	{
		domain = userNameParts[0];
		user = userNameParts[1];
	}
	else
	{
		user = username;
	}

	auto domainWide = WindowsStrings::toWCharArray(domain);
	auto userWide = WindowsStrings::toWCharArray(user);
	auto passwordString = QString::fromUtf8(password.constData(), password.size());
	const auto passwordLength = size_t(passwordString.size());
	auto passwordWide = WindowsStrings::toWCharArray(passwordString);
	passwordString.fill(QChar(0));
	// no copy of the password stays behind on the heap
	const auto wipePassword = qScopeGuard([&passwordWide, passwordLength]() {
		SecureZeroMemory(passwordWide.get(), passwordLength * sizeof(wchar_t));
	});

#ifdef VEYON_WITH_ULTRAVNC
	if (WindowsPlatformConfiguration(&VeyonCore::config()).disableSSPIBasedUserAuthentication() == false)
	{
		const bool result = SSPLogonUser(domainWide.get(), userWide.get(), passwordWide.get());
		const auto error = GetLastError();
		vDebug() << "SSPLogonUser()" << result << error;
		return result;
	}
#else
	vDebug() << "SSPI-based user authentication is not available as Veyon has been built without UltraVNC, "
				"using LogonUserW() instead";
#endif

	bool result = false;

	for (auto logonProvider : {LOGON32_PROVIDER_DEFAULT, LOGON32_PROVIDER_WINNT50, LOGON32_PROVIDER_WINNT40})
	{
		SmartHandle token;
		result = LogonUserW(userWide.get(), domain.isEmpty() ? nullptr : domainWide.get(), passwordWide.get(),
							LOGON32_LOGON_NETWORK, logonProvider, token.put());
		const auto error = GetLastError();
		vDebug() << "LogonUserW()" << logonProvider << result << error;
		if (token)
		{
			break;
		}
	}

	return result;
}

} // namespace Veyon::Platform
