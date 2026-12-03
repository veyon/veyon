// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "LinuxCoreFunctions.h"
#include "LinuxServiceCore.h"
#include "ServiceFunctions.h"

namespace Veyon::Platform {

QString ServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("veyon");
}



bool ServiceFunctions::isRegistered(const QString& name)
{
	Q_UNUSED(name);

	vCritical() << "Querying service registration is not supported on this platform.";

	return false;
}



bool ServiceFunctions::isRunning(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("status"), name}) == 0;
}



bool ServiceFunctions::start(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("start"), name}) == 0;
}



bool ServiceFunctions::stop(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("stop"), name}) == 0;
}



bool ServiceFunctions::install(const QString& name, const QString& filePath,
							   StartMode startMode, const QString& displayName)
{
	Q_UNUSED(name)
	Q_UNUSED(filePath)
	Q_UNUSED(startMode)
	Q_UNUSED(displayName)

	vCritical() << "Registering services is not supported on this platform.";

	return false;
}



bool ServiceFunctions::uninstall(const QString& name)
{
	Q_UNUSED(name)

	vCritical() << "Unregistering services is not supported on this platform.";

	return false;
}



bool ServiceFunctions::setStartMode(const QString& name, ServiceFunctions::StartMode startMode)
{
	if (LinuxCoreFunctions::isSystemdManaged() == false)
	{
		vWarning() << "System is not managed by systemd – unable to configure start mode for service" << name;
		return true;
	}

	if (startMode == StartMode::Auto)
	{
		return LinuxCoreFunctions::systemctl({QStringLiteral("enable"), name}) == 0;
	}

	return LinuxCoreFunctions::systemctl({QStringLiteral("disable"), name}) == 0;
}



bool ServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
{
	Q_UNUSED(name);

	serviceEntryPoint();

	return true;
}



void ServiceFunctions::manageServerInstances()
{
	LinuxServiceCore serviceCore;
	serviceCore.run();
}

} // namespace Veyon::Platform
