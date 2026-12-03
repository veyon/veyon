// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <windows.h>

#include <QTimer>

#include "VeyonCore.h"

// handling of windows which interfere with the screen capture (transparent topmost windows with a
// color key), active in veyon-server as configured (WindowsPlatformConfiguration)
class VEYON_CORE_EXPORT WindowsInterferingWindows
{
	Q_GADGET
public:
	enum class Handling {
		None,
		FixWindowAttributes,
		TerminateProcess,
		CloseSession
	};
	Q_ENUM(Handling)

	WindowsInterferingWindows();

private:
	void init();
	void inspectDesktopWindows();
	WINBOOL inspectDesktopWindow(HWND window);

	static constexpr auto DesktopWindowsInspectionInterval = 1000;

	Handling m_handling = Handling::None;
	QTimer m_desktopWindowsInspectionTimer;
};
