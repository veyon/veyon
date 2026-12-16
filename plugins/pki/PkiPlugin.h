// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Certificate.h"
#include "CommandLineIO.h"
#include "CommandLinePluginInterface.h"
#include "ConfigurationPagePluginInterface.h"
#include "pki/PkiEnrollmentClient.h"
#include "pki/PkiEnrollmentClientState.h"
#include "pki/TlsPinCollector.h"

#include <functional>

class ObjectDirectory;

// `veyon-cli tls …` of every computer (06-pki.md §12, 09-ui.md §8: pins, enrollment, certificate
// files, check; the CA commands are in the authority plugin) and the configurator page "Connection
// security" (09-ui.md §2)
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
	// one enrollment client step (test seam; default: PkiEnrollmentClient with the HTTPS transport
	// and, on the CA host, the local authority of the authority plugin)
	using EnrollmentStep = std::function<PkiEnrollmentClientState(VeyonConfiguration& configuration)>;
	// the Veyon Server of this computer for `tls check` (test seam; default: TlsPinCollector::probe())
	using LocalServerProbe = std::function<TlsPinCollector::Entry(int port)>;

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

	void setEnrollmentStep(const EnrollmentStep& step)
	{
		m_enrollmentStep = step;
	}

	void setLocalServerProbe(const LocalServerProbe& probe)
	{
		m_localServerProbe = probe;
	}

	// the exit status of `tls enroll` for the state after the step (09-ui.md §8)
	static RunResult enrollmentResult(const PkiEnrollmentClientState& state);

	static WriteResult writeSystemConfiguration(QString& errorString);

	// one enrollment client step (forced), with the local authority on the CA host; also "Enroll
	// now" of the configurator page (shorter lock timeout: the page waits for the thread on close)
	static PkiEnrollmentClientState runEnrollmentStep(VeyonConfiguration& configuration,
													  int lockTimeoutMs = PkiEnrollmentClient::DefaultStepLockTimeoutMs);
	// lastError of runEnrollmentStep() if a step of another process held the lock
	static QString enrollmentBusyError()
	{
		return QStringLiteral("another process (Veyon Service) is requesting the certificate; try again later");
	}

public Q_SLOTS:
	CommandLinePluginInterface::RunResult handle_help(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_pins(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_enroll(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_show(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_fingerprint(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_check(const QStringList& arguments);

private:
	CommandLinePluginInterface::RunResult collectPins(const QStringList& arguments);
	CommandLinePluginInterface::RunResult listPins(const QStringList& arguments);
	// the certificates of a PEM or DER file; std::nullopt (error printed) if there are none
	std::optional<QList<Veyon::Crypto::Certificate>> readCertificates(const QString& fileName);
	CommandLinePluginInterface::RunResult removePins(const QStringList& arguments);
	CommandLinePluginInterface::RunResult writeConfiguration();
	static void printEntries(const QList<TlsPinCollector::Entry>& entries);

	QMap<QString, QString> m_commands;
	ConfigurationWriter m_configurationWriter;
	Probe m_probe;
	DirectoryProvider m_directoryProvider;
	EnrollmentStep m_enrollmentStep;
	LocalServerProbe m_localServerProbe;
};
