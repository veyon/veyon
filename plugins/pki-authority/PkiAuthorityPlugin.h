// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "CommandLineIO.h"
#include "CommandLinePluginInterface.h"
#include "PkiAuthorityOperations.h"
#include "PluginInterface.h"
#include "pki/ConnectionSecurityExtension.h"

#include <functional>

// The certificate authority side of `veyon-cli tls` (06-pki.md §12) and of the configurator page
// "Connection security" (09-ui.md §2.3-§3, through ConnectionSecurityExtension).
//
// CAPABILITY BOUNDARY (06-pki.md §1): links veyon-pki-authority; the plugin manager loads it in
// veyon-cli and veyon-configurator only (PluginManager::isLoadableInComponent()), and the plugin
// itself offers nothing in other components.
class PkiAuthorityPlugin : public QObject,
						   CommandLinePluginInterface,
						   PluginInterface,
						   public ConnectionSecurityExtension,
						   CommandLineIO
{
	Q_OBJECT
	Q_PLUGIN_METADATA(IID "io.veyon.Veyon.Plugins.PkiAuthority")
	Q_INTERFACES(PluginInterface CommandLinePluginInterface ConnectionSecurityExtension)
public:
	// confirmation of `bundle import` without --yes (test seam; default: confirmOnTerminal())
	using Confirmation = std::function<bool(const QString& question)>;
	// passphrase input (test seam; default: SecretInputOutput::readPassphrase())
	using PassphraseReader = std::function<std::optional<Veyon::Crypto::SecureBuffer>(const QString& passphraseFile, bool confirm)>;

	explicit PkiAuthorityPlugin(QObject* parent = nullptr);
	// clock: test seam (default: the system clock)
	PkiAuthorityPlugin(PkiAuthority::Clock clock, QObject* parent = nullptr);
	~PkiAuthorityPlugin() override = default;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("5b1a8f0e-2c7d-4f3a-9e61-8d4b2a7c3f90")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 0);
	}

	QString name() const override
	{
		return QStringLiteral("PkiAuthority");
	}

	QString description() const override
	{
		return tr("Certificate authority for TLS connection security");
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

	// ConnectionSecurityExtension
	QList<Tab> createTabs(QWidget* parent, bool privileged, const PageCallbacks& callbacks) override;
	bool runTrustSetupWizard(QWidget* parent, const PageCallbacks& callbacks) override;
	std::optional<QStringList> issuedHostNames() override;
	PkiEnrollmentClient::LocalAuthority* localAuthority() override;
	QList<StatusRow> caStatusRows() override;

	PkiAuthorityOperations& operations()
	{
		return m_operations;
	}

	void setConfirmation(const Confirmation& confirmation)
	{
		m_confirmation = confirmation;
	}

	void setPassphraseReader(const PassphraseReader& reader)
	{
		m_passphraseReader = reader;
	}

	void setKdf(SecretExport::Kdf kdf)
	{
		m_kdf = kdf;
	}

	// helpers shared with the configurator tabs

	enum class DateTimeFormat {
		// for the CLI and exports: ISO 8601 in local time
		Iso,
		// for the configurator: short format of the locale with a four-digit year, like the status of the
		// connection security page
		Display,
	};
	static QString dateTime(qint64 seconds, DateTimeFormat format = DateTimeFormat::Iso);
	static QString displayDateTime(qint64 seconds)
	{
		return dateTime(seconds, DateTimeFormat::Display);
	}
	static QString age(qint64 seconds, qint64 now);
	static std::optional<PkiState::Policy> policyFromName(const QString& name);
	static QString policyDescription(PkiState::Policy policy);
	// what a key-theft alarm (06-pki.md §9) means and what to do, for the CA tab and `tls ca show`
	static QString keyTheftAlarmText(const PkiState::KeyTheftAlarm& alarm, DateTimeFormat format = DateTimeFormat::Iso);
	SecretExport::Kdf kdf() const
	{
		return m_kdf;
	}

	// whether the plugin offers anything in this process (veyon-cli, veyon-configurator)
	bool isEnabled() const
	{
		return m_enabled;
	}

public Q_SLOTS:
	CommandLinePluginInterface::RunResult handle_help(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_ca(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_bundle(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_enrollment(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_policy(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_token(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_requests(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_issued(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_reset_host(const QStringList& arguments);
	CommandLinePluginInterface::RunResult handle_revoke(const QStringList& arguments);

private:
	struct Options
	{
		QStringList positional;
		QMap<QString, QStringList> values; // options with a value, repeatable
		QStringList flags;
	};

	// parses --option value / --option=value / --flag; std::nullopt (error printed) for unknown options
	std::optional<Options> parseOptions(const QStringList& arguments, const QStringList& valueOptions,
										const QStringList& flagOptions);

	RunResult result(const PkiAuthorityOperations::Result& result);
	RunResult checked(const PkiAuthorityOperations::Result& check);

	RunResult createCa(const QStringList& arguments);
	RunResult issueLocalCertificateAfterCreation();
	RunResult showCa(const QStringList& arguments);
	RunResult acknowledgeKeyTheftAlarm(const QStringList& arguments);
	RunResult exportCaKey(const QStringList& arguments);
	RunResult importCaKey(const QStringList& arguments);
	RunResult createBundle(const QStringList& arguments);
	RunResult importBundle(const QStringList& arguments);
	RunResult enrollmentStatus();
	RunResult listRequests(const QStringList& arguments);
	RunResult approveRequest(const QStringList& arguments);
	RunResult denyRequest(const QStringList& arguments);

	static bool confirmOnTerminal(const QString& question);
	RunResult compactIssueLog(const QStringList& arguments);
	void printRevokedSerials(const QStringList& serials);
	// pins for the names of revoked certificates (06-pki.md §11.3)
	void printPinnedEntries(const QStringList& names);

	const bool m_enabled;
	const PkiAuthority::Clock m_clock;
	QMap<QString, QString> m_commands;
	PkiAuthorityOperations m_operations;
	Confirmation m_confirmation;
	PassphraseReader m_passphraseReader;
	SecretExport::Kdf m_kdf = SecretExport::Kdf::Scrypt;
	std::unique_ptr<PkiEnrollmentClient::LocalAuthority> m_localAuthority;
	// the CA certificate (PEM) whose key checkCaKey() last found matching: the status rows refresh
	// periodically and don't read the CA key each time
	QByteArray m_caKeyMatchingCertificate;
};
