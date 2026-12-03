// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "PluginInterface.h"


namespace Veyon::Platform {
class CoreFunctions;
class FilesystemFunctions;
class InputDeviceFunctions;
class NetworkFunctions;
class ServiceFunctions;
class SessionFunctions;
class UserFunctions;
}

// clazy:excludeall=copyable-polymorphic

class PlatformPluginInterface
{
public:
	virtual Veyon::Platform::CoreFunctions& coreFunctions() = 0;
	virtual Veyon::Platform::FilesystemFunctions& filesystemFunctions() = 0;
	virtual Veyon::Platform::InputDeviceFunctions& inputDeviceFunctions() = 0;
	virtual Veyon::Platform::NetworkFunctions& networkFunctions() = 0;
	virtual Veyon::Platform::ServiceFunctions& serviceFunctions() = 0;
	virtual Veyon::Platform::SessionFunctions& sessionFunctions() = 0;
	virtual Veyon::Platform::UserFunctions& userFunctions() = 0;
};

using PlatformPluginInterfaceList = QList<PlatformPluginInterface*>;

#define PlatformPluginInterface_iid "io.veyon.Veyon.Plugins.PlatformPluginInterface"

Q_DECLARE_INTERFACE(PlatformPluginInterface, PlatformPluginInterface_iid)
