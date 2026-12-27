// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <windows.h>

#include "VeyonCore.h"

#include <array>

// privileges of this process and security identifiers (SIDs)
class VEYON_CORE_EXPORT WindowsSecurity
{
public:
	struct alignas(SID) SecurityIdentifierBuffer : public std::array<std::byte, SECURITY_MAX_SID_SIZE>
	{
	};

	static bool enablePrivilege(LPCWSTR privilegeName, bool enable);

	// creates a named event which only SYSTEM and administrators can open; fails (nullptr) if an
	// event of that name exists already and has been created by someone else
	static HANDLE createProtectedEvent(LPCWSTR name);

	// kernel object (event, mutex, ...) created by SYSTEM, an administrator or the user of this process
	static bool isKernelObjectOwnerTrusted(HANDLE object);

	static QString securityIdentifierToString(const SecurityIdentifierBuffer& sidBuffer);
	static bool stringToSecurityIdentifier(const QString& sidString, SecurityIdentifierBuffer& sidBuffer);
};
