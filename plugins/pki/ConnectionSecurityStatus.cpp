// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>

#include "ConnectionSecurityStatus.h"
#include "VeyonConfiguration.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsConfiguration.h"



// the short format of many locales has a two-digit year, which is ambiguous for validity dates
static QString shortDateWithFullYear(const QDate& date)
{
	auto format = QLocale().dateFormat(QLocale::ShortFormat);
	if (format.contains(QLatin1String("yyyy")) == false)
	{
		format.replace(QLatin1String("yy"), QLatin1String("yyyy"));
	}
	return QLocale().toString(date, format);
}



static QString shortDateTimeWithFullYear(const QDateTime& dateTime)
{
	auto format = QLocale().dateTimeFormat(QLocale::ShortFormat);
	if (format.contains(QLatin1String("yyyy")) == false)
	{
		format.replace(QLatin1String("yy"), QLatin1String("yyyy"));
	}
	return QLocale().toString(dateTime, format);
}



ConnectionSecurityStatus::HostCertificate ConnectionSecurityStatus::hostCertificate(
	const VeyonConfiguration& configuration, const TlsHostCredentials::CredentialStatus& status, const QDateTime& now)
{
	using Error = TlsHostCredentials::Error;
	using Kind = TlsHostCredentials::CertificateKind;

	HostCertificate result;

	const QFileInfo certificateFile(status.certificateFilePath);
	// TLS/HostCertificateFile set to something else than the default location
	const auto isCustomPath = configuration.tlsHostCertificateFile().trimmed().isEmpty() == false &&
		QFileInfo(certificateFile.absoluteFilePath()) != QFileInfo(TlsHostCredentials::defaultCertificateFilePath());
	const auto tlsDisabled = TlsConfiguration::serverMode(configuration) == VeyonCore::TlsServerMode::Disabled;
	const auto hasCaCertificate = configuration.tlsCaCertificate().trimmed().isEmpty() == false;

	if (isCustomPath)
	{
		result.details.append(tr("File: %1").arg(QDir::toNativeSeparators(certificateFile.absoluteFilePath())));
	}

	const auto daysLeft = now.daysTo(status.notAfter);
	switch (status.error)
	{
	case Error::None:
		if (hasCaCertificate && isIssuedByConfiguredCa(configuration, status.certificateFilePath) == false)
		{
			result.state = {tr("not signed by a trusted CA"), Level::Error};
		}
		// the status is cached until the file changes, a page left open may pass the end of validity
		else if (status.notAfter.isValid() && now >= status.notAfter)
		{
			result.state = {tr("expired"), Level::Error};
		}
		else if (daysLeft <= 0)
		{
			result.state = {tr("expires today"), Level::Warning};
		}
		else if (daysLeft < TlsHostCredentials::ExpiryWarningDays)
		{
			result.state = {tr("expires in %n day(s)", "", int(daysLeft)), Level::Warning};
		}
		else
		{
			result.state = {tr("valid until %1").arg(shortDateWithFullYear(status.notAfter.toLocalTime().date()))};
		}
		break;
	case Error::MissingCertificate:
		result.state = {isCustomPath ? tr("not configured (file not found)") : tr("not configured"),
						tlsDisabled ? Level::Normal : Level::Warning};
		break;
	case Error::MissingKey:
	case Error::InvalidKey:
	case Error::UnsupportedKeyAlgorithm:
		result.state = {tr("host key missing or invalid"), Level::Error};
		break;
	case Error::InvalidCertificate: result.state = {tr("invalid"), Level::Error}; break;
	case Error::KeyMismatch: result.state = {tr("does not match key"), Level::Error}; break;
	case Error::NotYetValid: result.state = {tr("not yet valid"), Level::Error}; break;
	case Error::Expired: result.state = {tr("expired"), Level::Error}; break;
	}

	if (status.spkiFingerprint.isEmpty() == false)
	{
		result.details.append(tr("Key fingerprint: %1").arg(status.spkiFingerprint));
	}
	if (status.keyChecked == false && status.error != Error::MissingCertificate)
	{
		result.details.append(tr("The host key can only be checked with administrator privileges."));
	}

	switch (status.kind)
	{
	case Kind::SelfSigned: result.kind = {tr("self-signed (created automatically)")}; break;
	case Kind::CaIssued:
		result.kind = {status.isLeafSelfSigned ? tr("self-signed, followed by further or damaged content in the file") :
												 tr("issued by %1").arg(status.issuer)};
		break;
	case Kind::Unknown: result.kind = {tr("none")}; break;
	}

	if (status.kind == Kind::SelfSigned)
	{
		result.hint = tr("Connections are encrypted but other computers cannot verify this computer until its key is "
						 "pinned or a certificate authority is set up.");
	}
	else if (status.error == Error::MissingCertificate && tlsDisabled == false && hasCaCertificate == false && isCustomPath)
	{
		result.hint = tr("The configured certificate file does not exist. The Veyon Service creates a self-signed "
						 "certificate there only if the directory and all of its parent directories belong to the "
						 "system administrator and cannot be modified by other users. Clear the certificate file "
						 "setting to use the default location %1.")
						  .arg(QDir::toNativeSeparators(TlsHostCredentials::defaultCertificateFilePath()));
	}
	else if (status.error == Error::MissingCertificate && tlsDisabled == false && hasCaCertificate == false)
	{
		result.hint = tr("The Veyon Service creates a self-signed certificate when it starts.");
	}
	else if (status.error == Error::MissingCertificate && tlsDisabled == false)
	{
		result.hint = tr("With a certificate authority configured, this computer needs a certificate issued by it. "
						 "Until then it accepts unencrypted connections only (or none if TLS is required).");
	}
	else if (status.kind == Kind::CaIssued && status.isLeafSelfSigned &&
			 TlsHostCredentials::isUsable(status.error) == false && status.keyChecked)
	{
		result.hint = tr("The Veyon Service does not replace a certificate file with unexpected content. Remove the "
						 "file to let the service create a new certificate.");
	}
	else if (status.kind == Kind::CaIssued && TlsHostCredentials::isUsable(status.error) == false && status.keyChecked)
	{
		result.hint = tr("The Veyon Service never replaces a certificate issued by a certificate authority. Enroll "
						 "this computer again or remove the certificate file to let the service create a "
						 "self-signed certificate.");
	}

	return result;
}



ConnectionSecurityStatus::Row ConnectionSecurityStatus::serverMode(const VeyonConfiguration& configuration)
{
	const auto& property = configuration.tlsServerModeProperty();
	const auto isValid = TlsConfiguration::enumValue<VeyonCore::TlsServerMode>(property.variantValue()).has_value();

	Row row;
	switch (TlsConfiguration::serverMode(configuration))
	{
	case VeyonCore::TlsServerMode::Disabled:
		row = {tr("Disabled – this computer accepts unencrypted connections only"), Level::Warning};
		break;
	case VeyonCore::TlsServerMode::Optional:
		row = {tr("Optional – this computer accepts TLS and unencrypted connections (e.g. from Veyon 4.11)")};
		break;
	case VeyonCore::TlsServerMode::Required:
		row = {tr("Required – this computer accepts TLS connections only")};
		break;
	}

	if (isValid == false)
	{
		row = {tr("invalid value, handled as \"Required\""), Level::Error};
	}

	return row;
}



ConnectionSecurityStatus::Row ConnectionSecurityStatus::clientMode(const VeyonConfiguration& configuration)
{
	const auto& property = configuration.tlsClientModeProperty();
	const auto isValid = TlsConfiguration::enumValue<VeyonCore::TlsClientMode>(property.variantValue()).has_value();
	const auto trustAnchorConfigured = hasTrustAnchor(configuration);

	Row row;
	switch (TlsConfiguration::clientMode(configuration))
	{
	case VeyonCore::TlsClientMode::Disabled:
		row = {tr("Disabled – Veyon Master connects without encryption"), Level::Warning};
		break;
	case VeyonCore::TlsClientMode::Prefer:
		row = {tr("TLS – Veyon Master connects with encryption only; identity is verified where possible")};
		break;
	case VeyonCore::TlsClientMode::Required:
		row = trustAnchorConfigured ?
			Row{tr("Required – Veyon Master connects only to computers with verified identity")} :
			Row{tr("Required, but no trust anchor is configured – Veyon Master cannot connect to other "
				   "computers"),
				Level::Error};
		break;
	}

	if (isValid == false)
	{
		row = {tr("invalid value, handled as \"Required\""), Level::Error};
	}

	return row;
}



ConnectionSecurityStatus::Row ConnectionSecurityStatus::trustAnchors(const VeyonConfiguration& configuration,
																	 const QDateTime& now)
{
	const auto pem = configuration.tlsCaCertificate().trimmed();
	if (pem.isEmpty())
	{
		const auto modesDisabled = TlsConfiguration::serverMode(configuration) == VeyonCore::TlsServerMode::Disabled &&
			TlsConfiguration::clientMode(configuration) == VeyonCore::TlsClientMode::Disabled;
		return {tr("none"), modesDisabled ? Level::Normal : Level::Warning};
	}

	const auto certificates = TlsClientPolicy::parseCaCertificates(pem.toUtf8());
	if (certificates.has_value() == false)
	{
		return {tr("invalid CA certificate configuration – the identity of other computers cannot be verified"), Level::Error};
	}

	QStringList lines{tr("%n CA certificate(s)", "", int(certificates->size()))};
	auto level = Level::Normal;
	for (const auto& certificate : std::as_const(*certificates))
	{
		const auto name = certificate.subjectCommonName().isEmpty() ? certificate.subject() : certificate.subjectCommonName();
		auto line = QStringLiteral("%1 (%2)").arg(name, fingerprintPrefix(certificate.spkiFingerprint()));
		// certificates it issued don't verify outside its validity (all connections fail then)
		if (certificate.notAfter().isValid() && now >= certificate.notAfter())
		{
			line += QLatin1String(" – ") + tr("expired");
			level = Level::Error;
		}
		else if (certificate.notBefore().isValid() && now < certificate.notBefore())
		{
			line += QLatin1String(" – ") + tr("not yet valid");
			level = Level::Error;
		}
		lines.append(line);
	}

	return {lines.join(QLatin1Char('\n')), level};
}



ConnectionSecurityStatus::Row ConnectionSecurityStatus::pins(const VeyonConfiguration& configuration)
{
	int validEntries = 0;
	int ignoredEntries = 0;
	for (const auto& entry : configuration.tlsPinnedFingerprints())
	{
		if (TlsClientPolicy::parsePinEntry(entry).has_value())
		{
			++validEntries;
		}
		else
		{
			++ignoredEntries;
		}
	}

	if (validEntries == 0 && ignoredEntries == 0)
	{
		return {tr("none")};
	}

	auto text = tr("%n pinned key(s)", "", validEntries);
	if (ignoredEntries > 0)
	{
		text += QLatin1Char('\n') + tr("%n entry/entries ignored (no computer or invalid fingerprint)", "", ignoredEntries);
		return {text, Level::Warning};
	}

	return {text};
}



bool ConnectionSecurityStatus::hasTrustAnchor(const VeyonConfiguration& configuration)
{
	return TlsConfiguration::hasTrustAnchor(configuration);
}



bool ConnectionSecurityStatus::isIssuedByConfiguredCa(const VeyonConfiguration& configuration, const QString& certificateFilePath)
{
	const auto caCertificates = TlsClientPolicy::parseCaCertificates(configuration.tlsCaCertificate().toUtf8());
	QFile file(certificateFilePath);
	if (caCertificates.has_value() == false || file.open(QFile::ReadOnly) == false)
	{
		return false;
	}

	const auto chain = Veyon::Crypto::Certificate::chainFromPem(file.read(Veyon::Crypto::Certificate::MaximumPemSize));
	if (chain.has_value() == false)
	{
		return false;
	}

	for (int index = 0; index < chain->size(); ++index)
	{
		const auto& certificate = chain->at(index);
		for (const auto& caCertificate : std::as_const(*caCertificates))
		{
			if (certificate.isSignedBy(caCertificate.publicKey()))
			{
				return true;
			}
		}
		if (index + 1 >= chain->size() || certificate.isSignedBy(chain->at(index + 1).publicKey()) == false)
		{
			break;
		}
	}

	return false;
}



ConnectionSecurityStatus::Enrollment ConnectionSecurityStatus::enrollment(
	const VeyonConfiguration& configuration, const std::optional<PkiEnrollmentClientState>& state, const QDateTime& now)
{
	using State = PkiEnrollmentClientState;

	Enrollment enrollment;
	const auto configured = configuration.tlsEnrollmentUrl().isEmpty() == false;
	const auto active = state.has_value() && state->phase != State::Phase::Inactive;
	enrollment.visible = configured || active;
	if (enrollment.visible == false)
	{
		return enrollment;
	}

	if (state.has_value() == false)
	{
		enrollment.state = {tr("state of the enrollment unknown (can't read %1)").arg(State::fileName()),
							Level::Warning};
		return enrollment;
	}

	const auto nextAttempt = [&]() {
		if (state->nextAttempt <= 0)
		{
			return QString{};
		}
		const auto time = QDateTime::fromSecsSinceEpoch(state->nextAttempt).toLocalTime();
		return tr("next attempt at %1").arg(QLocale().toString(time.time(), QLocale::ShortFormat));
	};
	const auto withNextAttempt = [&](const QString& text) {
		const auto next = nextAttempt();
		return next.isEmpty() ? text : tr("%1 – %2").arg(text, next);
	};
	const auto lastError = state->lastError.isEmpty() ? State::resultName(state->lastResult) : state->lastError;

	switch (state->phase)
	{
	case State::Phase::Inactive:
		// configured, but the service hasn't picked it up yet (it checks at least once a minute and
		// after applying the configuration)
		enrollment.state = {tr("waiting for the Veyon Service to request a certificate from %1 (applies the configuration within a minute)")
								.arg(configuration.tlsEnrollmentUrl())};
		enrollment.busy = true;
		break;
	case State::Phase::Enrolling:
	case State::Phase::Renewing:
	{
		const auto action = state->phase == State::Phase::Renewing ? tr("renewing the certificate") : tr("requesting a certificate");
		if (state->lastResult == State::Result::None || state->lastResult == State::Result::Issued)
		{
			enrollment.state = {tr("%1…").arg(action)};
			enrollment.busy = true;
		}
		else
		{
			enrollment.state = {withNextAttempt(tr("%1 failed: %2").arg(action, lastError)), Level::Warning};
			enrollment.busy = state->nextAttempt > 0 && state->nextAttempt - now.toSecsSinceEpoch() <= 60;
		}
		break;
	}
	case State::Phase::Pending:
		enrollment.state = {withNextAttempt(tr("waiting for the administrator to approve request %1 on the CA computer")
												.arg(state->pendingReference))};
		enrollment.busy = true;
		break;
	case State::Phase::Enrolled:
		if (state->lastResult == State::Result::ClockSkew)
		{
			enrollment.state = {lastError, Level::Warning};
		}
		else
		{
			// the installation, also from the local CA of the CA host; the last answer of the
			// enrollment server only for a state of an earlier version
			const auto receivedAt = state->installedAt > 0 ? state->installedAt : state->lastContact;
			enrollment.state = {receivedAt > 0 ? tr("certificate received on %1")
													 .arg(shortDateTimeWithFullYear(QDateTime::fromSecsSinceEpoch(receivedAt).toLocalTime())) :
												 tr("certificate installed")};
		}
		break;
	case State::Phase::Failed:
		enrollment.state = {withNextAttempt(tr("failed: %1").arg(lastError)), Level::Error};
		break;
	}

	// a cloned or renamed computer keeps presenting the certificate of the other computer until an
	// enrollment succeeds (e.g. once an enrollment window is open)
	if (state->foreignCertificate && state->phase != State::Phase::Enrolled && state->phase != State::Phase::Inactive)
	{
		enrollment.state = {tr("the installed certificate belongs to another computer (cloned or renamed), a new one is "
							   "needed: %1")
								.arg(enrollment.state.text),
							enrollment.state.level == Level::Error ? Level::Error : Level::Warning};
	}

	return enrollment;
}



QList<ConnectionSecurityStatus::Row> ConnectionSecurityStatus::check(const VeyonConfiguration& configuration,
																	 const TlsHostCredentials::CredentialStatus& status,
																	 const LocalServerProbe& probeLocalServer)
{
	QList<Row> results;
	const auto addRow = [&results](const QString& title, const Row& row) {
		results.append({QStringLiteral("%1 %2").arg(title, row.text), row.level});
	};

	addRow(tr("Host certificate:"), hostCertificate(configuration, status).state);
	if (status.keyChecked == false && status.error != TlsHostCredentials::Error::MissingCertificate)
	{
		results.append({tr("The host key could not be checked (requires administrator privileges)."), Level::Warning});
	}
	addRow(tr("Incoming connections:"), serverMode(configuration));
	addRow(tr("Outgoing connections:"), clientMode(configuration));
	addRow(tr("Trust anchors:"), trustAnchors(configuration));
	addRow(tr("Pinned server keys:"), pins(configuration));

	// the same condition as the warning of the Settings tab, and only where Logon passwords are sent at all
	const auto credentialPolicy = TlsConfiguration::credentialPolicy(configuration);
	if (configuration.authenticationMethod() == VeyonCore::AuthenticationMethod::LogonAuthentication &&
		(credentialPolicy == VeyonCore::TlsCredentialPolicy::Always ||
		 (credentialPolicy == VeyonCore::TlsCredentialPolicy::Auto &&
		  hasTrustAnchor(configuration) == false)))
	{
		results.append({tr("Logon passwords are sent to computers without verified identity."), Level::Warning});
	}

	// the own Veyon Server presents this computer's certificate (05-tls.md §4.6a)
	if (TlsConfiguration::serverMode(configuration) != VeyonCore::TlsServerMode::Disabled)
	{
		const auto entry = probeLocalServer(configuration.veyonServerPort());

		const auto ownKey = TlsHostCredentials::leafSpkiSha256(TlsHostCredentials::certificateFilePath(configuration));
		switch (entry.state)
		{
		case TlsPinCollector::State::Unreachable:
			results.append({tr("The Veyon Server of this computer is not reachable. Please check "
							   "whether the Veyon Service is running."),
							Level::Warning});
			break;
		case TlsPinCollector::State::NoTls:
			results.append({tr("The Veyon Server of this computer does not use TLS (TLS disabled, "
							   "or Veyon older than 4.12)."),
							Level::Warning});
			break;
		case TlsPinCollector::State::Unusable:
			if (entry.kind == TlsPinCollector::CertificateKind::Ephemeral)
			{
				results.append({tr("The Veyon Server of this computer uses a temporary key (no usable "
								   "host certificate, or the host key is withheld from it – see the log "
								   "file). Masters can't verify this computer."),
								Level::Warning});
				break;
			}
			[[fallthrough]];
		default:
			if (ownKey.has_value() && entry.spkiSha256 == *ownKey)
			{
				results.append({tr("The Veyon Server of this computer uses this computer's certificate."), Level::Normal});
			}
			else
			{
				results.append({tr("The Veyon Server of this computer presents a different key than this "
								   "computer's certificate. Please restart the Veyon Service."),
								Level::Error});
			}
			break;
		}
	}

	return results;
}



QString ConnectionSecurityStatus::fingerprintPrefix(const QString& fingerprint)
{
	const auto prefix = QStringLiteral("sha256:");
	if (fingerprint.startsWith(prefix) == false)
	{
		return fingerprint;
	}

	return fingerprint.left(prefix.size() + FingerprintPrefixLength) + QStringLiteral("…");
}
