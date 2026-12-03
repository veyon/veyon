// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>

#include <interception.h>

#include <QCoreApplication>
#include <QProcess>

#include "VeyonConfiguration.h"
#include "WindowsInterception.h"
#include "WindowsPlatformConfiguration.h"


void WindowsInterception::checkInstallation()
{
	if (VeyonCore::config().multiSessionModeEnabled())
	{
		uninstall();
	}
	else if (WindowsPlatformConfiguration(&VeyonCore::config()).useInterceptionDriver())
	{
		const auto context = interception_create_context();
		if (context)
		{
			// a valid context means the interception driver is installed properly
			// so nothing to do here
			interception_destroy_context(context);
		}
		// try to (re)install interception driver
		else if (install() == false)
		{
			// failed to uninstall it so we can try to install it again on next reboot
			uninstall();
		}
	}
}



bool WindowsInterception::install()
{
	return runInstaller(QStringLiteral("/install")) == 0;
}



bool WindowsInterception::uninstall()
{
	return runInstaller(QStringLiteral("/uninstall")) == 0;
}



int WindowsInterception::runInstaller(const QString& argument)
{
	return QProcess::execute(QCoreApplication::applicationDirPath() + QStringLiteral("/interception/install-interception.exe"), {argument});
}
