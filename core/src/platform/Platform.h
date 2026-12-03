// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "CoreFunctions.h"
#include "FilesystemFunctions.h"
#include "InputDeviceFunctions.h"
#include "NetworkFunctions.h"
#include "ServiceFunctions.h"
#include "SessionFunctions.h"
#include "UserFunctions.h"

namespace Veyon::Platform {

// the platform layer of this build, available through VeyonCore::platform() (WP25)
class VEYON_CORE_EXPORT Platform
{
public:
	CoreFunctions& coreFunctions()
	{
		return m_coreFunctions;
	}

	FilesystemFunctions& filesystemFunctions()
	{
		return m_filesystemFunctions;
	}

	InputDeviceFunctions& inputDeviceFunctions()
	{
		return m_inputDeviceFunctions;
	}

	NetworkFunctions& networkFunctions()
	{
		return m_networkFunctions;
	}

	ServiceFunctions& serviceFunctions()
	{
		return m_serviceFunctions;
	}

	SessionFunctions& sessionFunctions()
	{
		return m_sessionFunctions;
	}

	UserFunctions& userFunctions()
	{
		return m_userFunctions;
	}

private:
	CoreFunctions m_coreFunctions{};
	FilesystemFunctions m_filesystemFunctions{};
	NetworkFunctions m_networkFunctions{};
	ServiceFunctions m_serviceFunctions{};
	SessionFunctions m_sessionFunctions{};
	UserFunctions m_userFunctions{};
	// last, so destroyed first: re-enabling the input devices uses the other functions (Windows: the
	// service functions)
	InputDeviceFunctions m_inputDeviceFunctions{};
};

// creates the plugin object of this platform (LinuxPlatformPlugin, WindowsPlatformPlugin), which
// provides the platform's configuration page until it moves to the configurator (WP25 step 3)
QObject* createPluginObject(QObject* parent);

} // namespace Veyon::Platform
