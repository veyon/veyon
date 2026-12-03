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

#include <memory>

namespace Veyon::Platform {

class PlatformPrivate;

// the platform layer of this build, available through VeyonCore::platform() (WP25)
class VEYON_CORE_EXPORT Platform
{
public:
	// sets up the process for the platform (PlatformLinux.cpp, PlatformWindows.cpp)
	Platform();
	~Platform();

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

	// state of the process setup, destroyed before the functions; null on OSes without state
	std::unique_ptr<PlatformPrivate> d;
};

} // namespace Veyon::Platform
