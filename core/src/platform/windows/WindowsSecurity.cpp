// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <aclapi.h>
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



HANDLE WindowsSecurity::createProtectedEvent(LPCWSTR name)
{
	SmartSecurityDescriptor securityDescriptor;
	if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1,
															 securityDescriptor.put(), nullptr) == false)
	{
		vCritical() << "could not create security descriptor:" << GetLastError();
		return nullptr;
	}

	SECURITY_ATTRIBUTES securityAttributes{};
	securityAttributes.nLength = sizeof(securityAttributes);
	securityAttributes.lpSecurityDescriptor = securityDescriptor.get();
	securityAttributes.bInheritHandle = false;

	SmartHandle event{CreateEventW(&securityAttributes, false, false, name)};
	const auto error = GetLastError();
	if (event.isInvalid())
	{
		vCritical() << "could not create event" << QString::fromWCharArray(name) << error;
		return nullptr;
	}

	// the security descriptor is not applied to an existing event, which anybody may have created
	if (error == ERROR_ALREADY_EXISTS && isKernelObjectOwnerTrusted(event.get()) == false)
	{
		vCritical() << "event" << QString::fromWCharArray(name) << "has been created by an untrusted user - not using it";
		return nullptr;
	}

	return event.release();
}



bool WindowsSecurity::isKernelObjectOwnerTrusted(HANDLE object)
{
	PSID owner = nullptr;
	SmartSecurityDescriptor securityDescriptor;
	if (GetSecurityInfo(object, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr,
						securityDescriptor.put()) != ERROR_SUCCESS ||
		owner == nullptr || IsValidSid(owner) == false)
	{
		return false;
	}

	if (IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid))
	{
		return true;
	}

	SmartToken processToken;
	std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> tokenUserBuffer{};
	DWORD tokenUserSize = 0;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, processToken.put()) == false ||
		GetTokenInformation(processToken.get(), TokenUser, tokenUserBuffer.data(), DWORD(tokenUserBuffer.size()),
							&tokenUserSize) == false)
	{
		return false;
	}

	return EqualSid(owner, reinterpret_cast<const TOKEN_USER*>(tokenUserBuffer.data())->User.Sid);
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
