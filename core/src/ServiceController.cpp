// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QtConcurrent/QtConcurrent>

#include "ServiceController.h"
#include "Toast.h"
#include "platform/Platform.h"
#include "platform/ServiceFunctions.h"


ServiceController::ServiceController(const QString& name,
									 const QString& filePath,
									 const QString& displayName,
									 QWidget* parent) :
	QObject(parent),
	m_name(name),
	m_filePath(filePath),
	m_displayName(displayName),
	m_parent(parent)
{
}



bool ServiceController::isServiceRegistered()
{
	return VeyonCore::platform().serviceFunctions().isRegistered(m_name);
}



bool ServiceController::isServiceRunning()
{
	return VeyonCore::platform().serviceFunctions().isRunning(m_name);
}



void ServiceController::startService()
{
	serviceControl(tr("Starting %1").arg(m_displayName),
				   QtConcurrent::run([this]() { VeyonCore::platform().serviceFunctions().start(m_name); }));
}



void ServiceController::stopService()
{
	serviceControl(tr("Stopping %1").arg(m_displayName),
				   QtConcurrent::run([this]() { VeyonCore::platform().serviceFunctions().stop(m_name); }));
}



void ServiceController::restartService()
{
	serviceControl(tr("Restarting %1").arg(m_displayName),
				   QtConcurrent::run([this]() {
		VeyonCore::platform().serviceFunctions().stop(m_name);
		VeyonCore::platform().serviceFunctions().start(m_name);
	}));
}



void ServiceController::registerService()
{
	serviceControl(tr("Registering %1").arg(m_displayName),
				   QtConcurrent::run([this]() { VeyonCore::platform().serviceFunctions().install(m_name,
																								 m_filePath,
																								 Veyon::Platform::ServiceFunctions::StartMode::Auto,
																								 m_displayName); }));
}



void ServiceController::unregisterService()
{
	serviceControl(tr("Unregistering %1").arg(m_displayName),
				   QtConcurrent::run([this]() { VeyonCore::platform().serviceFunctions().uninstall(m_name); }));
}



void ServiceController::serviceControl(const QString& title, const Operation& operation)
{
	if (m_parent)
	{
		graphicalFeedback(title, operation);
	}
	else
	{
		textFeedback(title, operation);
	}
}



void ServiceController::graphicalFeedback(const QString& title, const Operation& operation)
{
	auto toast = new Toast(m_parent);
	toast->setTitle(tr("Service control"));
	toast->setText(title);
	toast->applyPreset(Toast::Preset::Information);
	toast->setDuration(0);
	toast->show();

	while (operation.isRunning())
	{
		QCoreApplication::processEvents();
		QThread::msleep(10);
	}

	toast->hide();
}



void ServiceController::textFeedback(const QString& title, const Operation& operation)
{
	printf("%s", qUtf8Printable(title));

	while (operation.isFinished() == false)
	{
		QCoreApplication::processEvents();
		QThread::msleep(200);
		printf(".");
	}
}
