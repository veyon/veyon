// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "CryptoError.h"
#include "PkiAuthority.h"
#include "PkiEnrollmentToken.h"
#include "SecretStore.h"
#include "TlsDefaultHostCertificate.h"
#include "pki/TlsConfiguration.h"

#include <algorithm>
#include <string_view>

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
	static_assert(std::string_view(CaKeySecret) == "pki/caKey", "TlsConfiguration::isCaHost() uses the same name");
	return TlsConfiguration::isCaHost();
}



std::optional<PkiAuthority::Certificate> PkiAuthority::createCa(const CaParameters& parameters)
{
	const auto prepared = prepareCa(parameters);
	if (prepared.has_value() == false)
	{
		return std::nullopt;
	}

	return createCa(*prepared, 0, PkiState::Policy::Auto);
}



std::optional<PkiAuthority::PreparedCa> PkiAuthority::prepareCa(const CaParameters& parameters)
{
	const auto name = parameters.name.trimmed();
	const auto organization = parameters.organization.trimmed();
	if (isDisplaySafe(name, MaximumCaNameLength) == false ||
		(organization.isEmpty() == false && isDisplaySafe(organization, MaximumOrganizationLength) == false))
	{
		return fail(QStringLiteral("invalid CA name or organization"));
	}

	auto caKey = PrivateKey::generate(KeyAlgorithm::EcP256);
	if (caKey.has_value() == false)
	{
		return fail(QStringLiteral("key generation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	CertificateAuthority::CaParameters caParameters;
	caParameters.commonName = QStringLiteral("Veyon CA ") + name;
	caParameters.organization = organization;
	caParameters.validityDays = parameters.validityDays;
	caParameters.currentTime = now();

	auto caCertificate = CertificateAuthority::createCaCertificate(*caKey, caParameters);
	if (caCertificate.has_value() == false)
	{
		return fail(QStringLiteral("CA creation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	return PreparedCa{std::move(*caKey), std::move(*caCertificate)};
}



std::optional<PkiAuthority::Certificate> PkiAuthority::createCa(const PreparedCa& prepared, qint64 backupVerifiedAt,
																PkiState::Policy policy)
{
	// the same checks as for a backup of a CA (decryptBackup())
	if (prepared.key.algorithm() != KeyAlgorithm::EcP256 || prepared.certificate.isCa() == false ||
		prepared.certificate.isSelfSigned() == false || prepared.certificate.publicKey() != prepared.key.publicKey())
	{
		return fail(QStringLiteral("invalid CA"));
	}
	if (backupVerifiedAt < 0)
	{
		return fail(QStringLiteral("invalid backup verification time"));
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

	// never inherit the issue log of an earlier CA (name conflicts, revocations, clock rollback of
	// another CA) - it is archived and removed by the admin (06-pki.md §11.4); a damaged one is kept
	const auto storedLog = readOptionalSecret(IssueLogSecret);
	if (storedLog.has_value() == false)
	{
		return std::nullopt;
	}
	if (storedLog->has_value())
	{
		const auto log = PkiIssueLog::parse(**storedLog);
		if (log.has_value() == false || log->isEmpty() == false)
		{
			return fail(QStringLiteral("the issue log of an earlier CA exists, archive and remove it first"));
		}
	}

	auto tokenSigningKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
	if (tokenSigningKey.has_value() == false)
	{
		return fail(QStringLiteral("key generation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	const auto caKeyDer = prepared.key.toPkcs8Der();
	const auto tokenSigningKeyDer = tokenSigningKey->toPkcs8Der();
	if (caKeyDer.has_value() == false || tokenSigningKeyDer.has_value() == false)
	{
		return fail(QStringLiteral("CA creation failed: %1").arg(Veyon::Crypto::lastError()));
	}

	// a fresh state: nothing of an earlier CA (backup verification, window, policy) is inherited;
	// the token generation stays monotonic, so tokens of an earlier CA never become valid again
	const auto storedState = readOptionalSecret(StateSecret);
	if (storedState.has_value() == false)
	{
		return std::nullopt;
	}
	PkiState state;
	state.policy = policy;
	state.caBackupVerifiedAt = backupVerifiedAt;
	if (storedState->has_value())
	{
		const auto previousState = PkiState::parse(**storedState);
		if (previousState.has_value() == false)
		{
			return fail(QStringLiteral("the PKI state of an earlier CA is damaged"));
		}
		state.tokenGeneration = previousState->tokenGeneration;
		state.revokeEnrollmentTokens();
	}

	// pki/caKey last: its presence makes this host the CA host, so an interrupted creation leaves
	// no half-created CA (the other secrets are overwritten by the next attempt)
	if (writeIssueLog(PkiIssueLog{}) == false || writeState(state) == false ||
		SecretStore::write(QLatin1String(TokenSigningKeySecret), *tokenSigningKeyDer) == false ||
		SecretStore::write(QLatin1String(CaCertificateSecret), toSecureBuffer(prepared.certificate.toPem())) == false ||
		SecretStore::write(QLatin1String(CaKeySecret), *caKeyDer) == false)
	{
		return fail(QStringLiteral("can't store the CA"));
	}

	vInfo() << "pki: created CA" << prepared.certificate.subject() << prepared.certificate.spkiFingerprint();

	return prepared.certificate;
}



std::optional<PkiAuthority::Certificate> PkiAuthority::caCertificate()
{
	// the certificate only: callers that just need it (enrollment requests, token verification)
	// must not load the CA key each time
	const auto certificatePem = SecretStore::read(QLatin1String(CaCertificateSecret));
	if (certificatePem.has_value() == false)
	{
		return fail(QStringLiteral("this host has no CA or the CA certificate is not readable"));
	}

	auto certificate = Certificate::fromPem(*certificatePem);
	if (certificate.has_value() == false || isUsableCaCertificate(*certificate) == false)
	{
		return fail(QStringLiteral("the stored CA certificate is invalid"));
	}

	return certificate;
}



bool PkiAuthority::checkCaKey()
{
	return loadCa().has_value();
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
		// the SANs are authoritative; the CN is informational and limited to 64 characters
		for (const auto& name : dnsNames + ipAddressNames)
		{
			if (name.size() <= CertificateRequest::MaximumCommonNameSize)
			{
				commonName = name;
				break;
			}
		}
		if (commonName.isEmpty())
		{
			commonName = dnsNames.constFirst().section(QLatin1Char('.'), 0, 0);
		}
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
		return fail(QStringLiteral("can't lock the PKI state"), FailureKind::Unavailable);
	}

	auto ca = loadCa();
	auto log = loadIssueLog();
	if (ca.has_value() == false || log.has_value() == false)
	{
		m_lastFailureKind = FailureKind::Unavailable;
		return std::nullopt;
	}

	const auto currentTime = now();
	const auto currentSeconds = currentTime.toSecsSinceEpoch();

	if (ca->certificate.isValidAt(currentTime) == false)
	{
		return fail(QStringLiteral("the CA certificate is not valid now"), FailureKind::Unavailable);
	}

	if (subjectKey == ca->key.publicKey())
	{
		return fail(QStringLiteral("refusing to issue a certificate for the CA key"), FailureKind::Refused);
	}

	// entries due for removal no longer block names or keys
	applyRetention(*log, currentSeconds);

	const auto subjectSpki = QString::fromLatin1(subjectKey.spkiSha256().toHex());
	const auto issuer = QString::fromLatin1(ca->certificate.spkiSha256().toHex());

	// a key is certified once (a revoked or superseded key never gets a new certificate); only the
	// CA host's own certificate is renewed with the same key (tls/hostKey)
	for (const auto& entry : log->entries())
	{
		if (entry.spki == subjectSpki &&
			(request.kind != IssueKind::Local || entry.nameSource != PkiIssueLogEntry::NameSource::Local ||
			 entry.state == PkiIssueLogEntry::State::Revoked) &&
			(request.kind != IssueKind::Renew || request.repeatedRenewal == false || entry.serial != renewedSerial))
		{
			return fail(QStringLiteral("the key has been certified already (serial %1)").arg(entry.serial),
						FailureKind::Refused);
		}
	}

	// at most one valid "issued" certificate per name: everything else goes through Replace/Renew
	PkiIssueLogEntry* renewedEntry = nullptr;
	if (request.kind == IssueKind::Renew)
	{
		renewedEntry = log->entry(renewedSerial);
		if (renewedEntry == nullptr || renewedEntry->state != PkiIssueLogEntry::State::Issued || renewedEntry->issuer != issuer ||
			log->latestEntryForNames(renewedEntry->dnsNames, renewedEntry->ipAddresses) != renewedEntry)
		{
			return fail(QStringLiteral("serial %1 is not the current certificate of its names").arg(renewedSerial),
						FailureKind::Refused);
		}
		// DNS names are copied from the renewed certificate (06-pki.md §9 step 5)
		auto sortedNames = dnsNames;
		auto sortedRenewedNames = renewedEntry->dnsNames;
		sortedNames.sort();
		sortedRenewedNames.sort();
		if (sortedNames != sortedRenewedNames || renewedEntry->sharesNameWith(dnsNames, ipAddressNames) == false)
		{
			return fail(QStringLiteral("the names differ from the renewed certificate"), FailureKind::Refused);
		}
		if (request.repeatedRenewal)
		{
			// only a renewal is repeated, and only for its own key
			if (renewedEntry->spki != subjectSpki || renewedEntry->approver != request.approver)
			{
				return fail(QStringLiteral("serial %1 is no renewal for this key").arg(renewedSerial), FailureKind::Refused);
			}
		}
		else if (renewedEntry->spki == subjectSpki)
		{
			return fail(QStringLiteral("the renewal doesn't change the key"), FailureKind::Refused);
		}
	}

	if (request.kind == IssueKind::New || request.kind == IssueKind::Renew)
	{
		const auto conflict = nameConflict(*log, dnsNames, ipAddressNames, currentSeconds, request.kind, renewedEntry);
		if (conflict.isEmpty() == false)
		{
			return fail(conflict, FailureKind::Refused);
		}
	}

	// the CA host's own certificate never takes over a name from a valid certificate of another
	// host: that host would keep a valid certificate for the name but couldn't renew it any more
	// (the admin revokes it first if the name belongs to the CA host now)
	if (request.kind == IssueKind::Local)
	{
		for (const auto* entry : log->entriesForNames(dnsNames, ipAddressNames))
		{
			if (entry->state == PkiIssueLogEntry::State::Issued && entry->nameSource != NameSource::Local &&
				entry->notAfter >= currentSeconds)
			{
				return fail(QStringLiteral("a name of this host is certified for another host (serial %1): "
										   "revoke that certificate first")
								.arg(entry->serial));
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
		return fail(QStringLiteral("the CA certificate expires too soon"), FailureKind::Unavailable);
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
			return fail(QStringLiteral("issuing failed: %1").arg(Veyon::Crypto::lastError()), FailureKind::Unavailable);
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
		return fail(QStringLiteral("no unique serial number"), FailureKind::Unavailable);
	}
	if (certificate->publicKey() != subjectKey || certificate->isSignedBy(ca->certificate.publicKey()) == false)
	{
		return fail(QStringLiteral("the issued certificate doesn't match the request"));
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
	entry.issuer = issuer;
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

	if (log->append(entry) == false)
	{
		return fail(QStringLiteral("the issue log is full"), FailureKind::Unavailable);
	}

	// the certificate is only handed out once it is recorded
	if (writeIssueLog(*log) == false)
	{
		m_lastFailureKind = FailureKind::Unavailable;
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



QString PkiAuthority::nameConflict(PkiIssueLog& log, const QStringList& dnsNames, const QStringList& ipAddressNames,
								   qint64 currentSeconds, IssueKind kind, const PkiIssueLogEntry* renewedEntry)
{
	const auto entries = log.entriesForNames(dnsNames, ipAddressNames);
	for (const auto* entry : entries)
	{
		if (entry != renewedEntry && entry->state == PkiIssueLogEntry::State::Issued && entry->notAfter > currentSeconds)
		{
			return QStringLiteral("a valid certificate (serial %1) exists for these names").arg(entry->serial);
		}
		// a revoked host must not come back through an automatic enrollment
		if (kind == IssueKind::New && entry->state == PkiIssueLogEntry::State::Revoked && entry->notAfter > currentSeconds)
		{
			return QStringLiteral("a certificate (serial %1) of these names is revoked, only a replacement is possible")
				.arg(entry->serial);
		}
	}

	return {};
}



std::optional<PkiAuthority::Classification> PkiAuthority::classify(const QStringList& dnsNames,
																   const QList<QHostAddress>& ipAddresses)
{
	QStringList normalizedDnsNames;
	for (const auto& name : dnsNames)
	{
		const auto normalized = PkiIssueLog::normalizedDnsName(name);
		if (normalized.isEmpty())
		{
			return fail(QStringLiteral("invalid DNS name"));
		}
		normalizedDnsNames.append(normalized);
	}
	QStringList ipAddressNames;
	for (const auto& address : ipAddresses)
	{
		const auto normalized = PkiIssueLog::normalizedIpAddress(address.toString());
		if (normalized.isEmpty())
		{
			return fail(QStringLiteral("invalid IP address"));
		}
		ipAddressNames.append(normalized);
	}
	if (normalizedDnsNames.isEmpty() && ipAddressNames.isEmpty())
	{
		return fail(QStringLiteral("invalid number of names"));
	}

	auto log = issueLog();
	if (log.has_value() == false)
	{
		return std::nullopt;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	// the same view of the log as issue(): entries due for removal no longer block names
	applyRetention(*log, currentSeconds);

	Classification classification;
	classification.kind = nameConflict(*log, normalizedDnsNames, ipAddressNames, currentSeconds, IssueKind::New, nullptr).isEmpty() ? IssueKind::New : IssueKind::Replace;
	for (const auto* entry : log->entriesForNames(normalizedDnsNames, ipAddressNames))
	{
		if (entry->state != PkiIssueLogEntry::State::Revoked && entry->notAfter > currentSeconds)
		{
			classification.affectedSerials.append(entry->serial);
		}
	}

	return classification;
}



std::optional<PkiAuthority::IssueResult> PkiAuthority::issueLocalHostCertificate(int validityDays,
																				 const std::optional<QStringList>& dnsNames,
																				 const PrivateKey* key)
{
	const auto names = dnsNames.value_or(localHostNames());
	if (names.isEmpty())
	{
		return fail(QStringLiteral("no valid name for this host"));
	}

	std::optional<PrivateKey> hostKey;
	if (key == nullptr)
	{
		const auto hostKeyDer = SecretStore::read(QLatin1String(HostKeySecret));
		hostKey = hostKeyDer.has_value() ? PrivateKey::fromPkcs8Der(*hostKeyDer) : std::nullopt;
		if (hostKey.has_value() == false)
		{
			return fail(QStringLiteral("can't read the host key"));
		}
	}
	const auto& subjectKey = key ? *key : *hostKey;

	const auto certificateRequest = CertificateRequest::create(subjectKey, names.constFirst().left(CertificateRequest::MaximumCommonNameSize));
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
	// IP addresses in canonical form only (QHostAddress also accepts "123" or "010.0.0.5")
	auto ipAddress = PkiIssueLog::normalizedIpAddress(name);
	if (ipAddress.isEmpty() == false && ipAddress != name.trimmed().toLower())
	{
		return fail(QStringLiteral("invalid host name or address"));
	}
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



std::optional<PkiAuthority::Compaction> PkiAuthority::compactIssueLog(const QString& name)
{
	auto ipAddress = PkiIssueLog::normalizedIpAddress(name);
	if (ipAddress.isEmpty() == false && ipAddress != name.trimmed().toLower())
	{
		return fail(QStringLiteral("invalid host name or address"));
	}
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

	const auto removed = log->removeSupersededEntries(dnsName.isEmpty() ? QStringList{} : QStringList{dnsName},
													  ipAddress.isEmpty() ? QStringList{} : QStringList{ipAddress});
	Compaction compaction;
	compaction.removedEntries = int(removed.size());
	const auto currentSeconds = now().toSecsSinceEpoch();
	for (const auto& entry : removed)
	{
		if (entry.notAfter >= currentSeconds)
		{
			compaction.unexpiredSerials.append(entry.serial);
		}
	}

	if (removed.isEmpty() == false)
	{
		if (writeIssueLog(*log) == false)
		{
			return std::nullopt;
		}
		vInfo() << "pki: removed" << removed.size() << "superseded issue-log entries of" << name;
	}

	return compaction;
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

	// a changed window never keeps the tokens of the previous one (06-pki.md §5), whoever changes it
	if (modifiedState.openUntil != state->openUntil && modifiedState.tokenGeneration == state->tokenGeneration)
	{
		modifiedState.revokeEnrollmentTokens();
	}

	return modifiedState == *state || writeState(modifiedState);
}



std::optional<QList<PkiState::KeyTheftAlarm>> PkiAuthority::keyTheftAlarms()
{
	const auto currentState = state();
	if (currentState.has_value() == false)
	{
		return std::nullopt;
	}
	return currentState->keyTheftAlarms;
}



bool PkiAuthority::raiseKeyTheftAlarm(const QStringList& names, const QString& serial, const QString& currentSerial,
									  const QHostAddress& sourceAddress, int attempts)
{
	PkiState::KeyTheftAlarm alarm;
	alarm.count = attempts;
	for (const auto& name : names)
	{
		const auto dnsName = PkiIssueLog::normalizedDnsName(name);
		const auto address = PkiIssueLog::normalizedIpAddress(name);
		const auto normalized = dnsName.isEmpty() ? address : dnsName;
		if (normalized.isEmpty() == false && alarm.names.contains(normalized) == false &&
			alarm.names.size() < PkiState::MaximumKeyTheftAlarmNames)
		{
			alarm.names.append(normalized);
		}
	}
	alarm.serial = PkiIssueLog::normalizedSerial(serial);
	alarm.currentSerial = PkiIssueLog::normalizedSerial(currentSerial);
	alarm.sourceAddress = PkiIssueLog::normalizedIpAddress(sourceAddress.toString());
	alarm.time = now().toSecsSinceEpoch();
	alarm.lastTime = alarm.time;
	if (alarm.serial.isEmpty())
	{
		fail(QStringLiteral("invalid serial"));
		return false;
	}

	return updateState([&alarm](PkiState& state) {
		state.addKeyTheftAlarm(alarm);
		return true;
	});
}



bool PkiAuthority::acknowledgeKeyTheftAlarm(const QString& serial)
{
	const auto normalized = PkiIssueLog::normalizedSerial(serial);
	auto found = false;
	const auto updated = updateState([&](PkiState& state) {
		const auto count = state.keyTheftAlarms.size();
		state.keyTheftAlarms.erase(std::remove_if(state.keyTheftAlarms.begin(), state.keyTheftAlarms.end(),
												  [&normalized](const PkiState::KeyTheftAlarm& alarm) { return alarm.serial == normalized; }),
								   state.keyTheftAlarms.end());
		found = state.keyTheftAlarms.size() != count;
		return found;
	});
	if (found == false)
	{
		fail(QStringLiteral("no key-theft alarm for serial %1").arg(serial));
	}
	return updated && found;
}



std::optional<QByteArray> PkiAuthority::openEnrollmentWindow(qint64 durationSeconds)
{
	if (durationSeconds < 1 || durationSeconds > MaximumEnrollmentWindowSeconds)
	{
		return fail(QStringLiteral("invalid duration of the enrollment window"));
	}

	if (isClockRolledBack())
	{
		return fail(QStringLiteral("the clock is earlier than the newest issue-log entry"));
	}

	const auto openUntil = now().toSecsSinceEpoch() + durationSeconds;
	if (updateState([openUntil](PkiState& state) {
		state.openUntil = openUntil;
		state.revokeEnrollmentTokens();
		return true;
	}) == false)
	{
		return std::nullopt;
	}

	vInfo() << "pki: enrollment window opened until" << openUntil;

	return createEnrollmentToken();
}



bool PkiAuthority::closeEnrollmentWindow()
{
	if (updateState([](PkiState& state) {
		state.openUntil = 0;
		state.revokeEnrollmentTokens();
		return true;
	}) == false)
	{
		return false;
	}

	vInfo() << "pki: enrollment window closed";

	return true;
}



bool PkiAuthority::isClockRolledBack(const PkiIssueLog& log, const PkiState& state, qint64 currentSeconds)
{
	const auto newestIssueTime = log.newestIssueTime();
	// accepted entries from the future don't switch the check off until their time has come: the
	// clock must not go back behind the time it was accepted at either
	return (currentSeconds < newestIssueTime - ClockRollbackToleranceSeconds && newestIssueTime > state.clockAcceptedIssueTime) ||
		(state.clockAcceptedAt > 0 && currentSeconds < state.clockAcceptedAt - ClockRollbackToleranceSeconds);
}



bool PkiAuthority::isClockRolledBack()
{
	const auto log = loadIssueLog();
	const auto state = loadState();
	if (log.has_value() == false || state.has_value() == false)
	{
		return true;
	}

	return isClockRolledBack(*log, *state, now().toSecsSinceEpoch());
}



bool PkiAuthority::acceptClock()
{
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		fail(QStringLiteral("can't lock the PKI state"));
		return false;
	}

	auto state = loadState();
	const auto log = loadIssueLog();
	if (state.has_value() == false || log.has_value() == false)
	{
		return false;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	if (isClockRolledBack(*log, *state, currentSeconds) == false)
	{
		return true;
	}

	state->clockAcceptedIssueTime = log->newestIssueTime();
	state->clockAcceptedAt = currentSeconds;
	if (writeState(*state) == false)
	{
		return false;
	}

	vWarning() << "pki: clock accepted by an administrator: the issue-log entries up to" << state->clockAcceptedIssueTime
			   << "(later than the current time" << currentSeconds << ") no longer count as a clock rollback";

	return true;
}



std::optional<bool> PkiAuthority::checkEnrollmentWindow()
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
	if (isClockRolledBack(*log, *state, currentSeconds))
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

	const auto removedEntries = applyRetention(*log, now().toSecsSinceEpoch());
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

	// a consistent snapshot of key, certificate and issue log; encrypted after releasing the lock
	// (the KDF takes seconds)
	auto lock = SecretStore::lockScope(QLatin1String(Scope));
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
	lock.reset();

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



std::optional<QJsonObject> PkiAuthority::exportCaBackup(const PreparedCa& prepared, Veyon::Crypto::ByteView passphrase,
														SecretExport::Kdf kdf)
{
	if (SecretExport::isAcceptablePassphrase(passphrase) == false)
	{
		return fail(QStringLiteral("the passphrase must have at least %1 characters").arg(SecretExport::MinimumPassphraseLength));
	}

	auto caKeyDer = prepared.key.toPkcs8Der();
	if (caKeyDer.has_value() == false)
	{
		return fail(QStringLiteral("can't encode the CA key"));
	}

	SecretExport::Secrets secrets;
	secrets.emplace(QLatin1String(CaKeySecret), std::move(*caKeyDer));
	secrets.emplace(QLatin1String(CaCertificateSecret), toSecureBuffer(prepared.certificate.toPem()));

	auto document = SecretExport::encrypt(secrets, passphrase, kdf, SecretExport::Kind::CaKey);
	if (document.has_value() == false)
	{
		return fail(QStringLiteral("can't encrypt the backup"));
	}

	vInfo() << "pki: exported CA key backup of a new CA";

	return document;
}



bool PkiAuthority::verifyCaBackup(const PreparedCa& prepared, const QJsonObject& document, Veyon::Crypto::ByteView passphrase)
{
	const auto content = decryptBackup(document, passphrase);
	if (content.has_value() == false)
	{
		return false;
	}

	if (content->key.publicKey() != prepared.key.publicKey() || content->certificate != prepared.certificate)
	{
		fail(QStringLiteral("the backup doesn't contain the new CA"));
		return false;
	}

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

	const auto issuer = QString::fromLatin1(content->certificate.spkiSha256().toHex());
	const auto isLogOfThisCa = [&issuer](const PkiIssueLog& log) {
		return std::all_of(log.entries().cbegin(), log.entries().cend(),
						   [&issuer](const PkiIssueLogEntry& entry) { return entry.issuer == issuer; });
	};

	// an issue log left on this host (e.g. CA key removed by mistake) is kept: it is newer than the
	// snapshot in any backup; it must be readable and belong to this CA though
	const auto storedLogJson = readOptionalSecret(IssueLogSecret);
	const auto storedStateJson = readOptionalSecret(StateSecret);
	if (storedLogJson.has_value() == false || storedStateJson.has_value() == false)
	{
		return false;
	}
	std::optional<PkiIssueLog> log;
	if (storedLogJson->has_value())
	{
		log = PkiIssueLog::parse(**storedLogJson);
		if (log.has_value() == false)
		{
			fail(QStringLiteral("the issue log is damaged"));
			return false;
		}
		if (isLogOfThisCa(*log) == false)
		{
			fail(QStringLiteral("the issue log belongs to another CA, archive and remove it first"));
			return false;
		}
	}
	// an empty stored log (left by createCa()/importCaBackup()) carries no information: the log of
	// the backup is used then
	const auto keepStoredLog = log.has_value() && log->isEmpty() == false;
	if (keepStoredLog == false && content->issueLog.has_value())
	{
		log = PkiIssueLog::parse(*content->issueLog);
		if (log.has_value() == false || isLogOfThisCa(*log) == false)
		{
			fail(QStringLiteral("the issue log of the backup doesn't belong to its CA"));
			return false;
		}
	}

	// the policy of this host is kept if its state is readable; tokens signed with the previous
	// token key are invalid anyway, the generation is still incremented
	PkiState state;
	if (storedStateJson->has_value())
	{
		const auto storedState = PkiState::parse(**storedStateJson);
		if (storedState.has_value() == false)
		{
			fail(QStringLiteral("the PKI state is damaged"));
			return false;
		}
		state.policy = storedState->policy;
		state.tokenGeneration = storedState->tokenGeneration;
		state.revokeEnrollmentTokens();
	}

	const auto tokenSigningKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
	const auto tokenSigningKeyDer = tokenSigningKey.has_value() ? tokenSigningKey->toPkcs8Der() : std::nullopt;
	const auto caKeyDer = content->key.toPkcs8Der();
	if (tokenSigningKeyDer.has_value() == false || caKeyDer.has_value() == false)
	{
		fail(QStringLiteral("key generation failed"));
		return false;
	}

	const auto hasIssueLog = keepStoredLog || content->issueLog.has_value();
	const auto currentSeconds = now().toSecsSinceEpoch();
	state.issueLogIncompleteSince = hasIssueLog ? 0 : currentSeconds;
	state.caBackupVerifiedAt = currentSeconds;

	// pki/caKey last (see createCa())
	if ((keepStoredLog == false && writeIssueLog(log.value_or(PkiIssueLog{})) == false) ||
		writeState(state) == false ||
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



std::optional<Veyon::Crypto::PublicKey> PkiAuthority::tokenVerificationKey()
{
	auto key = loadTokenSigningKey();
	if (key.has_value() == false)
	{
		return std::nullopt;
	}

	return key->publicKey();
}



std::optional<QByteArray> PkiAuthority::createEnrollmentToken()
{
	const auto ca = caCertificate();
	const auto key = loadTokenSigningKey();
	if (ca.has_value() == false || key.has_value() == false)
	{
		return std::nullopt;
	}

	if (isEnrollmentWindowOpen() == false)
	{
		return fail(QStringLiteral("the enrollment window is closed"));
	}

	const auto currentState = state();
	if (currentState.has_value() == false)
	{
		return std::nullopt;
	}

	auto token = PkiEnrollmentToken::create(*key, *ca, currentState->tokenGeneration, now().toSecsSinceEpoch(),
											currentState->openUntil);
	if (token.has_value() == false)
	{
		return fail(QStringLiteral("can't create the enrollment token"));
	}

	return token;
}



std::optional<PkiRequestStore> PkiAuthority::requestStore()
{
	const auto stored = readOptionalSecret(RequestsSecret);
	if (stored.has_value() == false)
	{
		return std::nullopt;
	}
	if (stored->has_value() == false)
	{
		return PkiRequestStore{};
	}

	auto store = PkiRequestStore::parse(**stored);
	if (store.has_value() == false)
	{
		return fail(QStringLiteral("the enrollment request store is damaged"));
	}

	return store;
}



bool PkiAuthority::updateRequestStore(const std::function<bool(PkiRequestStore&)>& modifier)
{
	const auto lock = SecretStore::lockScope(QLatin1String(Scope));
	if (lock == nullptr)
	{
		fail(QStringLiteral("can't lock the PKI state"));
		return false;
	}

	auto store = requestStore();
	if (store.has_value() == false)
	{
		return false;
	}

	store->applyExpiry(now().toSecsSinceEpoch());
	if (modifier(*store) == false)
	{
		return false;
	}

	if (store->shrinkToFit() == false ||
		SecretStore::write(QLatin1String(RequestsSecret), toSecureBuffer(store->toJson())) == false)
	{
		fail(QStringLiteral("can't store the enrollment requests"));
		return false;
	}

	return true;
}



std::optional<PkiAuthority::IssueResult> PkiAuthority::approveRequest(int number, const QString& approver,
																	  const std::optional<QStringList>& dnsNames,
																	  const std::optional<QList<QHostAddress>>& ipAddresses,
																	  int validityDays)
{
	if (isReservedApprover(approver))
	{
		return fail(QStringLiteral("reserved approver name"));
	}

	auto store = requestStore();
	if (store.has_value() == false)
	{
		return std::nullopt;
	}
	// an expired request must not be approved (the requester stopped polling)
	store->applyExpiry(now().toSecsSinceEpoch());

	const auto* pending = store->requestByNumber(number);
	if (pending == nullptr || pending->state != PkiRequest::State::Pending)
	{
		return fail(QStringLiteral("no pending request #%1").arg(number));
	}
	const auto request = *pending;

	const auto csr = CertificateRequest::fromPem(request.csr);
	if (csr.has_value() == false)
	{
		return fail(QStringLiteral("invalid certificate request"));
	}

	IssueRequest issueRequest;
	issueRequest.request = *csr;
	issueRequest.dnsNames = dnsNames.value_or(request.dnsNames);
	if (ipAddresses.has_value())
	{
		issueRequest.ipAddresses = *ipAddresses;
	}
	else
	{
		for (const auto& address : request.ipAddresses)
		{
			issueRequest.ipAddresses.append(QHostAddress(address));
		}
	}
	issueRequest.sourceAddress = QHostAddress(request.sourceAddress);
	issueRequest.approver = approver;
	issueRequest.nameSource = dnsNames.has_value() || ipAddresses.has_value() ? NameSource::Admin : request.nameSource;
	issueRequest.validityDays = validityDays;

	// the admin decides with the names shown: a request that became a replacement meanwhile (or
	// whose names were edited) revokes the earlier certificates of the names (06-pki.md §8)
	const auto classification = classify(issueRequest.dnsNames, issueRequest.ipAddresses);
	if (classification.has_value() == false)
	{
		return std::nullopt;
	}
	issueRequest.kind = request.kind == PkiRequest::Kind::New ? classification->kind : IssueKind::Replace;

	auto result = issue(issueRequest);
	if (result.has_value() == false)
	{
		return std::nullopt;
	}

	// renewal of a serial missing from an incomplete issue log (decision Q5): the renewed
	// certificate is replaced as well
	if (request.kind == PkiRequest::Kind::Renew && request.renewedSerial.isEmpty() == false &&
		result->revokedSerials.contains(request.renewedSerial) == false)
	{
		result->revokedSerials.append(request.renewedSerial);
		vInfo() << "pki: revoked serial" << request.renewedSerial << "(renewed, not in the issue log)";
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	const auto recorded = updateRequestStore([&](PkiRequestStore& requests) {
		auto* stored = requests.requestByNumber(number);
		if (stored == nullptr)
		{
			return false;
		}
		stored->state = PkiRequest::State::Issued;
		stored->stateChangedAt = qMax(stored->createdAt, currentSeconds);
		stored->approver = approver;
		stored->serial = result->entry.serial;
		stored->chain = result->chainPem;
		stored->affectedSerials = result->revokedSerials;
		return true;
	});
	if (recorded == false)
	{
		// the certificate is recorded in the issue log; the requester can't fetch it and will enroll
		// again with a new key
		vWarning() << "pki: can't record approved request" << number << "-" << lastError();
	}

	return result;
}



bool PkiAuthority::isReservedApprover(const QString& approver)
{
	for (const auto reserved : {QLatin1String("auto"), QLatin1String("renew"), QLatin1String("local")})
	{
		if (approver.trimmed().compare(reserved, Qt::CaseInsensitive) == 0)
		{
			return true;
		}
	}
	return false;
}



bool PkiAuthority::denyRequest(int number, const QString& approver)
{
	if (isReservedApprover(approver))
	{
		fail(QStringLiteral("reserved approver name"));
		return false;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	return updateRequestStore([&](PkiRequestStore& requests) {
		auto* request = requests.requestByNumber(number);
		if (request == nullptr || request->state != PkiRequest::State::Pending)
		{
			fail(QStringLiteral("no pending request #%1").arg(number));
			return false;
		}
		request->state = PkiRequest::State::Denied;
		request->stateChangedAt = qMax(request->createdAt, currentSeconds);
		request->approver = approver;
		vInfo() << "pki: denied request" << number << "by" << approver;
		return true;
	});
}



bool PkiAuthority::addPreApproval(const QString& name, const QString& approver)
{
	if (isReservedApprover(approver))
	{
		fail(QStringLiteral("reserved approver name"));
		return false;
	}

	auto normalized = PkiIssueLog::normalizedDnsName(name);
	if (normalized.isEmpty())
	{
		normalized = PkiIssueLog::normalizedIpAddress(name);
	}
	if (normalized.isEmpty())
	{
		fail(QStringLiteral("invalid name"));
		return false;
	}

	const auto currentSeconds = now().toSecsSinceEpoch();
	return updateRequestStore([&](PkiRequestStore& requests) {
		if (requests.addPreApproval({normalized, approver, currentSeconds,
									 currentSeconds + PkiRequestStore::PreApprovalLifetimeSeconds}) == false)
		{
			fail(QStringLiteral("can't add the pre-approval"));
			return false;
		}
		vInfo() << "pki: pre-approved" << normalized << "by" << approver;
		return true;
	});
}



std::optional<Veyon::Crypto::PrivateKey> PkiAuthority::loadTokenSigningKey()
{
	const auto stored = SecretStore::read(QLatin1String(TokenSigningKeySecret));
	if (stored.has_value() == false)
	{
		return fail(QStringLiteral("can't read the token signing key"));
	}

	auto key = PrivateKey::fromPkcs8Der(*stored);
	if (key.has_value() == false || key->algorithm() != KeyAlgorithm::Ed25519)
	{
		return fail(QStringLiteral("invalid token signing key"));
	}

	return key;
}



QDateTime PkiAuthority::now() const
{
	return m_clock ? m_clock().toUTC() : QDateTime::currentDateTimeUtc();
}



std::nullopt_t PkiAuthority::fail(const QString& error, FailureKind kind)
{
	m_lastError = error;
	m_lastFailureKind = kind;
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
		isUsableCaCertificate(*certificate) == false || certificate->publicKey() != key->publicKey())
	{
		return fail(QStringLiteral("the stored CA key and certificate are invalid or don't match"));
	}

	return CaMaterial{std::move(*key), std::move(*certificate)};
}



bool PkiAuthority::isUsableCaCertificate(const Certificate& certificate)
{
	return certificate.isCa() && certificate.hasKeyUsage(Certificate::KeyUsage::KeyCertSign) &&
		certificate.isSelfSigned();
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



int PkiAuthority::applyRetention(PkiIssueLog& log, qint64 currentSeconds)
{
	// a clock far ahead (e.g. a wrong date after a CMOS reset) would remove most of the log at
	// once: with no issuance for this long, retention waits until the clock is plausible again
	const auto newestIssueTime = log.newestIssueTime();
	if (newestIssueTime > 0 && currentSeconds > newestIssueTime + MaximumRetentionClockJumpSeconds)
	{
		vWarning() << "pki: no issuance for more than" << MaximumRetentionClockJumpSeconds / SecondsPerDay
				   << "days - check the clock, retention skipped";
		return 0;
	}

	return log.applyRetention(currentSeconds);
}



std::optional<bool> PkiAuthority::isMissingAllowed(const char* key)
{
	// createCa() and importCaBackup() write both before pki/caKey: on a CA host a missing issue log
	// or state has been removed, and empty defaults would undo revocations, a closed policy or
	// "revoke-all" (06-pki.md §3) - fail closed
	const auto caKeyExists = SecretStore::exists(QLatin1String(CaKeySecret));
	if (caKeyExists.has_value() == false)
	{
		return fail(QStringLiteral("the secret storage is not available"));
	}
	if (*caKeyExists)
	{
		fail(QStringLiteral("secret %1 of the CA is missing").arg(QLatin1String(key)));
		return false;
	}
	return true;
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
		const auto missingAllowed = isMissingAllowed(IssueLogSecret);
		if (missingAllowed.value_or(false) == false)
		{
			return std::nullopt;
		}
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
		const auto missingAllowed = isMissingAllowed(StateSecret);
		if (missingAllowed.value_or(false) == false)
		{
			return std::nullopt;
		}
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
	// never store anything the parser would refuse (that would lock out all PKI operations)
	const auto json = log.toJson();
	if (json.size() > PkiIssueLog::MaximumEncodedSize || PkiIssueLog::parse(json).has_value() == false ||
		SecretStore::write(QLatin1String(IssueLogSecret), SecureBuffer::fromByteArray(json)) == false)
	{
		fail(QStringLiteral("can't write the issue log"));
		return false;
	}

	return true;
}



bool PkiAuthority::writeState(const PkiState& state)
{
	const auto json = state.toJson();
	if (PkiState::parse(json) != state ||
		SecretStore::write(QLatin1String(StateSecret), SecureBuffer::fromByteArray(json)) == false)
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
		isUsableCaCertificate(*certificate) == false || certificate->publicKey() != key->publicKey())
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
