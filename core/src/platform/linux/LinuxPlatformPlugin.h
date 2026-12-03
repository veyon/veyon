// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPagePluginInterface.h"
#include "CoreFunctions.h"
#include "FilesystemFunctions.h"
#include "InputDeviceFunctions.h"
#include "NetworkFunctions.h"
#include "PlatformPluginInterface.h"
#include "PluginInterface.h"
#include "ServiceFunctions.h"
#include "SessionFunctions.h"
#include "UserFunctions.h"

class LinuxPlatformPlugin : public QObject, PlatformPluginInterface, PluginInterface, ConfigurationPagePluginInterface
{
	Q_OBJECT
	Q_INTERFACES(PluginInterface PlatformPluginInterface ConfigurationPagePluginInterface)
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

	Veyon::Platform::CoreFunctions& coreFunctions() override
	{
		return m_coreFunctions;
	}

	Veyon::Platform::FilesystemFunctions& filesystemFunctions() override
	{
		return m_filesystemFunctions;
	}

	Veyon::Platform::InputDeviceFunctions& inputDeviceFunctions() override
	{
		return m_inputDeviceFunctions;
	}

	Veyon::Platform::NetworkFunctions& networkFunctions() override
	{
		return m_networkFunctions;
	}


	Veyon::Platform::ServiceFunctions& serviceFunctions() override
	{
		return m_serviceFunctions;
	}

	Veyon::Platform::SessionFunctions& sessionFunctions() override
	{
		return m_sessionFunctions;
	}

	Veyon::Platform::UserFunctions& userFunctions() override
	{
		return m_userFunctions;
	}

	ConfigurationPage* createConfigurationPage() override;

	static void abort(int signal);
	static QString formattedBacktraceString();

private:
	Veyon::Platform::CoreFunctions m_coreFunctions{};
	Veyon::Platform::FilesystemFunctions m_filesystemFunctions{};
	Veyon::Platform::InputDeviceFunctions m_inputDeviceFunctions{};
	Veyon::Platform::NetworkFunctions m_networkFunctions{};
	Veyon::Platform::ServiceFunctions m_serviceFunctions{};
	Veyon::Platform::SessionFunctions m_sessionFunctions{};
	Veyon::Platform::UserFunctions m_userFunctions{};
};
