// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsOnScreenKeyboard.h"
#include "WindowsProcesses.h"
#include "WtsSessionManager.h"


void WindowsOnScreenKeyboard::stop()
{
	WindowsProcesses::terminateProcess(WtsSessionManager::findProcessId(QStringLiteral("osk.exe")));
	WindowsProcesses::terminateProcess(WtsSessionManager::findProcessId(QStringLiteral("tabtip.exe")));
}
