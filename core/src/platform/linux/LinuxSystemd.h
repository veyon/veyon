// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "VeyonCore.h"

// the systemd service manager
class VEYON_CORE_EXPORT LinuxSystemd
{
public:
	static bool isSystemdManaged();

	// exit code of systemctl with the given arguments, -1 if it can't be run
	static int systemctl(const QStringList& arguments);

	static void restartDisplayManagers();
};
