// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <sddl.h>

#include "WindowsSecurity.h"
#include "WindowsSmartObjects.h"
#include "WindowsStrings.h"


bool WindowsSecurity::enablePrivilege(LPCWSTR privilegeName, bool enable)
{
	SmartToken processToken;
	if (!OpenProcessToken(GetCurrentProcess(),
						  TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY | TOKEN_READ, processToken.put()))
	{
		vCritical() << "could not open process token";
		return false;
	}

	LUID luid{};
	if (!LookupPrivilegeValue(nullptr, privilegeName, &luid))
	{
		vCritical() << "could not lookup privilege value" << privilegeName;
		return false;
	}

	TOKEN_PRIVILEGES tokenPrivileges{};
	tokenPrivileges.PrivilegeCount = 1;
	tokenPrivileges.Privileges[0].Luid = luid;
	tokenPrivileges.Privileges[0].Attributes = enable ? SE_PRIVILEGE_ENABLED : 0;

	const auto ret = AdjustTokenPrivileges(processToken.get(), false, &tokenPrivileges, 0, nullptr, nullptr);
	if (ret == false || GetLastError() != ERROR_SUCCESS)
	{
		vCritical() << "could not enable or disable privilege" << privilegeName;
		return false;
	}

	return true;
}



QString WindowsSecurity::securityIdentifierToString(const SecurityIdentifierBuffer& sidBuffer)
{
	SmartStringSID stringSid;
	if (ConvertSidToStringSidW(reinterpret_cast<PSID>(const_cast<std::byte*>(sidBuffer.data())), stringSid.put()))
	{
		const auto sidString = QString::fromWCharArray(stringSid.get());
		return sidString;
	}

	vCritical() << "Could not convert SID to string:" << GetLastError();

	return {};
}



bool WindowsSecurity::stringToSecurityIdentifier(const QString& sidString, SecurityIdentifierBuffer& sidBuffer)
{
	memset(sidBuffer.data(), 0, sidBuffer.size());

	SmartSID sid;
	if (ConvertStringSidToSid(WindowsStrings::toConstWCharArray(sidString), sid.put()) && sid)
	{
		const auto sidLength = GetLengthSid(sid.get());
		if (sidLength <= sidBuffer.size())
		{
			memcpy(sidBuffer.data(), sid.get(), sidLength);
		}
		return true;
	}

	vCritical() << "Could not convert SID string to SID:" << GetLastError();

	return false;
}
