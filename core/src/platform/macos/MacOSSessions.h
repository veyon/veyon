// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <sys/types.h>

// GUI login sessions of macOS (one per user, fast user switching)
class VEYON_CORE_EXPORT MacOSSessions
{
public:
	struct GuiSession
	{
		uid_t uid;
		bool onConsole;
		bool loginDone;
	};

	// GUI login sessions as published by the system in State:/Users/ConsoleUser (SessionInfo array)
	static QList<GuiSession> guiSessions();
};
