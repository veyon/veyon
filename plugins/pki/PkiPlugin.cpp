// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "Configuration/LocalStore.h"
#include "ConfigurationManager.h"
#include "ConnectionSecurityPage.h"
#include "ConnectionSecurityStatus.h"
#include "ObjectDirectoryManager.h"
#include "PinCollectTargets.h"
#include "PkiPlugin.h"
#include "PluginManager.h"
#include "SecretStore.h"
#include "VeyonConfiguration.h"
#include "pki/ConnectionSecurityExtension.h"
#include "pki/PkiEnrollmentClient.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsPeerVerifier.h"

#include <algorithm>


PkiPlugin::PkiPlugin(QObject* parent) :
	QObject(parent),
	m_commands({
		{QStringLiteral("pins"), tr("Collect, list and remove pinned server keys (TLS/PinnedFingerprints)")},
		{QStringLiteral("enroll"), tr("Request this computer's certificate from the enrollment server now")},
		{QStringLiteral("show"), tr("Show the certificates of a file")},
		{QStringLiteral("fingerprint"), tr("Print the key fingerprint (pin) of a certificate file")},
		{QStringLiteral("check"), tr("Check the connection security of this computer")},
	}),
	m_configurationWriter(&PkiPlugin::writeSystemConfiguration),
	m_probe([](const QString& host, int port) { return TlsPinCollector::probe(host, port); }),
	m_directoryProvider([]() { return VeyonCore::objectDirectoryManager().configuredDirectory(); }),
	m_enrollmentStep([](VeyonConfiguration& configuration) { return runEnrollmentStep(configuration); }),
	m_localServerProbe([](int port) {
		return TlsPinCollector::probe(QStringLiteral("localhost"), port, ConnectionSecurityPage::LocalServerProbeTimeout);
	})
{
}



QStringList PkiPlugin::commands() const
{
	return m_commands.keys();
}



QString PkiPlugin::commandHelp(const QString& command) const
{
	return m_commands.value(command);
}



int PkiPlugin::exitCode(RunResult result) const
{
	switch (result)
	{
	case Successful:
	case NoResult:
		return ExitSuccess;
	case InvalidArguments:
	case NotEnoughArguments:
	case EmptyCommand:
	case InvalidCommand:
		return ExitInvalidArguments;
	case InsufficientPrivileges:
		return ExitInsufficientPrivileges;
	case Unreachable:
		return ExitUnreachable;
	case NotCaHost:
		return ExitNotCaHost;
	default:
		break;
	}

	return ExitError;
}



ConfigurationPage* PkiPlugin::createConfigurationPage()
{
	return new ConnectionSecurityPage();
}



PkiPlugin::WriteResult PkiPlugin::writeSystemConfiguration(QString& errorString)
{
	if (Configuration::LocalStore(Configuration::Store::Scope::System).isWritable() == false)
	{
		errorString = tr("Writing the configuration requires administrator privileges.");
		return WriteResult::InsufficientPrivileges;
	}

	ConfigurationManager configurationManager;
	if (configurationManager.saveConfiguration() == false)
	{
		errorString = configurationManager.errorString();
		return WriteResult::Failed;
	}

	return WriteResult::Written;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_help(const QStringList& arguments)
{
	const auto command = arguments.value(0);
	const auto module = commandLineModuleName();
	if (command == QLatin1String("enroll"))
	{
		printUsage(module, command, {});
		printDescription(tr("Requests this computer's certificate from the enrollment server (TLS/Enrollment/Url) "
							"now instead of waiting for the Veyon Service; on the certificate authority it is issued "
							"directly. Exit codes: 0 certificate installed or request waiting for approval, 1 error "
							"(e.g. denied, enrollment window closed, invalid token), 3 insufficient privileges, 5 "
							"enrollment server not reachable."));
		return NoResult;
	}
	if (command == QLatin1String("show") || command == QLatin1String("fingerprint"))
	{
		printUsage(module, command, {{tr("FILE"), {}}});
		printDescription(command == QLatin1String("show") ?
							 tr("Shows subject, issuer, serial number, validity, names, extended key usage and key fingerprint of "
								"each certificate in a PEM or DER file.") :
							 tr("Prints the key fingerprint (SHA-256 of the public key) of the first certificate in a PEM or DER "
								"file, in the format of TLS/PinnedFingerprints."));
		return NoResult;
	}
	if (command == QLatin1String("check"))
	{
		printUsage(module, command, {});
		printDescription(tr("Checks this computer's certificate, the TLS settings, the trust anchors and whether the "
							"own Veyon Server uses this computer's certificate. Without administrator privileges the "
							"host key can't be checked. Exit codes: 0 no errors (warnings possible), 1 errors."));
		return NoResult;
	}
	if (command != QLatin1String("pins"))
	{
		error(tr("Please specify the command to display help for."));
		return NoResult;
	}

	printUsage(commandLineModuleName(), QStringLiteral("pins"),
			   {{QStringLiteral("collect"), {}},
				{QStringLiteral("<%1|%2>...").arg(tr("HOST"), tr("LOCATION")), {}}},
			   {{QStringLiteral("--accept-new"), {}},
				{QStringLiteral("--accept-changed"), {}},
				{QStringLiteral("<%1>=sha256:<%2>").arg(tr("HOST"), tr("FINGERPRINT")), QStringLiteral("--expect")},
				{QStringLiteral("--dry-run"), {}}});
	printUsage(commandLineModuleName(), QStringLiteral("pins"), {{QStringLiteral("list"), {}}}, {{QStringLiteral("--json"), {}}});
	printUsage(commandLineModuleName(), QStringLiteral("pins"), {{tr("HOST"), QStringLiteral("remove")}});
	printDescription(tr("\"pins collect\" connects to the given computers (host names, addresses or locations of the "
						"configured directory) with TLS and shows the key of each computer's certificate and how it "
						"relates to TLS/PinnedFingerprints. Pins are written only with --accept-new (computers without "
						"pin) and/or --accept-changed (computers whose key differs from their pin). --accept-changed "
						"replaces a pin only if the key was reviewed beforehand and given with --expect, e.g. "
						"--expect pc01=sha256:… from an earlier run; --expect also applies to new pins, and nothing is "
						"written if a key differs from its expectation. Collect pins at a "
						"trusted moment, e.g. right after imaging: whoever answers now is trusted afterwards. Computers "
						"sharing a name or a key are reported as conflict and never pinned. \"pins list\" shows the "
						"configured pins, \"pins remove\" removes all pins of a computer (this revokes its key), \"pins remove --invalid\" "
						"removes the entries that can't be parsed. "
						"Computers without TLS (Veyon 4.11, or TLS disabled on them) are listed as \"no TLS\"; Veyon "
						"Master doesn't connect to them unless TLS/ClientMode is \"Disabled\". Computers without host "
						"key answer with a temporary key, which is never pinned. Exit codes: 0 success, 1 error (also if a computer an --accept-* option applies to was "
						"not pinned, e.g. without --expect or because of a conflict), 2 invalid arguments, "
						"3 insufficient privileges, 5 no computer reachable. Computers that can't be reached while "
						"others can don't change the exit code; they are listed as unreachable."));
	printExamples(commandLineModuleName(), QStringLiteral("pins"),
				  {{tr("Show the keys of all computers of a location"), {QStringLiteral("collect"), QStringLiteral("\"Room 1\"")}},
				   {tr("Pin all new computers"), {QStringLiteral("collect"), QStringLiteral("--accept-new"), QStringLiteral("\"Room 1\"")}},
				   {tr("Accept the reviewed new key of a reinstalled computer"),
					{QStringLiteral("collect"), QStringLiteral("--accept-changed"), QStringLiteral("--expect"),
					 QStringLiteral("pc01.school.example=sha256:<%1>").arg(tr("FINGERPRINT")), QStringLiteral("pc01.school.example")}},
				   {tr("Remove the pin of a computer"), {QStringLiteral("remove"), QStringLiteral("pc01.school.example")}}});

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_pins(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("collect"))
	{
		return collectPins(arguments.mid(1));
	}
	if (subCommand == QLatin1String("list"))
	{
		return listPins(arguments.mid(1));
	}
	if (subCommand == QLatin1String("remove"))
	{
		return removePins(arguments.mid(1));
	}

	return InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiPlugin::collectPins(const QStringList& arguments)
{
	bool acceptNew = false;
	bool acceptChanged = false;
	bool dryRun = false;
	// keys the administrator reviewed (e.g. in an earlier run without --accept-*), by pin host
	QMap<QString, QByteArray> expectedKeys;
	QStringList names;
	for (int index = 0; index < arguments.size(); ++index)
	{
		const auto& argument = arguments.at(index);
		if (argument == QLatin1String("--accept-new"))
		{
			acceptNew = true;
		}
		else if (argument == QLatin1String("--accept-changed"))
		{
			acceptChanged = true;
		}
		else if (argument == QLatin1String("--dry-run"))
		{
			dryRun = true;
		}
		else if (argument == QLatin1String("--expect") || argument.startsWith(QLatin1String("--expect=")))
		{
			const auto value = argument == QLatin1String("--expect") ? arguments.value(++index) : argument.mid(9);
			const auto pin = TlsClientPolicy::parsePinEntry(value);
			if (pin.has_value() == false)
			{
				error(tr("Invalid expected key \"%1\": use <host>=sha256:<64 hex digits>.").arg(TlsPinCollector::printable(value)));
				return InvalidArguments;
			}
			if (expectedKeys.contains(pin->host) && expectedKeys.value(pin->host) != pin->spkiSha256)
			{
				error(tr("Different keys expected for %1.").arg(pin->host));
				return InvalidArguments;
			}
			expectedKeys[pin->host] = pin->spkiSha256;
		}
		else if (argument.startsWith(QLatin1String("--")))
		{
			error(tr("Unknown option %1").arg(TlsPinCollector::printable(argument)));
			return InvalidArguments;
		}
		else
		{
			names.append(argument);
		}
	}

	if (names.isEmpty())
	{
		return NotEnoughArguments;
	}

	const auto targets = PinCollectTargets::resolve(m_directoryProvider(), names);
	if (targets.isEmpty())
	{
		error(tr("No computers found."));
		return Failed;
	}

	const auto port = VeyonCore::config().veyonServerPort();
	QList<TlsPinCollector::Entry> entries;
	entries.reserve(targets.size());
	for (const auto& target : targets)
	{
		auto entry = m_probe(target.host, port);
		if (target.addressIsAuthoritative == false)
		{
			// pins of scanned hosts are bound to the name the administrator gave (05-tls.md §5.7)
			TlsPinCollector::bindToCertificateName(entry, target.expectedName, target.directoryName);
		}
		entries.append(entry);
	}

	const auto policy = TlsClientPolicy::fromConfiguration();
	TlsPinCollector::classify(entries, policy.pins);
	printEntries(entries);

	if (std::none_of(entries.cbegin(), entries.cend(), [](const TlsPinCollector::Entry& entry) {
		return entry.state != TlsPinCollector::State::Unreachable;
	}))
	{
		error(tr("No computer could be reached."));
		return Unreachable;
	}

	// a key the administrator did not review is never written (WP7 review: --accept-changed is bound
	// to the reviewed key); one mismatch stops the whole run
	auto result = Successful;
	for (auto it = expectedKeys.constBegin(); it != expectedKeys.constEnd(); ++it)
	{
		auto keyCollected = false;
		auto computerGiven = false;
		for (const auto& entry : std::as_const(entries))
		{
			if (entry.pinHost != it.key() && TlsPeerVerifier::normalizedHost(entry.host) != it.key())
			{
				continue;
			}
			computerGiven = true;
			if (entry.pinHost != it.key() || entry.spkiSha256.isEmpty())
			{
				continue;
			}
			keyCollected = true;
			if (entry.spkiSha256 != it.value())
			{
				error(tr("The key of %1 (%2) is not the expected one.").arg(entry.pinHost, entry.fingerprint()));
				result = Failed;
			}
		}
		if (computerGiven == false)
		{
			error(tr("A key is expected for %1, but the computer is not among the given ones.").arg(it.key()));
			return InvalidArguments;
		}
		if (keyCollected == false)
		{
			error(tr("No key of %1 was collected.").arg(it.key()));
			if (result == Successful)
			{
				result = Unreachable;
			}
		}
	}
	if (result != Successful)
	{
		error(tr("No pins written."));
		return result;
	}

	// computers an --accept-* option was meant for but whose key is not pinned: a script must not take
	// that for success (review A4)
	int skippedCount = 0;
	QList<TlsPinCollector::Entry> acceptedEntries;
	for (const auto& entry : std::as_const(entries))
	{
		const auto meantForNew = acceptNew && entry.state == TlsPinCollector::State::New;
		const auto meantForChanged = acceptChanged && entry.state == TlsPinCollector::State::Differs;
		if (entry.state == TlsPinCollector::State::Conflict || entry.acceptable == false)
		{
			if (meantForNew || meantForChanged ||
				((acceptNew || acceptChanged) && entry.state == TlsPinCollector::State::Conflict))
			{
				++skippedCount;
			}
			continue;
		}
		if (meantForNew)
		{
			acceptedEntries.append(entry);
		}
		else if (meantForChanged)
		{
			if (expectedKeys.contains(entry.pinHost))
			{
				acceptedEntries.append(entry);
			}
			else
			{
				info(tr("Not replacing the pin of %1: review the new key and confirm it with --expect %2.")
						 .arg(entry.pinHost, entry.pinEntry()));
				++skippedCount;
			}
		}
	}

	if (acceptNew == false && acceptChanged == false)
	{
		info(tr("No pins written: confirm with --accept-new and/or --accept-changed."));
		return Successful;
	}

	const auto withSkipped = [skippedCount](RunResult result) {
		if (result == Successful && skippedCount > 0)
		{
			error(tr("%n computer(s) not pinned although requested, see above.", "", skippedCount));
			return Failed;
		}
		return result;
	};

	if (acceptedEntries.isEmpty())
	{
		info(tr("No pins to write."));
		return withSkipped(Successful);
	}

	const auto updatedEntries = TlsPinCollector::updatedPinEntries(VeyonCore::config().tlsPinnedFingerprints(), acceptedEntries);
	for (const auto& entry : std::as_const(acceptedEntries))
	{
		print((dryRun ? tr("would pin %1") : tr("pinning %1")).arg(entry.pinEntry()));
	}
	if (dryRun)
	{
		return withSkipped(Successful);
	}

	VeyonCore::config().setTlsPinnedFingerprints(updatedEntries);

	return withSkipped(writeConfiguration());
}



CommandLinePluginInterface::RunResult PkiPlugin::listPins(const QStringList& arguments)
{
	if (arguments.isEmpty() == false && arguments != QStringList{QStringLiteral("--json")})
	{
		return InvalidArguments;
	}

	const auto entries = VeyonCore::config().tlsPinnedFingerprints();

	if (arguments.isEmpty() == false)
	{
		// {"host", "fingerprint"} per valid entry, {"entry", "valid": false} for the others
		QJsonArray pins;
		for (const auto& entry : entries)
		{
			const auto pin = TlsClientPolicy::parsePinEntry(entry);
			pins.append(pin.has_value() ?
							QJsonObject{{QStringLiteral("host"), pin->host},
										{QStringLiteral("fingerprint"), QString(QStringLiteral("sha256:") + QString::fromLatin1(pin->spkiSha256.toHex()))},
										{QStringLiteral("valid"), true}} :
							QJsonObject{{QStringLiteral("entry"), entry}, {QStringLiteral("valid"), false}});
		}
		print(QString::fromUtf8(QJsonDocument(pins).toJson(QJsonDocument::Indented)).trimmed());
		return NoResult;
	}

	for (const auto& entry : entries)
	{
		print(TlsPinCollector::printable(entry));
	}

	return Successful;
}



CommandLinePluginInterface::RunResult PkiPlugin::removePins(const QStringList& arguments)
{
	if (arguments.isEmpty())
	{
		return NotEnoughArguments;
	}
	if (arguments.size() > 1)
	{
		return InvalidArguments;
	}

	// entries that can't be parsed (the Status tab reports them as ignored) have no host to name
	const auto removeInvalid = arguments.first() == QLatin1String("--invalid");
	const auto host = removeInvalid ? QString{} : TlsPeerVerifier::normalizedHost(arguments.first());
	if (removeInvalid == false && host.isEmpty())
	{
		error(tr("Invalid computer name or address \"%1\".").arg(TlsPinCollector::printable(arguments.first())));
		return InvalidArguments;
	}

	QStringList remainingEntries;
	QStringList removedEntries;
	for (const auto& entry : VeyonCore::config().tlsPinnedFingerprints())
	{
		const auto pin = TlsClientPolicy::parsePinEntry(entry);
		if (removeInvalid ? pin.has_value() == false : (pin.has_value() && pin->host == host))
		{
			removedEntries.append(entry);
		}
		else
		{
			remainingEntries.append(entry);
		}
	}

	if (removedEntries.isEmpty())
	{
		error(removeInvalid ? tr("There are no invalid pin entries.") : tr("There is no pin for %1.").arg(host));
		return Failed;
	}

	for (const auto& entry : std::as_const(removedEntries))
	{
		print(tr("removing %1").arg(TlsPinCollector::printable(entry)));
	}

	VeyonCore::config().setTlsPinnedFingerprints(remainingEntries);

	return writeConfiguration();
}



CommandLinePluginInterface::RunResult PkiPlugin::writeConfiguration()
{
	QString errorString;
	switch (m_configurationWriter(errorString))
	{
	case WriteResult::Written: return Successful;
	case WriteResult::InsufficientPrivileges:
		error(errorString);
		return InsufficientPrivileges;
	case WriteResult::Failed: break;
	}

	error(errorString);
	return Failed;
}



void PkiPlugin::printEntries(const QList<TlsPinCollector::Entry>& entries)
{
	TableRows rows;
	rows.reserve(entries.size());
	for (const auto& entry : entries)
	{
		// host, directory name and messages come from the directory or the network (escape sequences
		// could rewrite the other columns); pin host and fingerprint are normalised
		rows.append({TlsPinCollector::printable(entry.host), TlsPinCollector::printable(entry.directoryName), entry.pinHost,
					 entry.spkiSha256.isEmpty() ? QString{} : entry.fingerprint(), TlsPinCollector::kindName(entry.kind),
					 TlsPinCollector::stateName(entry.state), TlsPinCollector::printable(entry.message)});
	}

	printTable({{tr("Computer"), tr("Directory name"), tr("Pin name"), tr("Key fingerprint"), tr("Certificate"),
				 tr("State"), tr("Details")},
				rows});
}



PkiPlugin::RunResult PkiPlugin::enrollmentResult(const PkiEnrollmentClientState& state)
{
	using Phase = PkiEnrollmentClientState::Phase;
	using Result = PkiEnrollmentClientState::Result;

	if (state.phase == Phase::Enrolled || state.phase == Phase::Pending ||
		(state.phase == Phase::Renewing && state.lastResult == Result::Issued))
	{
		return Successful;
	}

	switch (state.lastResult)
	{
	case Result::Unreachable:
		return Unreachable;
	case Result::Issued:
	case Result::Pending:
		return Successful;
	default:
		break;
	}

	return Failed;
}



PkiEnrollmentClientState PkiPlugin::runEnrollmentStep(VeyonConfiguration& configuration, int lockTimeoutMs)
{
	// on the CA host, the certificate comes from the local authority in this process (06-pki.md §11.1)
	PkiEnrollmentClient::LocalAuthority* localAuthority = nullptr;
	for (auto* object : VeyonCore::pluginManager().pluginObjects())
	{
		if (auto* extension = qobject_cast<ConnectionSecurityExtension*>(object); extension && localAuthority == nullptr)
		{
			localAuthority = extension->localAuthority();
		}
	}

	PkiEnrollmentHttpTransport transport;
	PkiEnrollmentClient::Dependencies dependencies;
	dependencies.transport = &transport;
	dependencies.localAuthority = localAuthority;
	dependencies.stepLockTimeoutMs = lockTimeoutMs;

	PkiEnrollmentClient client(dependencies);
	client.step(configuration, true);
	if (client.wasBusy())
	{
		// the step of the other process (usually veyon-service) took longer than the lock timeout
		auto state = PkiEnrollmentClientState::load(PkiEnrollmentClientState::filePath(configuration)).value_or(PkiEnrollmentClientState{});
		state.phase = PkiEnrollmentClientState::Phase::Failed;
		state.lastResult = PkiEnrollmentClientState::Result::LocalError;
		state.lastError = enrollmentBusyError();
		return state;
	}

	return client.state();
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_enroll(const QStringList& arguments)
{
	if (arguments.isEmpty() == false)
	{
		return InvalidArguments;
	}

	if (SecretStore::isAvailable() == false)
	{
		error(tr("Requesting this computer's certificate requires administrator privileges."));
		return InsufficientPrivileges;
	}

	const auto state = m_enrollmentStep(VeyonCore::config());

	using Phase = PkiEnrollmentClientState::Phase;
	using Result = PkiEnrollmentClientState::Result;

	if (state.phase == Phase::Inactive)
	{
		error(tr("This computer doesn't request a certificate: no enrollment address (TLS/Enrollment/Url) is "
				 "configured or TLS is disabled for incoming connections (TLS/ServerMode)."));
		return Failed;
	}

	print(tr("State: %1").arg(PkiEnrollmentClientState::phaseName(state.phase)));
	if (state.lastResult != Result::None)
	{
		print(tr("Result: %1").arg(PkiEnrollmentClientState::resultName(state.lastResult)));
	}

	if (state.foreignCertificate && state.phase != Phase::Enrolled)
	{
		warning(tr("The installed certificate belongs to another computer (cloned or renamed). This computer "
				   "requests a new one with a new key."));
	}

	const auto result = enrollmentResult(state);
	if (state.phase == Phase::Pending)
	{
		print(tr("The request %1… waits for approval on the certificate authority.").arg(state.pendingReference));
	}
	else if (result == Successful)
	{
		print(tr("This computer's certificate is installed."));
	}
	else if (state.lastError.isEmpty() == false)
	{
		error(TlsPinCollector::printable(state.lastError));
	}
	else if (result == Unreachable)
	{
		error(tr("The enrollment server %1 is not reachable.").arg(TlsPinCollector::printable(VeyonCore::config().tlsEnrollmentUrl())));
	}

	return result;
}



std::optional<QList<Veyon::Crypto::Certificate>> PkiPlugin::readCertificates(const QString& fileName)
{
	QFile file(fileName);
	if (file.open(QFile::ReadOnly) == false)
	{
		error(tr("Could not read %1: %2").arg(fileName, file.errorString()));
		return std::nullopt;
	}

	const auto data = file.read(Veyon::Crypto::Certificate::MaximumPemSize + 1);
	if (data.size() > Veyon::Crypto::Certificate::MaximumPemSize)
	{
		error(tr("%1 is too large.").arg(fileName));
		return std::nullopt;
	}

	if (data.contains("-----BEGIN"))
	{
		const auto chain = Veyon::Crypto::Certificate::chainFromPem(data);
		if (chain.has_value() && chain->isEmpty() == false)
		{
			return chain;
		}
	}
	else if (const auto certificate = Veyon::Crypto::Certificate::fromDer(data); certificate.has_value())
	{
		return QList<Veyon::Crypto::Certificate>{*certificate};
	}

	error(tr("%1 contains no valid certificate (PEM or DER).").arg(fileName));
	return std::nullopt;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_show(const QStringList& arguments)
{
	if (arguments.size() != 1)
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	const auto certificates = readCertificates(arguments.constFirst());
	if (certificates.has_value() == false)
	{
		return Failed;
	}

	using Certificate = Veyon::Crypto::Certificate;

	for (int index = 0; index < certificates->size(); ++index)
	{
		const auto& certificate = certificates->at(index);
		if (index > 0)
		{
			print({});
		}

		QStringList names;
		names.append(certificate.dnsNames());
		for (const auto& address : certificate.ipAddresses())
		{
			names.append(address.toString());
		}

		QStringList usages;
		if (certificate.hasExtendedKeyUsage(Certificate::ExtendedKeyUsage::ServerAuth))
		{
			usages.append(QStringLiteral("serverAuth"));
		}
		if (certificate.hasExtendedKeyUsage(Certificate::ExtendedKeyUsage::ClientAuth))
		{
			usages.append(QStringLiteral("clientAuth"));
		}

		QStringList kind;
		if (certificate.isCa())
		{
			kind.append(tr("certificate authority"));
		}
		if (certificate.isSelfSigned())
		{
			kind.append(tr("self-signed"));
		}

		// subjects and names are untrusted input
		print(tr("Certificate %1 of %2").arg(index + 1).arg(certificates->size()));
		print(QStringLiteral("  %1 %2").arg(tr("Subject:"), TlsPinCollector::printable(certificate.subject())));
		print(QStringLiteral("  %1 %2").arg(tr("Issuer:"), TlsPinCollector::printable(certificate.issuer())));
		print(QStringLiteral("  %1 %2").arg(tr("Serial:"), certificate.serialNumberHex()));
		print(QStringLiteral("  %1 %2 – %3")
				  .arg(tr("Valid:"), certificate.notBefore().toString(Qt::ISODate), certificate.notAfter().toString(Qt::ISODate)));
		print(QStringLiteral("  %1 %2").arg(tr("Names:"), names.isEmpty() ? QStringLiteral("-") : TlsPinCollector::printable(names.join(QStringLiteral(", ")))));
		print(QStringLiteral("  %1 %2").arg(tr("Extended key usage:"),
											certificate.hasExtendedKeyUsageExtension() ? usages.join(QStringLiteral(", ")) : QStringLiteral("-")));
		print(QStringLiteral("  %1 %2").arg(tr("Key fingerprint:"), certificate.spkiFingerprint()));
		if (kind.isEmpty() == false)
		{
			print(QStringLiteral("  %1 %2").arg(tr("Kind:"), kind.join(QStringLiteral(", "))));
		}
	}

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_fingerprint(const QStringList& arguments)
{
	if (arguments.size() != 1)
	{
		return arguments.isEmpty() ? NotEnoughArguments : InvalidArguments;
	}

	const auto certificates = readCertificates(arguments.constFirst());
	if (certificates.has_value() == false)
	{
		return Failed;
	}

	// the pin format of TLS/PinnedFingerprints (05-tls.md §5.5)
	print(certificates->constFirst().spkiFingerprint());

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_check(const QStringList& arguments)
{
	if (arguments.isEmpty() == false)
	{
		return InvalidArguments;
	}

	using Level = ConnectionSecurityStatus::Level;

	const auto& configuration = VeyonCore::config();
	auto rows = ConnectionSecurityStatus::check(configuration, TlsHostCredentials::status(configuration), m_localServerProbe);

	const auto enrollment = ConnectionSecurityStatus::enrollment(
		configuration, PkiEnrollmentClientState::load(PkiEnrollmentClientState::filePath(configuration)));
	if (enrollment.visible)
	{
		rows.append({tr("Enrollment: %1").arg(enrollment.state.text), enrollment.state.level});
	}

	auto hasError = false;
	for (const auto& row : std::as_const(rows))
	{
		switch (row.level)
		{
		case Level::Normal:
			print(row.text);
			break;
		case Level::Warning:
			warning(row.text);
			break;
		case Level::Error:
			error(row.text);
			hasError = true;
			break;
		}
	}

	return hasError ? Failed : NoResult;
}
