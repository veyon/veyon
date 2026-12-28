// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QLockFile>
#include <QRandomGenerator>

#include "CertificateRequest.h"
#include "CryptoError.h"
#include "Hash.h"
#include "HostAddress.h"
#include "PkiEnrollmentClient.h"
#include "PrivateKey.h"
#include "SecretStore.h"
#include "TlsConfiguration.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentialInstaller.h"
#include "TlsHostCredentials.h"
#include "TlsPeerVerifier.h"
#include "VeyonConfiguration.h"

#include <algorithm>
#include <utility>

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Protocol = PkiEnrollmentProtocol;
using Phase = PkiEnrollmentClientState::Phase;
using Result = PkiEnrollmentClientState::Result;
using Backoff = PkiEnrollmentClientState::Backoff;

namespace {

std::optional<Certificate> leafOf(const QByteArray& certificateChainPem)
{
	const auto chain = Certificate::chainFromPem(certificateChainPem);
	if (chain.has_value() == false || chain->isEmpty())
	{
		return std::nullopt;
	}
	return chain->constFirst();
}

QString normalizedSerial(const Certificate& certificate)
{
	return TlsClientPolicy::normalizedSerialNumber(certificate.serialNumberHex());
}

// IPv4 for IPv4-mapped IPv6 addresses, without scope id
QHostAddress enrollmentClientHostAddress(const QHostAddress& address)
{
	bool isIpv4 = false;
	const auto ipv4 = address.toIPv4Address(&isIpv4);
	if (isIpv4)
	{
		return QHostAddress(ipv4);
	}
	auto normalized = address;
	normalized.setScopeId({});
	return normalized;
}

}



PkiEnrollmentClient::PkiEnrollmentClient(const Dependencies& dependencies) :
	m_dependencies(dependencies)
{
	if (m_dependencies.clock == nullptr)
	{
		m_dependencies.clock = []() { return QDateTime::currentDateTimeUtc(); };
	}
	if (m_dependencies.random == nullptr)
	{
		m_dependencies.random = []() { return QRandomGenerator::global()->generateDouble(); };
	}
	if (m_dependencies.hostName == nullptr)
	{
		m_dependencies.hostName = &PkiEnrollmentClient::defaultHostName;
	}
	if (m_dependencies.hostIdentity == nullptr)
	{
		m_dependencies.hostIdentity = &PkiEnrollmentClient::currentHostIdentity;
	}
	if (m_dependencies.monotonicClock == nullptr)
	{
		m_dependencies.monotonicClock = []() {
			static QElapsedTimer timer;
			if (timer.isValid() == false)
			{
				timer.start();
			}
			return timer.elapsed();
		};
	}
}



bool PkiEnrollmentClient::isAbandonedLockFile(const QLockFile& lock, const QString& lockFilePath)
{
	qint64 pid = 0;
	QString hostName;
	QString appName;
	if (lock.getLockInfo(&pid, &hostName, &appName))
	{
		return false;
	}

	const QFileInfo info(lockFilePath);
	// also a modification time in the future (clock set back after it was written), like QLockFile
	return info.exists() && qAbs(info.lastModified().secsTo(QDateTime::currentDateTimeUtc())) > AbandonedLockSeconds;
}



qint64 PkiEnrollmentClient::step(const VeyonConfiguration& configuration, bool force)
{
	m_now = m_dependencies.clock().toUTC();
	m_busy = false;

	const auto stateFilePath = State::filePath(configuration);

	// held until this step returns; only a dead process' lock is taken over (steps with HTTP
	// exchanges can take longer than any fixed stale time)
	const QString lockFilePath = stateFilePath + QStringLiteral(".lock");
	QLockFile stepLock(lockFilePath);
	stepLock.setStaleLockTime(0);
	auto locked = stepLock.tryLock(m_dependencies.stepLockTimeoutMs);
	if (locked == false && stepLock.error() == QLockFile::LockFailedError && isAbandonedLockFile(stepLock, lockFilePath))
	{
		// written incompletely (crash, power loss): never stale by its process id
		vWarning() << "tls: enrollment: removing the unreadable lock file" << lockFilePath;
		stepLock.removeStaleLockFile();
		locked = stepLock.tryLock(0);
	}
	if (locked == false)
	{
		if (stepLock.error() == QLockFile::LockFailedError)
		{
			if (m_lockWarningLogged == false &&
				qAbs(QFileInfo(lockFilePath).lastModified().secsTo(QDateTime::currentDateTimeUtc())) > AbandonedLockSeconds)
			{
				vWarning() << "tls: enrollment: the step of another process holds" << lockFilePath << "for a long time";
				m_lockWarningLogged = true;
			}
			vDebug() << "tls: enrollment: a step of another process is running";
			m_busy = true;
			return BusyRetrySeconds;
		}
		// e.g. the directory doesn't exist yet: nothing to protect
		if (m_lockWarningLogged == false)
		{
			vWarning() << "tls: enrollment: can't create" << lockFilePath << "- continuing without it";
			m_lockWarningLogged = true;
		}
	}
	else
	{
		m_lockWarningLogged = false;
	}

	// the file is re-read so that changes of another process (`veyon-cli tls enroll`, WP11f) are
	// taken over; the state of this instance is kept if the file is unchanged since it was last read
	// or written (also if it can't be written)
	const auto loadedState = State::load(stateFilePath);
	if (loadedState.has_value())
	{
		const auto fileJson = loadedState->toJson();
		if (m_hasState == false || fileJson != m_fileJson)
		{
			m_state = *loadedState;
		}
		m_fileJson = fileJson;
		m_stateFileWarningLogged = false;

		// the request id in the file of an earlier version: into the SecretStore, and rewrite the file
		if (loadedState->pendingId.isEmpty() == false && m_state.pendingId == loadedState->pendingId)
		{
			storePendingId();
			if (m_storedPendingId == m_state.pendingId)
			{
				m_fileJson.clear();
			}
		}
	}
	else
	{
		if (m_stateFileWarningLogged == false)
		{
			vWarning() << "tls: enrollment: can't read" << stateFilePath << (m_hasState ? "" : "- starting over");
			m_stateFileWarningLogged = true;
		}
		if (m_hasState == false)
		{
			m_state = {};
		}
		m_fileJson.clear();
	}
	m_hasState = true;

	if (TlsConfiguration::serverMode(configuration) == VeyonCore::TlsServerMode::Disabled)
	{
		setPhase(Phase::Inactive);
		setResult(Result::None, QStringLiteral("TLS is disabled"));
		return inactive(configuration);
	}

	if (m_dependencies.localAuthority)
	{
		const auto isCaHost = m_dependencies.localAuthority->isCaHost();
		if (isCaHost.has_value() == false)
		{
			// fail closed: the CA host must never enroll at another server
			setPhase(Phase::Failed);
			setResult(Result::LocalError, QStringLiteral("can't tell whether this is the CA host"));
			if (force || isDue())
			{
				retryAfter(Backoff::Network);
			}
			return save(configuration);
		}
		if (*isCaHost)
		{
			return localStep(configuration, force);
		}
	}

	const auto url = PkiEnrollmentHttpClient::parseUrl(configuration.tlsEnrollmentUrl());
	const auto caCertificatesPem = configuration.tlsCaCertificate().trimmed().toUtf8();
	const auto caCertificates = caCertificatesPem.isEmpty() ? std::nullopt : TlsClientPolicy::parseCaCertificates(caCertificatesPem);
	if (caCertificates.has_value() == false || url.has_value() == false)
	{
		setPhase(Phase::Inactive);
		setResult(Result::None, caCertificates.has_value() ? QStringLiteral("no valid enrollment URL") : QStringLiteral("no valid CA certificate"));
		if (m_state.isPending())
		{
			clearPending();
			dropNextKey();
		}
		return inactive(configuration);
	}

	// a new trust bundle (URL, token or CA) means a new attempt right away (06-pki.md §10)
	const auto token = readToken(configuration);
	QByteArray hashInput = configuration.tlsEnrollmentUrl().toUtf8();
	hashInput += '\n';
	auto tokenBytes = token.has_value() ? token->toUnprotectedByteArray() : QByteArray{};
	hashInput += tokenBytes;
	tokenBytes.fill(0);
	hashInput += '\n';
	hashInput += caCertificatesPem;
	const auto hash = Veyon::Crypto::Hash::sha256(hashInput);
	hashInput.fill(0);
	const auto configurationHash = hash.has_value() ? QString::fromLatin1(hash->toHex().left(32)) : QString{};
	// a token that exists but can't be read right now (transient SecretStore error) changes nothing
	auto tokenUnreadable = false;
	if (token.has_value() == false && configuration.tlsEnrollmentToken().isValid())
	{
		const auto exists = SecretStore::exists(configuration.tlsEnrollmentToken().key());
		tokenUnreadable = exists.has_value() == false || *exists;
	}
	if (tokenUnreadable == false && configurationHash != m_state.configurationHash)
	{
		// a request at the previous server (or with the previous token) is given up
		if (m_state.isPending())
		{
			vInfo() << "tls: enrollment: trust bundle changed, giving up request" << qUtf8Printable(m_state.pendingReference);
			clearPending();
			dropNextKey();
		}
		m_state.configurationHash = configurationHash;
		m_state.backoff = Backoff::None;
		m_state.attempt = 0;
		force = true;
	}

	if (force == false && isDue() == false)
	{
		return save(configuration);
	}

	auto policy = PkiEnrollmentHttpClient::serverPolicy(configuration);
	policy.caCertificates = *caCertificates;

	Installed installed;
	{
		const auto lock = TlsHostCredentialInstaller::lock();
		const auto recovery = lock ? TlsHostCredentialInstaller::recover(configuration) : TlsHostCredentialInstaller::Recovery::Failed;
		if (recovery == TlsHostCredentialInstaller::Recovery::Failed)
		{
			setPhase(Phase::Failed);
			setResult(Result::LocalError, QStringLiteral("can't access the host credentials"));
			retryAfter(Backoff::Network);
			return save(configuration);
		}
		installed = classify(configuration, policy, m_now);
		// an installation interrupted earlier is complete now: running servers may switch, but only
		// to a certificate of the CA (recover() also reports removed leftovers as completed)
		if (recovery == TlsHostCredentialInstaller::Recovery::Completed && installed.localError == false &&
			installed.leaf.has_value())
		{
			notifyInstalled();
		}
	}

	if (installed.localError)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't access the host credentials"));
		retryAfter(Backoff::Network);
		return save(configuration);
	}

	// whether the installed certificate is another computer's isn't decided yet (host name unknown,
	// or a new mismatch that has to last): a pending request and its key are kept and polled
	const auto keepPending = installed.foreignUndecided && installed.requestInstalled == false && m_state.isPending();

	if (installed.action == Action::None && keepPending == false)
	{
		// a request of an earlier attempt (e.g. installed by `veyon-cli tls enroll` meanwhile)
		if (m_state.isPending())
		{
			clearPending();
			dropNextKey();
		}
		m_state.renewalDeniedSerial.clear();
		m_state.renewalDenials = 0;
		m_state.renewalDeniedAt = 0;
		setPhase(Phase::Enrolled);
		setEnrolledResult(installed);
		m_state.backoff = Backoff::None;
		m_state.attempt = 0;
		m_state.nextAttempt = installed.nextCheck.toSecsSinceEpoch();
		return save(configuration);
	}

	const auto isRenewal = installed.action == Action::Renew;
	const auto renewedSerial = installed.leaf.has_value() ? normalizedSerial(*installed.leaf) : QString{};
	if (m_state.isPending() && keepPending == false && m_state.pendingRenewal != isRenewal)
	{
		clearPending();
		dropNextKey();
	}

	if (m_state.isPending() && restorePendingId() == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't read the id of the pending request"));
		retryAfter(Backoff::Network);
		return save(configuration);
	}

	m_state.lastAttempt = m_now.toSecsSinceEpoch();

	if (m_state.isPending())
	{
		poll(configuration, *url, policy, renewedSerial);
	}
	else if (isRenewal)
	{
		renew(configuration, *url, policy, *installed.leaf);
	}
	else
	{
		enroll(configuration, *url, policy);
	}

	return save(configuration);
}



qint64 PkiEnrollmentClient::localStep(const VeyonConfiguration& configuration, bool force)
{
	auto& authority = *m_dependencies.localAuthority;

	clearPending();
	m_state.configurationHash.clear();

	if (force == false && isDue() == false)
	{
		return save(configuration);
	}

	const auto caCertificate = authority.caCertificate();
	const auto revokedSerials = authority.revokedSerials(configuration.tlsRevokedSerials());
	if (caCertificate.has_value() == false || revokedSerials.has_value() == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't read the CA: %1").arg(authority.lastError()));
		retryAfter(Backoff::Network);
		return save(configuration);
	}

	// the certificate must be one of this CA (the enrollment listener uses it, 06-pki.md §6)
	TlsClientPolicy policy;
	policy.mode = VeyonCore::TlsClientMode::Required;
	policy.ipTargetPolicy = VeyonCore::TlsIpTargetPolicy::RequireIpSan;
	policy.caCertificates = {*caCertificate};
	for (const auto& serial : *revokedSerials)
	{
		const auto normalized = TlsClientPolicy::normalizedSerialNumber(serial);
		if (normalized.isEmpty() == false)
		{
			policy.revokedSerials.append(normalized);
		}
	}

	Installed installed;
	{
		const auto lock = TlsHostCredentialInstaller::lock();
		const auto recovery = lock ? TlsHostCredentialInstaller::recover(configuration) : TlsHostCredentialInstaller::Recovery::Failed;
		if (recovery == TlsHostCredentialInstaller::Recovery::Failed)
		{
			setPhase(Phase::Failed);
			setResult(Result::LocalError, QStringLiteral("can't access the host credentials"));
			retryAfter(Backoff::Network);
			return save(configuration);
		}
		installed = classify(configuration, policy, m_now);
		// an installation interrupted earlier is complete now: running servers may switch, but only
		// to a certificate of the CA (recover() also reports removed leftovers as completed)
		if (recovery == TlsHostCredentialInstaller::Recovery::Completed && installed.localError == false &&
			installed.leaf.has_value())
		{
			notifyInstalled();
		}
	}

	if (installed.localError)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't access the host credentials"));
		retryAfter(Backoff::Network);
		return save(configuration);
	}

	if (installed.action == Action::None)
	{
		m_localChain.clear();
		setPhase(Phase::Enrolled);
		setEnrolledResult(installed);
		m_state.backoff = Backoff::None;
		m_state.attempt = 0;
		m_state.nextAttempt = installed.nextCheck.toSecsSinceEpoch();
		return save(configuration);
	}

	setPhase(installed.action == Action::Renew ? Phase::Renewing : Phase::Enrolling);
	m_state.lastAttempt = m_now.toSecsSinceEpoch();

	// a new key like on every other host (maintainer decision Q1); a chain issued in an earlier step
	// whose installation failed is installed first instead of issuing another one (issue log)
	auto chain = m_localChain.isEmpty() ? std::optional<QByteArray>{} : std::optional<QByteArray>(m_localChain);
	if (chain.has_value() == false)
	{
		const auto key = nextKey();
		if (key.has_value())
		{
			rememberRequest(*key, currentHostName());
		}
		chain = key.has_value() ? authority.issueLocalHostCertificate(configuration, &*key) : std::nullopt;
		if (chain.has_value() == false)
		{
			setPhase(Phase::Failed);
			setResult(Result::LocalError, QStringLiteral("can't issue the local host certificate: %1").arg(authority.lastError()));
			retryAfter(Backoff::Network);
			return save(configuration);
		}
	}

	if (install(configuration, *chain, policy, true) == false)
	{
		// kept for the next step unless it doesn't fit; with the long backoff, so that a persistent
		// local error doesn't fill the issue log
		m_localChain = m_state.lastResult == Result::InvalidCertificate ? QByteArray{} : *chain;
		if (m_localChain.isEmpty())
		{
			dropNextKey();
		}
		setPhase(Phase::Failed);
		retryAfter(Backoff::Denied);
		return save(configuration);
	}
	m_localChain.clear();

	const auto leaf = leafOf(*chain);
	vInfo() << "tls: enrollment: installed the local host certificate" << (leaf ? normalizedSerial(*leaf) : QString{})
			<< "valid until" << (leaf ? leaf->notAfter().toString(Qt::ISODate) : QString{});
	setPhase(Phase::Enrolled);
	setResult(Result::Issued);
	m_state.backoff = Backoff::None;
	m_state.attempt = 0;
	retryIn(1);
	return save(configuration);
}



PkiEnrollmentClient::Installed PkiEnrollmentClient::classify(const VeyonConfiguration& configuration,
															 const TlsClientPolicy& policy, const QDateTime& now)
{
	Installed installed;
	installed.action = Action::Enroll;

	const auto status = TlsHostCredentials::status(configuration, now);
	if (status.keyChecked == false)
	{
		installed.localError = true;
		return installed;
	}
	// decided anew below; a certificate that isn't usable any more is not another computer's either
	auto wasForeign = std::exchange(m_state.foreignCertificate, false);
	const auto foreignSerial = std::exchange(m_state.foreignSerial, QString{});
	if (TlsHostCredentials::isUsable(status.error) == false || status.kind != TlsHostCredentials::CertificateKind::CaIssued)
	{
		return installed;
	}

	QByteArray certificateChainPem;
	if (TlsHostCredentials::readCertificateFile(status.certificateFilePath, certificateChainPem) !=
		TlsHostCredentials::FileState::Readable)
	{
		return installed;
	}
	const auto leaf = leafOf(certificateChainPem);
	if (leaf.has_value() == false)
	{
		return installed;
	}

	// chain, CA and revocation at a time within the validity period of the leaf; the period itself
	// is decided below
	const auto verificationTime = std::clamp(now, leaf->notBefore(), leaf->notAfter());
	QString reason;
	if (isAcceptableChain(certificateChainPem, leaf->publicKey(), policy, verificationTime, &reason) == false)
	{
		vDebug() << "tls: enrollment: the installed host certificate is not usable:" << reason;
		return installed;
	}

	// a certificate of another computer: a cloned disk image (every clone has the key of the
	// original) or a renamed computer
	// installed from a request of this client, also if the installation was completed by someone else
	// (TlsHostCredentialInstaller::recover() at service start)
	if (normalizedSerial(*leaf) != m_state.installedSerial && isRequestedKey(leaf->publicKey()))
	{
		recordInstalled(*leaf);
		installed.requestInstalled = true;
	}
	// found foreign earlier, also before a restart: only this certificate
	wasForeign = wasForeign && foreignSerial == normalizedSerial(*leaf);

	const auto foreign = checkForeignCertificate(*leaf, wasForeign);
	installed.foreignUndecided = foreign == ForeignCheck::Undecided || foreign == ForeignCheck::Mismatch;
	installed.foreignMismatch = foreign == ForeignCheck::Mismatch;
	if (foreign == ForeignCheck::Foreign)
	{
		const auto serial = normalizedSerial(*leaf);
		if (m_foreignCertificateLogged != serial)
		{
			vWarning() << "tls: enrollment: the installed host certificate" << serial << "for" << leaf->dnsNames()
					   << leaf->ipAddresses() << "belongs to another computer (cloned or renamed) - enrolling with a new key";
			m_foreignCertificateLogged = serial;
		}
		m_state.foreignCertificate = true;
		m_state.foreignSerial = serial;
		clearMismatch();
		return installed;
	}

	installed.leaf = leaf;

	if (now.toSecsSinceEpoch() > leaf->notAfter().toSecsSinceEpoch() + RenewalGraceSeconds)
	{
		return installed;
	}
	if (normalizedSerial(*leaf) == m_state.renewalDeniedSerial && m_state.renewalDenials >= State::MaximumRenewalDenials)
	{
		// enroll instead; a renewal the server refused (not one an administrator denied) is tried
		// again from time to time. A retried renewal that is pending now is polled like any other
		// (enrolling instead would give up its request and key). The enrollment has to be out of the
		// way first, since both use the same next key: no retry while an enrollment request is
		// pending, or while the answer to the last one is unknown (State::enrollmentUnanswered; the
		// server may have recorded the request, and the next enrollment attempt gets its stored answer)
		const auto deniedAt = m_state.renewalDeniedAt;
		const auto currentSeconds = now.toSecsSinceEpoch();
		const auto retryDue = deniedAt > 0 && (currentSeconds < deniedAt || currentSeconds >= deniedAt + RenewalDenialRetrySeconds);
		const auto renewalPending = m_state.isPending() && m_state.pendingRenewal;
		const auto enrollmentUndecided = m_state.isPending() || m_state.enrollmentUnanswered;
		if (renewalPending == false && (retryDue == false || enrollmentUndecided))
		{
			return installed;
		}
	}

	if (now.toSecsSinceEpoch() < leaf->notBefore().toSecsSinceEpoch() - ClockToleranceSeconds)
	{
		installed.action = Action::None;
		installed.clockSkew = true;
		installed.nextCheck = now.addSecs(ClockSkewCheckSeconds);
		return installed;
	}

	const auto renewal = renewalTime(*leaf, TlsConfiguration::enrollmentRenewBeforeDays(configuration));
	if (now >= renewal)
	{
		if (installed.foreignMismatch || (installed.foreignUndecided && isRecorded(*leaf) == false))
		{
			// not before it is decided whether the certificate is another computer's: a clone's
			// renewal would supersede the certificate of the computer it was cloned from, and one
			// without record would be recorded under the clone's name; only an unknown host name
			// (e.g. "localhost" for good) doesn't hold up the renewal of a recorded certificate
			installed.action = Action::None;
			installed.nextCheck = now.addSecs(NetworkBackoffMaximumSeconds);
			return installed;
		}
		installed.action = Action::Renew;
		return installed;
	}

	installed.action = Action::None;
	installed.nextCheck =
		std::min(renewal, now.addSecs(installed.foreignMismatch ? MismatchCheckSeconds : EnrolledCheckSeconds));
	return installed;
}



void PkiEnrollmentClient::enroll(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url,
								 const TlsClientPolicy& policy)
{
	setPhase(Phase::Enrolling);

	const auto token = readToken(configuration);
	auto tokenBytes = token.has_value() ? token->toUnprotectedByteArray() : QByteArray{};
	if (Protocol::isTokenSyntaxValid(tokenBytes) == false)
	{
		tokenBytes.fill(0);
		// without a token no enrollment attempt can be answered any more: don't hold up the renewal
		m_state.enrollmentUnanswered = false;
		setResult(Result::NoToken, QStringLiteral("no valid enrollment token"));
		retryAfter(Backoff::Closed);
		return;
	}

	const auto hostName = m_dependencies.hostName();
	if (hostName.isEmpty())
	{
		setResult(Result::LocalError, QStringLiteral("no valid host name"));
		retryAfter(Backoff::Closed);
		return;
	}

	const auto key = nextKey();
	const auto certificateRequest = key.has_value() ? CertificateRequest::create(*key, commonName(hostName)) : std::nullopt;
	if (key.has_value())
	{
		rememberRequest(*key, currentHostName());
	}
	if (certificateRequest.has_value() == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't create a key and a certificate request"));
		retryAfter(Backoff::Network);
		return;
	}

	Protocol::EnrollRequest request;
	request.token = std::move(tokenBytes);
	request.hostname = hostName;
	request.csr = certificateRequest->toPem();

	auto body = request.toJson();
	// until the server has answered (handleFailure(), handleResponse())
	m_state.enrollmentUnanswered = true;
	const auto result = m_dependencies.transport->exchange(configuration, url, {"POST", Protocol::EnrollPath, body});
	body.fill(0);
	request.token.fill(0);

	handleResponse(configuration, result, Protocol::Endpoint::Enroll, policy, {});
}



void PkiEnrollmentClient::renew(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url,
								const TlsClientPolicy& policy, const Certificate& leaf)
{
	setPhase(Phase::Renewing);

	std::optional<PrivateKey> currentKey;
	{
		const auto lock = TlsHostCredentialInstaller::lock();
		const auto currentKeyDer = lock ? SecretStore::read(TlsHostCredentials::PrivateKeySecret) : std::nullopt;
		currentKey = currentKeyDer.has_value() ? PrivateKey::fromPkcs8Der(*currentKeyDer) : std::nullopt;
	}
	const auto key = nextKey();
	const auto certificateRequest = key.has_value() ? CertificateRequest::create(*key, commonName(m_dependencies.hostName())) : std::nullopt;
	if (key.has_value())
	{
		// the renewed certificate belongs to the computer the current one was installed on
		rememberRequest(*key, isRecorded(leaf) ? m_state.installedHostName : currentHostName());
	}
	if (currentKey.has_value() == false || certificateRequest.has_value() == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't read the host key or create a certificate request"));
		retryAfter(Backoff::Network);
		return;
	}

	const auto challengeResult = m_dependencies.transport->exchange(configuration, url, {"GET", Protocol::ChallengePath});
	if (handleFailure(challengeResult, Protocol::Endpoint::Renew))
	{
		return;
	}

	const auto challengeObject = Protocol::parseJsonObject(challengeResult.response.body, Protocol::MaximumResponseBodySize);
	const auto challenge = challengeObject.has_value() ? Protocol::ChallengeResponse::fromJson(*challengeObject) : std::nullopt;
	const auto message = challenge.has_value() ? Protocol::renewalSignatureMessage(challenge->nonce, certificateRequest->toDer(), leaf.toDer()) : std::nullopt;
	if (message.has_value() == false)
	{
		setResult(Result::InvalidResponse, QStringLiteral("invalid challenge"));
		retryAfter(Backoff::Network);
		return;
	}

	const auto signature = currentKey->sign(*message);
	if (signature.has_value() == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't sign the renewal request"));
		retryAfter(Backoff::Network);
		return;
	}

	Protocol::RenewRequest request;
	request.certificate = leaf.toPem();
	request.csr = certificateRequest->toPem();
	request.nonce = challenge->nonce;
	request.signature = *signature;

	const auto result = m_dependencies.transport->exchange(configuration, url, {"POST", Protocol::RenewPath, request.toJson()});
	handleResponse(configuration, result, Protocol::Endpoint::Renew, policy, normalizedSerial(leaf));
}



void PkiEnrollmentClient::poll(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url,
							   const TlsClientPolicy& policy, const QString& renewedSerial)
{
	setPhase(Phase::Pending);

	const auto result = m_dependencies.transport->exchange(
		configuration, url, {"GET", Protocol::requestPath(m_state.pendingId).toLatin1()});
	handleResponse(configuration, result, Protocol::Endpoint::Request, policy, renewedSerial);
}



bool PkiEnrollmentClient::handleFailure(const PkiEnrollmentHttpClient::Result& result, Protocol::Endpoint endpoint)
{
	using Error = PkiEnrollmentHttpClient::Error;

	if (result.error != Error::None)
	{
		// a server that can't be verified is reachable, but not the enrollment server it should be
		const auto failure = result.error == Error::InvalidResponse ? Result::InvalidResponse : result.error == Error::Verification ? Result::Verification :
																																	  Result::Unreachable;
		setResult(failure, result.errorString);
		retryAfter(Backoff::Network);
		return true;
	}

	m_state.lastContact = m_now.toSecsSinceEpoch();

	const auto& response = result.response;
	if (response.statusCode == 200)
	{
		return false;
	}

	const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
	// assigned, not initialised by a conditional expression: GCC 14 -O2 reports the latter as
	// maybe-uninitialized (-Werror)
	std::optional<Protocol::ErrorCode> code;
	if (object.has_value())
	{
		code = Protocol::parseErrorDocument(*object);
	}

	// every refusal but an internal error is the answer to an enrollment request: nothing recorded
	if (endpoint == Protocol::Endpoint::Enroll &&
		(response.statusCode == 429 || (code.has_value() && *code != Protocol::ErrorCode::Internal)))
	{
		m_state.enrollmentUnanswered = false;
	}

	if (response.statusCode == 429 || code == Protocol::ErrorCode::RateLimited)
	{
		setResult(Result::RateLimited, QStringLiteral("rate limited by the enrollment server"));
		if (response.retryAfterSeconds.has_value())
		{
			// never earlier than asked for; the backoff of the previous attempts stays
			const auto delay = std::clamp<qint64>(*response.retryAfterSeconds, MinimumRetryAfterSeconds, MaximumRetryAfterSeconds);
			retryIn(delay + qint64(double(delay) * Jitter * std::clamp(m_dependencies.random(), 0.0, 1.0)));
		}
		else
		{
			retryAfter(Backoff::Network);
		}
		return true;
	}

	if (code == Protocol::ErrorCode::NotFound && endpoint == Protocol::Endpoint::Request)
	{
		// unknown or removed request: like denied, a new request with a new key
		return false;
	}

	if (code.has_value())
	{
		switch (*code)
		{
		case Protocol::ErrorCode::InvalidToken:
			setResult(Result::InvalidToken, QStringLiteral("the enrollment token was refused"));
			retryAfter(Backoff::Closed);
			return true;
		case Protocol::ErrorCode::EnrollmentClosed:
			setResult(Result::EnrollmentClosed, QStringLiteral("enrollment is closed"));
			retryAfter(Backoff::Closed);
			return true;
		case Protocol::ErrorCode::Internal:
			setResult(Result::ServerError, QStringLiteral("internal error of the enrollment server"));
			retryAfter(Backoff::Network);
			return true;
		case Protocol::ErrorCode::NotFound:
			setResult(Result::NotFound, QStringLiteral("not found"));
			retryAfter(Backoff::Closed);
			return true;
		case Protocol::ErrorCode::BadRequest:
		case Protocol::ErrorCode::Forbidden:
		case Protocol::ErrorCode::TooLarge:
		case Protocol::ErrorCode::RateLimited:
			break;
		}
		setResult(Result::BadRequest, QStringLiteral("request refused (%1)").arg(Protocol::errorCodeName(*code)));
		retryAfter(Backoff::Closed);
		return true;
	}

	if (response.statusCode >= 500)
	{
		setResult(Result::ServerError, QStringLiteral("HTTP status %1").arg(response.statusCode));
		retryAfter(Backoff::Network);
	}
	else if (response.statusCode == 413 || response.statusCode == 414 || response.statusCode == 431 ||
			 response.statusCode == 400)
	{
		// limits of QHttpServer (bare response without error document)
		setResult(Result::BadRequest, QStringLiteral("HTTP status %1").arg(response.statusCode));
		retryAfter(Backoff::Closed);
	}
	else
	{
		setResult(Result::InvalidResponse, QStringLiteral("HTTP status %1").arg(response.statusCode));
		retryAfter(Backoff::Network);
	}
	return true;
}



void PkiEnrollmentClient::handleResponse(const VeyonConfiguration& configuration,
										 const PkiEnrollmentHttpClient::Result& result, Protocol::Endpoint endpoint,
										 const TlsClientPolicy& policy, const QString& renewedSerial)
{
	if (handleFailure(result, endpoint))
	{
		return;
	}

	const auto isRenewal = endpoint == Protocol::Endpoint::Renew ||
		(endpoint == Protocol::Endpoint::Request && m_state.pendingRenewal);

	std::optional<Protocol::IssuanceResponse> response;
	if (result.response.statusCode == 200)
	{
		const auto object = Protocol::parseJsonObject(result.response.body, Protocol::MaximumResponseBodySize);
		response = object.has_value() ? Protocol::IssuanceResponse::fromJson(*object, endpoint) : std::nullopt;
		if (response.has_value() == false)
		{
			setResult(Result::InvalidResponse, QStringLiteral("invalid response"));
			retryAfter(Backoff::Network);
			return;
		}
	}
	else
	{
		// 404 for a pending request
		response = Protocol::IssuanceResponse{};
		response->state = Protocol::State::Expired;
	}

	switch (response->state)
	{
	case Protocol::State::Issued:
		if (install(configuration, response->certificateChain, policy, true) == false)
		{
			// the server returns the same chain for 7 days; nothing is dropped
			retryAfter(Backoff::Network);
			return;
		}
		clearPending();
		m_state.enrollmentUnanswered = false;
		m_state.renewalDeniedSerial.clear();
		m_state.renewalDenials = 0;
		m_state.renewalDeniedAt = 0;
		setPhase(Phase::Enrolled);
		setResult(Result::Issued);
		m_state.backoff = Backoff::None;
		m_state.attempt = 0;
		// the next step classifies the new certificate and schedules its renewal
		retryIn(1);
		return;

	case Protocol::State::Pending:
		m_state.enrollmentUnanswered = false;
		if (endpoint != Protocol::Endpoint::Request)
		{
			m_state.pendingId = response->id;
			m_state.pendingReference = response->id.left(State::PendingReferenceSize);
			storePendingId();
			m_state.pendingSince = m_now.toSecsSinceEpoch();
			m_state.pendingRenewal = endpoint == Protocol::Endpoint::Renew;
			vInfo() << "tls: enrollment:" << (m_state.pendingRenewal ? "renewal" : "request") << "pending, id"
					<< qUtf8Printable(shortId(m_state.pendingId));
		}
		setPhase(Phase::Pending);
		setResult(Result::Pending);
		retryAfter(Backoff::Pending);
		return;

	case Protocol::State::Denied:
	case Protocol::State::Expired:
		break;
	}

	const auto denied = response->state == Protocol::State::Denied;
	const auto deniedResult = denied ? Result::Denied : (result.response.statusCode == 200 ? Result::Expired : Result::NotFound);
	// the CA certifies a key only once (WP11c review): a new request always comes with a new key
	clearPending();
	dropNextKey();

	if (isRenewal && renewedSerial.isEmpty() == false)
	{
		if (m_state.renewalDeniedSerial != renewedSerial)
		{
			m_state.renewalDeniedSerial = renewedSerial;
			m_state.renewalDenials = 0;
			m_state.renewalDeniedAt = 0;
		}
		// a renewal request an administrator denied (GET /requests/<id>) is final; a direct refusal of
		// POST /renew is tried once more
		m_state.renewalDenials = endpoint == Protocol::Endpoint::Renew ?
			std::min(m_state.renewalDenials + 1, State::MaximumRenewalDenials) :
			State::MaximumRenewalDenials;
		m_state.renewalDeniedAt = endpoint == Protocol::Endpoint::Renew ? m_now.toSecsSinceEpoch() : 0;
		setPhase(Phase::Renewing);
		if (m_state.renewalDenials < State::MaximumRenewalDenials)
		{
			// e.g. the nonce got lost by a restart of the CA host's service: once more with a fresh
			// challenge
			setResult(deniedResult, QStringLiteral("renewal refused, retrying once"));
			retryAfter(Backoff::Network);
			return;
		}
		// enroll instead of renewing this certificate (it may be superseded or revoked); right away,
		// the current certificate stays in use meanwhile
		setResult(deniedResult, QStringLiteral("renewal refused again, enrolling with a new key"));
		m_state.backoff = Backoff::None;
		m_state.attempt = 0;
		retryIn(1);
		return;
	}

	setPhase(Phase::Enrolling);
	setResult(deniedResult, QStringLiteral("request refused, retrying with a new key later"));
	retryAfter(Backoff::Denied);
}



bool PkiEnrollmentClient::install(const VeyonConfiguration& configuration, const QByteArray& certificateChainPem,
								  const TlsClientPolicy& policy, bool nextKey)
{
	const auto lock = TlsHostCredentialInstaller::lock();
	if (lock == nullptr)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't lock the host credentials"));
		return false;
	}

	const auto keySecret = nextKey ? TlsHostCredentialInstaller::NextPrivateKeySecret : TlsHostCredentials::PrivateKeySecret;
	const auto keyDer = SecretStore::read(keySecret);
	const auto key = keyDer.has_value() ? PrivateKey::fromPkcs8Der(*keyDer) : std::nullopt;

	QString reason;
	if (key.has_value() == false ||
		isAcceptableChain(certificateChainPem, key->publicKey(), policy, m_now, &reason) == false)
	{
		vWarning() << "tls: enrollment: refusing the issued certificate:"
				   << (key.has_value() ? reason : QStringLiteral("no key for it"));
		setResult(Result::InvalidCertificate, QStringLiteral("the issued certificate is not acceptable: %1").arg(reason));
		return false;
	}

	if (const auto leaf = leafOf(certificateChainPem); leaf.has_value() && isCertificateForHost(*leaf, m_dependencies.hostIdentity()) == false)
	{
		// legitimate behind NAT, with a display name as directory name or with names edited on approval
		vInfo() << "tls: enrollment: the issued certificate for" << leaf->dnsNames() << leaf->ipAddresses()
				<< "doesn't name this computer by its host name or addresses - check its directory entry";
	}

	const auto result = nextKey ? TlsHostCredentialInstaller::installNextKey(configuration, certificateChainPem) : TlsHostCredentialInstaller::installForCurrentKey(configuration, certificateChainPem);
	auto installed = result == TlsHostCredentialInstaller::Result::Installed;
	if (result == TlsHostCredentialInstaller::Result::Failed &&
		TlsHostCredentialInstaller::recover(configuration) == TlsHostCredentialInstaller::Recovery::Completed)
	{
		// the steps written so far were completed: installed after all if key and chain are the new ones
		QByteArray installedChainPem;
		const auto installedKeyDer = SecretStore::read(TlsHostCredentials::PrivateKeySecret);
		const auto installedKey = installedKeyDer.has_value() ? PrivateKey::fromPkcs8Der(*installedKeyDer) : std::nullopt;
		installed = TlsHostCredentials::readCertificateFile(TlsHostCredentials::certificateFilePath(configuration),
															installedChainPem) == TlsHostCredentials::FileState::Readable &&
			installedChainPem == certificateChainPem && installedKey.has_value() &&
			installedKey->publicKey() == key->publicKey();
	}
	if (installed == false)
	{
		setPhase(Phase::Failed);
		setResult(Result::LocalError, QStringLiteral("can't install the issued certificate"));
		return false;
	}

	const auto leaf = leafOf(certificateChainPem);
	if (leaf.has_value())
	{
		recordInstalled(*leaf);
	}
	vInfo() << "tls: enrollment: installed host certificate" << (leaf ? normalizedSerial(*leaf) : QString{})
			<< "for" << (leaf ? leaf->dnsNames() : QStringList{}) << "valid until"
			<< (leaf ? leaf->notAfter().toString(Qt::ISODate) : QString{})
			<< "- used by newly started servers and servers without a verifiable certificate";
	notifyInstalled();
	return true;
}



void PkiEnrollmentClient::notifyInstalled()
{
	if (m_dependencies.installed)
	{
		m_dependencies.installed();
	}
}



std::optional<PrivateKey> PkiEnrollmentClient::nextKey()
{
	const auto lock = TlsHostCredentialInstaller::lock();
	if (lock == nullptr)
	{
		return std::nullopt;
	}

	const auto der = SecretStore::read(TlsHostCredentialInstaller::NextPrivateKeySecret);
	auto key = der.has_value() ? PrivateKey::fromPkcs8Der(*der) : std::nullopt;
	if (key.has_value() && key->algorithm() == KeyAlgorithm::EcP256)
	{
		return key;
	}

	if (der.has_value() == false)
	{
		const auto exists = SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret);
		if (exists.has_value() == false || *exists)
		{
			vWarning() << "tls: enrollment: can't read" << TlsHostCredentialInstaller::NextPrivateKeySecret;
			return std::nullopt;
		}
	}

	key = PrivateKey::generate(KeyAlgorithm::EcP256);
	const auto newDer = key.has_value() ? key->toPkcs8Der() : std::nullopt;
	if (newDer.has_value() == false || SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *newDer) == false)
	{
		vWarning() << "tls: enrollment: can't create a new host key";
		return std::nullopt;
	}

	return key;
}



void PkiEnrollmentClient::storePendingId()
{
	if (m_state.pendingId.isEmpty() || m_state.pendingId == m_storedPendingId)
	{
		return;
	}

	if (SecretStore::write(State::requestIdSecret(),
						   Veyon::Crypto::SecureBuffer::fromByteArray(m_state.pendingId.toLatin1())))
	{
		m_storedPendingId = m_state.pendingId;
	}
	else
	{
		// kept in memory: after a restart the request is sent again (same key, same answer)
		vWarning() << "tls: enrollment: can't write" << State::requestIdSecret();
	}
}



bool PkiEnrollmentClient::restorePendingId()
{
	if (m_state.pendingId.isEmpty() == false)
	{
		return true;
	}

	const auto secret = State::requestIdSecret();
	const auto stored = SecretStore::read(secret);
	if (stored.has_value() == false)
	{
		const auto exists = SecretStore::exists(secret);
		if (exists.has_value() == false || *exists)
		{
			return false;
		}
	}

	const auto id = stored.has_value() ? QString::fromLatin1(stored->toUnprotectedByteArray()) : QString{};
	if (PkiEnrollmentProtocol::isValidRequestId(id) == false || id.startsWith(m_state.pendingReference) == false)
	{
		// the next key is kept: sending the request again with it brings the same answer
		vWarning() << "tls: enrollment: the id of the pending request" << qUtf8Printable(m_state.pendingReference)
				   << "is missing - sending the request again";
		clearPending();
		return true;
	}

	m_state.pendingId = id;
	m_storedPendingId = id;
	return true;
}



void PkiEnrollmentClient::dropNextKey()
{
	const auto lock = TlsHostCredentialInstaller::lock();
	if (lock == nullptr || TlsHostCredentialInstaller::removeNextKey() == false)
	{
		vWarning() << "tls: enrollment: can't remove" << TlsHostCredentialInstaller::NextPrivateKeySecret;
	}
	// a request for it has no meaning any more
	m_state.enrollmentUnanswered = false;
}



void PkiEnrollmentClient::clearPending()
{
	if (m_state.isPending() && SecretStore::remove(State::requestIdSecret()) == false)
	{
		vWarning() << "tls: enrollment: can't remove" << State::requestIdSecret();
	}
	m_storedPendingId.clear();
	m_state.pendingId.clear();
	m_state.pendingReference.clear();
	m_state.pendingSince = 0;
	m_state.pendingRenewal = false;
}



std::optional<Veyon::Crypto::SecureBuffer> PkiEnrollmentClient::readToken(const VeyonConfiguration& configuration)
{
	const auto reference = configuration.tlsEnrollmentToken();
	if (reference.isValid() == false)
	{
		return std::nullopt;
	}
	auto token = SecretStore::read(reference.key());
	if (token.has_value() == false || token->isEmpty())
	{
		return std::nullopt;
	}
	return token;
}



QString PkiEnrollmentClient::commonName(const QString& hostName)
{
	const auto name = hostName.left(CertificateRequest::MaximumCommonNameSize);
	return name.isEmpty() ? QStringLiteral("Veyon host") : name;
}



void PkiEnrollmentClient::setPhase(Phase phase)
{
	if (m_state.phase != phase)
	{
		vInfo() << "tls: enrollment:" << qUtf8Printable(State::phaseName(m_state.phase)) << "->"
				<< qUtf8Printable(State::phaseName(phase));
		m_state.phase = phase;
		m_state.since = m_now.toSecsSinceEpoch();
	}
}



void PkiEnrollmentClient::setResult(Result result, const QString& error)
{
	const auto changed = m_state.lastResult != result || m_state.lastError != error;
	m_state.lastResult = result;
	m_state.lastError = error.left(State::MaximumErrorSize);

	if (result == Result::None || result == Result::Issued || result == Result::Pending)
	{
		return;
	}

	// repeated identical failures only at debug level
	if (changed)
	{
		vWarning() << "tls: enrollment:" << qUtf8Printable(State::resultName(result)) << "-" << error;
	}
	else
	{
		vDebug() << "tls: enrollment:" << qUtf8Printable(State::resultName(result)) << "-" << error;
	}
}



void PkiEnrollmentClient::retryAfter(Backoff backoff)
{
	if (m_state.backoff != backoff)
	{
		m_state.backoff = backoff;
		m_state.attempt = 0;
	}

	qint64 minimum = NetworkBackoffMinimumSeconds;
	qint64 maximum = NetworkBackoffMaximumSeconds;
	switch (backoff)
	{
	case Backoff::None:
	case Backoff::Network:
	case Backoff::Pending:
		break;
	case Backoff::Closed:
		maximum = ClosedBackoffMaximumSeconds;
		break;
	case Backoff::Denied:
		minimum = DeniedBackoffMinimumSeconds;
		maximum = DeniedBackoffMaximumSeconds;
		break;
	}

	auto delay = minimum;
	for (int i = 0; i < m_state.attempt && delay < maximum; ++i)
	{
		delay *= 2;
	}
	delay = std::min(delay, maximum);
	m_state.attempt = std::min(m_state.attempt + 1, State::MaximumAttempt);

	retryIn(jittered(delay));
}



qint64 PkiEnrollmentClient::inactive(const VeyonConfiguration& configuration)
{
	// unchanged state while inactive: enrollment.json is written once, not every minute, and not at
	// all on a host that never enrolled (no file, no directory just for it)
	m_state.nextAttempt = 0;
	m_state.backoff = Backoff::None;
	m_state.attempt = 0;
	if (QFileInfo::exists(State::filePath(configuration)))
	{
		(void)save(configuration);
	}
	return InactiveCheckSeconds;
}



void PkiEnrollmentClient::setEnrolledResult(const Installed& installed)
{
	if (installed.clockSkew)
	{
		setResult(Result::ClockSkew, QStringLiteral("the host certificate is not valid yet - check the clock"));
	}
	else if (m_state.lastResult == Result::ClockSkew)
	{
		setResult(Result::None);
	}
}



bool PkiEnrollmentClient::isDue() const
{
	const auto remaining = m_state.nextAttempt - m_now.toSecsSinceEpoch();
	// a time beyond the longest delay is left from a clock that went backwards
	return m_state.phase == Phase::Inactive || remaining <= 0 || remaining > MaximumDelaySeconds;
}



void PkiEnrollmentClient::retryIn(qint64 seconds)
{
	m_state.nextAttempt = m_now.toSecsSinceEpoch() + std::max<qint64>(1, seconds);
}



qint64 PkiEnrollmentClient::jittered(qint64 seconds)
{
	const auto factor = 1.0 + Jitter * (2.0 * std::clamp(m_dependencies.random(), 0.0, 1.0) - 1.0);
	return std::max<qint64>(1, qint64(double(seconds) * factor));
}



qint64 PkiEnrollmentClient::save(const VeyonConfiguration& configuration)
{
	const auto json = m_state.toJson();
	if (json != m_fileJson)
	{
		const auto path = State::filePath(configuration);
		if (m_state.save(path))
		{
			m_fileJson = json;
			m_failedJson.clear();
		}
		else if (json != m_failedJson)
		{
			vWarning() << "tls: enrollment: can't write" << path;
			m_failedJson = json;
		}
	}

	return std::max<qint64>(1, m_state.nextAttempt - m_now.toSecsSinceEpoch());
}



QString PkiEnrollmentClient::defaultHostName()
{
	const auto identity = currentHostIdentity();
	for (const auto& name : {identity.fullyQualifiedDomainName, identity.hostName})
	{
		const auto normalized = TlsPeerVerifier::normalizedHost(name);
		if (normalized.isEmpty() == false && QHostAddress(normalized).isNull() &&
			normalized.size() <= Protocol::MaximumHostnameSize)
		{
			return normalized;
		}
	}
	return {};
}



TlsDefaultHostCertificate::HostIdentity PkiEnrollmentClient::currentHostIdentity()
{
	auto identity = TlsDefaultHostCertificate::currentHostIdentity();
	// HostAddress::localFQDN() keeps the name of the start of the process (e.g. still "localhost"
	// before DHCP has set the host name)
	identity.fullyQualifiedDomainName = HostAddress::resolveLocalFQDN();
	return identity;
}



bool PkiEnrollmentClient::isUnknownHostName(const QString& hostName)
{
	const auto normalized = TlsPeerVerifier::normalizedHost(hostName);
	if (normalized.isEmpty() || QHostAddress(normalized).isNull() == false)
	{
		return true;
	}
	static const QStringList placeholders{QStringLiteral("localhost"), QStringLiteral("localhost4"),
										  QStringLiteral("localhost6"), QStringLiteral("ip6-localhost"),
										  QStringLiteral("ip6-loopback"), QStringLiteral("localdomain"),
										  QStringLiteral("(none)")};
	return placeholders.contains(normalized.section(QLatin1Char('.'), 0, 0));
}



QStringList PkiEnrollmentClient::knownHostNames(const TlsDefaultHostCertificate::HostIdentity& identity) const
{
	QStringList names;
	for (const auto& name : {m_dependencies.hostName(), identity.fullyQualifiedDomainName, identity.hostName})
	{
		const auto recordable = recordableHostName(name);
		if (recordable.isEmpty() == false && isUnknownHostName(recordable) == false && names.contains(recordable) == false)
		{
			names.append(recordable);
		}
	}
	return names;
}



PkiEnrollmentClient::ForeignCheck PkiEnrollmentClient::checkForeignCertificate(const Certificate& leaf, bool wasForeign)
{
	const auto serial = normalizedSerial(leaf);
	auto identity = m_dependencies.hostIdentity();
	const auto hostNames = knownHostNames(identity);

	// a mismatch makes a certificate foreign only once it has lasted; one found foreign earlier
	// (enrollment.json, also before a restart) stays foreign while the mismatch holds
	const auto mismatch = [&]() {
		return wasForeign || isPersistentMismatch(serial, hostNames.isEmpty() ? QString{} : hostNames.constFirst()) ? ForeignCheck::Foreign : ForeignCheck::Mismatch;
	};

	// installed by this client: only a change of the host name counts, never the names and addresses
	// of the certificate (the server takes them from the directory: NAT addresses, display names,
	// names edited on approval, addresses that are missing for a moment)
	if (serial == m_state.installedSerial && m_state.installedHostName.isEmpty() == false)
	{
		if (hostNames.isEmpty())
		{
			// no usable host name right now (e.g. "localhost" before DHCP has set it): no decision
			return wasForeign ? ForeignCheck::Foreign : ForeignCheck::Undecided;
		}
		for (const auto& hostName : hostNames)
		{
			if (isSameHostName(hostName, m_state.installedHostName))
			{
				clearMismatch();
				return ForeignCheck::NotForeign;
			}
		}
		return mismatch();
	}

	// installed before this record existed, or by something else: its names
	if (isUnknownHostName(identity.hostName))
	{
		identity.hostName.clear();
	}
	if (isUnknownHostName(identity.fullyQualifiedDomainName))
	{
		identity.fullyQualifiedDomainName.clear();
	}
	if (isCertificateForHost(leaf, identity))
	{
		clearMismatch();
		if (hostNames.isEmpty() == false)
		{
			if (serial != m_state.installedSerial)
			{
				// installed by something else: shown with its time of issue, never with the time of
				// an earlier answer of the enrollment server (the fallback for states of earlier builds)
				m_state.installedAt = std::max<qint64>(leaf.notBefore().toSecsSinceEpoch(), 1);
			}
			m_state.installedSerial = serial;
			m_state.installedHostName = hostNames.constFirst();
		}
		return ForeignCheck::NotForeign;
	}

	return mismatch();
}



bool PkiEnrollmentClient::isPersistentMismatch(const QString& serial, const QString& hostName)
{
	// the uptime between the steps of this process that saw the mismatch, summed over restarts in
	// enrollment.json (a computer running for less than the period at a time decides as well); a
	// monotonic clock: setting the clock (NTP after boot) doesn't shorten the period
	const auto now = m_dependencies.monotonicClock();
	// the host name by its first label (isSameHostName()): the domain arriving later (DHCP)
	// doesn't start it again
	if (m_state.mismatchSerial != serial || isSameHostName(m_state.mismatchHostName, hostName) == false)
	{
		m_state.mismatchSerial = serial;
		m_state.mismatchHostName = hostName;
		m_state.mismatchSeconds = 0;
		m_state.mismatchSteps = 0;
		m_mismatchSeenAt = now;
	}
	else if (m_mismatchSeenAt.has_value() == false || now < *m_mismatchSeenAt)
	{
		// first step of this process: the time before it isn't known to be uptime with the mismatch
		m_mismatchSeenAt = now;
	}
	else
	{
		const auto seconds = (now - *m_mismatchSeenAt) / 1000;
		m_state.mismatchSeconds = qMin(m_state.mismatchSeconds + seconds, State::MaximumMismatchSeconds);
		// whole seconds only: the remainder counts towards the next step
		*m_mismatchSeenAt += seconds * 1000;
	}
	m_state.mismatchSteps = qMin(m_state.mismatchSteps + 1, State::MaximumMismatchSteps);

	return m_state.mismatchSteps >= ForeignCertificateSteps && m_state.mismatchSeconds >= ForeignCertificateSeconds;
}



void PkiEnrollmentClient::clearMismatch()
{
	m_state.mismatchSerial.clear();
	m_state.mismatchHostName.clear();
	m_state.mismatchSeconds = 0;
	m_state.mismatchSteps = 0;
	m_mismatchSeenAt.reset();
}



void PkiEnrollmentClient::rememberRequest(const PrivateKey& key, const QString& hostName)
{
	m_state.requestedKey = QString::fromLatin1(key.publicKey().spkiSha256().toHex());
	m_state.requestedHostName = hostName;
}



QString PkiEnrollmentClient::currentHostName() const
{
	const auto hostNames = knownHostNames(m_dependencies.hostIdentity());
	return hostNames.isEmpty() ? QString{} : hostNames.constFirst();
}



bool PkiEnrollmentClient::isRecorded(const Certificate& leaf) const
{
	return m_state.installedHostName.isEmpty() == false && normalizedSerial(leaf) == m_state.installedSerial;
}



bool PkiEnrollmentClient::isRequestedKey(const Veyon::Crypto::PublicKey& key) const
{
	return m_state.requestedKey.isEmpty() == false &&
		m_state.requestedKey == QString::fromLatin1(key.spkiSha256().toHex());
}



void PkiEnrollmentClient::recordInstalled(const Certificate& leaf)
{
	// the host name the request was sent under; for a certificate of another request (e.g.
	// `veyon-cli tls enroll`) the current one
	QString hostName;
	if (isRequestedKey(leaf.publicKey()))
	{
		hostName = m_state.requestedHostName;
		m_state.requestedKey.clear();
		m_state.requestedHostName.clear();
	}
	else
	{
		const auto hostNames = knownHostNames(m_dependencies.hostIdentity());
		hostName = hostNames.isEmpty() ? QString{} : hostNames.constFirst();
	}

	if (hostName.isEmpty() == false)
	{
		m_state.installedHostName = hostName;
	}
	else if (m_state.foreignCertificate || m_state.installedSerial.isEmpty())
	{
		// no usable host name: a renewal keeps the name of the earlier certificate, a certificate
		// replacing another computer's stays without record (checked by its names)
		m_state.installedHostName.clear();
	}
	m_state.installedSerial = normalizedSerial(leaf);
	m_state.installedAt = m_now.toSecsSinceEpoch();
	m_state.foreignCertificate = false;
	m_state.foreignSerial.clear();
	clearMismatch();
}



QString PkiEnrollmentClient::recordableHostName(const QString& hostName)
{
	const auto normalized = TlsPeerVerifier::normalizedHost(hostName);
	if (normalized.size() > Protocol::MaximumHostnameSize)
	{
		return {};
	}
	for (const auto c : normalized)
	{
		if (c.unicode() <= 0x20 || c.unicode() > 0x7e)
		{
			return {};
		}
	}
	return normalized;
}



bool PkiEnrollmentClient::isSameHostName(const QString& name, const QString& otherName)
{
	// the first labels: a host name with or without its domain (like the name binding, 06-pki.md §7)
	const auto firstLabel = [](const QString& hostName) {
		return TlsPeerVerifier::normalizedHost(hostName).section(QLatin1Char('.'), 0, 0);
	};
	return firstLabel(name) == firstLabel(otherName);
}



bool PkiEnrollmentClient::isCertificateForHost(const Certificate& certificate,
											   const TlsDefaultHostCertificate::HostIdentity& identity)
{
	QStringList hostNames;
	for (const auto& name : {identity.hostName, identity.fullyQualifiedDomainName})
	{
		const auto normalized = TlsPeerVerifier::normalizedHost(name);
		if (normalized.isEmpty() == false && QHostAddress(normalized).isNull())
		{
			hostNames.append(normalized);
		}
	}
	QList<QHostAddress> hostAddresses;
	for (const auto& address : identity.ipAddresses)
	{
		hostAddresses.append(enrollmentClientHostAddress(address));
	}
	if (hostNames.isEmpty() && hostAddresses.isEmpty())
	{
		return true;
	}

	const auto firstLabel = [](const QString& name) { return name.section(QLatin1Char('.'), 0, 0); };
	for (const auto& dnsName : certificate.dnsNames())
	{
		const auto name = TlsPeerVerifier::normalizedHost(dnsName);
		for (const auto& hostName : std::as_const(hostNames))
		{
			if (name.isEmpty() == false &&
				(name == hostName ||
				 (name.contains(QLatin1Char('.')) == false && hostName.contains(QLatin1Char('.')) && firstLabel(hostName) == name) ||
				 (hostName.contains(QLatin1Char('.')) == false && name.contains(QLatin1Char('.')) && firstLabel(name) == hostName)))
			{
				return true;
			}
		}
	}

	for (const auto& address : certificate.ipAddresses())
	{
		if (hostAddresses.contains(enrollmentClientHostAddress(address)))
		{
			return true;
		}
	}

	return false;
}



QDateTime PkiEnrollmentClient::renewalTime(const Certificate& certificate, int renewBeforeDays)
{
	const auto lifetime = certificate.notBefore().secsTo(certificate.notAfter());
	// a short validity (TLS/Enrollment/CertValidityDays of the CA host) must not make a certificate
	// due right after its issuance
	const auto lead = std::min<qint64>(qint64(renewBeforeDays) * 24 * 60 * 60, std::max<qint64>(0, lifetime / 2));
	return certificate.notAfter().addSecs(-lead);
}



bool PkiEnrollmentClient::isAcceptableChain(const QByteArray& certificateChainPem, const Veyon::Crypto::PublicKey& key,
											const TlsClientPolicy& policy, const QDateTime& time, QString* reason)
{
	const auto refuse = [reason](const QString& text) {
		if (reason)
		{
			*reason = text;
		}
		return false;
	};

	if (certificateChainPem.size() > Certificate::MaximumPemSize)
	{
		return refuse(QStringLiteral("chain too large"));
	}
	const auto chain = Certificate::chainFromPem(certificateChainPem);
	if (chain.has_value() == false || chain->isEmpty() || chain->size() > Certificate::MaximumChainLength)
	{
		return refuse(QStringLiteral("invalid certificate chain"));
	}

	const auto& leaf = chain->constFirst();
	if (leaf.publicKey().isNull() || leaf.publicKey() != key)
	{
		return refuse(QStringLiteral("the certificate does not belong to the key"));
	}
	if (leaf.isCa())
	{
		return refuse(QStringLiteral("CA certificate"));
	}

	// name check against one of its own names: what is verified here is the chain, the CA, the
	// validity, serverAuth and revocation
	TlsPeerVerifier::Target target;
	const auto dnsNames = leaf.dnsNames();
	const auto ipAddresses = leaf.ipAddresses();
	if (dnsNames.isEmpty() == false)
	{
		target.host = TlsPeerVerifier::normalizedHost(dnsNames.constFirst());
	}
	else if (ipAddresses.isEmpty() == false)
	{
		target.host = ipAddresses.constFirst().toString();
	}
	if (target.host.isEmpty())
	{
		return refuse(QStringLiteral("no usable subjectAltName"));
	}

	auto verifierPolicy = policy;
	verifierPolicy.mode = VeyonCore::TlsClientMode::Required;
	verifierPolicy.pins.clear();
	verifierPolicy.hasIgnoredPinEntries = false;
	verifierPolicy.acceptEphemeralHostKey = false;
	verifierPolicy.ipTargetPolicy = VeyonCore::TlsIpTargetPolicy::RequireIpSan;
	if (verifierPolicy.hasCaCertificates() == false)
	{
		return refuse(QStringLiteral("no CA certificate"));
	}

	QList<QSslCertificate> sslChain;
	for (const auto& certificate : *chain)
	{
		sslChain.append(certificate.toQSslCertificate());
	}

	const auto result = TlsPeerVerifier(verifierPolicy).verify(sslChain, {}, target, time);
	if (result.status != TlsPeerVerifier::Status::Verified)
	{
		return refuse(result.reason.isEmpty() ? tlsErrorCode(result.error) : result.reason);
	}

	return true;
}



QString PkiEnrollmentClient::shortId(const QString& id)
{
	return id.left(8) + QStringLiteral("…");
}



PkiEnrollmentHttpTransport::PkiEnrollmentHttpTransport(const DirectoryHostNameResolver& directoryHostNameResolver) :
	m_directoryHostNameResolver(directoryHostNameResolver)
{
}



PkiEnrollmentHttpClient::Result PkiEnrollmentHttpTransport::exchange(const VeyonConfiguration& configuration,
																	 const PkiEnrollmentHttpClient::Url& url,
																	 const PkiEnrollmentHttpClient::Request& request)
{
	return PkiEnrollmentHttpClient(endpoint(configuration, url, m_directoryHostNameResolver)).exchange(request);
}



PkiEnrollmentHttpClient::Endpoint PkiEnrollmentHttpTransport::endpoint(const VeyonConfiguration& configuration,
																	   const PkiEnrollmentHttpClient::Url& url,
																	   const DirectoryHostNameResolver& directoryHostNameResolver)
{
	PkiEnrollmentHttpClient::Endpoint endpoint;
	endpoint.host = url.host;
	endpoint.port = url.port;
	endpoint.policy = PkiEnrollmentHttpClient::serverPolicy(configuration);
	endpoint.target.host = url.host;
	endpoint.target.addressIsAuthoritative = true;

	const QHostAddress address(url.host);
	if (address.isNull() ||
		TlsConfiguration::enrollmentServerNameCheck(configuration) != VeyonCore::TlsEnrollmentServerNameCheck::IpTargetPolicy)
	{
		return endpoint;
	}

	switch (endpoint.policy.ipTargetPolicy)
	{
	case VeyonCore::TlsIpTargetPolicy::RequireIpSan:
		break;
	case VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname:
		if (directoryHostNameResolver)
		{
			endpoint.target.directoryHostName = TlsPeerVerifier::normalizedDirectoryHostName(directoryHostNameResolver(address));
		}
		break;
	case VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithReverseDnsHostname:
	{
		// forward-confirmed reverse DNS name (05-tls.md §5.2), as VncClientTransport
		const auto reverseName = QHostInfo::fromName(url.host).hostName();
		if (reverseName.isEmpty() == false && QHostAddress(reverseName).isNull() &&
			QHostInfo::fromName(reverseName).addresses().contains(address))
		{
			endpoint.target.confirmedReverseDnsHostName = reverseName;
		}
		break;
	}
	}

	return endpoint;
}
