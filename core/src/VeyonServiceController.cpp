// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>

#include "VeyonServiceController.h"
#include "platform/Platform.h"
#include "platform/ServiceFunctions.h"


VeyonServiceController::VeyonServiceController(QWidget* parent) :
	ServiceController(name(), filePath(), displayName(), parent)
{
}



bool VeyonServiceController::setAutostart(bool enabled)
{
	return VeyonCore::platform().serviceFunctions().setStartMode(name(), enabled ? Veyon::Platform::ServiceFunctions::StartMode::Auto : Veyon::Platform::ServiceFunctions::StartMode::Manual);
}



QString VeyonServiceController::name()
{
	return VeyonCore::platform().serviceFunctions().veyonServiceName();
}



QString VeyonServiceController::filePath()
{
	return QDir::toNativeSeparators(
		QCoreApplication::applicationDirPath() +
		QDir::separator() +
		QStringLiteral("veyon-service") + VeyonCore::executableSuffix());
}



QString VeyonServiceController::displayName()
{
	return tr("Veyon Service");
}
