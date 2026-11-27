// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Configuration/Proxy.h"

// DisplayIndex: -1 shows all displays in one framebuffer (in points, like the screen geometries the master selects
// a screen with), 0..n a single display. NativeResolution applies to a single display only, which includes -1 on
// a computer with one display.
#define FOREACH_MAC_VNC_CONFIG_PROPERTY(OP) \
	OP(MacVncConfiguration, m_configuration, bool, viewOnly, setViewOnly, "ViewOnly", "MacVncServer", false, Configuration::Property::Flag::Standard) \
	OP(MacVncConfiguration, m_configuration, bool, preventDimming, setPreventDimming, "PreventDimming", "MacVncServer", false, Configuration::Property::Flag::Advanced) \
	OP(MacVncConfiguration, m_configuration, bool, preventSleep, setPreventSleep, "PreventSleep", "MacVncServer", true, Configuration::Property::Flag::Advanced) \
	OP(MacVncConfiguration, m_configuration, int, displayIndex, setDisplayIndex, "DisplayIndex", "MacVncServer", -1, Configuration::Property::Flag::Advanced) \
	OP(MacVncConfiguration, m_configuration, bool, nativeResolution, setNativeResolution, "NativeResolution", "MacVncServer", true, Configuration::Property::Flag::Advanced)

DECLARE_CONFIG_PROXY(MacVncConfiguration, FOREACH_MAC_VNC_CONFIG_PROPERTY)
