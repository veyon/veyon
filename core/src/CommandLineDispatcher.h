// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QObject>
#include <QStringList>

#include "CommandLinePluginInterface.h"

#include <optional>

// Runs a command of veyon-cli: `<program> <module> [<command> [<arguments>...]]`. A module may be
// provided by several plugins (e.g. `tls`: the pki plugin and the pki-authority plugin, which links
// the CA code, 06-pki.md §1); each command runs in the plugin whose commands() list it, and
// `help <command>` goes to that plugin as well. The command list printed for an empty or unknown
// command merges all plugins of the module.
class VEYON_CORE_EXPORT CommandLineDispatcher
{
public:
	// the plugin objects implementing CommandLinePluginInterface, in this order
	explicit CommandLineDispatcher(const QObjectList& pluginObjects);

	// the exit code of the command; std::nullopt if no plugin provides the module
	std::optional<int> run(const QStringList& arguments) const;

	// "<module> - <help>" of every module (once per module), sorted
	QStringList moduleHelpStrings() const;

private:
	struct Plugin
	{
		CommandLinePluginInterface* commandLineInterface;
		QObject* object;
	};

	static bool hasHandler(const Plugin& plugin, const QString& handlerName);
	static bool hasMainHandler(const Plugin& plugin);
	static CommandLinePluginInterface::RunResult invoke(const Plugin& plugin, const QString& handlerName,
														const std::optional<QStringList>& arguments);

	QList<Plugin> m_plugins;
};
