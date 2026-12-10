// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QHash>
#include <QHostAddress>

#include "PkiAuthority.h"
#include "PkiNameBinding.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <deque>
#include <functional>

// Request handling of the enrollment server (06-pki.md §6–§9) without the HTTP layer: validation,
// token check, idempotency, name binding, classification, policy, issuance, renewal, nonces and the
// rate limits of the CA host (WP11c F16). Not thread-safe: the server calls it from its single
// worker thread, which also owns the PkiAuthority instance (one CA operation at a time).
//
// Order of POST /enroll (05 design §7.1): parse → CSR key policy → hostname → token (401) →
// idempotent answer for a key with a stored request (WP11c F14) → policy Closed / window (403) →
// key certified already (WP11c N2: denied) → rate limits (429) → name binding (§7) →
// classification (PkiAuthority::classify(), WP11c F5) → reset-host pre-approval / Auto / pending →
// record (pki/requests).
class PkiEnrollmentHandler
{
public:
	using Clock = std::function<QDateTime()>;
	using Protocol = PkiEnrollmentProtocol;

	struct Settings
	{
		PkiNameBinding::Options nameBinding;
		int validityDays = PkiAuthority::DefaultValidityDays; // TLS/Enrollment/CertValidityDays
		QStringList configuredRevokedSerials;				  // TLS/RevokedSerials (WP11c F9)
		// TLS/Enrollment/SuggestSourceAddressForUnknownHosts: pending requests of unknown hosts
		// propose the source address as IP SAN (static addressing without DNS); off by default,
		// since a DHCP address may belong to another host soon
		bool suggestSourceAddressForUnknownHosts = false;
	};

	// rate limits and growth bounds (maintainer decision Q4 of WP11d)
	static constexpr int MaximumNonces = 1024;
	static constexpr int MaximumNoncesPerSource = 4;
	static constexpr int MaximumEnrollmentsPerSourcePerHour = 10;
	static constexpr int MaximumAutomaticIssuancesPerSourcePerDay = 4;
	static constexpr int MaximumAutomaticIssuancesPerDay = 2000;
	static constexpr int MaximumTrackedSources = 4096;
	static constexpr int IssueLogAutomaticIssuanceLimitPercent = 90;
	static constexpr int IssueLogWarningPercent = 80;
	static constexpr qint64 RenewalNotBeforeToleranceSeconds = 5 * 60;
	static constexpr qint64 RenewalGraceSeconds = 180LL * 24 * 60 * 60; // 06-pki.md §9
	static constexpr qint64 TheftAlarmSeconds = 24 * 60 * 60;
	static constexpr qint64 HourSeconds = 60 * 60;
	static constexpr qint64 DaySeconds = 24 * 60 * 60;
	static constexpr int DirectoryRetrySeconds = 60;

	struct Response
	{
		int status = 200;
		QByteArray body;
		int retryAfter = 0;			// seconds, for 429
		bool authFailed = false;	// invalid token or failed renewal proof: back off (ConnectionLimiter)
		bool authSucceeded = false; // valid token or renewal proof: resets the backoff of the address
	};

	PkiEnrollmentHandler(PkiAuthority& authority, PkiNameResolver& resolver, const Settings& settings,
						 const Clock& clock = {});

	void setSettings(const Settings& settings)
	{
		m_settings = settings;
	}

	Response status();
	Response enroll(const QByteArray& body, const QHostAddress& source);
	Response request(const QString& id, const QHostAddress& source);
	Response challenge(const QHostAddress& source);
	Response renew(const QByteArray& body, const QHostAddress& source);

	static Response error(Protocol::ErrorCode code, const QString& message, int retryAfter = 0);

	// accepted CSR keys (06-pki.md §9 step 4; Ed25519 is reserved for 5.0)
	static bool isAcceptedKey(const Veyon::Crypto::PublicKey& key);

private:
	using Endpoint = Protocol::Endpoint;

	struct Nonce
	{
		QByteArray value;
		QString source;
		qint64 expiresAt = 0;
	};

	qint64 now() const;
	static Response issuance(const Protocol::IssuanceResponse& response, Endpoint endpoint);
	static Response denied(Endpoint endpoint);
	Response internalError(const QString& reason);

	// the stored answer of a key with a request (F14); std::nullopt if there is none
	std::optional<Response> storedAnswer(const PkiRequest& request, const QString& id, Endpoint endpoint);

	// sliding windows of timestamps per source; prune() drops entries older than the window
	static void prune(std::deque<qint64>& events, qint64 since);
	bool isEnrollmentRateExceeded(const QString& source);
	void uncountEnrollment(const QString& source);
	bool isAutomaticIssuanceAllowed(const QString& source);
	void recordAutomaticIssuance(const QString& source);
	bool isIssueLogNearlyFull(const PkiIssueLog& log) const;

	// adds the request (pending or issued) to pki/requests; the request id, empty on errors,
	// std::nullopt if a limit is reached
	std::optional<QString> recordRequest(PkiRequest& request);

	enum class RenewDenial {
		Unverified,	 // before the proof of possession (nonce, certificate state)
		ProofFailed, // forged certificate or invalid signature
		AfterProof,	 // valid proof, refused for the state of the certificate or the new key
	};
	Response renewDenied(const QString& serial, const QString& reason, const QString& source, RenewDenial denial);
	void checkRenewalTheft(const QStringList& names, const QString& source);

	PkiAuthority& m_authority;
	PkiNameResolver& m_resolver;
	Settings m_settings;
	Clock m_clock;

	std::deque<Nonce> m_nonces;
	QHash<QString, std::deque<qint64>> m_enrollments;
	QHash<QString, std::deque<qint64>> m_automaticIssuancesPerSource;
	std::deque<qint64> m_automaticIssuances;
	bool m_issueLogWarningLogged = false;
	std::optional<Veyon::Crypto::PublicKey> m_tokenKey;
	qint64 m_tokenKeyGeneration = -1;
	bool m_tokenKeyReloaded = false;
};
