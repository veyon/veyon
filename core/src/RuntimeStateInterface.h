// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "PluginInterface.h"

// clazy:excludeall=copyable-polymorphic

// optional interface for plugins which change the state of the system at runtime in
// a way which persists beyond the lifetime of Veyon's processes (e.g. by disabling
// devices or adding firewall rules) - the configuration itself is not affected
class RuntimeStateInterface
{
public:
	// reverts all such changes, e.g. before uninstalling Veyon; returns false on failure
	virtual bool revertRuntimeState() = 0;
};

#define RuntimeStateInterface_iid "io.veyon.Veyon.Plugins.RuntimeStateInterface"

Q_DECLARE_INTERFACE(RuntimeStateInterface, RuntimeStateInterface_iid)
