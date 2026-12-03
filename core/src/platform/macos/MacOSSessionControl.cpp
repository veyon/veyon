// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QProcess>

#include "MacOSSessionControl.h"

#include <unistd.h>


namespace {

MacOSSessionControl::PowerRequestHandler& powerRequestHandler()
{
	static MacOSSessionControl::PowerRequestHandler handler;
	return handler;
}

}



void MacOSSessionControl::setPowerRequestHandler(const PowerRequestHandler& handler)
{
	powerRequestHandler() = handler;
}



bool MacOSSessionControl::hasPowerRequestHandler()
{
	return bool(powerRequestHandler());
}



void MacOSSessionControl::requestPowerAction(MacOSCoreNative::PowerAction action)
{
	const auto mechanism = MacOSCoreNative::powerMechanism(getuid() == 0 || geteuid() == 0);

	if (mechanism == MacOSCoreNative::PowerMechanism::ShutdownTool)
	{
		// root: shutdown(8) signals all processes and restarts/halts without asking anybody (like a forced
		// shutdown on Windows); absolute path and argument list, no shell
		const auto program = QStringLiteral("/sbin/shutdown");
		const auto arguments = MacOSCoreNative::shutdownToolArguments(action);
		if (powerRequestHandler())
		{
			powerRequestHandler()(mechanism, QStringList{program} + arguments);
		}
		else if (QProcess::startDetached(program, arguments, QDir::rootPath()) == false)
		{
			vCritical() << "failed to run /sbin/shutdown";
		}
		return;
	}

	// Session user: loginwindow performs the restart/shutdown like the Apple menu item without its
	// confirmation dialog. Unlike a forced shutdown on Windows, applications with unsaved documents can still
	// veto it (they ask the user and the request is cancelled if nobody answers). Checks the Automation
	// permission for loginwindow first and logs a missing grant.
	if (powerRequestHandler())
	{
		powerRequestHandler()(mechanism, {QStringLiteral("loginwindow"), action == MacOSCoreNative::PowerAction::Restart ? QStringLiteral("restart") : QStringLiteral("shutdown")});
	}
	else if (MacOSCoreNative::sendLoginWindowEvent(action) == false)
	{
		vWarning() << "failed to send power event to loginwindow";
	}
}



bool MacOSSessionControl::requestLogoff()
{
	// sends kAEReallyLogOut to loginwindow only if this process holds the Automation grant for it
	return MacOSCoreNative::sendLoginWindowEvent(MacOSCoreNative::PowerAction::LogOut);
}
