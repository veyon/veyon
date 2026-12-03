// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PlatformPluginInterface.h"
#include "PlatformUserFunctions.h"
#include "VeyonConfiguration.h"
#include "WindowsInterferingWindows.h"
#include "WindowsPlatformConfiguration.h"
#include "WindowsSmartObjects.h"


WindowsInterferingWindows::WindowsInterferingWindows()
{
	if (VeyonCore::component() == VeyonCore::Component::Server)
	{
		QObject::connect(VeyonCore::instance(), &VeyonCore::initialized,
						 VeyonCore::instance(), [this]() { init(); });
	}
}



void WindowsInterferingWindows::init()
{
	WindowsPlatformConfiguration config(&VeyonCore::config());

	m_handling = config.interferingWindowsHandling();

	if (m_handling != Handling::None)
	{
		QObject::connect(&m_desktopWindowsInspectionTimer, &QTimer::timeout, &m_desktopWindowsInspectionTimer, [this]() {
			inspectDesktopWindows();
		});
		m_desktopWindowsInspectionTimer.start(DesktopWindowsInspectionInterval);
	}
}



void WindowsInterferingWindows::inspectDesktopWindows()
{
	EnumWindows([](HWND window, LPARAM instance) -> WINBOOL CALLBACK {
		const auto _this = reinterpret_cast<WindowsInterferingWindows*>(instance);
		return _this->inspectDesktopWindow(window);
	}, LPARAM(this));
}



WINBOOL WindowsInterferingWindows::inspectDesktopWindow(HWND window)
{
	const auto windowStyle = GetWindowLong(window, GWL_EXSTYLE);
	if (windowStyle & (WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED))
	{
		COLORREF crKey;
		BYTE alpha;
		DWORD flags;
		if (GetLayeredWindowAttributes(window, &crKey, &alpha, &flags) && (flags & LWA_COLORKEY))
		{
			std::wstring windowTitle(GetWindowTextLength(window) + 1, L'\0');
			GetWindowTextW(window, &windowTitle[0], windowTitle.size());

			switch (m_handling)
			{
			case Handling::FixWindowAttributes:
				vDebug() << "fixing attributes of interfering window" << window << windowTitle << flags << crKey << alpha;
				SetLayeredWindowAttributes(window, 0, 255, LWA_COLORKEY | LWA_ALPHA);
				SetWindowLong(window, GWL_EXSTYLE,
							  windowStyle & ~(WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOPMOST));
				RedrawWindow(window, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
				ShowWindow(window, SW_HIDE);
				break;
			case Handling::TerminateProcess:
			{
				vDebug() << "terminating process of interfering window" << window << windowTitle << flags << crKey << alpha;
				DWORD processId = 0;
				if (GetWindowThreadProcessId(window, &processId))
				{
					SmartHandle processHandle{OpenProcess(PROCESS_TERMINATE, 0, processId)};
					if (processHandle)
					{
						TerminateProcess(processHandle.get(), 0);
					}
					else
					{
						PostMessage(window, WM_QUIT, 0, 0);
					}
				}
				break;
			}
			case Handling::CloseSession:
				vDebug() << "closing session due to interfering window" << window << windowTitle << flags << crKey << alpha;
				VeyonCore::platform().userFunctions().logoff();
				break;
			default:
				break;
			}
		}
	}
	return TRUE;
}
