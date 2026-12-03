// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"
#include "WindowsSmartObjects.h"

// conversion of Qt strings for Windows API functions
class VEYON_CORE_EXPORT WindowsStrings
{
public:
	// newly allocated copy
	static SmartWCharPtr toWCharArray(const QString& qstring);
	// valid as long as qstring is unchanged
	static const wchar_t* toConstWCharArray(const QString& qstring);
};
