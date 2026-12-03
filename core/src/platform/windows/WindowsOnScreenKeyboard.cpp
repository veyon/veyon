// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsCoreFunctions.h"
#include "WindowsOnScreenKeyboard.h"
#include "WtsSessionManager.h"


void WindowsOnScreenKeyboard::stop()
{
	WindowsCoreFunctions::terminateProcess(WtsSessionManager::findProcessId(QStringLiteral("osk.exe")));
	WindowsCoreFunctions::terminateProcess(WtsSessionManager::findProcessId(QStringLiteral("tabtip.exe")));
}
