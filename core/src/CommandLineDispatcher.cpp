// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QMap>

#include "CommandLineDispatcher.h"
#include "CommandLineIO.h"
#include "VeyonCore.h"

#include <algorithm>


CommandLineDispatcher::CommandLineDispatcher(const QObjectList& pluginObjects)
{
	for (auto pluginObject : pluginObjects)
	{
		auto commandLinePluginInterface = qobject_cast<CommandLinePluginInterface*>(pluginObject);
		if (commandLinePluginInterface)
		{
			m_plugins.append({commandLinePluginInterface, pluginObject});
		}
	}
}



std::optional<int> CommandLineDispatcher::run(const QStringList& arguments) const
{
	const auto module = arguments.value(1);

	QList<Plugin> modulePlugins;
	std::copy_if(m_plugins.cbegin(), m_plugins.cend(), std::back_inserter(modulePlugins),
				 [&module](const Plugin& plugin) { return plugin.commandLineInterface->commandLineModuleName() == module; });
	if (modulePlugins.isEmpty())
	{
		return std::nullopt;
	}

	// the plugin listing the command, else the first one with a handler for it
	const auto ownerOf = [&modulePlugins](const QString& command) -> std::optional<Plugin> {
		const auto handlerName = QString(command).replace(QLatin1Char('-'), QLatin1Char('_'));
		for (const auto& plugin : std::as_const(modulePlugins))
		{
			if (plugin.commandLineInterface->commands().contains(command) && hasHandler(plugin, handlerName))
			{
				return plugin;
			}
		}
		for (const auto& plugin : std::as_const(modulePlugins))
		{
			if (hasHandler(plugin, handlerName))
			{
				return plugin;
			}
		}
		return std::nullopt;
	};

	// the commands of all plugins of the module, the help text of a command from its first plugin
	const auto printCommands = [&modulePlugins]() {
		QMap<QString, QString> commandHelps;
		for (const auto& modulePlugin : std::as_const(modulePlugins))
		{
			const auto commands = modulePlugin.commandLineInterface->commands();
			for (const auto& command : commands)
			{
				if (commandHelps.contains(command) == false)
				{
					commandHelps[command] = modulePlugin.commandLineInterface->commandHelp(command);
				}
			}
		}

		CommandLineIO::print(VeyonCore::tr("Available commands:"));
		for (auto it = commandHelps.constBegin(), end = commandHelps.constEnd(); it != end; ++it)
		{
			CommandLineIO::print(QStringLiteral("    %1 - %2").arg(it.key(), it.value()));
		}
	};

	auto runResult = CommandLinePluginInterface::Unknown;
	auto plugin = modulePlugins.first();

	if (arguments.count() > 2)
	{
		const auto& command = arguments[2];
		auto owner = ownerOf(command);
		// "help <command>" in a module of several plugins: the plugin of that command
		if (command == QLatin1String("help") && modulePlugins.count() > 1)
		{
			const auto helpOwner = arguments.count() > 3 ? ownerOf(arguments[3]) : std::nullopt;
			owner = helpOwner.has_value() && hasHandler(*helpOwner, QStringLiteral("help")) ? helpOwner : std::nullopt;
			if (owner.has_value() == false)
			{
				// no command or one without help: the merged list of the module
				printCommands();
				runResult = CommandLinePluginInterface::NoResult;
			}
		}

		if (owner.has_value())
		{
			plugin = *owner;
			// commands like "export-premigration" are handled by handle_export_premigration()
			runResult = invoke(plugin, QString(command).replace(QLatin1Char('-'), QLatin1Char('_')), arguments.mid(3));
		}
		else if (runResult == CommandLinePluginInterface::Unknown && command != QLatin1String("help"))
		{
			runResult = CommandLinePluginInterface::InvalidCommand;
		}
		else if (runResult == CommandLinePluginInterface::Unknown)
		{
			runResult = CommandLinePluginInterface::EmptyCommand;
		}
	}
	else
	{
		const auto mainPlugin = std::find_if(modulePlugins.cbegin(), modulePlugins.cend(),
											 [](const Plugin& p) { return hasMainHandler(p); });
		if (mainPlugin != modulePlugins.cend())
		{
			plugin = *mainPlugin;
			runResult = invoke(plugin, QStringLiteral("main"), std::nullopt);
		}
		else
		{
			runResult = CommandLinePluginInterface::EmptyCommand;
		}
	}

	switch (runResult)
	{
	case CommandLinePluginInterface::NoResult:
		break;
	case CommandLinePluginInterface::Successful:
		CommandLineIO::print(VeyonCore::tr("[OK]"));
		break;
	case CommandLinePluginInterface::Failed:
	case CommandLinePluginInterface::Unreachable:
		CommandLineIO::print(VeyonCore::tr("[FAIL]"));
		break;
	case CommandLinePluginInterface::InvalidArguments:
		CommandLineIO::error(VeyonCore::tr("Invalid arguments given"));
		break;
	case CommandLinePluginInterface::NotEnoughArguments:
		CommandLineIO::error(VeyonCore::tr("Not enough arguments given - "
										   "use \"%1 help\" for more information")
								 .arg(module));
		break;
	case CommandLinePluginInterface::EmptyCommand:
		CommandLineIO::error(VeyonCore::tr("No command given"));
		printCommands();
		break;
	case CommandLinePluginInterface::InvalidCommand:
		CommandLineIO::error(VeyonCore::tr("Invalid command given"));
		printCommands();
		break;
	case CommandLinePluginInterface::NotLicensed:
		CommandLineIO::error(VeyonCore::tr("Plugin not licensed"));
		break;
	case CommandLinePluginInterface::InsufficientPrivileges:
	case CommandLinePluginInterface::NotCaHost:
		// the plugin has printed the details, a second, general line would only repeat it
		break;
	case CommandLinePluginInterface::Unknown:
	default:
		CommandLineIO::error(VeyonCore::tr("Unknown command result"));
		return -1;
	}

	return plugin.commandLineInterface->exitCode(runResult);
}



QStringList CommandLineDispatcher::moduleHelpStrings() const
{
	QStringList modules;
	QStringList helpStrings;
	for (const auto& plugin : m_plugins)
	{
		const auto module = plugin.commandLineInterface->commandLineModuleName();
		if (modules.contains(module) == false)
		{
			modules.append(module);
			helpStrings.append(QStringLiteral("%1 - %2").arg(module, plugin.commandLineInterface->commandLineModuleHelp()));
		}
	}

	std::sort(helpStrings.begin(), helpStrings.end());
	return helpStrings;
}



// handler of a command: handle_<command>(QStringList)
bool CommandLineDispatcher::hasHandler(const Plugin& plugin, const QString& handlerName)
{
	const auto signature = QStringLiteral("handle_%1(QStringList)").arg(handlerName);
	return plugin.object->metaObject()->indexOfMethod(signature.toUtf8().constData()) >= 0;
}



// handler of the module without a command: handle_main()
bool CommandLineDispatcher::hasMainHandler(const Plugin& plugin)
{
	return plugin.object->metaObject()->indexOfMethod("handle_main()") >= 0;
}



CommandLinePluginInterface::RunResult CommandLineDispatcher::invoke(const Plugin& plugin, const QString& handlerName,
																	const std::optional<QStringList>& arguments)
{
	auto runResult = CommandLinePluginInterface::Unknown;
	const auto method = QStringLiteral("handle_%1").arg(handlerName).toUtf8();
	if (arguments.has_value())
	{
		QMetaObject::invokeMethod(plugin.object, method.constData(), Qt::DirectConnection,
								  Q_RETURN_ARG(CommandLinePluginInterface::RunResult, runResult),
								  Q_ARG(QStringList, *arguments));
	}
	else
	{
		QMetaObject::invokeMethod(plugin.object, method.constData(), Qt::DirectConnection,
								  Q_RETURN_ARG(CommandLinePluginInterface::RunResult, runResult));
	}
	return runResult;
}
