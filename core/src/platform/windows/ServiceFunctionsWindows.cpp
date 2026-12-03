// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ServiceFunctions.h"
#include "WindowsServiceControl.h"
#include "WindowsServiceCore.h"

namespace Veyon::Platform {

static int windowsServiceStartType(ServiceFunctions::StartMode startMode);



QString ServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("VeyonService");
}



bool ServiceFunctions::isRegistered(const QString& name)
{
	return WindowsServiceControl(name).isRegistered();
}



bool ServiceFunctions::isRunning(const QString& name)
{
	return WindowsServiceControl(name).isRunning();
}



bool ServiceFunctions::start(const QString& name)
{
	return WindowsServiceControl(name).start();
}



bool ServiceFunctions::stop(const QString& name)
{
	return WindowsServiceControl(name).stop();
}



bool ServiceFunctions::install(const QString& name, const QString& filePath,
							   StartMode startMode, const QString& displayName)
{
	return WindowsServiceControl(name).install(filePath, displayName) &&
		setStartMode(name, startMode);
}



bool ServiceFunctions::uninstall(const QString& name)
{
	return WindowsServiceControl(name).uninstall();
}



bool ServiceFunctions::setStartMode(const QString& name, ServiceFunctions::StartMode startMode)
{
	return WindowsServiceControl(name).setStartType(windowsServiceStartType(startMode));
}



bool ServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
{
	WindowsServiceCore windowsServiceCore(name, serviceEntryPoint);
	return windowsServiceCore.runAsService();
}



void ServiceFunctions::manageServerInstances()
{
	WindowsServiceCore::instance()->manageServerInstances();
}



static int windowsServiceStartType(ServiceFunctions::StartMode startMode)
{
	switch (startMode)
	{
	case ServiceFunctions::StartMode::Auto: return SERVICE_AUTO_START;
	case ServiceFunctions::StartMode::Manual: return SERVICE_DEMAND_START;
	default: break;
	}

	return SERVICE_DISABLED;
}

} // namespace Veyon::Platform
