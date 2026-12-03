// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPagePluginInterface.h"
#include "PluginInterface.h"

class QWindow;

class WindowsPlatformPlugin : public QObject, PluginInterface, ConfigurationPagePluginInterface
{
	Q_OBJECT
	Q_INTERFACES(PluginInterface ConfigurationPagePluginInterface)
public:
	WindowsPlatformPlugin(QObject* parent = nullptr);
	~WindowsPlatformPlugin() override;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("1baa01e0-02d6-4494-a766-788f5b225991")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 1);
	}

	QString name() const override
	{
		return QStringLiteral("WindowsPlatformPlugin");
	}

	QString description() const override
	{
		return tr("Plugin implementing abstract functions for the Windows platform");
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

private:
	QWindow* m_dummyWindow{nullptr};
};
