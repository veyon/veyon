// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "CommandLineIO.h"
#include "CommandLinePluginInterface.h"
#include "ConfigurationPagePluginInterface.h"
#include "pki/TlsPinCollector.h"

#include <functional>

class ObjectDirectory;

// `veyon-cli tls …` (06-pki.md §12) and the configurator page "Connection security" (09-ui.md §2);
// for now the administrator's pin management (05-tls.md §5.5)
class PkiPlugin : public QObject, CommandLinePluginInterface, PluginInterface, ConfigurationPagePluginInterface, CommandLineIO
{
	Q_OBJECT
	Q_PLUGIN_METADATA(IID "io.veyon.Veyon.Plugins.Pki")
	Q_INTERFACES(PluginInterface CommandLinePluginInterface ConfigurationPagePluginInterface)
public:
	// exit codes of `veyon-cli tls …` (09-ui.md §8)
	enum ExitCode {
		ExitSuccess = 0,
		ExitError = 1,
		ExitInvalidArguments = 2,
		ExitInsufficientPrivileges = 3,
		ExitNotCaHost = 4,
		ExitUnreachable = 5,
	};

	enum class WriteResult {
		Written,
		InsufficientPrivileges,
		Failed,
	};

	// saves the configuration (test seam; default: the system configuration, if writable)
	using ConfigurationWriter = std::function<WriteResult(QString& errorString)>;
	using Probe = std::function<TlsPinCollector::Entry(const QString& host, int port)>;
	using DirectoryProvider = std::function<ObjectDirectory*()>;

	explicit PkiPlugin(QObject* parent = nullptr);
	~PkiPlugin() override = default;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("c8d3a3e6-6b6f-4b8e-9f35-0d6a1b54e2a7")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 0);
	}

	QString name() const override
	{
		return QStringLiteral("Pki");
	}

	QString description() const override
	{
		return tr("Connection security (TLS) settings and commands");
	}

	QString vendor() const override
	{
		return QStringLiteral("Veyon Community");
	}

	QString copyright() const override
	{
		return QStringLiteral("Tobias Junghans");
	}

	QString commandLineModuleName() const override
	{
		return QStringLiteral("tls");
	}

	QString commandLineModuleHelp() const override
	{
		return tr("Commands for TLS connection security");
	}

	QStringList commands() const override;
	QString commandHelp(const QString& command) const override;
	int exitCode(RunResult result) const override;

	ConfigurationPage* createConfigurationPage() override;

	void setConfigurationWriter(const ConfigurationWriter& writer)
	{
		m_configurationWriter = writer;
	}

	void setProbe(const Probe& probe)
	{
		m_probe = probe;
	}

	void setDirectoryProvider(const DirectoryProvider& provider)
	{
		m_directoryProvider = provider;
	}

	static WriteResult writeSystemConfiguration(QString& errorString);

public Q_SLOTS:
	CommandLinePluginInterface::RunResult handle_help(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_pins(const QStringList& arguments);

private:
	CommandLinePluginInterface::RunResult collectPins(const QStringList& arguments);
	CommandLinePluginInterface::RunResult listPins();
	CommandLinePluginInterface::RunResult removePins(const QStringList& arguments);
	CommandLinePluginInterface::RunResult writeConfiguration();
	static void printEntries(const QList<TlsPinCollector::Entry>& entries);

	QMap<QString, QString> m_commands;
	ConfigurationWriter m_configurationWriter;
	Probe m_probe;
	DirectoryProvider m_directoryProvider;
};
