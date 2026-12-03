// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "MacOSCoreNative.h"
#include "VeyonCore.h"

#include <functional>

// restart, shutdown and logout requests: root uses shutdown(8), the session user asks loginwindow
class VEYON_CORE_EXPORT MacOSSessionControl
{
public:
	// tests only: called instead of running /sbin/shutdown or sending the loginwindow event, with the mechanism
	// and the command ({"/sbin/shutdown", "-r", "now"} or {"loginwindow", "restart"/"shutdown"}); nothing is
	// executed while a handler is set. Pass an empty function to restore the real behaviour.
	using PowerRequestHandler = std::function<void(MacOSCoreNative::PowerMechanism, const QStringList&)>;
	static void setPowerRequestHandler(const PowerRequestHandler& handler);
	static bool hasPowerRequestHandler();

	static void requestPowerAction(MacOSCoreNative::PowerAction action);

	// asks loginwindow to log out the current user (no dialog); false if the Automation grant is missing or
	// sending failed
	static bool requestLogoff();
};
