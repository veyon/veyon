// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsServiceFunctions.h"
#include "WindowsServiceControl.h"
#include "WindowsServiceCore.h"


QString WindowsServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("VeyonService");
}



bool WindowsServiceFunctions::isRegistered(const QString& name)
{
	return WindowsServiceControl(name).isRegistered();
}



bool WindowsServiceFunctions::isRunning(const QString& name)
{
	return WindowsServiceControl(name).isRunning();
}



bool WindowsServiceFunctions::start(const QString& name)
{
	return WindowsServiceControl(name).start();
}



bool WindowsServiceFunctions::stop(const QString& name)
{
	return WindowsServiceControl(name).stop();
}



bool WindowsServiceFunctions::install(const QString& name, const QString& filePath,
									  StartMode startMode, const QString& displayName)
{
	return WindowsServiceControl(name).install(filePath, displayName) &&
		setStartMode(name, startMode);
}



bool WindowsServiceFunctions::uninstall(const QString& name)
{
	return WindowsServiceControl(name).uninstall();
}



bool WindowsServiceFunctions::setStartMode(const QString& name, PlatformServiceFunctions::StartMode startMode)
{
	return WindowsServiceControl(name).setStartType(windowsServiceStartType(startMode));
}



bool WindowsServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
{
	WindowsServiceCore windowsServiceCore(name, serviceEntryPoint);
	return windowsServiceCore.runAsService();
}



void WindowsServiceFunctions::manageServerInstances()
{
	WindowsServiceCore::instance()->manageServerInstances();
}



bool WindowsServiceFunctions::waitForServerShutdownRequest(int timeout)
{
	// signaled by the Veyon Service when the server has to shut down (e.g. when stopping the service)
	static const auto shutdownEvent = []() {
		const auto event = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, false, WindowsServiceCore::ServerShutdownEventName);
		if (event)
		{
			// discard a shutdown request left over from a previous server instance
			ResetEvent(event);
		}
		return event;
	}();

	if (shutdownEvent)
	{
		switch (WaitForSingleObject(shutdownEvent, DWORD(timeout)))
		{
		case WAIT_OBJECT_0:
			return true;
		case WAIT_TIMEOUT:
			return false;
		default:
			break;
		}
	}

	// no event or waiting failed - don't busy-loop
	Sleep(DWORD(timeout));

	return false;
}



int WindowsServiceFunctions::windowsServiceStartType(PlatformServiceFunctions::StartMode startMode)
{
	switch (startMode)
	{
	case StartMode::Auto: return SERVICE_AUTO_START;
	case StartMode::Manual: return SERVICE_DEMAND_START;
	default: break;
	}

	return SERVICE_DISABLED;
}
