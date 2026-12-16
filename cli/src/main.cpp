// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>

#include "CommandLineDispatcher.h"
#include "ConfigCommands.h"
#include "FeatureCommands.h"
#include "Logger.h"
#include "PluginCommands.h"
#include "PluginManager.h"
#include "ServiceControlCommands.h"
#include "ShellCommands.h"

#include <openssl/crypto.h>


int main(int argc, char** argv)
{
	VeyonCore::setupApplicationParameters();

	std::unique_ptr<QCoreApplication> app{};

#ifdef Q_OS_LINUX
	// do not create graphical application if DISPLAY is not available
	if (qEnvironmentVariableIsSet("DISPLAY") == false)
	{
		app = std::make_unique<QCoreApplication>(argc, argv);
	}
	else
	{
		app = std::make_unique<QApplication>(argc, argv);
	}
#else
	app = std::make_unique<QApplication>(argc, argv);
#endif

	const auto arguments = QCoreApplication::arguments();

	if (arguments.count() == 2)
	{
		if (arguments.last() == QLatin1String("-v") || arguments.last() == QLatin1String("--version"))
		{
			CommandLineIO::print(VeyonCore::versionString());
			return 0;
		}
		if (arguments.last() == QLatin1String("about"))
		{
			CommandLineIO::print(QStringLiteral("Veyon: %1 (%2)").arg(VeyonCore::versionString()).arg(QLatin1String(__DATE__)));
			CommandLineIO::print(QStringLiteral("Qt: %1 (built against %2/%3)").arg(QLatin1String(qVersion())).arg(QLatin1String(QT_VERSION_STR)).arg(QSysInfo::buildAbi()));
			CommandLineIO::print(QStringLiteral("OpenSSL: %1").arg(QLatin1String(SSLeay_version(SSLEAY_VERSION))));
			return 0;
		}
	}

	// disable logging at all in order to avoid clobbering
	if (qEnvironmentVariableIsEmpty(Logger::logLevelEnvironmentVariable()))
	{
		qputenv(Logger::logLevelEnvironmentVariable(), QByteArray::number(static_cast<int>(Logger::LogLevel::Nothing)));
	}

	const auto core = std::make_unique<VeyonCore>(app.get(), VeyonCore::Component::CLI, QStringLiteral("CLI"),
												  VeyonCore::defaultInitialization() | VeyonCore::InitializationFlag::SecretStore);
	VeyonCore::pluginManager().registerExtraPluginInterface(new ConfigCommands(core.get()));
	VeyonCore::pluginManager().registerExtraPluginInterface(new FeatureCommands(core.get()));
	VeyonCore::pluginManager().registerExtraPluginInterface(new PluginCommands(core.get()));
	VeyonCore::pluginManager().registerExtraPluginInterface(new ServiceControlCommands(core.get()));
	VeyonCore::pluginManager().registerExtraPluginInterface(new ShellCommands(core.get()));

	const CommandLineDispatcher dispatcher(VeyonCore::pluginManager().pluginObjects());
	const auto exitCode = dispatcher.run(arguments);
	if (exitCode.has_value())
	{
		return *exitCode;
	}

	int rc = -1;

	if (arguments.value(1) == QLatin1String("help"))
	{
		CommandLineIO::print(VeyonCore::tr("Available modules:"));
		rc = 0;
	}
	else
	{
		CommandLineIO::error(VeyonCore::tr("No module specified or module not found - available modules are:"));
	}

	const auto modulesHelpStrings = dispatcher.moduleHelpStrings();
	for (const auto& helpString : modulesHelpStrings)
	{
		CommandLineIO::print(QStringLiteral("    ") + helpString);
	}

	return rc;
}
