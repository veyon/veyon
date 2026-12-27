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
	// milliseconds of a monotonic clock (QElapsedTimer by default)
	using MonotonicClock = std::function<qint64()>;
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
		// whether an address belongs to the CA host (enrollment requests from it are refused);
		// empty: loopback or an address of a local network interface (isLocalAddress())
		std::function<bool(const QHostAddress&)> isLocalAddress;
	};

	// rate limits and growth bounds (maintainer decision Q4 of WP11d)
	static constexpr int MaximumNonces = 1024;
	static constexpr int MaximumNoncesPerSource = 4;
	static constexpr int MaximumEnrollmentsPerSourcePerHour = 10;
	static constexpr int MaximumAutomaticIssuancesPerSourcePerDay = 4;
	static constexpr int MaximumAutomaticIssuancesPerDay = 2000;
	static constexpr int MaximumTrackedSources = 4096;
	// per IPv6 /64 or link (PkiRequestStore::prefixKey()), besides the per-address limits: a host
	// chooses its IPv6 interface identifiers freely, a classroom shares one prefix
	static constexpr int MaximumNoncesPerPrefix = 32 * MaximumNoncesPerSource;
	static constexpr int MaximumEnrollmentsPerPrefixPerHour = 64 * MaximumEnrollmentsPerSourcePerHour;
	static constexpr int MaximumAutomaticIssuancesPerPrefixPerDay = 64 * MaximumAutomaticIssuancesPerSourcePerDay;
	static constexpr int MaximumTrackedPrefixes = 1024;
	static constexpr int IssueLogAutomaticIssuanceLimitPercent = 90;
	static constexpr int IssueLogWarningPercent = PkiIssueLog::WarningUsagePercent;
	static constexpr qint64 RenewalNotBeforeToleranceSeconds = 5 * 60;
	static constexpr qint64 RenewalGraceSeconds = 180LL * 24 * 60 * 60; // 06-pki.md §9
	static constexpr qint64 TheftAlarmSeconds = 24 * 60 * 60;
	// repeated renewals with the key of a superseded certificate: the alarm is logged at once,
	// then at most hourly per serial; the alarm in pki/state is updated at most every 10 minutes
	// (lastTime, count), unless it has been acknowledged
	static constexpr qint64 KeyTheftAlarmLogSeconds = 60 * 60;
	static constexpr qint64 KeyTheftAlarmWriteSeconds = 10 * 60;
	static constexpr int MaximumThrottledKeyTheftAlarms = 64;
	// a renewal earlier than the enrollment client ever renews (renewalEarliestTime()) is answered
	// with 429/Retry-After, never denied (two denials make the client request a replacement)
	static constexpr qint64 RenewalEarlinessMarginSeconds = 7LL * 24 * 60 * 60;
	// renewals per name set (issue-log entries of the names with approver "renew") and in total;
	// the client renews about twice per certificate lifetime (at least 30 days, 06-pki.md §11.2)
	static constexpr int MaximumRenewalsPerNames = 4;
	static constexpr qint64 RenewalsPerNamesPeriodSeconds = 30LL * 24 * 60 * 60;
	static constexpr int MaximumRenewalsPerDay = 2000;
	static constexpr qint64 HourSeconds = 60 * 60;
	static constexpr qint64 DaySeconds = 24 * 60 * 60;
	static constexpr int DirectoryRetrySeconds = 60;
	static constexpr qint64 InternalErrorWarningSeconds = 60;

	struct Response
	{
		int status = 200;
		QByteArray body;
		int retryAfter = 0;			// seconds, for 429
		bool authFailed = false;	// invalid token or failed renewal proof: back off (ConnectionLimiter)
		bool authSucceeded = false; // valid token or renewal proof: resets the backoff of the address
	};

	// clock: time of records, tokens and certificates; monotonicClock: the limits kept in memory
	// (nonces, enrollments and automatic issuances per source), which a clock set forward or back
	// must neither lift nor extend
	PkiEnrollmentHandler(PkiAuthority& authority, PkiNameResolver& resolver, const Settings& settings,
						 const Clock& clock = {}, const MonotonicClock& monotonicClock = {});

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

	// the earliest time the server accepts a renewal of the certificate: the client renews at
	// notAfter - min(TLS/Enrollment/RenewBeforeDays, lifetime / 2) (PkiEnrollmentClient::renewalTime()),
	// so never before half the lifetime; minus a margin of a quarter of the lifetime, at most
	// RenewalEarlinessMarginSeconds, for clocks ahead of the CA host's clock
	static qint64 renewalEarliestTime(const Veyon::Crypto::Certificate& certificate);

	// loopback or an address of a network interface of this computer
	static bool isLocalAddress(const QHostAddress& address);

	// accepted CSR keys (06-pki.md §9 step 4; Ed25519 is reserved for 5.0)
	static bool isAcceptedKey(const Veyon::Crypto::PublicKey& key);

private:
	using Endpoint = Protocol::Endpoint;

	struct Nonce
	{
		QByteArray value;
		QString source;
		QString prefix;
		qint64 expiresAt = 0; // monotonicNow()
	};

	// what the per-source limits count: the normalized address and its prefix
	// (PkiRequestStore::prefixKey(), empty for IPv4)
	struct LimitKeys
	{
		QString address;
		QString prefix;
	};
	static LimitKeys limitKeys(const QHostAddress& source);
	using EventTable = QHash<QString, std::deque<qint64>>;
	// whether one more event of key fits into its window (limit) and the table of tracked keys
	// (maximumTracked; fails closed instead of forgetting other keys)
	static bool hasRoom(EventTable& table, const QString& key, qint64 since, int limit, int maximumTracked);

	qint64 now() const;
	// seconds of the monotonic clock
	qint64 monotonicNow() const;
	static Response issuance(const Protocol::IssuanceResponse& response, Endpoint endpoint);
	static Response denied(Endpoint endpoint);
	// approver of renewals in the issue log
	static QString renewApprover()
	{
		return QStringLiteral("renew");
	}
	Response internalError(const QString& reason);

	// the stored answer of a key with a request (F14); std::nullopt if there is none
	std::optional<Response> storedAnswer(const PkiRequest& request, const QString& id, Endpoint endpoint);

	// sliding windows of timestamps per address and per prefix; prune() drops entries older than
	// the window
	static void prune(std::deque<qint64>& events, qint64 since);
	bool isEnrollmentRateExceeded(const LimitKeys& keys);
	void uncountEnrollment(const LimitKeys& keys);
	bool isAutomaticIssuanceAllowed(const LimitKeys& keys);
	void recordAutomaticIssuance(const LimitKeys& keys);
	// whether automatic issuance has to stop (IssueLogAutomaticIssuanceLimitPercent); warns from
	// IssueLogWarningPercent on
	bool isIssueLogNearlyFull(const PkiIssueLog& log);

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
	// logs and records a renewal with the key of a superseded certificate (throttled)
	void raiseKeyTheftAlarm(const PkiIssueLogEntry& entry, const QString& currentSerial, const QHostAddress& source);
	// seconds until another renewal of the names is allowed (MaximumRenewalsPerNames,
	// MaximumRenewalsPerDay), 0 if it is allowed now
	qint64 renewalCapDelay(const PkiIssueLog& log, const QStringList& dnsNames, const QStringList& ipAddresses,
						   const QString& source) const;

	PkiAuthority& m_authority;
	PkiNameResolver& m_resolver;
	Settings m_settings;
	Clock m_clock;
	MonotonicClock m_monotonicClock;

	std::deque<Nonce> m_nonces;
	EventTable m_enrollments;
	EventTable m_enrollmentsPerPrefix;
	EventTable m_automaticIssuancesPerSource;
	EventTable m_automaticIssuancesPerPrefix;
	std::deque<qint64> m_automaticIssuances;
	std::optional<qint64> m_issueLogWarnedAt; // monotonicNow()
	struct KeyTheftAlarmThrottle
	{
		qint64 loggedAt = 0;
		qint64 writtenAt = 0;
		int unloggedAttempts = 0;
		int unwrittenAttempts = 0;
	};
	QHash<QString, KeyTheftAlarmThrottle> m_keyTheftAlarmThrottles; // by superseded serial
	std::optional<qint64> m_internalErrorWarnedAt;
	int m_suppressedInternalErrors = 0;
	std::optional<Veyon::Crypto::PublicKey> m_tokenKey;
	qint64 m_tokenKeyGeneration = -1;
	bool m_tokenKeyReloaded = false;
};
