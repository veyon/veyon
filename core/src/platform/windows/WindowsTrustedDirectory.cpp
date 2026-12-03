// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <QScopeGuard>

#include "Random.h"
#include "WindowsTrustedDirectory.h"

#include <array>

// rights other principals may have with DaclCheck::ReadOnlyForOthers (0x1200a9 and the generic forms)
static constexpr ACCESS_MASK ReadAndExecuteAccess = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE | GENERIC_READ | GENERIC_EXECUTE;



LPCWSTR WindowsTrustedDirectory::wideString(const QString& string)
{
	return reinterpret_cast<LPCWSTR>(string.utf16());
}



bool WindowsTrustedDirectory::isTrustedSid(PSID sid)
{
	return sid && IsValidSid(sid) &&
		(IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid));
}



bool WindowsTrustedDirectory::hasTrustedSecurity(HANDLE handle, DaclCheck daclCheck)
{
	PSID owner = nullptr;
	PACL dacl = nullptr;
	SmartSecurityDescriptor securityDescriptor;
	if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
						&owner, nullptr, &dacl, nullptr, securityDescriptor.put()) != ERROR_SUCCESS ||
		isTrustedSid(owner) == false)
	{
		return false;
	}

	if (daclCheck == DaclCheck::None)
	{
		return true;
	}

	SECURITY_DESCRIPTOR_CONTROL control = 0;
	DWORD revision = 0;
	// a NULL DACL grants full access to everyone
	if (dacl == nullptr ||
		GetSecurityDescriptorControl(securityDescriptor.get(), &control, &revision) == FALSE ||
		(control & SE_DACL_PROTECTED) == 0)
	{
		return false;
	}

	for (DWORD i = 0; i < dacl->AceCount; ++i)
	{
		LPVOID ace = nullptr;
		if (GetAce(dacl, i, &ace) == FALSE || ace == nullptr)
		{
			return false;
		}
		const auto header = static_cast<const ACE_HEADER*>(ace);
		if (header->AceType == ACCESS_DENIED_ACE_TYPE)
		{
			continue;
		}
		// any other allow ACE type (object, callback, …) is refused
		if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
		{
			return false;
		}
		const auto allowedAce = static_cast<ACCESS_ALLOWED_ACE*>(ace);
		if (isTrustedSid(&allowedAce->SidStart))
		{
			continue;
		}
		// also inherit-only ACEs: they apply to the files created in the directory
		if (daclCheck == DaclCheck::TrustedOnly || (allowedAce->Mask & ~ReadAndExecuteAccess) != 0)
		{
			return false;
		}
	}

	return true;
}



SmartFileHandle WindowsTrustedDirectory::open(const QString& path, DaclCheck daclCheck, bool* isUntrusted)
{
	if (isUntrusted)
	{
		*isUntrusted = false;
	}

	SmartFileHandle handle(CreateFileW(wideString(path), READ_CONTROL | FILE_LIST_DIRECTORY | FILE_TRAVERSE,
									   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
									   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	if (handle.isInvalid())
	{
		return {};
	}

	BY_HANDLE_FILE_INFORMATION information{};
	if (GetFileInformationByHandle(handle.get(), &information) == FALSE ||
		(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
		(information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
		hasTrustedSecurity(handle.get(), daclCheck) == false)
	{
		vCritical() << "refusing directory with wrong type, owner or permissions:" << path;
		if (isUntrusted)
		{
			*isUntrusted = true;
		}
		return {};
	}

	return handle;
}



bool WindowsTrustedDirectory::create(const QString& path, LPCWSTR securityDescriptor, bool mustCreate)
{
	SECURITY_ATTRIBUTES attributes{};
	attributes.nLength = sizeof(attributes);
	if (ConvertStringSecurityDescriptorToSecurityDescriptorW(securityDescriptor, SDDL_REVISION_1,
															 &attributes.lpSecurityDescriptor, nullptr) == FALSE)
	{
		return false;
	}
	const auto freeDescriptor = qScopeGuard([&attributes]() { LocalFree(attributes.lpSecurityDescriptor); });

	if (CreateDirectoryW(wideString(path), &attributes) == FALSE &&
		(mustCreate || GetLastError() != ERROR_ALREADY_EXISTS))
	{
		vCritical() << "failed to create directory" << path << "- error" << GetLastError();
		return false;
	}

	return true;
}



bool WindowsTrustedDirectory::setPrivilege(LPCWSTR privilegeName, bool enable)
{
	SmartHandle token;
	LUID luid{};
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, token.put()) == FALSE ||
		LookupPrivilegeValueW(nullptr, privilegeName, &luid) == FALSE)
	{
		return false;
	}

	TOKEN_PRIVILEGES privileges{};
	privileges.PrivilegeCount = 1;
	privileges.Privileges[0].Luid = luid;
	privileges.Privileges[0].Attributes = enable ? SE_PRIVILEGE_ENABLED : 0;

	return AdjustTokenPrivileges(token.get(), FALSE, &privileges, sizeof(privileges), nullptr, nullptr) &&
		GetLastError() == ERROR_SUCCESS;
}



bool WindowsTrustedDirectory::isReparsePoint(const QString& path)
{
	const auto attributes = GetFileAttributesW(wideString(path));
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}



bool WindowsTrustedDirectory::isEmpty(const QString& path)
{
	WIN32_FIND_DATAW findData{};
	const QString pattern = path + QStringLiteral("\\*");
	const auto findHandle = FindFirstFileW(wideString(pattern), &findData);
	if (findHandle == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	const auto closeFind = qScopeGuard([findHandle]() { FindClose(findHandle); });

	do
	{
		const auto name = QString::fromWCharArray(findData.cFileName);
		if (name != QLatin1String(".") && name != QLatin1String(".."))
		{
			return false;
		}
	} while (FindNextFileW(findHandle, &findData));

	return true;
}



bool WindowsTrustedDirectory::moveAside(const QString& path)
{
	static constexpr int Attempts = 5;
	static constexpr DWORD RetryDelayMs = 200;

	for (int attempt = 0; attempt < Attempts; ++attempt)
	{
		const auto randomSuffix = Veyon::Crypto::Random::hex(8);
		if (randomSuffix.has_value() == false)
		{
			return false;
		}
		const QString asidePath = path + QStringLiteral(".untrusted-") + *randomSuffix;
		if (MoveFileExW(wideString(path), wideString(asidePath), 0))
		{
			vWarning() << "moved untrusted directory" << path << "to" << asidePath;
			return true;
		}
		Sleep(RetryDelayMs);
	}

	vCritical() << "failed to move untrusted directory" << path << "aside - error" << GetLastError();
	return false;
}



bool WindowsTrustedDirectory::takeOver(const QString& path, LPCWSTR securityDescriptor)
{
	// open and change the directory regardless of its current DACL and owner (only for this call)
	static constexpr std::array<LPCWSTR, 3> Privileges{L"SeTakeOwnershipPrivilege", L"SeRestorePrivilege",
													   L"SeBackupPrivilege"};
	for (const auto privilege : Privileges)
	{
		setPrivilege(privilege, true);
	}
	const auto disablePrivileges = qScopeGuard([]() {
		for (const auto privilege : Privileges)
		{
			setPrivilege(privilege, false);
		}
	});

	SmartFileHandle handle(CreateFileW(wideString(path), READ_CONTROL | WRITE_DAC | WRITE_OWNER,
									   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
									   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	BY_HANDLE_FILE_INFORMATION information{};
	if (handle.isInvalid() ||
		GetFileInformationByHandle(handle.get(), &information) == FALSE ||
		(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
		(information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
	{
		vCritical() << "can't take over directory" << path << "- error" << GetLastError();
		return false;
	}

	SmartSecurityDescriptor descriptor;
	PSID owner = nullptr;
	PACL dacl = nullptr;
	BOOL ownerDefaulted = FALSE;
	BOOL daclPresent = FALSE;
	BOOL daclDefaulted = FALSE;
	if (ConvertStringSecurityDescriptorToSecurityDescriptorW(securityDescriptor, SDDL_REVISION_1, descriptor.put(),
															 nullptr) == FALSE ||
		GetSecurityDescriptorOwner(descriptor.get(), &owner, &ownerDefaulted) == FALSE ||
		GetSecurityDescriptorDacl(descriptor.get(), &daclPresent, &dacl, &daclDefaulted) == FALSE ||
		daclPresent == FALSE || dacl == nullptr)
	{
		return false;
	}

	const auto result = SetSecurityInfo(handle.get(), SE_FILE_OBJECT,
										OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
											PROTECTED_DACL_SECURITY_INFORMATION,
										owner, nullptr, dacl, nullptr);
	if (result != ERROR_SUCCESS)
	{
		vCritical() << "failed to take over directory" << path << "- error" << result;
		return false;
	}

	vWarning() << "took over directory with foreign owner or permissions:" << path;

	return true;
}
