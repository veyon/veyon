// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "PluginInterface.h"

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT CommandLinePluginInterface
{
	Q_GADGET
public:
	enum RunResult {
		Unknown,
		Successful,
		Failed,
		InvalidArguments,
		NotEnoughArguments,
		EmptyCommand,
		InvalidCommand,
		NotLicensed,
		NoResult,
		// the plugin has printed what needs which privileges
		InsufficientPrivileges,
		Unreachable,
		// PKI commands for the CA host only (`veyon-cli tls`, 09-ui.md §8); the plugin has printed why
		NotCaHost,
		RunResultCount
	};

	Q_ENUM(RunResult)

	// exit code of veyon-cli for the result of a command; modules with documented exit codes (e.g.
	// `veyon-cli tls`, 09-ui.md §8) override it
	virtual int exitCode(RunResult result) const
	{
		return result == Successful || result == NoResult ? 0 : -1;
	}

	virtual QString commandLineModuleName() const = 0;
	virtual QString commandLineModuleHelp() const = 0;
	virtual QStringList commands() const = 0;
	virtual QString commandHelp(const QString& command) const = 0;
};

using CommandLinePluginInterfaceList = QList<CommandLinePluginInterface*>;

#define CommandLinePluginInterface_iid "io.veyon.Veyon.Plugins.CommandLinePluginInterface"

Q_DECLARE_INTERFACE(CommandLinePluginInterface, CommandLinePluginInterface_iid)
