// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>

#include "VeyonCore.h"

// installation of the Interception keyboard/mouse filter driver used for disabling input devices
class VEYON_CORE_EXPORT WindowsInterception
{
public:
	// (un)installs the driver depending on the configuration (multi-session mode, interception
	// driver enabled)
	static void checkInstallation();

private:
	static bool install();
	static bool uninstall();
	static int runInstaller(const QString& argument);
};
