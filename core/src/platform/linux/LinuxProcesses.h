// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "VeyonCore.h"

#include <functional>

// processes of this system (procps)
class VEYON_CORE_EXPORT LinuxProcesses
{
public:
	struct ProcessInfo
	{
		int pid = 0;
		// "NAME=value" entries, only read if requested
		QStringList environment;
	};

	// visits the descendants of a process (and the process itself if visitParent is set); the children
	// of a process are visited only if the visitor returned true for it
	static void forEachChildProcess(int parentPid, bool visitParent, bool readEnvironment,
									const std::function<bool(const ProcessInfo&)>& visitor);

	// whether the process exited within the timeout (in milliseconds)
	static bool waitForProcess(qint64 pid, int timeout, int sleepInterval);
};
