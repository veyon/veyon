// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "PluginInterface.h"

class PlatformCoreFunctions;
class PlatformFilesystemFunctions;
class PlatformSecretFunctions;
class PlatformSessionFunctions;
class PlatformUserFunctions;

namespace Veyon::Platform {
class InputDeviceFunctions;
class NetworkFunctions;
class ServiceFunctions;
}

// clazy:excludeall=copyable-polymorphic

class PlatformPluginInterface
{
public:
	virtual PlatformCoreFunctions& coreFunctions() = 0;
	virtual PlatformFilesystemFunctions& filesystemFunctions() = 0;
	virtual Veyon::Platform::InputDeviceFunctions& inputDeviceFunctions() = 0;
	virtual Veyon::Platform::NetworkFunctions& networkFunctions() = 0;
	virtual PlatformSecretFunctions& secretFunctions() = 0;
	virtual Veyon::Platform::ServiceFunctions& serviceFunctions() = 0;
	virtual PlatformSessionFunctions& sessionFunctions() = 0;
	virtual PlatformUserFunctions& userFunctions() = 0;
};

using PlatformPluginInterfaceList = QList<PlatformPluginInterface*>;

#define PlatformPluginInterface_iid "io.veyon.Veyon.Plugins.PlatformPluginInterface"

Q_DECLARE_INTERFACE(PlatformPluginInterface, PlatformPluginInterface_iid)
