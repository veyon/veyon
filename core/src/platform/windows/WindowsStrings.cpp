// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsStrings.h"


SmartWCharPtr WindowsStrings::toWCharArray(const QString& qstring)
{
	auto wcharArray = new wchar_t[qstring.size() + 1];
	qstring.toWCharArray(wcharArray);
	wcharArray[qstring.size()] = 0;

	return SmartWCharPtr{wcharArray};
}



const wchar_t* WindowsStrings::toConstWCharArray(const QString& qstring)
{
	return reinterpret_cast<const wchar_t*>(qstring.utf16());
}
