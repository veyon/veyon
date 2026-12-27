// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QNetworkInterface>

#include "ConstantTime.h"
#include "PkiEnrollmentHandler.h"
#include "PkiEnrollmentToken.h"
#include "Random.h"

#include <algorithm>

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using IssueKind = PkiAuthority::IssueKind;

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentHandlerPrivate {

QString spkiHex(const Veyon::Crypto::PublicKey& key)
{
	return QString::fromLatin1(key.spkiSha256().toHex());
}



QStringList addressStrings(const QList<QHostAddress>& addresses)
{
	QStringList strings;
	for (const auto& address : addresses)
	{
		strings.append(PkiIssueLog::normalizedIpAddress(address.toString()));
	}
	return strings;
}

} // namespace PkiEnrollmentHandlerPrivate



PkiEnrollmentHandler::PkiEnrollmentHandler(PkiAuthority& authority, PkiNameResolver& resolver, const Settings& settings,
										   const Clock& clock, const MonotonicClock& monotonicClock) :
	m_authority(authority),
	m_resolver(resolver),
	m_settings(settings),
	m_clock(clock),
	m_monotonicClock(monotonicClock)
{
	if (m_monotonicClock == nullptr)
	{
		m_monotonicClock = []() {
			static const QElapsedTimer timer = []() {
				QElapsedTimer started;
				started.start();
				return started;
			}();
			return timer.elapsed();
		};
	}
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::status()
{
	const auto state = m_authority.state();
	const auto caCertificate = m_authority.caCertificate();
	if (state.has_value() == false || caCertificate.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	return {200, Protocol::StatusResponse{PkiState::policyName(state->policy), caCertificate->toPem()}.toJson()};
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::enroll(const QByteArray& body, const QHostAddress& source)
{
	using namespace PkiEnrollmentHandlerPrivate;

	const auto sourceAddress = PkiNameBinding::normalizedSourceAddress(source);
	const auto sourceText = PkiIssueLog::normalizedIpAddress(sourceAddress.toString());
	// per-address and per-prefix limits
	const auto keys = limitKeys(source);

	const auto object = Protocol::parseJsonObject(body, Protocol::MaximumRequestBodySize);
	const auto request = object.has_value() ? Protocol::EnrollRequest::fromJson(*object) : std::nullopt;
	if (request.has_value() == false || sourceText.isEmpty())
	{
		return error(Protocol::ErrorCode::BadRequest, QStringLiteral("malformed request"));
	}

	// the CA host gets its certificate locally (06-pki.md §11.1); a request through the network
	// stack of the CA host comes from a local user, who must not get a certificate for an address
	// or name of the CA host
	if (m_settings.isLocalAddress ? m_settings.isLocalAddress(sourceAddress) : isLocalAddress(sourceAddress))
	{
		vInfo() << "pki: enrollment from local address" << sourceText << "refused";
		return error(Protocol::ErrorCode::Forbidden, QStringLiteral("enrollment from the CA host"));
	}

	const auto csr = CertificateRequest::fromPem(request->csr);
	if (csr.has_value() == false || isAcceptedKey(csr->publicKey()) == false)
	{
		return error(Protocol::ErrorCode::BadRequest, QStringLiteral("invalid certificate request or key type"));
	}

	const auto hostname = PkiNameBinding::normalizedHostname(request->hostname, m_settings.nameBinding.allowMulticastDns);
	if (hostname.isEmpty())
	{
		return error(Protocol::ErrorCode::BadRequest, QStringLiteral("invalid hostname"));
	}

	const auto caCertificate = m_authority.caCertificate();
	const auto state = m_authority.state();
	if (caCertificate.has_value() == false || state.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	// the public key only, derived once per token generation (a new token key comes with a new generation)
	if (m_tokenKey.has_value() == false || m_tokenKeyGeneration != state->tokenGeneration)
	{
		m_tokenKey = m_authority.tokenVerificationKey();
		m_tokenKeyGeneration = state->tokenGeneration;
		if (m_tokenKey.has_value() == false)
		{
			return internalError(m_authority.lastError());
		}
	}

	auto claims = PkiEnrollmentToken::verify(request->token, *m_tokenKey, *caCertificate, state->tokenGeneration, now());
	if (claims.has_value() == false && m_tokenKeyReloaded == false)
	{
		// the signing key may have been replaced without a new generation: reload once per failure
		// burst (a valid token resets this)
		m_tokenKeyReloaded = true;
		if (const auto key = m_authority.tokenVerificationKey(); key.has_value())
		{
			m_tokenKey = key;
			claims = PkiEnrollmentToken::verify(request->token, *m_tokenKey, *caCertificate, state->tokenGeneration, now());
		}
	}
	if (claims.has_value())
	{
		m_tokenKeyReloaded = false;
	}
	if (claims.has_value() == false)
	{
		vDebug() << "pki: invalid enrollment token from" << sourceText;
		auto response = error(Protocol::ErrorCode::InvalidToken, QStringLiteral("invalid token"));
		response.authFailed = true;
		return response;
	}

	const auto spki = spkiHex(csr->publicKey());

	// a repeated request of the same key (lost response, WP11c F14) gets the stored answer, also
	// after the window has been closed
	auto store = m_authority.requestStore();
	if (store.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}
	store->applyExpiry(now());
	if (const auto* existing = store->requestBySpki(spki))
	{
		// the same key from another host (e.g. computers cloned from a disk image captured during
		// enrollment) doesn't get the answer for the names of the first one
		if (existing->sourceAddress != sourceText || existing->hostname != hostname)
		{
			auto sameNames = existing->hostname == hostname;
			if (existing->known)
			{
				const auto binding = PkiNameBinding::bind(m_resolver, hostname, sourceAddress, m_settings.nameBinding);
				if (binding.directoryUnavailable)
				{
					return error(Protocol::ErrorCode::RateLimited, QStringLiteral("directory unavailable, retry later"),
								 DirectoryRetrySeconds);
				}
				auto boundNames = binding.dnsNames + addressStrings(binding.ipAddresses);
				auto storedNames = existing->dnsNames + existing->ipAddresses;
				boundNames.sort();
				storedNames.sort();
				sameNames = binding.known && boundNames == storedNames;
			}
			if (sameNames == false)
			{
				vWarning() << "pki: enrollment from" << sourceText << "host" << hostname << "denied: its key belongs to"
						   << "request #" << existing->number << "of" << existing->sourceAddress << "host" << existing->hostname
						   << "(cloned computer?)";
				return denied(Endpoint::Enroll);
			}
		}

		auto answer = storedAnswer(*existing, store->requestId(spki), Endpoint::Enroll);
		vInfo() << "pki: repeated enrollment request #" << existing->number << "from" << sourceText
				<< "(jti" << claims->jti << ")";
		answer->authSucceeded = answer->status == 200;
		return *answer;
	}

	// a state that can't be read right now says nothing about the window: no "closed" (the client
	// backs off for up to an hour then)
	const auto windowOpen = state->policy == PkiState::Policy::Closed ? std::optional<bool>(false) : m_authority.checkEnrollmentWindow();
	if (windowOpen.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}
	if (*windowOpen == false)
	{
		vInfo() << "pki: enrollment from" << sourceText << "refused: enrollment closed (jti" << claims->jti << ")";
		return error(Protocol::ErrorCode::EnrollmentClosed, QStringLiteral("enrollment closed"));
	}

	const auto log = m_authority.issueLog();
	if (log.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	// a key is certified once (WP11c N2): refuse it now instead of at approval time
	for (const auto& entry : log->entries())
	{
		if (entry.spki == spki)
		{
			vInfo() << "pki: enrollment from" << sourceText << "denied: key certified already (serial" << entry.serial << ")";
			return denied(Endpoint::Enroll);
		}
	}

	if (isEnrollmentRateExceeded(keys))
	{
		vDebug() << "pki: enrollment rate of" << sourceText << "exceeded";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many requests"), int(HourSeconds));
	}

	// name binding (06-pki.md §7) and classification (06-pki.md §8, WP11c F5)
	const auto binding = PkiNameBinding::bind(m_resolver, hostname, sourceAddress, m_settings.nameBinding);
	if (binding.directoryUnavailable)
	{
		// no record: a pending request would stick to the key (F14) although the host may be known
		vWarning() << "pki: enrollment from" << sourceText << "postponed: directory unavailable";
		uncountEnrollment(keys);
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("directory unavailable, retry later"),
					 DirectoryRetrySeconds);
	}
	const auto dnsNames = binding.known ? binding.dnsNames : QStringList{hostname};
	auto ipAddresses = binding.ipAddresses;
	if (binding.known == false)
	{
		// unknown hosts are never issued automatically: the names only prefill the admin's decision
		ipAddresses.clear();
		if (m_settings.suggestSourceAddressForUnknownHosts)
		{
			ipAddresses.append(sourceAddress);
		}
	}

	const auto classification = m_authority.classify(dnsNames, ipAddresses);
	if (classification.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	PkiRequest record;
	record.kind = classification->kind == IssueKind::New ? PkiRequest::Kind::New : PkiRequest::Kind::Replace;
	record.hostname = hostname;
	record.known = binding.known;
	record.dnsNames = dnsNames;
	record.ipAddresses = addressStrings(ipAddresses);
	record.nameSource = binding.nameSource;
	record.sourceAddress = sourceText;
	record.csr = csr->toPem();
	record.spki = spki;
	record.affectedSerials = classification->affectedSerials;
	record.createdAt = now();
	record.stateChangedAt = record.createdAt;

	// the CA couldn't issue for a reason that says nothing about the request (lock, storage, clock)
	QString issueUnavailableReason;
	const auto issue = [&](IssueKind kind, const QString& approver) {
		PkiAuthority::IssueRequest issueRequest;
		issueRequest.kind = kind;
		issueRequest.request = *csr;
		issueRequest.dnsNames = dnsNames;
		issueRequest.ipAddresses = ipAddresses;
		issueRequest.sourceAddress = sourceAddress;
		issueRequest.approver = approver;
		issueRequest.nameSource = binding.nameSource;
		issueRequest.validityDays = m_settings.validityDays;
		auto result = m_authority.issue(issueRequest);
		if (result.has_value() == false)
		{
			// e.g. the names or the key were taken meanwhile: never issue silently, ask the admin
			vWarning() << "pki: issuing for" << dnsNames << "failed:" << m_authority.lastError();
			if (m_authority.lastFailureKind() == PkiAuthority::FailureKind::Unavailable)
			{
				issueUnavailableReason = m_authority.lastError();
			}
		}
		return result;
	};

	std::optional<PkiAuthority::IssueResult> result;
	if (binding.known)
	{
		// one-time reset-host pre-approval of an admin (06-pki.md §8): name binding still applies
		std::optional<PkiPreApproval> preApproval;
		const auto names = dnsNames + record.ipAddresses;
		(void)m_authority.updateRequestStore([&](PkiRequestStore& requests) {
			preApproval = requests.takePreApproval(names, now());
			return preApproval.has_value();
		});

		if (preApproval.has_value())
		{
			vInfo() << "pki: using the pre-approval of" << preApproval->name << "by" << preApproval->approver;
			result = issue(classification->kind, preApproval->approver);
			if (result.has_value() == false)
			{
				// one-time approval for a certificate, not for an attempt: put it back
				(void)m_authority.updateRequestStore([&](PkiRequestStore& requests) {
					return requests.addPreApproval(*preApproval);
				});
			}
			else if (result->revokedSerials.isEmpty() == false)
			{
				vWarning() << "pki: serials" << result->revokedSerials
						   << "revoked by the replacement - distribute TLS/RevokedSerials";
			}
		}
		else if (classification->kind == IssueKind::New && state->policy == PkiState::Policy::Auto &&
				 isIssueLogNearlyFull(*log) == false)
		{
			// limits of automatic issuance (design §8, decision Q4): 429, no sticky pending record
			if (isAutomaticIssuanceAllowed(keys) == false)
			{
				uncountEnrollment(keys);
				return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many automatic issuances"),
							 int(HourSeconds));
			}
			result = issue(IssueKind::New, QStringLiteral("auto"));
			if (result.has_value())
			{
				recordAutomaticIssuance(keys);
			}
		}
	}

	if (result.has_value())
	{
		record.state = PkiRequest::State::Issued;
		record.approver = result->entry.approver;
		record.serial = result->entry.serial;
		record.chain = result->chainPem;
		record.affectedSerials = result->revokedSerials;
		if (recordRequest(record).value_or(QString{}).isEmpty())
		{
			// the certificate is in the issue log; a repeated request will be denied (N2)
			vWarning() << "pki: can't record the issued request:" << m_authority.lastError();
		}

		vInfo() << "pki: enrollment from" << sourceText << "host" << hostname << "issued serial" << record.serial
				<< "(" << binding.reason << ", jti" << claims->jti << ")";

		Protocol::IssuanceResponse response;
		response.state = Protocol::State::Issued;
		response.certificateChain = result->chainPem;
		auto issued = issuance(response, Endpoint::Enroll);
		issued.authSucceeded = true;
		return issued;
	}

	if (issueUnavailableReason.isEmpty() == false)
	{
		// no pending request for the admin (it would stick to the key): the client repeats the request
		uncountEnrollment(keys);
		return internalError(issueUnavailableReason);
	}

	record.state = PkiRequest::State::Pending;
	const auto id = recordRequest(record);
	if (id.has_value() == false)
	{
		vInfo() << "pki: enrollment from" << sourceText << "refused: pending request limit reached";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many pending requests"), int(HourSeconds));
	}
	if (id->isEmpty())
	{
		return internalError(m_authority.lastError());
	}

	vInfo() << "pki: enrollment from" << sourceText << "host" << hostname << "pending #" << record.number
			<< PkiRequest::kindName(record.kind) << (binding.known ? "known" : "unknown") << "(" << binding.reason
			<< ", jti" << claims->jti << ")";

	Protocol::IssuanceResponse response;
	response.state = Protocol::State::Pending;
	response.id = *id;
	auto pending = issuance(response, Endpoint::Enroll);
	pending.authSucceeded = true;
	return pending;
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::request(const QString& id, const QHostAddress& source)
{
	Q_UNUSED(source)

	if (Protocol::isValidRequestId(id) == false)
	{
		return error(Protocol::ErrorCode::NotFound, QStringLiteral("not found"));
	}

	auto store = m_authority.requestStore();
	if (store.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}
	store->applyExpiry(now());

	const auto* request = store->requestByIdHash(PkiRequestStore::idHash(id));
	if (request == nullptr)
	{
		return error(Protocol::ErrorCode::NotFound, QStringLiteral("not found"));
	}

	return *storedAnswer(*request, id, Endpoint::Request);
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::challenge(const QHostAddress& source)
{
	// per address and per prefix
	const auto keys = limitKeys(source);
	const auto& sourceText = keys.address;
	const auto currentTime = monotonicNow();

	m_nonces.erase(std::remove_if(m_nonces.begin(), m_nonces.end(),
								  [currentTime](const Nonce& nonce) { return nonce.expiresAt <= currentTime; }),
				   m_nonces.end());

	const auto perSource = std::count_if(m_nonces.begin(), m_nonces.end(),
										 [&sourceText](const Nonce& nonce) { return nonce.source == sourceText; });
	const auto perPrefix = keys.prefix.isEmpty() ? 0 : std::count_if(m_nonces.begin(), m_nonces.end(), [&keys](const Nonce& nonce) {
		return nonce.prefix == keys.prefix;
	});
	if (perSource >= MaximumNoncesPerSource || perPrefix >= MaximumNoncesPerPrefix)
	{
		vDebug() << "pki: nonce limit of" << sourceText << keys.prefix << "reached";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many challenges"), Protocol::NonceLifetimeSeconds);
	}

	// full of unexpired nonces: refuse instead of evicting (evicting lets many addresses flush the
	// nonces of renewing hosts, whose renewals then fail)
	if (m_nonces.size() >= MaximumNonces)
	{
		vDebug() << "pki: nonce table full";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many challenges"), Protocol::NonceLifetimeSeconds);
	}

	const auto bytes = Veyon::Crypto::Random::bytes(Protocol::NonceSize);
	if (bytes.has_value() == false)
	{
		return internalError(QStringLiteral("no random numbers"));
	}

	const auto nonce = QByteArray(bytes->data(), bytes->size());
	m_nonces.push_back({nonce, sourceText, keys.prefix, currentTime + Protocol::NonceLifetimeSeconds});

	return {200, Protocol::ChallengeResponse{nonce, Protocol::NonceLifetimeSeconds}.toJson()};
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::renew(const QByteArray& body, const QHostAddress& source)
{
	using namespace PkiEnrollmentHandlerPrivate;

	const auto sourceAddress = PkiNameBinding::normalizedSourceAddress(source);
	const auto sourceText = PkiIssueLog::normalizedIpAddress(sourceAddress.toString());

	const auto object = Protocol::parseJsonObject(body, Protocol::MaximumRequestBodySize);
	const auto request = object.has_value() ? Protocol::RenewRequest::fromJson(*object) : std::nullopt;
	if (request.has_value() == false || sourceText.isEmpty())
	{
		return error(Protocol::ErrorCode::BadRequest, QStringLiteral("malformed request"));
	}

	// 1. nonce: known, unexpired, single use (consumed even if a later check fails); not bound to
	// the connection, the signature covers it
	const auto currentTime = now();
	const auto nonce = std::find_if(m_nonces.begin(), m_nonces.end(), [&request](const Nonce& candidate) {
		return Veyon::Crypto::constantTimeEquals(candidate.value, request->nonce);
	});
	if (nonce == m_nonces.end())
	{
		return renewDenied({}, QStringLiteral("unknown nonce"), sourceText, RenewDenial::Unverified);
	}
	const auto nonceExpired = nonce->expiresAt <= monotonicNow();
	m_nonces.erase(nonce);
	if (nonceExpired)
	{
		return renewDenied({}, QStringLiteral("expired nonce"), sourceText, RenewDenial::Unverified);
	}

	const auto certificate = Certificate::fromPem(request->certificate);
	const auto csr = CertificateRequest::fromPem(request->csr);
	if (certificate.has_value() == false || csr.has_value() == false)
	{
		return renewDenied({}, QStringLiteral("invalid certificate or certificate request"), sourceText, RenewDenial::Unverified);
	}

	const auto caCertificate = m_authority.caCertificate();
	if (caCertificate.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	// 2. issued by this CA, within validity plus grace, not revoked (configured serials included, WP11c F9)
	const auto serial = PkiIssueLog::normalizedSerial(certificate->serialNumberHex());
	if (certificate->isSignedBy(caCertificate->publicKey()) == false || certificate->isCa() || serial.isEmpty())
	{
		return renewDenied(serial, QStringLiteral("not issued by this CA"), sourceText, RenewDenial::ProofFailed);
	}
	if (currentTime < certificate->notBefore().toSecsSinceEpoch() - RenewalNotBeforeToleranceSeconds)
	{
		// this CA issued the certificate, so the clock of this host is behind now: no verdict on the
		// certificate (a denied renewal makes the client give up renewing it)
		return internalError(QStringLiteral("the clock of this computer is earlier than the validity of serial %1 - check the clock").arg(serial));
	}
	if (currentTime > certificate->notAfter().toSecsSinceEpoch() + RenewalGraceSeconds)
	{
		return renewDenied(serial, QStringLiteral("outside the validity period and grace time"), sourceText, RenewDenial::Unverified);
	}

	const auto revokedSerials = m_authority.effectiveRevokedSerials(m_settings.configuredRevokedSerials);
	if (revokedSerials.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}
	for (const auto& revoked : *revokedSerials)
	{
		if (PkiIssueLog::normalizedSerial(revoked) == serial)
		{
			return renewDenied(serial, QStringLiteral("revoked"), sourceText, RenewDenial::Unverified);
		}
	}

	// 3. proof of possession of the current key
	const auto message = Protocol::renewalSignatureMessage(request->nonce, csr->toDer(), certificate->toDer());
	if (message.has_value() == false || certificate->publicKey().verify(*message, request->signature) == false)
	{
		return renewDenied(serial, QStringLiteral("invalid proof of the current key"), sourceText, RenewDenial::ProofFailed);
	}

	// 4. new key
	if (isAcceptedKey(csr->publicKey()) == false)
	{
		return renewDenied(serial, QStringLiteral("key type not accepted"), sourceText, RenewDenial::AfterProof);
	}
	if (csr->publicKey() == certificate->publicKey())
	{
		return renewDenied(serial, QStringLiteral("the key is not changed"), sourceText, RenewDenial::AfterProof);
	}

	const auto spki = spkiHex(csr->publicKey());
	QStringList dnsNames;
	for (const auto& name : certificate->dnsNames())
	{
		const auto normalized = PkiIssueLog::normalizedDnsName(name);
		if (normalized.isEmpty() == false && dnsNames.contains(normalized) == false)
		{
			dnsNames.append(normalized);
		}
	}

	// a repeated renewal with the same new key (lost response, F14)
	auto store = m_authority.requestStore();
	if (store.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}
	store->applyExpiry(currentTime);
	if (const auto* existing = store->requestBySpki(spki))
	{
		if (existing->kind == PkiRequest::Kind::Renew && existing->renewedSerial == serial)
		{
			vInfo() << "pki: repeated renewal of serial" << serial << "from" << sourceText;
			auto answer = *storedAnswer(*existing, store->requestId(spki), Endpoint::Renew);
			answer.authSucceeded = answer.status == 200;
			return answer;
		}
		return renewDenied(serial, QStringLiteral("the new key belongs to another request"), sourceText, RenewDenial::AfterProof);
	}

	// the directory can't tell right now whether the address is still the host's: postponed like an
	// enrollment, the certificate must not lose its IP SAN for its whole next validity period
	const auto directoryUnavailable = [&]() {
		vWarning() << "pki: renewal of serial" << serial << "from" << sourceText << "postponed: directory unavailable";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("directory unavailable, retry later"),
					 DirectoryRetrySeconds);
	};

	// not earlier than the client would renew: a holder of the key must not be able to fill the
	// issue log with renewals (each entry stays until notAfter plus the retention time)
	const auto earliestTime = renewalEarliestTime(*certificate);
	const auto notDueYet = [&]() {
		vInfo() << "pki: renewal of serial" << serial << "from" << sourceText << "refused until" << earliestTime
				<< "(certificate too young)";
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("renewal not due yet"),
					 int(std::clamp<qint64>(earliestTime - currentTime, 1, Protocol::MaximumRetryAfterSeconds)));
	};

	const auto log = m_authority.issueLog();
	const auto state = m_authority.state();
	if (log.has_value() == false || state.has_value() == false)
	{
		return internalError(m_authority.lastError());
	}

	const auto* entry = log->entry(serial);
	if (entry == nullptr)
	{
		if (state->issueLogIncompleteSince == 0)
		{
			return renewDenied(serial, QStringLiteral("serial not in the issue log"), sourceText, RenewDenial::AfterProof);
		}

		// CA restored without its issue log (maintainer decision Q5): the admin decides; approved as
		// a replacement of the names. Certificates issued after the restore are in the log.
		if (certificate->notBefore().toSecsSinceEpoch() > state->issueLogIncompleteSince)
		{
			return renewDenied(serial, QStringLiteral("serial not in the issue log"), sourceText, RenewDenial::AfterProof);
		}
		for (const auto& logEntry : log->entries())
		{
			if (logEntry.spki == spki)
			{
				return renewDenied(serial, QStringLiteral("the new key is certified already"), sourceText,
								   RenewDenial::AfterProof);
			}
		}
		if (currentTime < earliestTime)
		{
			return notDueYet();
		}

		// no stale addresses: IP SAN only if the directory has this address for the host now
		QList<QHostAddress> currentAddresses;
		const auto isStatic = PkiNameBinding::isStaticAddress(m_resolver, dnsNames, sourceAddress, m_settings.nameBinding);
		if (isStatic.has_value() == false)
		{
			return directoryUnavailable();
		}
		if (*isStatic)
		{
			currentAddresses.append(sourceAddress);
		}

		const auto recordedName = dnsNames.isEmpty() ? addressStrings(currentAddresses).value(0) : dnsNames.constFirst();
		if (recordedName.isEmpty())
		{
			// an IP-only certificate whose address is not static any more: nothing to approve
			return renewDenied(serial, QStringLiteral("no current name for the certificate"), sourceText,
							   RenewDenial::AfterProof);
		}

		PkiRequest record;
		record.kind = PkiRequest::Kind::Renew;
		record.state = PkiRequest::State::Pending;
		record.hostname = recordedName;
		record.dnsNames = dnsNames;
		record.ipAddresses = addressStrings(currentAddresses);
		record.nameSource = PkiIssueLogEntry::NameSource::Directory;
		record.sourceAddress = sourceText;
		record.csr = csr->toPem();
		record.spki = spki;
		record.renewedSerial = serial;
		record.createdAt = currentTime;
		record.stateChangedAt = currentTime;
		const auto id = recordRequest(record);
		if (id.has_value() == false)
		{
			return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many pending requests"), int(HourSeconds));
		}
		if (id->isEmpty())
		{
			return internalError(m_authority.lastError());
		}
		vInfo() << "pki: renewal of serial" << serial << "from" << sourceText
				<< "pending #" << record.number << "(serial missing from the incomplete issue log)";
		Protocol::IssuanceResponse response;
		response.state = Protocol::State::Pending;
		response.id = *id;
		auto pending = issuance(response, Endpoint::Renew);
		pending.authSucceeded = true;
		return pending;
	}

	// the renewal of this serial was issued for the same new key, but its answer was neither sent nor
	// recorded (the CA host stopped between writing the issue log and the request store): the host
	// repeats its request and gets another certificate for its new key, which supersedes the lost one
	const PkiIssueLogEntry* lostRenewal = nullptr;
	if (entry->state == PkiIssueLogEntry::State::Superseded)
	{
		const auto* current = log->latestEntryForNames(entry->dnsNames, entry->ipAddresses);
		if (current && current != entry && current->state == PkiIssueLogEntry::State::Issued && current->spki == spki &&
			current->approver == renewApprover() && current->issuedAt == entry->stateChangedAt)
		{
			lostRenewal = current;
		}
	}

	if (entry->state != PkiIssueLogEntry::State::Issued && lostRenewal == nullptr)
	{
		// a valid proof for a superseded certificate: a copy of the old key in other hands, unless
		// the host lost a renewal answer and renewed with another key since (a retry with the same new
		// key gets the stored answer above). An alarm for the admin, nothing is blocked automatically.
		if (entry->state == PkiIssueLogEntry::State::Superseded)
		{
			const auto* current = log->latestEntryForNames(entry->dnsNames, entry->ipAddresses);
			const auto currentSerial =
				current && current != entry && current->state == PkiIssueLogEntry::State::Issued ? current->serial : QString{};
			raiseKeyTheftAlarm(*entry, currentSerial, sourceAddress);
		}
		return renewDenied(serial, QStringLiteral("serial is %1").arg(PkiIssueLogEntry::stateName(entry->state)), sourceText,
						   RenewDenial::AfterProof);
	}

	if (lostRenewal == nullptr && currentTime < earliestTime)
	{
		return notDueYet();
	}
	const auto capDelay = renewalCapDelay(*log, entry->dnsNames, entry->ipAddresses, sourceText);
	if (capDelay > 0)
	{
		return error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many renewals"),
					 int(std::clamp<qint64>(capDelay, 1, Protocol::MaximumRetryAfterSeconds)));
	}

	// 5. IP SAN only if the directory has this address for the host now (check 3a)
	QList<QHostAddress> ipAddresses;
	const auto isStatic = PkiNameBinding::isStaticAddress(m_resolver, dnsNames, sourceAddress, m_settings.nameBinding);
	if (isStatic.has_value() == false)
	{
		return directoryUnavailable();
	}
	if (*isStatic)
	{
		ipAddresses.append(sourceAddress);
	}
	if (dnsNames.isEmpty() && ipAddresses.isEmpty())
	{
		// an IP-only certificate whose address is not static any more
		return renewDenied(serial, QStringLiteral("no current name for the certificate"), sourceText, RenewDenial::AfterProof);
	}

	// renewals fill the issue log as well
	(void)isIssueLogNearlyFull(*log);

	// 6. issue
	PkiAuthority::IssueRequest issueRequest;
	issueRequest.kind = IssueKind::Renew;
	issueRequest.request = *csr;
	issueRequest.dnsNames = dnsNames;
	issueRequest.ipAddresses = ipAddresses;
	issueRequest.sourceAddress = sourceAddress;
	issueRequest.approver = renewApprover();
	issueRequest.nameSource = entry->nameSource;
	issueRequest.renewedSerial = lostRenewal ? lostRenewal->serial : serial;
	issueRequest.repeatedRenewal = lostRenewal != nullptr;
	issueRequest.validityDays = m_settings.validityDays;
	if (lostRenewal)
	{
		vWarning() << "pki: renewal of serial" << serial << "from" << sourceText << "was issued as serial"
				   << lostRenewal->serial << "but never answered - issuing again for the same key";
	}

	auto result = m_authority.issue(issueRequest);
	if (result.has_value() == false && m_authority.lastFailureKind() == PkiAuthority::FailureKind::Refused &&
		ipAddresses.isEmpty() == false && dnsNames.isEmpty() == false)
	{
		// the address may still be in a valid certificate of another host (WP11c F9): renew without it
		vInfo() << "pki: renewal of serial" << serial << "with IP SAN failed (" << m_authority.lastError()
				<< "), retrying without";
		issueRequest.ipAddresses.clear();
		result = m_authority.issue(issueRequest);
	}
	if (result.has_value() == false)
	{
		// only a conflict with the issue log is a verdict on this renewal; a CA that can't issue right
		// now (lock, storage, full issue log, clock, CA certificate) must not make the client give up
		// renewing this certificate: it retries after an internal error
		if (m_authority.lastFailureKind() == PkiAuthority::FailureKind::Refused)
		{
			return renewDenied(serial, m_authority.lastError(), sourceText, RenewDenial::AfterProof);
		}
		return internalError(QStringLiteral("renewal of serial %1 failed: %2").arg(serial, m_authority.lastError()));
	}

	PkiRequest record;
	record.kind = PkiRequest::Kind::Renew;
	record.state = PkiRequest::State::Issued;
	record.hostname = dnsNames.isEmpty() ? result->entry.ipAddresses.value(0) : dnsNames.constFirst();
	record.dnsNames = result->entry.dnsNames;
	record.ipAddresses = result->entry.ipAddresses;
	record.nameSource = entry->nameSource;
	record.sourceAddress = sourceText;
	record.csr = csr->toPem();
	record.spki = spki;
	record.renewedSerial = serial;
	record.createdAt = currentTime;
	record.stateChangedAt = currentTime;
	record.approver = result->entry.approver;
	record.serial = result->entry.serial;
	record.chain = result->chainPem;
	if (recordRequest(record).value_or(QString{}).isEmpty())
	{
		vWarning() << "pki: can't record the renewal:" << m_authority.lastError();
	}

	checkRenewalTheft(result->entry.dnsNames + result->entry.ipAddresses, sourceText);

	vInfo() << "pki: renewed serial" << serial << "->" << result->entry.serial << "for" << sourceText;

	Protocol::IssuanceResponse response;
	response.state = Protocol::State::Issued;
	response.certificateChain = result->chainPem;
	auto issued = issuance(response, Endpoint::Renew);
	issued.authSucceeded = true;
	return issued;
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::error(Protocol::ErrorCode code, const QString& message, int retryAfter)
{
	return {Protocol::httpStatus(code), Protocol::errorDocument(code, message), retryAfter, false};
}



qint64 PkiEnrollmentHandler::renewalEarliestTime(const Certificate& certificate)
{
	const auto notBefore = certificate.notBefore().toSecsSinceEpoch();
	const auto lifetime = std::max<qint64>(0, certificate.notAfter().toSecsSinceEpoch() - notBefore);
	return notBefore + lifetime / 2 - std::min<qint64>(lifetime / 4, RenewalEarlinessMarginSeconds);
}



qint64 PkiEnrollmentHandler::renewalCapDelay(const PkiIssueLog& log, const QStringList& dnsNames,
											 const QStringList& ipAddresses, const QString& source) const
{
	const auto currentTime = now();
	const auto renewApprover = PkiEnrollmentHandler::renewApprover();

	// issue times of the renewals in the periods, oldest first (the log is sorted by sequence)
	QList<qint64> namesRenewals;
	QList<qint64> allRenewals;
	for (const auto& entry : log.entries())
	{
		if (entry.approver != renewApprover)
		{
			continue;
		}
		if (entry.issuedAt > currentTime - DaySeconds)
		{
			allRenewals.append(entry.issuedAt);
		}
		if (entry.issuedAt > currentTime - RenewalsPerNamesPeriodSeconds && entry.sharesNameWith(dnsNames, ipAddresses))
		{
			namesRenewals.append(entry.issuedAt);
		}
	}

	if (namesRenewals.size() >= MaximumRenewalsPerNames)
	{
		vWarning() << "pki: renewal of" << (dnsNames + ipAddresses) << "from" << source << "refused:"
				   << namesRenewals.size() << "renewals within" << RenewalsPerNamesPeriodSeconds / DaySeconds
				   << "days - if this host didn't make them, its key may be stolen";
		std::sort(namesRenewals.begin(), namesRenewals.end());
		return namesRenewals.at(namesRenewals.size() - MaximumRenewalsPerNames) + RenewalsPerNamesPeriodSeconds -
			currentTime;
	}

	if (allRenewals.size() >= MaximumRenewalsPerDay)
	{
		vWarning() << "pki: renewal of" << (dnsNames + ipAddresses) << "from" << source << "refused:"
				   << allRenewals.size() << "renewals of all hosts within 24 hours";
		std::sort(allRenewals.begin(), allRenewals.end());
		return allRenewals.at(allRenewals.size() - MaximumRenewalsPerDay) + DaySeconds - currentTime;
	}

	return 0;
}



bool PkiEnrollmentHandler::isLocalAddress(const QHostAddress& address)
{
	const auto normalized = PkiNameBinding::normalizedSourceAddress(address);
	if (normalized.isLoopback())
	{
		return true;
	}

	const auto localAddresses = QNetworkInterface::allAddresses();
	for (const auto& localAddress : localAddresses)
	{
		if (PkiNameBinding::normalizedSourceAddress(localAddress) == normalized)
		{
			return true;
		}
	}

	return false;
}



bool PkiEnrollmentHandler::isAcceptedKey(const Veyon::Crypto::PublicKey& key)
{
	switch (key.algorithm())
	{
	case KeyAlgorithm::EcP256: return true;
	case KeyAlgorithm::Rsa:
		return key.bits() >= Veyon::Crypto::PrivateKey::MinimumRsaBits && key.bits() <= Veyon::Crypto::PrivateKey::MaximumRsaBits;
	case KeyAlgorithm::Ed25519: // reserved for 5.0 (06-pki.md §9.4)
	case KeyAlgorithm::Invalid: break;
	}
	return false;
}



qint64 PkiEnrollmentHandler::now() const
{
	return (m_clock ? m_clock() : QDateTime::currentDateTimeUtc()).toSecsSinceEpoch();
}



qint64 PkiEnrollmentHandler::monotonicNow() const
{
	return m_monotonicClock() / 1000;
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::issuance(const Protocol::IssuanceResponse& response, Endpoint endpoint)
{
	return {200, response.toJson(endpoint)};
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::denied(Endpoint endpoint)
{
	Protocol::IssuanceResponse response;
	response.state = Protocol::State::Denied;
	return issuance(response, endpoint);
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::internalError(const QString& reason)
{
	// e.g. a SecretStore that can't be read fails every request: one warning per minute
	const auto currentTime = monotonicNow();
	if (m_internalErrorWarnedAt.has_value() == false || currentTime - *m_internalErrorWarnedAt >= InternalErrorWarningSeconds)
	{
		if (m_suppressedInternalErrors > 0)
		{
			vWarning() << "pki: enrollment request failed:" << reason << "(" << m_suppressedInternalErrors
					   << "more failed requests not logged)";
		}
		else
		{
			vWarning() << "pki: enrollment request failed:" << reason;
		}
		m_internalErrorWarnedAt = currentTime;
		m_suppressedInternalErrors = 0;
	}
	else
	{
		vDebug() << "pki: enrollment request failed:" << reason;
		++m_suppressedInternalErrors;
	}
	return error(Protocol::ErrorCode::Internal, QStringLiteral("internal error"));
}



std::optional<PkiEnrollmentHandler::Response> PkiEnrollmentHandler::storedAnswer(const PkiRequest& request, const QString& id,
																				 Endpoint endpoint)
{
	Protocol::IssuanceResponse response;
	switch (request.state)
	{
	case PkiRequest::State::Pending:
		if (endpoint != Endpoint::Request && id.isEmpty())
		{
			return internalError(QStringLiteral("no request id"));
		}
		response.state = Protocol::State::Pending;
		response.id = id;
		break;
	case PkiRequest::State::Issued:
		// the chain is kept for ChainRetentionSeconds; afterwards the requester starts over with a new key
		if (request.chain.isEmpty())
		{
			response.state = Protocol::State::Denied;
			break;
		}
		// a certificate revoked in the meantime is never handed out again
		if (const auto chain = Certificate::chainFromPem(request.chain); chain.has_value() && chain->isEmpty() == false)
		{
			const auto serial = PkiIssueLog::normalizedSerial(chain->first().serialNumberHex());
			const auto revokedSerials = m_authority.effectiveRevokedSerials(m_settings.configuredRevokedSerials);
			if (revokedSerials.has_value() == false)
			{
				return internalError(m_authority.lastError());
			}
			if (std::any_of(revokedSerials->cbegin(), revokedSerials->cend(),
							[&serial](const QString& revoked) { return PkiIssueLog::normalizedSerial(revoked) == serial; }))
			{
				vDebug() << "pki: not answering with the revoked certificate" << serial;
				response.state = Protocol::State::Denied;
				break;
			}
		}
		response.state = Protocol::State::Issued;
		response.certificateChain = request.chain;
		break;
	case PkiRequest::State::Denied:
		response.state = Protocol::State::Denied;
		break;
	case PkiRequest::State::Expired:
		response.state = endpoint == Endpoint::Request ? Protocol::State::Expired : Protocol::State::Denied;
		break;
	}

	return issuance(response, endpoint);
}



void PkiEnrollmentHandler::prune(std::deque<qint64>& events, qint64 since)
{
	while (events.empty() == false && events.front() < since)
	{
		events.pop_front();
	}
}



PkiEnrollmentHandler::LimitKeys PkiEnrollmentHandler::limitKeys(const QHostAddress& source)
{
	const auto address = PkiIssueLog::normalizedIpAddress(PkiNameBinding::normalizedSourceAddress(source).toString());
	return {address, PkiRequestStore::prefixKey(address, source.scopeId())};
}



bool PkiEnrollmentHandler::hasRoom(EventTable& table, const QString& key, qint64 since, int limit, int maximumTracked)
{
	if (table.contains(key) == false && table.size() >= maximumTracked)
	{
		for (auto it = table.begin(); it != table.end();)
		{
			prune(it.value(), since);
			it = it.value().empty() ? table.erase(it) : std::next(it);
		}
		if (table.size() >= maximumTracked)
		{
			return false;
		}
	}

	const auto it = table.find(key);
	if (it == table.end())
	{
		return limit > 0;
	}
	prune(it.value(), since);
	return int(it.value().size()) < limit;
}



bool PkiEnrollmentHandler::isEnrollmentRateExceeded(const LimitKeys& keys)
{
	const auto currentTime = monotonicNow();
	const auto since = currentTime - HourSeconds;

	if (hasRoom(m_enrollments, keys.address, since, MaximumEnrollmentsPerSourcePerHour, MaximumTrackedSources) == false ||
		(keys.prefix.isEmpty() == false &&
		 hasRoom(m_enrollmentsPerPrefix, keys.prefix, since, MaximumEnrollmentsPerPrefixPerHour, MaximumTrackedPrefixes) == false))
	{
		return true;
	}

	m_enrollments[keys.address].push_back(currentTime);
	if (keys.prefix.isEmpty() == false)
	{
		m_enrollmentsPerPrefix[keys.prefix].push_back(currentTime);
	}
	return false;
}



void PkiEnrollmentHandler::uncountEnrollment(const LimitKeys& keys)
{
	// postponed requests (429) are retried by the client: they don't use up the hourly budget
	for (auto [table, key] : {std::pair{&m_enrollments, keys.address}, std::pair{&m_enrollmentsPerPrefix, keys.prefix}})
	{
		const auto it = table->find(key);
		if (it != table->end() && it.value().empty() == false)
		{
			it.value().pop_back();
		}
	}
}



bool PkiEnrollmentHandler::isAutomaticIssuanceAllowed(const LimitKeys& keys)
{
	const auto since = monotonicNow() - DaySeconds;

	prune(m_automaticIssuances, since);
	if (int(m_automaticIssuances.size()) >= MaximumAutomaticIssuancesPerDay)
	{
		vInfo() << "pki: daily limit of automatic issuances reached, requests are postponed (429)";
		return false;
	}

	if (hasRoom(m_automaticIssuancesPerSource, keys.address, since, MaximumAutomaticIssuancesPerSourcePerDay,
				MaximumTrackedSources) == false ||
		(keys.prefix.isEmpty() == false &&
		 hasRoom(m_automaticIssuancesPerPrefix, keys.prefix, since, MaximumAutomaticIssuancesPerPrefixPerDay,
				 MaximumTrackedPrefixes) == false))
	{
		vInfo() << "pki: limit of automatic issuances for" << keys.address << keys.prefix << "reached, requests are postponed (429)";
		return false;
	}

	return true;
}



void PkiEnrollmentHandler::recordAutomaticIssuance(const LimitKeys& keys)
{
	const auto currentTime = monotonicNow();
	m_automaticIssuances.push_back(currentTime);
	m_automaticIssuancesPerSource[keys.address].push_back(currentTime);
	if (keys.prefix.isEmpty() == false)
	{
		m_automaticIssuancesPerPrefix[keys.prefix].push_back(currentTime);
	}
}



bool PkiEnrollmentHandler::isIssueLogNearlyFull(const PkiIssueLog& log)
{
	const auto percent = log.usagePercent();

	// once a day while it lasts: entries leave the log only with the retention time or by compacting
	const auto currentTime = monotonicNow();
	if (percent >= IssueLogWarningPercent &&
		(m_issueLogWarnedAt.has_value() == false || currentTime - *m_issueLogWarnedAt >= DaySeconds))
	{
		vWarning() << "pki: the issue log is" << percent << "% full (" << log.entries().size() << "of"
				   << PkiIssueLog::MaximumEntries << "entries) - automatic issuance for new computers stops at"
				   << IssueLogAutomaticIssuanceLimitPercent << "%, renewals at 100 %";
		m_issueLogWarnedAt = currentTime;
	}

	return percent >= IssueLogAutomaticIssuanceLimitPercent;
}



std::optional<QString> PkiEnrollmentHandler::recordRequest(PkiRequest& request)
{
	QString id;
	auto limitReached = false;
	const auto stored = m_authority.updateRequestStore([&](PkiRequestStore& store) {
		id = store.requestId(request.spki);
		if (id.isEmpty())
		{
			return false;
		}
		request.idHash = PkiRequestStore::idHash(id);
		const auto number = store.addRequest(request);
		if (number.has_value() == false)
		{
			// a refused record (e.g. too large) is an internal error, a full store a limit
			limitReached = request.state == PkiRequest::State::Pending &&
				(store.pendingCount() >= PkiRequestStore::MaximumPendingRequests ||
				 store.pendingCountForSource(request.sourceAddress) >= PkiRequestStore::MaximumPendingRequestsPerSource ||
				 store.pendingCountForPrefix(PkiRequestStore::prefixKey(request.sourceAddress)) >=
					 PkiRequestStore::MaximumPendingRequestsPerPrefix);
			return false;
		}
		request.number = *number;
		return true;
	});

	if (stored)
	{
		return id;
	}
	if (limitReached)
	{
		return std::nullopt;
	}
	return QString{};
}



PkiEnrollmentHandler::Response PkiEnrollmentHandler::renewDenied(const QString& serial, const QString& reason,
																 const QString& source, RenewDenial denial)
{
	const auto subject = serial.isEmpty() ? QString{} : QStringLiteral("of serial ") + serial;
	if (denial == RenewDenial::AfterProof)
	{
		vInfo() << "pki: renewal" << subject << "from" << source << "denied:" << reason;
	}
	else
	{
		// before the proof of possession: anyone can cause this, no info-level log lines
		vDebug() << "pki: renewal" << subject << "from" << source << "denied:" << reason;
	}

	auto response = denied(Endpoint::Renew);
	// backoff only for a failed proof, never for state-dependent answers (hosts behind one NAT address)
	response.authFailed = denial == RenewDenial::ProofFailed;
	return response;
}



void PkiEnrollmentHandler::raiseKeyTheftAlarm(const PkiIssueLogEntry& entry, const QString& currentSerial,
											  const QHostAddress& source)
{
	const auto currentTime = monotonicNow();
	const auto names = entry.dnsNames + entry.ipAddresses;

	auto throttle = m_keyTheftAlarmThrottles.find(entry.serial);
	const auto known = throttle != m_keyTheftAlarmThrottles.end();
	if (known == false)
	{
		if (m_keyTheftAlarmThrottles.size() >= MaximumThrottledKeyTheftAlarms)
		{
			// forget the one written longest ago (its next attempt is logged and written again)
			const auto oldest = std::min_element(m_keyTheftAlarmThrottles.begin(), m_keyTheftAlarmThrottles.end(),
												 [](const KeyTheftAlarmThrottle& a, const KeyTheftAlarmThrottle& b) {
				return a.writtenAt < b.writtenAt;
			});
			m_keyTheftAlarmThrottles.erase(oldest);
		}
		throttle = m_keyTheftAlarmThrottles.insert(entry.serial, {});
	}
	++throttle->unloggedAttempts;
	++throttle->unwrittenAttempts;

	if (known == false || currentTime - throttle->loggedAt >= KeyTheftAlarmLogSeconds)
	{
		vWarning() << "pki: KEY THEFT ALARM: renewal of superseded serial" << entry.serial << "of" << names
				   << "(current serial" << currentSerial << ") from" << source.toString()
				   << "with a valid proof of its key - unless this host lost a renewal answer,"
				   << "its old key is in other hands: revoke and reset the host;" << throttle->unloggedAttempts
				   << "attempt(s) since the last warning";
		throttle->loggedAt = currentTime;
		throttle->unloggedAttempts = 0;
	}

	// only lastTime and count would change: written in batches, unless the alarm has been acknowledged
	if (known && currentTime - throttle->writtenAt < KeyTheftAlarmWriteSeconds)
	{
		const auto alarms = m_authority.keyTheftAlarms();
		if (alarms.has_value() && std::any_of(alarms->cbegin(), alarms->cend(), [&entry](const PkiState::KeyTheftAlarm& alarm) {
			return alarm.serial == entry.serial;
		}))
		{
			return;
		}
	}

	if (m_authority.raiseKeyTheftAlarm(names, entry.serial, currentSerial, source, throttle->unwrittenAttempts))
	{
		throttle->writtenAt = currentTime;
		throttle->unwrittenAttempts = 0;
	}
	else
	{
		vCritical() << "pki: can't record the key-theft alarm:" << m_authority.lastError();
	}
}



void PkiEnrollmentHandler::checkRenewalTheft(const QStringList& names, const QString& source)
{
	const auto currentTime = now();
	(void)m_authority.updateRequestStore([&](PkiRequestStore& store) {
		const auto others = store.renewalsFromOtherSources(names, source, currentTime - TheftAlarmSeconds);
		if (others.isEmpty() == false)
		{
			vWarning() << "pki: possible key theft:" << names << "renewed from" << source << "and"
					   << others.constFirst().sourceAddress << "within 24 hours - revoke and reset the host if in doubt";
		}
		store.addRenewal({names, source, currentTime});
		return true;
	});
}
