// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPagePluginInterface.h"
#include "PluginInterface.h"

class LinuxPlatformPlugin : public QObject, PluginInterface, ConfigurationPagePluginInterface
{
	Q_OBJECT
	Q_INTERFACES(PluginInterface ConfigurationPagePluginInterface)
public:
	explicit LinuxPlatformPlugin(QObject* parent = nullptr);
	~LinuxPlatformPlugin() override;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("63928a8a-4c51-4bfd-888e-9e13c6f3907a")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 1);
	}

	QString name() const override
	{
		return QStringLiteral("LinuxPlatformPlugin");
	}

	QString description() const override
	{
		return tr("Plugin implementing abstract functions for the Linux platform");
	}

	QString vendor() const override
	{
		return QStringLiteral("Veyon Community");
	}

	QString copyright() const override
	{
		return QStringLiteral("Tobias Junghans");
	}

	Plugin::Flags flags() const override
	{
		return Plugin::ProvidesDefaultImplementation;
	}

	ConfigurationPage* createConfigurationPage() override;

	static void abort(int signal);
	static QString formattedBacktraceString();
};
