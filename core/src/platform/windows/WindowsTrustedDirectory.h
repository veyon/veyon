// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <windows.h>

#include "VeyonCore.h"
#include "WindowsSmartObjects.h"

// Directories only SYSTEM and Administrators may change (secret store, TLS host certificate):
// created with an explicit security descriptor, verified by handle (owner, DACL, type), reparse
// points are never followed
class VEYON_CORE_EXPORT WindowsTrustedDirectory
{
public:
	enum class DaclCheck {
		None,			   // owner only
		TrustedOnly,	   // protected DACL, allow ACEs for SYSTEM and Administrators only
		ReadOnlyForOthers, // protected DACL, others may only read and execute (also in inherit-only ACEs)
	};

	static bool isTrustedSid(PSID sid);

	// owner SYSTEM or Administrators and the DACL as requested
	static bool hasTrustedSecurity(HANDLE handle, DaclCheck daclCheck);

	// directory handle without FILE_SHARE_DELETE so that the directory can't be renamed or replaced
	// while it is in use; isUntrusted tells an existing directory with wrong type or security from
	// other errors; reparse points are refused
	static SmartFileHandle open(const QString& path, DaclCheck daclCheck, bool* isUntrusted = nullptr);

	// creates the directory (only the last path component); an existing one is accepted unless
	// mustCreate is set (e.g. after moving an untrusted directory aside)
	static bool create(const QString& path, LPCWSTR securityDescriptor, bool mustCreate = false);

	static bool isReparsePoint(const QString& path);
	static bool isEmpty(const QString& path);

	// renames path itself (a reparse point is renamed, never its target); retried because another
	// process may hold a handle without FILE_SHARE_DELETE for a moment
	static bool moveAside(const QString& path);

	// takes ownership of the directory itself and replaces its DACL, by handle: the handle is opened
	// with FILE_FLAG_OPEN_REPARSE_POINT and refused if it is a reparse point, so no junction or
	// symlink is followed (unlike takeown/icacls)
	static bool takeOver(const QString& path, LPCWSTR securityDescriptor);

private:
	static LPCWSTR wideString(const QString& string);
	static bool setPrivilege(LPCWSTR privilegeName, bool enable);
};
