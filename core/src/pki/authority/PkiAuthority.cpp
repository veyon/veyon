// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "CryptoError.h"
#include "PkiAuthority.h"
#include "SecretStore.h"
#include "TlsDefaultHostCertificate.h"

using Veyon::Crypto::CertificateAuthority;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::SecureBuffer;

static constexpr qint64 SecondsPerDay = 24 * 60 * 60;



static SecureBuffer toSecureBuffer(QByteArray data)
{
	auto buffer = SecureBuffer::fromByteArray(data);
	data.fill(0);
	return buffer;
}



static QStringList ipAddressStrings(const QList<QHostAddress>& addresses)
{
	QStringList strings;
	for (const auto& address : addresses)
	{
		strings.append(PkiIssueLog::normalizedIpAddress(address.toString()));
	}
	return strings;
}



static bool isDisplaySafe(const QString& text, int maximumLength)
{
	if (text.isEmpty() || text.size() > maximumLength)
	{
		return false;
	}

	for (const auto character : text)
	{
		const auto category = character.category();
		if (category == QChar::Other_Control || category == QChar::Other_Format ||
			category == QChar::Other_Surrogate || category == QChar::Other_NotAssigned ||
			category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
		{
			return false;
		}
	}

	return true;
}



PkiAuthority::PkiAuthority(Clock clock) :
	m_clock(std::move(clock))
{
}



std::optional<bool> PkiAuthority::isCaHost()
{
	return SecretStore::exists(QLatin1String(CaKeySecret));
}



std::optional<PkiAuthority::Certificate> PkiAuthority::createCa(const CaParameters& parameters)
{
	const auto name = parameters.name.trimmed();
	const auto organization = parameters.organization.trimmed();
	if (isDisplaySafe(name, MaximumCaNameLength) == false ||
		(organization.isEmpty() == false && isDisplaySafe(organization, MaximumOrganizationLength) == false))
	{
		return fail(QStringLiteral("invalid CA name or organization"));
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	const auto caKeyExists = SecretStore::exists(QLatin1String(CaKeySecret));
	if (caKeyExists.has_value() == false)
	{
		return fail(QStringLiteral("the secret storage is not available"));
	}
	if (*caKeyExists)
	{
		return fail(QStringLiteral("a CA exists already"));
	}

	auto caKey = PrivateKey::generate(KeyAlgorithm::EcP256);
	auto tokenSigningKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
	if (caKey.has_value() == false || tokenSigningKey.has_value() == false)
	{
		return fail(QStringLiteral("key generation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	CertificateAuthority::CaParameters caParameters;
	caParameters.commonName = QStringLiteral("Veyon CA ") + name;
	caParameters.organization = organization;
	caParameters.validityDays = parameters.validityDays;
	caParameters.currentTime = now();

	const auto caCertificate = CertificateAuthority::createCaCertificate(*caKey, caParameters);
	const auto caKeyDer = caKey->toPkcs8Der();
	const auto tokenSigningKeyDer = tokenSigningKey->toPkcs8Der();
	if (caCertificate.has_value() == false || caKeyDer.has_value() == false || tokenSigningKeyDer.has_value() == false)
	{
		return fail(QStringLiteral("CA creation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	// pki/caKey last: its presence makes this host the CA host, so an interrupted creation leaves
	// no half-created CA (the other secrets are overwritten by the next attempt)
	if (SecretStore::write(QLatin1String(TokenSigningKeySecret), *tokenSigningKeyDer) == false ||
		SecretStore::write(QLatin1String(CaCertificateSecret), toSecureBuffer(caCertificate->toPem())) == false ||
		SecretStore::write(QLatin1String(CaKeySecret), *caKeyDer) == false)
	{
		return fail(QStringLiteral("can't store the CA"));
	}

	vInfo() << "pki: created CA" << caCertificate->subject() << caCertificate->spkiFingerprint();

	return caCertificate;
}



std::optional<PkiAuthority::Certificate> PkiAuthority::caCertificate()
{
	auto ca = loadCa();
	if (ca.has_value() == false)
	{
		return std::nullopt;
	}

	return ca->certificate;
}



std::optional<PkiAuthority::IssueResult> PkiAuthority::issue(const IssueRequest& request)
{
	// names, normalised and without duplicates
	QStringList dnsNames;
	for (const auto& name : request.dnsNames)
	{
		const auto normalized = PkiIssueLog::normalizedDnsName(name);
		if (normalized.isEmpty())
		{
			return fail(QStringLiteral("invalid DNS name"));
		}
		if (dnsNames.contains(normalized) == false)
		{
			dnsNames.append(normalized);
		}
	}
	QList<QHostAddress> ipAddresses;
	for (const auto& address : request.ipAddresses)
	{
		if (PkiIssueLog::normalizedIpAddress(address.toString()).isEmpty())
		{
			return fail(QStringLiteral("invalid IP address"));
		}
		if (ipAddresses.contains(address) == false)
		{
			ipAddresses.append(address);
		}
	}
	const auto ipAddressNames = ipAddressStrings(ipAddresses);
	const auto nameCount = dnsNames.size() + ipAddresses.size();
	if (nameCount < 1 || nameCount > PkiIssueLog::MaximumNamesPerEntry)
	{
		return fail(QStringLiteral("invalid number of names"));
	}

	auto commonName = request.commonName;
	if (commonName.isEmpty())
	{
		commonName = dnsNames.isEmpty() ? ipAddressNames.constFirst() : dnsNames.constFirst();
	}
	if (isDisplaySafe(commonName, CertificateRequest::MaximumCommonNameSize) == false)
	{
		return fail(QStringLiteral("invalid common name"));
	}

	if (isDisplaySafe(request.approver, PkiIssueLog::MaximumApproverLength) == false)
	{
		return fail(QStringLiteral("invalid approver"));
	}

	if (request.validityDays < MinimumValidityDays || request.validityDays > MaximumValidityDays)
	{
		return fail(QStringLiteral("invalid validity"));
	}

	const auto sourceAddress = request.sourceAddress.isNull() ? QString{} : PkiIssueLog::normalizedIpAddress(request.sourceAddress.toString());
	if (request.sourceAddress.isNull() == false && sourceAddress.isEmpty())
	{
		return fail(QStringLiteral("invalid source address"));
	}

	const auto renewedSerial = PkiIssueLog::normalizedSerial(request.renewedSerial);
	if (request.kind == IssueKind::Renew && renewedSerial.isEmpty())
	{
		return fail(QStringLiteral("invalid renewed serial"));
	}

	const auto subjectKey = request.request.publicKey();
	if (subjectKey.isNull())
	{
		return fail(QStringLiteral("invalid certificate request"));
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	auto ca = loadCa();
	auto log = loadIssueLog();
	if (ca.has_value() == false || log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto currentTime = now();
	const auto currentSeconds = currentTime.toSecsSinceEpoch();

	if (ca->certificate.isValidAt(currentTime) == false)
	{
		return fail(QStringLiteral("the CA certificate is not valid now"));
	}

	if (subjectKey == ca->key.publicKey())
	{
		return fail(QStringLiteral("refusing to issue a certificate for the CA key"));
	}

	const auto subjectSpki = QString::fromLatin1(subjectKey.spkiSha256().toHex());

	// at most one valid "issued" certificate per name: everything else goes through Replace/Renew
	PkiIssueLogEntry* renewedEntry = nullptr;
	if (request.kind == IssueKind::Renew)
	{
		renewedEntry = log->entry(renewedSerial);
		if (renewedEntry == nullptr || renewedEntry->state != PkiIssueLogEntry::State::Issued ||
			log->latestEntryForNames(renewedEntry->dnsNames, renewedEntry->ipAddresses) != renewedEntry)
		{
			return fail(QStringLiteral("serial %1 is not the current certificate of its names").arg(renewedSerial));
		}
		// DNS names are copied from the renewed certificate (06-pki.md §9 step 5)
		auto sortedNames = dnsNames;
		auto sortedRenewedNames = renewedEntry->dnsNames;
		sortedNames.sort();
		sortedRenewedNames.sort();
		if (sortedNames != sortedRenewedNames || renewedEntry->sharesNameWith(dnsNames, ipAddressNames) == false)
		{
			return fail(QStringLiteral("the names differ from the renewed certificate"));
		}
		if (renewedEntry->spki == subjectSpki)
		{
			return fail(QStringLiteral("the renewal doesn't change the key"));
		}
	}

	if (request.kind == IssueKind::New || request.kind == IssueKind::Renew)
	{
		const auto entries = log->entriesForNames(dnsNames, ipAddressNames);
		for (const auto* entry : entries)
		{
			if (entry != renewedEntry && entry->state == PkiIssueLogEntry::State::Issued && entry->notAfter > currentSeconds)
			{
				return fail(QStringLiteral("a valid certificate (serial %1) exists for these names").arg(entry->serial));
			}
		}
	}

	// never beyond the CA certificate
	const auto remainingCaDays = int(qMin<qint64>((currentTime.secsTo(ca->certificate.notAfter())) / SecondsPerDay, MaximumValidityDays));
	auto validityDays = request.validityDays;
	if (validityDays > remainingCaDays)
	{
		vWarning() << "pki: validity limited to" << remainingCaDays << "days by the CA certificate";
		validityDays = remainingCaDays;
	}
	if (validityDays < 1)
	{
		return fail(QStringLiteral("the CA certificate expires too soon"));
	}

	CertificateAuthority::IssuanceProfile profile;
	profile.commonName = commonName;
	profile.dnsNames = dnsNames;
	profile.ipAddresses = ipAddresses;
	profile.validityDays = validityDays;
	profile.currentTime = currentTime;

	std::optional<Certificate> certificate;
	QString serial;
	for (int attempt = 0; attempt < MaximumSerialAttempts && certificate.has_value() == false; ++attempt)
	{
#if defined(VEYON_WITH_TESTS)
		auto candidate = m_certificateIssuer ? m_certificateIssuer(ca->certificate, ca->key, request.request, profile) : CertificateAuthority::issue(ca->certificate, ca->key, request.request, profile);
#else
		auto candidate = CertificateAuthority::issue(ca->certificate, ca->key, request.request, profile);
#endif
		if (candidate.has_value() == false)
		{
			return fail(QStringLiteral("issuing failed: %1").arg(Veyon::Crypto::lastError()));
		}

		serial = PkiIssueLog::normalizedSerial(candidate->serialNumberHex());
		if (serial.isEmpty() == false && log->entry(serial) == nullptr)
		{
			certificate = std::move(candidate);
		}
		else
		{
			vWarning() << "pki: serial number collision, issuing again";
		}
	}

	if (certificate.has_value() == false)
	{
		return fail(QStringLiteral("no unique serial number"));
	}

	IssueResult result;

	// state changes of earlier entries
	if (request.kind == IssueKind::Replace || request.kind == IssueKind::Local)
	{
		const auto entries = log->entriesForNames(dnsNames, ipAddressNames);
		for (auto* entry : entries)
		{
			if (request.kind == IssueKind::Replace && entry->state != PkiIssueLogEntry::State::Revoked)
			{
				entry->state = PkiIssueLogEntry::State::Revoked;
				entry->stateChangedAt = currentSeconds;
				result.revokedSerials.append(entry->serial);
			}
			else if (request.kind == IssueKind::Local && entry->state == PkiIssueLogEntry::State::Issued)
			{
				entry->state = PkiIssueLogEntry::State::Superseded;
				entry->stateChangedAt = currentSeconds;
				result.supersededSerials.append(entry->serial);
			}
		}
	}
	else if (renewedEntry)
	{
		renewedEntry->state = PkiIssueLogEntry::State::Superseded;
		renewedEntry->stateChangedAt = currentSeconds;
		result.supersededSerials.append(renewedEntry->serial);
	}

	PkiIssueLogEntry entry;
	entry.serial = serial;
	entry.issuer = QString::fromLatin1(ca->certificate.spkiSha256().toHex());
	entry.commonName = commonName;
	entry.dnsNames = dnsNames;
	entry.ipAddresses = ipAddressNames;
	entry.spki = QString::fromLatin1(certificate->spkiSha256().toHex());
	entry.notBefore = certificate->notBefore().toSecsSinceEpoch();
	entry.notAfter = certificate->notAfter().toSecsSinceEpoch();
	entry.issuedAt = currentSeconds;
	entry.state = PkiIssueLogEntry::State::Issued;
	entry.stateChangedAt = currentSeconds;
	entry.approver = request.approver;
	entry.nameSource = request.nameSource;
	entry.sourceAddress = sourceAddress;

	log->applyRetention(currentSeconds);
	if (log->append(entry) == false)
	{
		return fail(QStringLiteral("the issue log is full"));
	}

	// the certificate is only handed out once it is recorded
	if (writeIssueLog(*log) == false)
	{
		return std::nullopt;
	}

	result.entry = log->entries().constLast();
	result.chainPem = certificate->toPem() + ca->certificate.toPem();
	result.certificate = std::move(*certificate);

	vInfo() << "pki: issued serial" << result.entry.serial << "for" << (dnsNames + ipAddressNames)
			<< "approver" << request.approver;
	if (result.revokedSerials.isEmpty() == false)
	{
		vInfo() << "pki: revoked serials" << result.revokedSerials << "(replaced)";
	}

	return result;
}



std::optional<PkiAuthority::IssueResult> PkiAuthority::issueLocalHostCertificate(int validityDays,
																				 const std::optional<QStringList>& dnsNames)
{
	const auto names = dnsNames.value_or(localHostNames());
	if (names.isEmpty())
	{
		return fail(QStringLiteral("no valid name for this host"));
	}

	const auto hostKeyDer = SecretStore::read(QLatin1String(HostKeySecret));
	const auto hostKey = hostKeyDer.has_value() ? PrivateKey::fromPkcs8Der(*hostKeyDer) : std::nullopt;
	if (hostKey.has_value() == false)
	{
		return fail(QStringLiteral("can't read the host key"));
	}

	const auto certificateRequest = CertificateRequest::create(*hostKey, names.constFirst().left(CertificateRequest::MaximumCommonNameSize));
	if (certificateRequest.has_value() == false)
	{
		return fail(QStringLiteral("can't create a certificate request: %1").arg(Veyon::Crypto::lastError()));
	}

	IssueRequest request;
	request.kind = IssueKind::Local;
	request.request = *certificateRequest;
	request.dnsNames = names;
	request.approver = QStringLiteral("local");
	request.nameSource = NameSource::Local;
	request.validityDays = validityDays;

	return issue(request);
}



QStringList PkiAuthority::localHostNames()
{
	const auto identity = TlsDefaultHostCertificate::currentHostIdentity();

	QStringList names;
	for (const auto& name : {identity.fullyQualifiedDomainName, identity.hostName})
	{
		const auto normalized = PkiIssueLog::normalizedDnsName(name);
		if (normalized.isEmpty() == false && names.contains(normalized) == false)
		{
			names.append(normalized);
		}
	}

	return names;
}



std::optional<QStringList> PkiAuthority::revokeSerial(const QString& serial)
{
	const auto normalized = PkiIssueLog::normalizedSerial(serial);
	if (normalized.isEmpty())
	{
		return fail(QStringLiteral("invalid serial number"));
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	auto log = loadIssueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	auto entry = log->entry(normalized);
	if (entry == nullptr)
	{
		return fail(QStringLiteral("serial %1 is not in the issue log").arg(normalized));
	}

	if (entry->state == PkiIssueLogEntry::State::Revoked)
	{
		return QStringList{};
	}

	entry->state = PkiIssueLogEntry::State::Revoked;
	entry->stateChangedAt = now().toSecsSinceEpoch();

	if (writeIssueLog(*log) == false)
	{
		return std::nullopt;
	}

	vInfo() << "pki: revoked serial" << normalized;

	return QStringList{normalized};
}



std::optional<QStringList> PkiAuthority::revokeHost(const QString& name)
{
	const auto ipAddress = PkiIssueLog::normalizedIpAddress(name);
	const auto dnsName = ipAddress.isEmpty() ? PkiIssueLog::normalizedDnsName(name) : QString{};
	if (ipAddress.isEmpty() && dnsName.isEmpty())
	{
		return fail(QStringLiteral("invalid host name or address"));
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	auto log = loadIssueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	QStringList revokedSerials;
	const auto entries = log->entriesForNames(dnsName.isEmpty() ? QStringList{} : QStringList{dnsName},
											  ipAddress.isEmpty() ? QStringList{} : QStringList{ipAddress});
	for (auto* entry : entries)
	{
		if (entry->state != PkiIssueLogEntry::State::Revoked)
		{
			entry->state = PkiIssueLogEntry::State::Revoked;
			entry->stateChangedAt = currentSeconds;
			revokedSerials.append(entry->serial);
		}
	}

	if (revokedSerials.isEmpty() == false)
	{
		if (writeIssueLog(*log) == false)
		{
			return std::nullopt;
		}
		vInfo() << "pki: revoked serials" << revokedSerials << "of" << name;
	}

	return revokedSerials;
}



std::optional<QStringList> PkiAuthority::effectiveRevokedSerials(const QStringList& configured)
{
	const auto log = loadIssueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	QStringList configuredSerials;
	for (const auto& serial : configured)
	{
		configuredSerials.append(PkiIssueLog::normalizedSerial(serial.trimmed().remove(QLatin1Char(':'))));
	}

	auto result = configured;
	for (const auto& entry : log->entries())
	{
		if (entry.state == PkiIssueLogEntry::State::Revoked && configuredSerials.contains(entry.serial) == false)
		{
			result.append(entry.serial);
			configuredSerials.append(entry.serial);
		}
	}

	return result;
}



std::optional<PkiIssueLog> PkiAuthority::issueLog()
{
	return loadIssueLog();
}



std::optional<PkiState> PkiAuthority::state()
{
	return loadState();
}



bool PkiAuthority::updateState(const std::function<bool(PkiState&)>& modifier)
{
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		fail(QStringLiteral("can't lock the PKI state"));
		return false;
	}

	const auto state = loadState();
	if (state.has_value() == false)
	{
		return false;
	}

	auto modifiedState = *state;
	if (modifier(modifiedState) == false)
	{
		return false;
	}

	return modifiedState == *state || writeState(modifiedState);
}



std::optional<bool> PkiAuthority::isClockRolledBack()
{
	const auto log = loadIssueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	return now().toSecsSinceEpoch() < log->newestIssueTime() - ClockRollbackToleranceSeconds;
}



std::optional<bool> PkiAuthority::isEnrollmentWindowOpen()
{
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	const auto state = loadState();
	const auto log = loadIssueLog();
	if (state.has_value() == false || log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	if (currentSeconds < log->newestIssueTime() - ClockRollbackToleranceSeconds)
	{
		vWarning() << "pki: clock-rollback - the current time is earlier than the newest issue-log entry,"
				   << "treating the enrollment window as closed";
		return false;
	}

	if (state->openUntil == 0)
	{
		return false;
	}

	if (currentSeconds >= state->openUntil)
	{
		auto closedState = *state;
		closedState.openUntil = 0;
		if (writeState(closedState) == false)
		{
			return std::nullopt;
		}
		vInfo() << "pki: enrollment window expired";
		return false;
	}

	return true;
}



std::optional<int> PkiAuthority::applyRetention()
{
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	auto log = loadIssueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto removedEntries = log->applyRetention(now().toSecsSinceEpoch());
	if (removedEntries > 0 && writeIssueLog(*log) == false)
	{
		return std::nullopt;
	}

	return removedEntries;
}



std::optional<QJsonObject> PkiAuthority::exportCaBackup(Veyon::Crypto::ByteView passphrase, bool includeIssueLog,
														SecretExport::Kdf kdf)
{
	if (SecretExport::isAcceptablePassphrase(passphrase) == false)
	{
		return fail(QStringLiteral("the passphrase must have at least %1 characters").arg(SecretExport::MinimumPassphraseLength));
	}

	// a consistent snapshot of key, certificate and issue log
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		return fail(QStringLiteral("can't lock the PKI state"));
	}

	const auto ca = loadCa();
	if (ca.has_value() == false)
	{
		return std::nullopt;
	}

	auto caKeyDer = ca->key.toPkcs8Der();
	if (caKeyDer.has_value() == false)
	{
		return fail(QStringLiteral("can't encode the CA key"));
	}

	SecretExport::Secrets secrets;
	secrets.emplace(QLatin1String(CaKeySecret), std::move(*caKeyDer));
	secrets.emplace(QLatin1String(CaCertificateSecret), toSecureBuffer(ca->certificate.toPem()));

	if (includeIssueLog)
	{
		const auto log = loadIssueLog();
		if (log.has_value() == false)
		{
			return std::nullopt;
		}
		secrets.emplace(QLatin1String(IssueLogSecret), toSecureBuffer(log->toJson()));
	}

	auto document = SecretExport::encrypt(secrets, passphrase, kdf, SecretExport::Kind::CaKey);
	if (document.has_value() == false)
	{
		return fail(QStringLiteral("can't encrypt the backup"));
	}

	vInfo() << "pki: exported CA key backup" << (includeIssueLog ? "with issue log" : "");

	return document;
}



bool PkiAuthority::verifyCaBackup(const QJsonObject& document, Veyon::Crypto::ByteView passphrase)
{
	const auto content = decryptBackup(document, passphrase);
	if (content.has_value() == false)
	{
		return false;
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		fail(QStringLiteral("can't lock the PKI state"));
		return false;
	}

	const auto ca = loadCa();
	if (ca.has_value() == false)
	{
		return false;
	}

	if (content->key.publicKey() != ca->key.publicKey() || content->certificate != ca->certificate)
	{
		fail(QStringLiteral("the backup doesn't contain the CA of this host"));
		return false;
	}

	auto state = loadState();
	if (state.has_value() == false)
	{
		return false;
	}
	state->caBackupVerifiedAt = now().toSecsSinceEpoch();
	if (writeState(*state) == false)
	{
		return false;
	}

	vInfo() << "pki: CA key backup verified";

	return true;
}



bool PkiAuthority::importCaBackup(const QJsonObject& document, Veyon::Crypto::ByteView passphrase)
{
	const auto content = decryptBackup(document, passphrase);
	if (content.has_value() == false)
	{
		return false;
	}

	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		fail(QStringLiteral("can't lock the PKI state"));
		return false;
	}

	const auto caKeyExists = SecretStore::exists(QLatin1String(CaKeySecret));
	if (caKeyExists.has_value() == false)
	{
		fail(QStringLiteral("the secret storage is not available"));
		return false;
	}
	if (*caKeyExists)
	{
		fail(QStringLiteral("a CA exists already"));
		return false;
	}

	// an issue log left on this host (e.g. CA key removed by mistake) is kept: it is newer than the
	// snapshot in any backup; it must be readable though
	const auto storedLog = readOptionalSecret(IssueLogSecret);
	auto state = loadState();
	if (storedLog.has_value() == false || state.has_value() == false ||
		(storedLog->has_value() && loadIssueLog().has_value() == false))
	{
		return false;
	}

	const auto tokenSigningKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
	const auto tokenSigningKeyDer = tokenSigningKey.has_value() ? tokenSigningKey->toPkcs8Der() : std::nullopt;
	const auto caKeyDer = content->key.toPkcs8Der();
	if (tokenSigningKeyDer.has_value() == false || caKeyDer.has_value() == false)
	{
		fail(QStringLiteral("key generation failed"));
		return false;
	}

	const auto hasIssueLog = storedLog->has_value() || content->issueLog.has_value();
	const auto currentSeconds = now().toSecsSinceEpoch();
	state->issueLogIncompleteSince = hasIssueLog ? 0 : currentSeconds;
	state->caBackupVerifiedAt = currentSeconds;

	// pki/caKey last (see createCa())
	if ((storedLog->has_value() == false && content->issueLog.has_value() &&
		 SecretStore::write(QLatin1String(IssueLogSecret), *content->issueLog) == false) ||
		writeState(*state) == false ||
		SecretStore::write(QLatin1String(TokenSigningKeySecret), *tokenSigningKeyDer) == false ||
		SecretStore::write(QLatin1String(CaCertificateSecret), toSecureBuffer(content->certificate.toPem())) == false ||
		SecretStore::write(QLatin1String(CaKeySecret), *caKeyDer) == false)
	{
		fail(QStringLiteral("can't store the CA"));
		return false;
	}

	vInfo() << "pki: restored CA" << content->certificate.subject() << content->certificate.spkiFingerprint()
			<< (hasIssueLog ? "" : "without issue log");

	return true;
}



QDateTime PkiAuthority::now() const
{
	return m_clock ? m_clock().toUTC() : QDateTime::currentDateTimeUtc();
}



std::nullopt_t PkiAuthority::fail(const QString& error)
{
	m_lastError = error;
	vWarning() << "pki:" << qUtf8Printable(error);
	return std::nullopt;
}



std::optional<PkiAuthority::CaMaterial> PkiAuthority::loadCa()
{
	const auto keyDer = SecretStore::read(QLatin1String(CaKeySecret));
	const auto certificatePem = SecretStore::read(QLatin1String(CaCertificateSecret));
	if (keyDer.has_value() == false || certificatePem.has_value() == false)
	{
		return fail(QStringLiteral("this host has no CA or the CA is not readable"));
	}

	auto key = PrivateKey::fromPkcs8Der(*keyDer);
	auto certificate = Certificate::fromPem(*certificatePem);
	if (key.has_value() == false || key->algorithm() != KeyAlgorithm::EcP256 || certificate.has_value() == false ||
		certificate->isCa() == false || certificate->hasKeyUsage(Certificate::KeyUsage::KeyCertSign) == false ||
		certificate->isSelfSigned() == false || certificate->publicKey() != key->publicKey())
	{
		return fail(QStringLiteral("the stored CA key and certificate are invalid or don't match"));
	}

	return CaMaterial{std::move(*key), std::move(*certificate)};
}



std::optional<std::optional<SecureBuffer>> PkiAuthority::readOptionalSecret(const char* key)
{
	const auto exists = SecretStore::exists(QLatin1String(key));
	if (exists.has_value() == false)
	{
		return fail(QStringLiteral("can't access secret %1").arg(QLatin1String(key)));
	}

	if (*exists == false)
	{
		return std::optional<SecureBuffer>{};
	}

	auto value = SecretStore::read(QLatin1String(key));
	if (value.has_value() == false)
	{
		return fail(QStringLiteral("can't read secret %1").arg(QLatin1String(key)));
	}

	return std::optional<SecureBuffer>{std::move(*value)};
}



std::optional<PkiIssueLog> PkiAuthority::loadIssueLog()
{
	const auto json = readOptionalSecret(IssueLogSecret);
	if (json.has_value() == false)
	{
		return std::nullopt;
	}

	if (json->has_value() == false)
	{
		return PkiIssueLog{};
	}

	auto log = PkiIssueLog::parse(**json);
	if (log.has_value() == false)
	{
		return fail(QStringLiteral("the issue log is damaged"));
	}

	return log;
}



std::optional<PkiState> PkiAuthority::loadState()
{
	const auto json = readOptionalSecret(StateSecret);
	if (json.has_value() == false)
	{
		return std::nullopt;
	}

	if (json->has_value() == false)
	{
		return PkiState{};
	}

	auto state = PkiState::parse(**json);
	if (state.has_value() == false)
	{
		return fail(QStringLiteral("the PKI state is damaged"));
	}

	return state;
}



bool PkiAuthority::writeIssueLog(const PkiIssueLog& log)
{
	const auto json = log.toJson();
	if (json.size() > PkiIssueLog::MaximumEncodedSize ||
		SecretStore::write(QLatin1String(IssueLogSecret), SecureBuffer::fromByteArray(json)) == false)
	{
		fail(QStringLiteral("can't write the issue log"));
		return false;
	}

	return true;
}



bool PkiAuthority::writeState(const PkiState& state)
{
	if (SecretStore::write(QLatin1String(StateSecret), SecureBuffer::fromByteArray(state.toJson())) == false)
	{
		fail(QStringLiteral("can't write the PKI state"));
		return false;
	}

	return true;
}



std::optional<PkiAuthority::BackupContent> PkiAuthority::decryptBackup(const QJsonObject& document,
																	   Veyon::Crypto::ByteView passphrase)
{
	const auto secrets = SecretExport::decrypt(document, passphrase, SecretExport::Kind::CaKey);
	if (secrets.has_value() == false)
	{
		return fail(QStringLiteral("invalid backup, wrong passphrase or modified backup"));
	}

	const auto keyIt = secrets->find(QLatin1String(CaKeySecret));
	const auto certificateIt = secrets->find(QLatin1String(CaCertificateSecret));
	const auto issueLogIt = secrets->find(QLatin1String(IssueLogSecret));
	const auto expectedSize = issueLogIt == secrets->end() ? 2 : 3;
	if (keyIt == secrets->end() || certificateIt == secrets->end() || secrets->size() != size_t(expectedSize))
	{
		return fail(QStringLiteral("unexpected content of the backup"));
	}

	auto key = PrivateKey::fromPkcs8Der(keyIt->second);
	auto certificate = Certificate::fromPem(certificateIt->second);
	if (key.has_value() == false || key->algorithm() != KeyAlgorithm::EcP256 || certificate.has_value() == false ||
		certificate->isCa() == false || certificate->hasKeyUsage(Certificate::KeyUsage::KeyCertSign) == false ||
		certificate->isSelfSigned() == false || certificate->publicKey() != key->publicKey())
	{
		return fail(QStringLiteral("the backup contains no valid CA"));
	}

	std::optional<SecureBuffer> issueLog;
	if (issueLogIt != secrets->end())
	{
		if (PkiIssueLog::parse(issueLogIt->second).has_value() == false)
		{
			return fail(QStringLiteral("the issue log of the backup is damaged"));
		}
		issueLog = issueLogIt->second.clone();
	}

	return BackupContent{std::move(*key), std::move(*certificate), std::move(issueLog)};
}
