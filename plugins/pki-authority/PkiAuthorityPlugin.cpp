// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QTextStream>

#include "CertificateAuthorityTab.h"
#include "EnrollmentRequestsTab.h"
#include "IssuedCertificatesTab.h"
#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "PkiLocalAuthority.h"
#include "SecretInputOutput.h"
#include "TrustSetupWizard.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TlsPinCollector.h"

#include <algorithm>
#include <cstdio>


static constexpr int SpkiPrefixLength = 16;



PkiAuthorityPlugin::PkiAuthorityPlugin(QObject* parent) :
	PkiAuthorityPlugin(PkiAuthority::Clock{}, parent)
{
}



PkiAuthorityPlugin::PkiAuthorityPlugin(PkiAuthority::Clock clock, QObject* parent) :
	QObject(parent),
	// second line of defence behind PluginManager::isLoadableInComponent() (06-pki.md §1)
	m_enabled(VeyonCore::instance() != nullptr && (VeyonCore::component() == VeyonCore::Component::CLI || VeyonCore::component() == VeyonCore::Component::Configurator)),
	m_clock(clock),
	m_commands({
		{QStringLiteral("ca"), tr("Create, show, back up and restore the certificate authority")},
		{QStringLiteral("bundle"), tr("Create and import trust bundles")},
		{QStringLiteral("enrollment"), tr("Open, close and show the enrollment window")},
		{QStringLiteral("policy"), tr("Show and set the enrollment policy (Auto, Approve, Closed)")},
		{QStringLiteral("token"), tr("Revoke all enrollment tokens")},
		{QStringLiteral("requests"), tr("List, approve and deny enrollment requests")},
		{QStringLiteral("issued"), tr("List the issued certificates")},
		{QStringLiteral("reset-host"), tr("Pre-approve the next enrollment request of a reinstalled computer")},
		{QStringLiteral("revoke"), tr("Revoke a certificate or all certificates of a computer")},
	}),
	m_operations(clock),
	m_passphraseReader(&SecretInputOutput::readPassphrase)
{
	if (m_enabled == false && VeyonCore::instance())
	{
		vWarning() << "the authority plugin must not be loaded in this component";
	}
}



QStringList PkiAuthorityPlugin::commands() const
{
	return m_enabled ? m_commands.keys() : QStringList{};
}



QString PkiAuthorityPlugin::commandHelp(const QString& command) const
{
	return m_commands.value(command);
}



int PkiAuthorityPlugin::exitCode(RunResult result) const
{
	// 09-ui.md §8, the same codes as the pki plugin
	switch (result)
	{
	case Successful:
	case NoResult: return 0;
	case InvalidArguments:
	case NotEnoughArguments:
	case EmptyCommand:
	case InvalidCommand: return 2;
	case InsufficientPrivileges: return 3;
	case NotCaHost: return 4;
	case Unreachable: return 5;
	default: break;
	}

	return 1;
}



QList<ConnectionSecurityExtension::Tab> PkiAuthorityPlugin::createTabs(QWidget* parent, bool privileged,
																	   const PageCallbacks& callbacks)
{
	if (m_enabled == false)
	{
		return {};
	}

	auto caTab = new CertificateAuthorityTab(*this, privileged, callbacks, parent);
	QList<Tab> tabs{{tr("Certificate authority"), caTab, [caTab]() { caTab->resetWidgets(); }}};

	// 09-ui.md §2.4, §2.5: CA host only (unknown without privileges)
	if (privileged && TlsConfiguration::isCaHost().value_or(false))
	{
		tabs.append({tr("Enrollment requests"), new EnrollmentRequestsTab(*this, parent)});
		tabs.append({tr("Issued certificates"), new IssuedCertificatesTab(*this, parent)});
	}

	return tabs;
}



bool PkiAuthorityPlugin::runTrustSetupWizard(QWidget* parent, const PageCallbacks& callbacks)
{
	if (m_enabled == false)
	{
		return false;
	}

	const auto check = m_operations.checkCaCreation();
	if (check.isOk() == false)
	{
		PkiAuthorityUi::message(parent, QMessageBox::Critical, tr("Set up classroom trust"), check.error);
		return false;
	}

	// Q8: the wizard saves the whole configuration
	if (callbacks.applyPendingChanges && callbacks.applyPendingChanges() == false)
	{
		return false;
	}

	TrustSetupWizard wizard(*this, parent);
	wizard.exec();

	// also after Cancel on the Create page: the CA may have been stored
	return wizard.isCaCreated();
}



std::optional<QStringList> PkiAuthorityPlugin::issuedHostNames()
{
	if (m_enabled == false || PkiAuthorityOperations::checkCaHost().isOk() == false)
	{
		return std::nullopt;
	}

	const auto log = m_operations.authority().issueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto now = m_operations.now().toSecsSinceEpoch();
	QStringList names;
	for (const auto& entry : log->entries())
	{
		if (entry.state != PkiIssueLogEntry::State::Issued || entry.notAfter <= now)
		{
			continue;
		}
		// the first name of the certificate, the one clients connect to
		const auto name = entry.dnsNames.isEmpty() ? entry.ipAddresses.value(0) : entry.dnsNames.constFirst();
		if (name.isEmpty() == false && names.contains(name) == false)
		{
			names.append(name);
		}
	}

	return names;
}



PkiEnrollmentClient::LocalAuthority* PkiAuthorityPlugin::localAuthority()
{
	if (m_enabled == false)
	{
		return nullptr;
	}

	// also if it can't be told: the enrollment client then fails closed instead of enrolling at
	// another server
	if (TlsConfiguration::isCaHost() == std::optional<bool>(false))
	{
		return nullptr;
	}

	if (m_localAuthority == nullptr)
	{
		m_localAuthority = std::make_unique<PkiLocalAuthority>(m_clock);
	}

	return m_localAuthority.get();
}



QList<ConnectionSecurityExtension::StatusRow> PkiAuthorityPlugin::caStatusRows()
{
	using Level = StatusRow::Level;

	if (m_enabled == false || PkiAuthorityOperations::checkCaHost().isOk() == false)
	{
		return {};
	}

	auto& authority = m_operations.authority();
	const auto caCertificate = authority.caCertificate();
	const auto state = authority.state();
	const auto requests = authority.requestStore();
	if (caCertificate.has_value() == false || state.has_value() == false || requests.has_value() == false)
	{
		return {{tr("Certificate authority"), tr("can't be read: %1").arg(authority.lastError()), Level::Error}};
	}

	const auto caTab = tr("Certificate authority");
	QList<StatusRow> rows{
		{tr("Certificate authority"), tr("this computer (%1)").arg(TlsPinCollector::printable(caCertificate->subject())),
		 Level::Normal, caTab}};
	const auto caPem = caCertificate->toPem();
	if (m_caKeyMatchingCertificate != caPem)
	{
		if (authority.checkCaKey())
		{
			m_caKeyMatchingCertificate = caPem;
		}
	}
	if (m_caKeyMatchingCertificate != caPem)
	{
		rows.append({tr("CA key"), tr("missing or doesn't match the CA certificate: restore the CA from its backup"),
					 Level::Error, caTab});
	}

	const auto isOpen = authority.isEnrollmentWindowOpen();
	rows.append({tr("Enrollment"),
				 (isOpen ? tr("open until %1").arg(displayDateTime(state->openUntil)) : tr("closed")) +
					 QStringLiteral(" (%1)").arg(tr("policy %1").arg(PkiState::policyName(state->policy))),
				 Level::Normal, caTab});

	const auto pending = requests->pendingCount();
	rows.append({tr("Pending requests"), QString::number(pending), pending > 0 ? Level::Warning : Level::Normal,
				 tr("Enrollment requests")});

	// alarms
	if (state->caBackupVerifiedAt <= 0)
	{
		rows.append({tr("Backup"), tr("no verified backup of the CA key"), Level::Warning, caTab});
	}
	if (authority.isClockRolledBack())
	{
		rows.append({tr("Clock"),
					 tr("earlier than the newest issued certificate: no certificates are issued until it is corrected"),
					 Level::Error});
	}
	if (state->keyTheftAlarms.isEmpty() == false)
	{
		rows.append({tr("Alarm"),
					 tr("possible key theft (%n alarm(s)): renewal attempted with the key of a replaced certificate",
						"", int(state->keyTheftAlarms.size())),
					 Level::Error, caTab});
	}
	const auto alarms = IssuedCertificatesTab::renewalAlarms(*requests);
	if (alarms.isEmpty() == false)
	{
		rows.append({tr("Alarm"),
					 tr("%n computer(s) renewed from different addresses", "", int(alarms.size())), Level::Error,
					 tr("Issued certificates")});
	}
	const auto& configuration = VeyonCore::config();
	if (state->policy == PkiState::Policy::Auto &&
		(configuration.tlsEnrollmentAllowMulticastDns() || configuration.tlsEnrollmentAllowReverseDns()))
	{
		rows.append({tr("Name check"),
					 tr("policy Auto accepts mDNS or reverse DNS names, which any device on the local network can "
						"answer; use policy Approve"),
					 Level::Warning, caTab});
	}

	return rows;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_help(const QStringList& arguments)
{
	const auto command = arguments.value(0);
	const auto module = commandLineModuleName();
	const auto passphraseFile = QStringLiteral("--passphrase-file");

	if (command == QLatin1String("ca"))
	{
		printUsage(module, command, {{QStringLiteral("create"), {}}, {tr("NAME"), QStringLiteral("--name")}, {tr("FILE"), QStringLiteral("--backup")}},
				   {{tr("ORGANIZATION"), QStringLiteral("--organization")},
					{QStringLiteral("https://<%1>:<%2>").arg(tr("HOST"), tr("PORT")), QStringLiteral("--url")},
					{QStringLiteral("Auto|Approve"), QStringLiteral("--policy")},
					{tr("FILE"), passphraseFile}});
		printUsage(module, command, {{QStringLiteral("show"), {}}}, {{QStringLiteral("--json"), {}}});
		printUsage(module, command, {{tr("SERIAL"), QStringLiteral("acknowledge-alarm")}});
		printUsage(module, command, {{tr("FILE"), QStringLiteral("export-key")}},
				   {{QStringLiteral("--with-issue-log"), {}}, {tr("FILE"), passphraseFile}});
		printUsage(module, command, {{tr("FILE"), QStringLiteral("import-key")}}, {{tr("FILE"), passphraseFile}});
		printDescription(tr("\"ca create\" makes this computer the certificate authority (CA) of the classroom "
							"network. The CA key is written to the encrypted backup file and verified before "
							"anything is stored; keep the backup and its passphrase in a safe place, without it "
							"all computers have to enroll again when this computer is lost. Afterwards this "
							"computer gets its own certificate, TLS/CaCertificate and TLS/Enrollment/Url are set. "
							"\"ca export-key\" writes a further verified backup, \"ca import-key\" restores a backup "
							"on a computer without CA; on a CA whose configuration couldn't be saved it completes "
							"the configuration with a backup of this CA (other backups are refused). \"ca show\" "
							"also lists the key-theft alarms (a renewal with the key of a replaced certificate) and "
							"exits with 1 while there are any or the CA key doesn't match; \"ca acknowledge-alarm\" "
							"removes an alarm once the computer has been checked. The passphrase is read from the terminal (without echo) or "
							"from the first line of the passphrase file, which must be accessible by its owner only. "
							"Exit codes: 0 success, 1 error, 2 invalid arguments, 3 insufficient privileges, 4 not "
							"the CA host."));
		return NoResult;
	}
	if (command == QLatin1String("bundle"))
	{
		printUsage(module, command, {{QStringLiteral("create"), {}}},
				   {{tr("FILE"), QStringLiteral("--out")}, {QStringLiteral("--with-modes"), {}}});
		printUsage(module, command, {{tr("FILE"), QStringLiteral("import")}}, {{QStringLiteral("--yes"), {}}});
		printDescription(tr("\"bundle create\" writes the trust bundle for the current enrollment window "
							"(default file name %1): the CA certificates, the enrollment address and an enrollment "
							"token, which is valid while the window is open. The file is readable by the current "
							"user only; it is a secret like a password. --with-modes adds the TLS modes of this "
							"computer. \"bundle import\" shows the CA and asks before applying a bundle to this "
							"computer (--yes for unattended use).")
							 .arg(QLatin1String(PkiAuthorityOperations::DefaultBundleFileName)));
		return NoResult;
	}
	if (command == QLatin1String("enrollment"))
	{
		printUsage(module, command, {{QStringLiteral("open"), {}}},
				   {{QStringLiteral("1-168"), QStringLiteral("--hours")}, {QStringLiteral("--accept-clock"), {}}});
		printUsage(module, command, {{QStringLiteral("close"), {}}});
		printUsage(module, command, {{QStringLiteral("status"), {}}});
		printDescription(tr("While the enrollment window is open (default 24 hours), computers with a trust "
							"bundle can request their certificates."));
		return NoResult;
	}
	if (command == QLatin1String("policy"))
	{
		printUsage(module, command, {{QStringLiteral("show"), {}}});
		printUsage(module, command, {{QStringLiteral("Auto|Approve|Closed"), QStringLiteral("set")}});
		printDescription(tr("Auto issues certificates to known computers right away, Approve waits for an "
							"administrator, Closed refuses all new requests (renewals continue)."));
		return NoResult;
	}
	if (command == QLatin1String("token"))
	{
		printUsage(module, command, {{QStringLiteral("revoke-all"), {}}});
		printDescription(tr("Makes every trust bundle created so far useless for enrollment."));
		return NoResult;
	}
	if (command == QLatin1String("requests"))
	{
		printUsage(module, command, {{QStringLiteral("list"), {}}}, {{QStringLiteral("--all"), {}}});
		printUsage(module, command, {{tr("NUMBER"), QStringLiteral("approve")}},
				   {{tr("NAME"), QStringLiteral("--dns")}, {tr("ADDRESS"), QStringLiteral("--ip")}});
		printUsage(module, command, {{tr("NUMBER"), QStringLiteral("deny")}});
		printDescription(tr("Names claimed by unknown computers are unverified: compare the key fingerprint with "
							"the one shown on the computer before approving. --dns and --ip replace the names of "
							"the certificate (repeatable)."));
		return NoResult;
	}
	if (command == QLatin1String("issued"))
	{
		printUsage(module, command, {{QStringLiteral("list"), {}}},
				   {{QStringLiteral("issued|superseded|revoked"), QStringLiteral("--state")}, {QStringLiteral("--csv"), {}}});
		printUsage(module, command, {{tr("NAME"), QStringLiteral("compact")}}, {{QStringLiteral("--revoke-unexpired"), {}}});
		printDescription(tr("\"compact\" removes the superseded certificates of a computer (name or address) from the "
							"issue log, e.g. after many renewals filled it. They can't be revoked through the issue log "
							"any more: --revoke-unexpired adds those that are still valid to TLS/RevokedSerials."));
		return NoResult;
	}
	if (command == QLatin1String("reset-host"))
	{
		printUsage(module, command, {{tr("NAME"), {}}});
		printDescription(tr("Issues the next certificate request for this name within 24 hours without "
							"approval, e.g. after reinstalling the computer."));
		return NoResult;
	}
	if (command == QLatin1String("revoke"))
	{
		printUsage(module, command, {{QStringLiteral("<%1|%2>").arg(tr("SERIAL"), tr("NAME")), {}}});
		printDescription(tr("Revokes a certificate (serial of the issue log) or all certificates of a computer "
							"and adds them to TLS/RevokedSerials. Distribute the configuration afterwards."));
		return NoResult;
	}

	error(tr("Please specify the command to display help for."));
	return NoResult;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_ca(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("create"))
	{
		return createCa(arguments.mid(1));
	}
	if (subCommand == QLatin1String("show"))
	{
		return showCa(arguments.mid(1));
	}
	if (subCommand == QLatin1String("acknowledge-alarm"))
	{
		return acknowledgeKeyTheftAlarm(arguments.mid(1));
	}
	if (subCommand == QLatin1String("export-key"))
	{
		return exportCaKey(arguments.mid(1));
	}
	if (subCommand == QLatin1String("import-key"))
	{
		return importCaKey(arguments.mid(1));
	}

	return subCommand.isEmpty() ? NotEnoughArguments : InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_bundle(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("create"))
	{
		return createBundle(arguments.mid(1));
	}
	if (subCommand == QLatin1String("import"))
	{
		return importBundle(arguments.mid(1));
	}

	return subCommand.isEmpty() ? NotEnoughArguments : InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_enrollment(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("status") && arguments.size() == 1)
	{
		return enrollmentStatus();
	}
	if (subCommand == QLatin1String("close") && arguments.size() == 1)
	{
		const auto check = checked(PkiAuthorityOperations::checkCaHost());
		if (check != Successful)
		{
			return check;
		}
		const auto closed = result(m_operations.setEnrollmentWindow(0));
		if (closed == Successful)
		{
			print(tr("The enrollment window is closed."));
		}
		return closed;
	}
	if (subCommand == QLatin1String("open"))
	{
		// --accept-clock: the clock of this computer is right now, certificates issued while it was
		// ahead no longer keep the window closed
		const auto options = parseOptions(arguments.mid(1), {QStringLiteral("--hours")}, {QStringLiteral("--accept-clock")});
		if (options.has_value() == false)
		{
			return InvalidArguments;
		}
		if (options->positional.isEmpty() == false || options->values.value(QStringLiteral("--hours")).size() > 1)
		{
			return InvalidArguments;
		}
		auto hours = PkiAuthorityOperations::DefaultWindowHours;
		if (options->values.contains(QStringLiteral("--hours")))
		{
			bool ok = false;
			hours = options->values.value(QStringLiteral("--hours")).constFirst().toInt(&ok);
			if (ok == false || hours < PkiAuthorityOperations::MinimumWindowHours ||
				hours > PkiAuthorityOperations::MaximumWindowHours)
			{
				error(tr("The enrollment window can be opened for %1 to %2 hours.")
						  .arg(PkiAuthorityOperations::MinimumWindowHours)
						  .arg(PkiAuthorityOperations::MaximumWindowHours));
				return InvalidArguments;
			}
		}
		const auto check = checked(PkiAuthorityOperations::checkCaHost());
		if (check != Successful)
		{
			return check;
		}
		const auto opened =
			result(m_operations.setEnrollmentWindow(hours, options->flags.contains(QStringLiteral("--accept-clock"))));
		if (opened == Successful)
		{
			const auto state = m_operations.authority().state();
			print(tr("The enrollment window is open until %1.").arg(dateTime(state.has_value() ? state->openUntil : 0)));
			print(tr("Trust bundles exported earlier are no longer valid for enrollment: create a new one (veyon-cli tls "
					 "bundle create)."));
		}
		return opened;
	}

	return subCommand.isEmpty() ? NotEnoughArguments : InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_policy(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("show") && arguments.size() == 1)
	{
		const auto check = checked(PkiAuthorityOperations::checkCaHost());
		if (check != Successful)
		{
			return check;
		}
		const auto state = m_operations.authority().state();
		if (state.has_value() == false)
		{
			error(m_operations.authority().lastError());
			return Failed;
		}
		print(PkiState::policyName(state->policy));
		return NoResult;
	}
	if (subCommand == QLatin1String("set"))
	{
		if (arguments.size() != 2)
		{
			return arguments.size() < 2 ? NotEnoughArguments : InvalidArguments;
		}
		const auto policy = policyFromName(arguments.at(1));
		if (policy.has_value() == false)
		{
			error(tr("Invalid policy \"%1\": use Auto, Approve or Closed.").arg(TlsPinCollector::printable(arguments.at(1))));
			return InvalidArguments;
		}
		const auto check = checked(PkiAuthorityOperations::checkCaHost());
		if (check != Successful)
		{
			return check;
		}
		return result(m_operations.setPolicy(*policy));
	}

	return subCommand.isEmpty() ? NotEnoughArguments : InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_token(const QStringList& arguments)
{
	if (arguments != QStringList{QStringLiteral("revoke-all")})
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidCommand;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto revoked = result(m_operations.revokeAllTokens());
	if (revoked == Successful)
	{
		print(tr("All trust bundles created so far are no longer valid for enrollment. Create a new bundle for "
				 "computers which still have to enroll."));
	}
	return revoked;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_requests(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("list"))
	{
		return listRequests(arguments.mid(1));
	}
	if (subCommand == QLatin1String("approve"))
	{
		return approveRequest(arguments.mid(1));
	}
	if (subCommand == QLatin1String("deny"))
	{
		return denyRequest(arguments.mid(1));
	}

	return subCommand.isEmpty() ? NotEnoughArguments : InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_issued(const QStringList& arguments)
{
	if (arguments.value(0) == QLatin1String("compact"))
	{
		return compactIssueLog(arguments.mid(1));
	}

	if (arguments.value(0) != QLatin1String("list"))
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidCommand;
	}

	const auto options = parseOptions(arguments.mid(1), {QStringLiteral("--state")}, {QStringLiteral("--csv")});
	if (options.has_value() == false || options->positional.isEmpty() == false ||
		options->values.value(QStringLiteral("--state")).size() > 1)
	{
		return InvalidArguments;
	}

	std::optional<PkiIssueLogEntry::State> stateFilter;
	if (options->values.contains(QStringLiteral("--state")))
	{
		const auto stateName = options->values.value(QStringLiteral("--state")).constFirst();
		for (const auto state : {PkiIssueLogEntry::State::Issued, PkiIssueLogEntry::State::Superseded, PkiIssueLogEntry::State::Revoked})
		{
			if (PkiIssueLogEntry::stateName(state) == stateName)
			{
				stateFilter = state;
			}
		}
		if (stateFilter.has_value() == false)
		{
			error(tr("Invalid state \"%1\": use issued, superseded or revoked.").arg(TlsPinCollector::printable(stateName)));
			return InvalidArguments;
		}
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto log = m_operations.authority().issueLog();
	if (log.has_value() == false)
	{
		error(m_operations.authority().lastError());
		return Failed;
	}

	const auto csv = options->flags.contains(QStringLiteral("--csv"));
	const TableHeader header{tr("Serial"), tr("Names"), tr("State"), tr("Valid until"), tr("Issued"), tr("Approver"),
							 tr("Name source"), tr("Source address"), tr("Key fingerprint")};

	TableRows rows;
	for (auto it = log->entries().crbegin(); it != log->entries().crend(); ++it)
	{
		const auto& entry = *it;
		if (stateFilter.has_value() && entry.state != *stateFilter)
		{
			continue;
		}
		rows.append({entry.serial, (entry.dnsNames + entry.ipAddresses).join(QLatin1Char(' ')),
					 PkiIssueLogEntry::stateName(entry.state), dateTime(entry.notAfter), dateTime(entry.issuedAt),
					 TlsPinCollector::printable(entry.approver), PkiIssueLogEntry::nameSourceName(entry.nameSource),
					 entry.sourceAddress, csv ? entry.spki : entry.spki.left(SpkiPrefixLength)});
	}

	if (csv)
	{
		print(PkiAuthorityOperations::csvLine(header));
		for (const auto& row : std::as_const(rows))
		{
			print(PkiAuthorityOperations::csvLine(row));
		}
		return NoResult;
	}

	printTable({header, rows});
	return NoResult;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_reset_host(const QStringList& arguments)
{
	if (arguments.size() != 1)
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto reset = result(m_operations.resetHost(arguments.constFirst()));
	if (reset == Successful)
	{
		print(tr("The next certificate request of %1 within 24 hours is issued without approval.")
				  .arg(TlsPeerVerifier::normalizedHost(arguments.constFirst())));
	}
	return reset;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::handle_revoke(const QStringList& arguments)
{
	if (arguments.size() != 1)
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	QStringList revokedSerials;
	const auto revoked = result(m_operations.revoke(arguments.constFirst(), &revokedSerials));
	if (revoked == Successful)
	{
		if (revokedSerials.isEmpty())
		{
			print(tr("The certificates were revoked already."));
		}
		printRevokedSerials(revokedSerials);
		printPinnedEntries(m_operations.namesOfSerials(revokedSerials));
	}
	return revoked;
}



std::optional<PkiAuthorityPlugin::Options> PkiAuthorityPlugin::parseOptions(const QStringList& arguments,
																			const QStringList& valueOptions,
																			const QStringList& flagOptions)
{
	Options options;
	for (int index = 0; index < arguments.size(); ++index)
	{
		const auto& argument = arguments.at(index);
		if (argument.startsWith(QLatin1String("--")) == false)
		{
			options.positional.append(argument);
			continue;
		}

		const auto separator = argument.indexOf(QLatin1Char('='));
		const auto name = separator > 0 ? argument.left(separator) : argument;
		if (valueOptions.contains(name))
		{
			if (separator < 0 && index + 1 >= arguments.size())
			{
				error(tr("Option %1 requires a value.").arg(name));
				return std::nullopt;
			}
			options.values[name].append(separator > 0 ? argument.mid(separator + 1) : arguments.at(++index));
		}
		else if (flagOptions.contains(argument))
		{
			options.flags.append(argument);
		}
		else
		{
			error(tr("Unknown option %1").arg(TlsPinCollector::printable(argument)));
			return std::nullopt;
		}
	}

	return options;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::result(const PkiAuthorityOperations::Result& result)
{
	switch (result.status)
	{
	case PkiAuthorityOperations::Status::Ok: return Successful;
	case PkiAuthorityOperations::Status::Failed:
		error(result.error);
		return Failed;
	case PkiAuthorityOperations::Status::InvalidArguments:
		error(result.error);
		return InvalidArguments;
	case PkiAuthorityOperations::Status::InsufficientPrivileges:
		error(result.error);
		return InsufficientPrivileges;
	case PkiAuthorityOperations::Status::NotCaHost:
		error(result.error);
		return NotCaHost;
	}

	return Failed;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::checked(const PkiAuthorityOperations::Result& check)
{
	if (m_enabled == false)
	{
		return Failed;
	}

	return result(check);
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::createCa(const QStringList& arguments)
{
	const auto options = parseOptions(arguments,
									  {QStringLiteral("--name"), QStringLiteral("--organization"), QStringLiteral("--backup"),
									   QStringLiteral("--url"), QStringLiteral("--policy"), QStringLiteral("--passphrase-file")},
									  {});
	if (options.has_value() == false || options->positional.isEmpty() == false)
	{
		return InvalidArguments;
	}
	for (const auto& values : options->values)
	{
		if (values.size() > 1)
		{
			return InvalidArguments;
		}
	}

	const auto value = [&options](const char* name) {
		return options->values.value(QLatin1String(name)).value(0);
	};

	const auto name = value("--name");
	const auto backupFile = value("--backup");
	if (name.isEmpty() || backupFile.isEmpty())
	{
		error(tr("--name and --backup are required: the CA is created only with a verified backup of its key."));
		return NotEnoughArguments;
	}

	auto policy = PkiState::Policy::Auto;
	if (options->values.contains(QStringLiteral("--policy")))
	{
		const auto parsed = policyFromName(value("--policy"));
		if (parsed.has_value() == false || *parsed == PkiState::Policy::Closed)
		{
			error(tr("Invalid policy \"%1\": use Auto or Approve.").arg(TlsPinCollector::printable(value("--policy"))));
			return InvalidArguments;
		}
		policy = *parsed;
	}

	const auto url = options->values.contains(QStringLiteral("--url")) ? value("--url") : PkiAuthorityOperations::defaultEnrollmentUrl();
	if (TrustBundle::normalizedEnrollmentUrl(url).isEmpty())
	{
		error(tr("The enrollment address \"%1\" is not valid; use --url https://<host>:<port>.").arg(TlsPinCollector::printable(url)));
		return InvalidArguments;
	}

	// the same command again after the configuration could not be saved: complete it, the stored CA
	// and its backup stay as they are
	if (TlsConfiguration::isCaHost().value_or(false) && PkiAuthorityOperations::checkPrivileges().isOk() &&
		m_operations.isCaHostConfigured() == false)
	{
		const auto configured = m_operations.configureCaHost(url);
		if (configured.isOk() == false)
		{
			return result(configured);
		}
		print(tr("The configuration of the existing certificate authority has been completed; no new certificate "
				 "authority and no backup were created."));
		return issueLocalCertificateAfterCreation();
	}

	const auto check = checked(m_operations.checkCaCreation());
	if (check != Successful)
	{
		return check;
	}

	const auto prepared = m_operations.authority().prepareCa({name, value("--organization")});
	if (prepared.has_value() == false)
	{
		error(tr("Could not create the certificate authority: %1").arg(m_operations.authority().lastError()));
		return InvalidArguments;
	}

	const auto passphrase = m_passphraseReader(value("--passphrase-file"), true);
	if (passphrase.has_value() == false)
	{
		return Failed;
	}

	print(tr("Writing and verifying the backup %1 …").arg(backupFile));
	PkiAuthorityOperations::Result backupResult;
	const auto verifiedAt = m_operations.writeVerifiedBackup(*prepared, backupFile, *passphrase, m_kdf, &backupResult);
	if (verifiedAt.has_value() == false)
	{
		return result(backupResult);
	}

	const auto created = m_operations.createCa(*prepared, *verifiedAt, policy, url);
	if (created.isOk() == false)
	{
		const auto isCaHost = TlsConfiguration::isCaHost();
		if (isCaHost.value_or(false))
		{
			// the CA exists, only the configuration failed: never remove a CA whose backup exists
			error(tr("The certificate authority has been created, but the configuration could not be saved: %1")
					  .arg(created.error));
			error(PkiAuthorityOperations::configurationRecoveryHint(created, QStringLiteral("veyon-cli tls ca create")));
			return created.status == PkiAuthorityOperations::Status::InsufficientPrivileges ? InsufficientPrivileges : Failed;
		}
		return result(created);
	}

	print(tr("Certificate authority created: %1").arg(prepared->certificate.subject()));
	print(tr("Key fingerprint (SHA-256): %1").arg(prepared->certificate.spkiFingerprint()));
	print(tr("Enrollment address: %1").arg(TrustBundle::normalizedEnrollmentUrl(url)));
	print(tr("Next steps: open the enrollment window (\"veyon-cli tls enrollment open\"), create the trust bundle "
			 "(\"veyon-cli tls bundle create\") and import it on all computers."));

	return issueLocalCertificateAfterCreation();
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::issueLocalCertificateAfterCreation()
{
	if (TlsConfiguration::serverMode(VeyonCore::config()) == VeyonCore::TlsServerMode::Disabled)
	{
		print(tr("TLS is disabled for incoming connections (TLS/ServerMode): this computer gets its certificate "
				 "when it is enabled."));
		return Successful;
	}

	const auto local = m_operations.issueLocalCertificate(VeyonCore::config());
	if (local.isOk() == false)
	{
		error(local.error);
		error(tr("The Veyon Service of this computer retries it within a minute."));
	}
	else
	{
		print(tr("This computer's certificate has been issued."));
	}

	return local.isOk() ? Successful : Failed;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::showCa(const QStringList& arguments)
{
	const auto json = arguments == QStringList{QStringLiteral("--json")};
	if (arguments.isEmpty() == false && json == false)
	{
		return InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	auto& authority = m_operations.authority();
	const auto caCertificate = authority.caCertificate();
	const auto state = authority.state();
	if (caCertificate.has_value() == false || state.has_value() == false)
	{
		error(authority.lastError());
		return Failed;
	}

	const auto utc = [](qint64 seconds) {
		return seconds > 0 ? QDateTime::fromSecsSinceEpoch(seconds).toUTC().toString(Qt::ISODate) : QString{};
	};

	if (json)
	{
		const auto caKeyOk = authority.checkCaKey();
		QJsonArray alarms;
		for (const auto& alarm : std::as_const(state->keyTheftAlarms))
		{
			alarms.append(QJsonObject{{QStringLiteral("names"), QJsonArray::fromStringList(alarm.names)},
									  {QStringLiteral("serial"), alarm.serial},
									  {QStringLiteral("currentSerial"), alarm.currentSerial},
									  {QStringLiteral("sourceAddress"), alarm.sourceAddress},
									  {QStringLiteral("firstAttempt"), utc(alarm.time)},
									  {QStringLiteral("lastAttempt"), utc(alarm.lastTime)},
									  {QStringLiteral("attempts"), alarm.count}});
		}
		const auto issueLog = authority.issueLog();
		QJsonObject object{{QStringLiteral("subject"), caCertificate->subject()},
						   {QStringLiteral("keyFingerprint"), caCertificate->spkiFingerprint()},
						   {QStringLiteral("validUntil"), caCertificate->notAfter().toUTC().toString(Qt::ISODate)},
						   {QStringLiteral("caKeyMatches"), caKeyOk},
						   {QStringLiteral("backupVerified"), utc(state->caBackupVerifiedAt)},
						   {QStringLiteral("issueLogIncompleteSince"), utc(state->issueLogIncompleteSince)},
						   {QStringLiteral("issueLogEntries"), issueLog.has_value() ? int(issueLog->entries().size()) : -1},
						   {QStringLiteral("issueLogMaximumEntries"), PkiIssueLog::MaximumEntries},
						   {QStringLiteral("issueLogUsagePercent"), issueLog.has_value() ? issueLog->usagePercent() : -1},
						   {QStringLiteral("keyTheftAlarms"), alarms}};
		if (caKeyOk == false)
		{
			object[QStringLiteral("caKeyError")] = authority.lastError();
		}
		print(QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Indented)).trimmed());
		return caKeyOk && alarms.isEmpty() ? NoResult : Failed;
	}

	print(tr("Subject: %1").arg(caCertificate->subject()));
	print(tr("Key fingerprint (SHA-256): %1").arg(caCertificate->spkiFingerprint()));
	print(tr("Valid until: %1").arg(caCertificate->notAfter().toString(Qt::ISODate)));
	const auto caKeyOk = authority.checkCaKey();
	if (caKeyOk == false)
	{
		error(tr("The CA key is missing or doesn't match the CA certificate (%1). Restore the CA from its backup.")
				  .arg(authority.lastError()));
	}
	print(tr("Backup verified: %1").arg(state->caBackupVerifiedAt > 0 ? dateTime(state->caBackupVerifiedAt) : tr("never")));
	if (state->issueLogIncompleteSince > 0)
	{
		warning(tr("The issue log is incomplete since %1 (restored without issue log).").arg(dateTime(state->issueLogIncompleteSince)));
	}
	if (const auto issueLog = authority.issueLog(); issueLog.has_value())
	{
		// automatic issuance for new computers stops at 90 %, everything at 100 %
		const auto usage = tr("Issue log: %1 of %2 entries (%3 % full)")
							   .arg(issueLog->entries().size())
							   .arg(PkiIssueLog::MaximumEntries)
							   .arg(issueLog->usagePercent());
		if (issueLog->usagePercent() >= PkiIssueLog::WarningUsagePercent)
		{
			warning(usage);
		}
		else
		{
			print(usage);
		}
	}
	for (const auto& alarm : std::as_const(state->keyTheftAlarms))
	{
		QStringList commands;
		for (const auto& name : alarm.names)
		{
			commands.append(QStringLiteral("\"veyon-cli tls revoke %1\"").arg(TlsPinCollector::printable(name)));
		}
		// also if the issue log lacks them
		commands.append(QStringLiteral("\"veyon-cli tls revoke %1\"").arg(alarm.serial));
		if (alarm.currentSerial.isEmpty() == false)
		{
			commands.append(QStringLiteral("\"veyon-cli tls revoke %1\"").arg(alarm.currentSerial));
		}
		if (alarm.names.isEmpty() == false)
		{
			commands.append(QStringLiteral("\"veyon-cli tls reset-host %1\"").arg(TlsPinCollector::printable(alarm.names.constFirst())));
		}
		commands.append(QStringLiteral("\"veyon-cli tls ca acknowledge-alarm %1\"").arg(alarm.serial));
		error(keyTheftAlarmText(alarm) + QLatin1Char(' ') + tr("Commands: %1.").arg(commands.join(QStringLiteral(", "))));
	}

	return caKeyOk && state->keyTheftAlarms.isEmpty() ? NoResult : Failed;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::acknowledgeKeyTheftAlarm(const QStringList& arguments)
{
	if (arguments.isEmpty())
	{
		return NotEnoughArguments;
	}
	if (arguments.size() > 1)
	{
		return InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto acknowledged = result(m_operations.acknowledgeKeyTheftAlarm(arguments.constFirst()));
	if (acknowledged == Successful)
	{
		print(tr("The key-theft alarm has been acknowledged. A further renewal with this key raises it again."));
	}
	return acknowledged;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::exportCaKey(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {QStringLiteral("--passphrase-file")}, {QStringLiteral("--with-issue-log")});
	if (options.has_value() == false || options->positional.size() != 1 ||
		options->values.value(QStringLiteral("--passphrase-file")).size() > 1)
	{
		return options.has_value() && options->positional.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto passphrase = m_passphraseReader(options->values.value(QStringLiteral("--passphrase-file")).value(0), true);
	if (passphrase.has_value() == false)
	{
		return Failed;
	}

	const auto fileName = options->positional.constFirst();
	const auto exported = result(m_operations.exportVerifiedBackup(
		fileName, *passphrase, options->flags.contains(QStringLiteral("--with-issue-log")), m_kdf));
	if (exported == Successful)
	{
		print(tr("The backup %1 has been written and verified.").arg(fileName));
	}
	return exported;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::importCaKey(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {QStringLiteral("--passphrase-file")}, {});
	if (options.has_value() == false || options->positional.size() != 1 ||
		options->values.value(QStringLiteral("--passphrase-file")).size() > 1)
	{
		return options.has_value() && options->positional.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	// the same command again after the configuration could not be saved: complete it, but only with
	// a backup of the stored CA
	const auto completeConfiguration = TlsConfiguration::isCaHost().value_or(false) &&
		PkiAuthorityOperations::checkPrivileges().isOk() &&
		m_operations.isCaHostConfigured() == false;
	const auto check = checked(completeConfiguration ? m_operations.checkConfigurationWritable() : m_operations.checkCaCreation());
	if (check != Successful)
	{
		return check;
	}

	// before the passphrase prompt
	const auto fileName = options->positional.constFirst();
	if (QFileInfo(fileName).isFile() == false || QFileInfo(fileName).isReadable() == false)
	{
		error(tr("Could not read %1.").arg(fileName));
		return Failed;
	}

	const auto passphrase = m_passphraseReader(options->values.value(QStringLiteral("--passphrase-file")).value(0), false);
	if (passphrase.has_value() == false)
	{
		return Failed;
	}

	if (completeConfiguration)
	{
		const auto configured = m_operations.completeCaHostConfiguration(fileName, *passphrase);
		if (configured.isOk() == false)
		{
			return result(configured);
		}
		print(tr("The configuration of the restored certificate authority has been completed; nothing was "
				 "imported."));
		print(tr("Enrollment address: %1").arg(VeyonCore::config().tlsEnrollmentUrl()));
		return Successful;
	}

	const auto restored = m_operations.restoreCaBackup(fileName, *passphrase);
	if (restored.imported == false)
	{
		return result(restored.result);
	}

	const auto caCertificate = m_operations.authority().caCertificate();
	print(tr("The certificate authority has been restored: %1").arg(caCertificate.has_value() ? caCertificate->subject() : QString{}));
	if (restored.issueLogIncomplete)
	{
		warning(tr("The backup contains no issue log: renewals of earlier certificates need approval."));
	}
	if (restored.result.isOk() == false)
	{
		// restored, only the configuration failed: the CA stays
		error(tr("The configuration could not be saved: %1").arg(restored.result.error));
		error(PkiAuthorityOperations::configurationRecoveryHint(restored.result, QStringLiteral("veyon-cli tls ca import-key")));
		return restored.result.status == PkiAuthorityOperations::Status::InsufficientPrivileges ? InsufficientPrivileges : Failed;
	}

	print(tr("Enrollment address: %1").arg(VeyonCore::config().tlsEnrollmentUrl()));
	print(tr("If this computer has a new name or address, change the enrollment address (TLS/Enrollment/Url) and "
			 "distribute a new trust bundle."));

	return Successful;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::createBundle(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {QStringLiteral("--out")}, {QStringLiteral("--with-modes")});
	if (options.has_value() == false || options->positional.isEmpty() == false ||
		options->values.value(QStringLiteral("--out")).size() > 1)
	{
		return InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	// a private file, never standard output: the bundle contains the enrollment token
	const auto fileName = options->values.value(QStringLiteral("--out"), {QLatin1String(PkiAuthorityOperations::DefaultBundleFileName)})
							  .constFirst();
	const auto written = result(m_operations.writeTrustBundle(fileName, options->flags.contains(QStringLiteral("--with-modes"))));
	if (written != Successful)
	{
		return written;
	}

	const auto state = m_operations.authority().state();
	print(tr("The trust bundle %1 has been written. It is valid for enrollment until %2.")
			  .arg(fileName, dateTime(state.has_value() ? state->openUntil : 0)));
	print(tr("Import it on all computers (\"veyon-cli tls bundle import\", the configurator or the installer). Treat "
			 "it like a password."));

	return Successful;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::importBundle(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {}, {QStringLiteral("--yes")});
	if (options.has_value() == false || options->positional.size() != 1)
	{
		return options.has_value() && options->positional.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	if (m_enabled == false)
	{
		return Failed;
	}
	const auto privileges = PkiAuthorityOperations::checkPrivileges();
	const auto writable = m_operations.checkConfigurationWritable();
	if (privileges.isOk() == false || writable.isOk() == false)
	{
		return result(privileges.isOk() ? writable : privileges);
	}

	const auto fileName = options->positional.constFirst();
	QFile file(fileName);
	if (file.open(QFile::ReadOnly) == false)
	{
		error(tr("Could not read %1: %2").arg(fileName, file.errorString()));
		return Failed;
	}
	auto json = file.read(TrustBundle::MaximumSize + 1);
	auto bundle = TrustBundle::fromJson(json);
	json.fill(0);
	if (bundle.has_value() == false)
	{
		error(tr("%1 is not a valid trust bundle.").arg(fileName));
		return Failed;
	}

	// 06-pki.md §4: the bundle has no signature, the administrator compares the CA with the one
	// shown on the CA host
	print(tr("Certificate authority:"));
	for (const auto& certificate : std::as_const(bundle->caCertificates))
	{
		print(QStringLiteral("    %1").arg(TlsPinCollector::printable(certificate.subject())));
		print(QStringLiteral("    %1").arg(tr("Key fingerprint (SHA-256): %1").arg(certificate.spkiFingerprint())));
	}
	if (bundle->enrollmentUrl.isEmpty() == false)
	{
		print(tr("Enrollment address: %1").arg(bundle->enrollmentUrl));
	}
	// the bundle may also lower the modes (review A7 of the import on the configurator page)
	const auto& configuration = VeyonCore::config();
	const auto printMode = [](const QString& key, const char* value, bool lower) {
		if (lower)
		{
			warning(tr("%1: %2 (less secure than the current setting)").arg(key, QLatin1String(value)));
		}
		else
		{
			print(QStringLiteral("%1: %2").arg(key, QLatin1String(value)));
		}
	};
	if (bundle->serverMode.has_value())
	{
		printMode(QStringLiteral("TLS/ServerMode"),
				  QMetaEnum::fromType<VeyonCore::TlsServerMode>().valueToKey(int(*bundle->serverMode)),
				  *bundle->serverMode < TlsConfiguration::serverMode(configuration));
	}
	if (bundle->clientMode.has_value())
	{
		printMode(QStringLiteral("TLS/ClientMode"),
				  QMetaEnum::fromType<VeyonCore::TlsClientMode>().valueToKey(int(*bundle->clientMode)),
				  *bundle->clientMode < TlsConfiguration::clientMode(configuration));
	}

	if (options->flags.contains(QStringLiteral("--yes")) == false)
	{
		const auto question = tr("Trust this certificate authority? [y/N] ");
		if (m_confirmation == nullptr && SecretInputOutput::isStandardInputTerminal() == false)
		{
			error(tr("Confirm with --yes when not running on a terminal."));
			return InvalidArguments;
		}
		if ((m_confirmation ? m_confirmation(question) : confirmOnTerminal(question)) == false)
		{
			error(tr("Not imported."));
			return Failed;
		}
	}

	const auto imported = result(m_operations.importTrustBundle(*bundle));
	if (imported == Successful)
	{
		print(tr("The trust bundle has been imported."));
	}
	return imported;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::enrollmentStatus()
{
	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	auto& authority = m_operations.authority();
	const auto isOpen = authority.isEnrollmentWindowOpen();
	const auto state = authority.state();
	const auto requests = authority.requestStore();
	if (state.has_value() == false || requests.has_value() == false)
	{
		error(authority.lastError());
		return Failed;
	}

	print(isOpen ? tr("Enrollment window: open until %1").arg(dateTime(state->openUntil)) : tr("Enrollment window: closed"));
	print(tr("Policy: %1 (%2)").arg(PkiState::policyName(state->policy), policyDescription(state->policy)));
	print(tr("Pending requests: %1").arg(requests->pendingCount()));
	if (authority.isClockRolledBack())
	{
		warning(tr("The clock of this computer is earlier than the newest issued certificate: no certificates are "
				   "issued until it is corrected."));
	}

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::listRequests(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {}, {QStringLiteral("--all")});
	if (options.has_value() == false || options->positional.isEmpty() == false)
	{
		return InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto store = m_operations.authority().requestStore();
	if (store.has_value() == false)
	{
		error(m_operations.authority().lastError());
		return Failed;
	}

	const auto all = options->flags.contains(QStringLiteral("--all"));
	const auto now = m_operations.now().toSecsSinceEpoch();
	TableRows rows;
	for (const auto& request : store->requests())
	{
		if (all == false && request.state != PkiRequest::State::Pending)
		{
			continue;
		}
		// the claimed name of an unknown computer is unverified (06-pki.md §7.5)
		const auto names = (request.dnsNames + request.ipAddresses).join(QLatin1Char(' '));
		rows.append({QString::number(request.number), PkiRequest::kindName(request.kind),
					 request.known ? tr("known") : tr("unverified"),
					 TlsPinCollector::printable(request.hostname.isEmpty() ? names : request.hostname),
					 TlsPinCollector::printable(names), request.sourceAddress, request.spki.left(SpkiPrefixLength),
					 age(request.createdAt, now), PkiRequest::stateName(request.state)});
	}

	if (rows.isEmpty())
	{
		print(all ? tr("There are no enrollment requests.") : tr("There are no pending enrollment requests."));
		return NoResult;
	}

	printTable({{tr("Number"), tr("Kind"), tr("Identity"), tr("Claimed name"), tr("Certificate names"),
				 tr("Source address"), tr("Key fingerprint"), tr("Age"), tr("State")},
				rows});

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::approveRequest(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {QStringLiteral("--dns"), QStringLiteral("--ip")}, {});
	if (options.has_value() == false || options->positional.size() != 1)
	{
		return options.has_value() && options->positional.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	bool ok = false;
	const auto number = options->positional.constFirst().toInt(&ok);
	if (ok == false || number <= 0)
	{
		error(tr("Invalid request number \"%1\".").arg(TlsPinCollector::printable(options->positional.constFirst())));
		return InvalidArguments;
	}

	std::optional<QStringList> dnsNames;
	std::optional<QList<QHostAddress>> ipAddresses;
	if (options->values.contains(QStringLiteral("--dns")) || options->values.contains(QStringLiteral("--ip")))
	{
		// the given names replace the names of the request
		dnsNames = options->values.value(QStringLiteral("--dns"));
		ipAddresses = QList<QHostAddress>{};
		for (const auto& address : options->values.value(QStringLiteral("--ip")))
		{
			const QHostAddress hostAddress(address);
			if (hostAddress.isNull())
			{
				error(tr("Invalid IP address \"%1\".").arg(TlsPinCollector::printable(address)));
				return InvalidArguments;
			}
			ipAddresses->append(hostAddress);
		}
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	QStringList revokedSerials;
	const auto approved = result(m_operations.approveRequest(number, dnsNames, ipAddresses, &revokedSerials));
	if (approved == Successful)
	{
		print(tr("Request %1 has been approved; the computer gets its certificate with its next attempt.").arg(number));
		printRevokedSerials(revokedSerials);
	}
	return approved;
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::denyRequest(const QStringList& arguments)
{
	if (arguments.size() != 1)
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	bool ok = false;
	const auto number = arguments.constFirst().toInt(&ok);
	if (ok == false || number <= 0)
	{
		error(tr("Invalid request number \"%1\".").arg(TlsPinCollector::printable(arguments.constFirst())));
		return InvalidArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	return result(m_operations.denyRequest(number));
}



bool PkiAuthorityPlugin::confirmOnTerminal(const QString& question)
{
	QTextStream(stdout) << question << Qt::flush;

	Veyon::Crypto::SecureBuffer answer;
	if (SecretInputOutput::readLine(fileno(stdin), answer) != SecretInputOutput::LineResult::Read)
	{
		return false;
	}

	const auto text = QString::fromUtf8(answer.constData(), answer.size()).trimmed().toLower();
	return text == QLatin1String("y") || text == QLatin1String("yes");
}



QString PkiAuthorityPlugin::keyTheftAlarmText(const PkiState::KeyTheftAlarm& alarm, DateTimeFormat format)
{
	const auto names = alarm.names.isEmpty() ? tr("an unknown computer")
											 : TlsPinCollector::printable(alarm.names.join(QStringLiteral(", ")));
	const auto source = alarm.sourceAddress.isEmpty() ? tr("unknown address")
													  : TlsPinCollector::printable(alarm.sourceAddress);
	auto text = tr("Possible key theft: a certificate renewal for %1 was attempted with the key of the replaced "
				   "certificate %2 (from %3, first %4, last %5, at least %n attempt(s)). Someone else probably has "
				   "a copy of the key of this computer, unless the computer lost the answer of a renewal.",
				   "", alarm.count)
					.arg(names, alarm.serial, source, dateTime(alarm.time, format),
						 dateTime(alarm.lastTime, format));
	text += QLatin1Char(' ');
	text += alarm.currentSerial.isEmpty() ?
		tr("Check the computer, then revoke its certificates and reset the host so it enrolls with a new key.") :
		tr("Check the computer, then revoke its current certificate %1 and reset the host so it enrolls with a "
		   "new key.")
			.arg(alarm.currentSerial);
	return text;
}



QString PkiAuthorityPlugin::dateTime(qint64 seconds, DateTimeFormat format)
{
	if (seconds <= 0)
	{
		return QStringLiteral("-");
	}

	if (format == DateTimeFormat::Iso)
	{
		return QDateTime::fromSecsSinceEpoch(seconds).toString(Qt::ISODate);
	}

	// the short format of many locales has a two-digit year, which is ambiguous for validity dates
	const QLocale locale;
	auto localeFormat = locale.dateTimeFormat(QLocale::ShortFormat);
	if (localeFormat.contains(QLatin1String("yyyy")) == false)
	{
		localeFormat.replace(QLatin1String("yy"), QLatin1String("yyyy"));
	}
	return locale.toString(QDateTime::fromSecsSinceEpoch(seconds), localeFormat);
}



QString PkiAuthorityPlugin::age(qint64 seconds, qint64 now)
{
	const auto minutes = qMax<qint64>(0, now - seconds) / 60;
	if (minutes < 60)
	{
		return tr("%n minute(s)", "", int(minutes));
	}
	if (minutes < 48 * 60)
	{
		return tr("%n hour(s)", "", int(minutes / 60));
	}
	return tr("%n day(s)", "", int(minutes / (24 * 60)));
}



std::optional<PkiState::Policy> PkiAuthorityPlugin::policyFromName(const QString& name)
{
	for (const auto policy : {PkiState::Policy::Auto, PkiState::Policy::Approve, PkiState::Policy::Closed})
	{
		if (PkiState::policyName(policy).compare(name, Qt::CaseInsensitive) == 0)
		{
			return policy;
		}
	}

	return std::nullopt;
}



QString PkiAuthorityPlugin::policyDescription(PkiState::Policy policy)
{
	switch (policy)
	{
	case PkiState::Policy::Auto: return tr("Known computers get their certificates right away.");
	case PkiState::Policy::Approve: return tr("Every request waits for an administrator.");
	case PkiState::Policy::Closed: return tr("No new certificates, renewals continue.");
	}

	return {};
}



CommandLinePluginInterface::RunResult PkiAuthorityPlugin::compactIssueLog(const QStringList& arguments)
{
	const auto options = parseOptions(arguments, {}, {QStringLiteral("--revoke-unexpired")});
	if (options.has_value() == false || options->positional.size() > 1)
	{
		return InvalidArguments;
	}
	if (options->positional.isEmpty())
	{
		return NotEnoughArguments;
	}

	const auto check = checked(PkiAuthorityOperations::checkCaHost());
	if (check != Successful)
	{
		return check;
	}

	const auto revokeUnexpired = options->flags.contains(QStringLiteral("--revoke-unexpired"));
	PkiAuthority::Compaction compaction;
	const auto compacted = result(m_operations.compactIssueLog(options->positional.constFirst(), revokeUnexpired, &compaction));
	if (compacted != Successful)
	{
		// removed, but not added to TLS/RevokedSerials: they are no longer in the issue log
		if (compaction.unexpiredSerials.isEmpty() == false)
		{
			error(tr("Removed %n superseded certificate(s) from the issue log. Add these serial numbers to "
					 "TLS/RevokedSerials by hand (page Connection security): %1",
					 nullptr, compaction.removedEntries)
					  .arg(compaction.unexpiredSerials.join(QStringLiteral(", "))));
		}
		return compacted;
	}

	print(tr("Removed %n superseded certificate(s) from the issue log.", nullptr, compaction.removedEntries));
	if (compaction.unexpiredSerials.isEmpty() == false)
	{
		if (revokeUnexpired)
		{
			printRevokedSerials(compaction.unexpiredSerials);
		}
		else
		{
			warning(tr("These removed certificates are still valid: %1. If their keys may be in other hands, add "
					   "them to TLS/RevokedSerials on the page Connection security (they are no longer in the issue "
					   "log, so --revoke-unexpired can't do it any more) or revoke the computer.")
						.arg(compaction.unexpiredSerials.join(QStringLiteral(", "))));
		}
	}

	return NoResult;
}



void PkiAuthorityPlugin::printPinnedEntries(const QStringList& names)
{
	const auto pins = PkiAuthorityOperations::pinnedEntriesForNames(names);
	if (pins.isEmpty())
	{
		return;
	}

	warning(tr("TLS/PinnedFingerprints has pins for these names: %1. Revocation doesn't affect a pin of a self-signed "
			   "key: remove or replace these pins (veyon-cli tls pins remove <HOST>) and distribute the "
			   "configuration.")
				.arg(TlsPinCollector::printable(pins.join(QStringLiteral(", ")))));
}



void PkiAuthorityPlugin::printRevokedSerials(const QStringList& serials)
{
	if (serials.isEmpty())
	{
		return;
	}

	print(tr("Revoked: %1").arg(serials.join(QStringLiteral(", "))));
	print(tr("TLS/RevokedSerials has been updated. Distribute the configuration to all computers (e.g. export and "
			 "import it, or GPO), so that they reject the revoked certificates."));
}
