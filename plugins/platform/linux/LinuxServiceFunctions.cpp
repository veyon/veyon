// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QThread>

#include "LinuxCoreFunctions.h"
#include "LinuxServiceCore.h"
#include "LinuxServiceFunctions.h"


QString LinuxServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("veyon");
}



bool LinuxServiceFunctions::isRegistered(const QString& name)
{
	Q_UNUSED(name);

	vCritical() << "Querying service registration is not supported on this platform.";

	return false;
}



bool LinuxServiceFunctions::isRunning(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("status"), name}) == 0;
}



bool LinuxServiceFunctions::start(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("start"), name}) == 0;
}



bool LinuxServiceFunctions::stop(const QString& name)
{
	return LinuxCoreFunctions::systemctl({QStringLiteral("stop"), name}) == 0;
}



bool LinuxServiceFunctions::install(const QString& name, const QString& filePath,
									StartMode startMode, const QString& displayName)
{
	Q_UNUSED(name)
	Q_UNUSED(filePath)
	Q_UNUSED(startMode)
	Q_UNUSED(displayName)

	vCritical() << "Registering services is not supported on this platform.";

	return false;
}



bool LinuxServiceFunctions::uninstall(const QString& name)
{
	Q_UNUSED(name)

	vCritical() << "Unregistering services is not supported on this platform.";

	return false;
}



bool LinuxServiceFunctions::setStartMode(const QString& name, PlatformServiceFunctions::StartMode startMode)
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



bool LinuxServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
{
	Q_UNUSED(name);

	serviceEntryPoint();

	return true;
}



void LinuxServiceFunctions::manageServerInstances()
{
	LinuxServiceCore serviceCore;
	serviceCore.run();
}



bool LinuxServiceFunctions::waitForServerShutdownRequest(int timeout)
{
	// servers are stopped by signals (LinuxServerProcess::stop())
	QThread::msleep(timeout);

	return false;
}
