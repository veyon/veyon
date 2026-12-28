// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>

#include "Certificate.h"
#include "PkiEnrollmentClientState.h"
#include "PkiEnrollmentHttpClient.h"
#include "PkiEnrollmentProtocol.h"
#include "SecureBuffer.h"
#include "TlsClientPolicy.h"
#include "TlsDefaultHostCertificate.h"

#include <functional>
#include <optional>

class QLockFile;

namespace Veyon::Crypto {
class PrivateKey;
}

// Enrollment client of every host (06-pki.md §9, §10, WP11e), run by veyon-service in a thread of its
// own (and by `veyon-cli tls enroll`, WP11f): obtains a CA-issued host certificate for a new key,
// polls pending requests, renews the certificate before it expires and installs key and chain
// (TlsHostCredentialInstaller), so that newly started session servers get them via GetTlsHostKey.
//
// - Active with TLS/ServerMode != Disabled and, on hosts other than the CA host, a valid
//   TLS/CaCertificate and TLS/Enrollment/Url. The CA host (LocalAuthority::isCaHost()) issues its own
//   certificate locally, without HTTP, for a new key; if it can't tell whether it is the CA host,
//   nothing happens (fail closed). A locally issued chain that can't be installed is kept for the
//   next attempt (long backoff) instead of issuing another one.
// - Every new or renewed certificate gets a new key (tls/hostKey.next, EC P-256; maintainer decision
//   Q1): the CA certifies a key only once, and the current pair stays in use until the new one is
//   installed. The next key is kept across retries that leave it uncertified (closed window, rate
//   limit, network errors) and dropped after denied/expired/not-found.
// - Retry delays (±20 % jitter): network errors and pending requests 60 s doubling to 15 min, a
//   closed window, invalid or missing token 60 s doubling to 1 h, denied/expired 15 min doubling to
//   24 h, 429 as Retry-After (60 s .. 24 h, jitter only upwards); persisted in enrollment.json;
//   reset when TLS/Enrollment/Url, the token or TLS/CaCertificate change, which also gives up a
//   pending request. While inactive, enrollment.json is neither created nor rewritten.
// - Renewal from notAfter - min(TLS/Enrollment/RenewBeforeDays, lifetime / 2); a denied renewal is
//   retried once with a fresh challenge (the server also denies after losing the nonce), a second
//   denial makes the client enroll with a new key; while that doesn't yield a request or a
//   certificate (e.g. no valid token any more), the renewal is tried again once per
//   RenewalDenialRetrySeconds, unless an administrator denied it or the answer to the last
//   enrollment request is unknown (both use the next key); 180 days after notAfter it enrolls
//   instead.
// - An installed certificate of another computer (a cloned disk image or a renamed computer) is
//   replaced with a new key: for a certificate installed by this client the host name recorded at
//   installation decides (isSameHostName() with the current host name or FQDN), never the names of
//   the certificate; for one without record its names (isCertificateForHost()). Either only if the
//   mismatch lasts ForeignCertificateSteps steps and ForeignCertificateSeconds of uptime (summed over
//   restarts in enrollment.json, for the same certificate and host name); unknown host names
//   (isUnknownHostName()) decide nothing and are never recorded.
//
// - One step at a time per computer: step() holds enrollment.json.lock (QLockFile next to enrollment.json)
//   so that veyon-service, `veyon-cli tls enroll` and "Enroll now" never use the same next key or
//   pending request concurrently.
//
// Never logs the token, keys, CSRs, signatures, nonces, certificates or the full request id.
// Not thread-safe; one instance per thread.
class VEYON_CORE_EXPORT PkiEnrollmentClient
{
public:
	using State = PkiEnrollmentClientState;

	static constexpr qint64 InactiveCheckSeconds = 60;
	static constexpr qint64 EnrolledCheckSeconds = 6 * 60 * 60;
	static constexpr qint64 ClockSkewCheckSeconds = 60 * 60;
	static constexpr qint64 NetworkBackoffMinimumSeconds = 60;
	static constexpr qint64 NetworkBackoffMaximumSeconds = 15 * 60;
	// steps while a host name mismatch is undecided: its uptime is summed over the steps, so a
	// computer that runs for less than EnrolledCheckSeconds at a time decides as well
	static constexpr qint64 MismatchCheckSeconds = 15 * 60;
	static constexpr qint64 ClosedBackoffMaximumSeconds = 60 * 60;
	static constexpr qint64 DeniedBackoffMinimumSeconds = 15 * 60;
	static constexpr int ForeignCertificateSteps = 3;
	static constexpr qint64 ForeignCertificateSeconds = 60 * 60;
	static constexpr qint64 DeniedBackoffMaximumSeconds = 24 * 60 * 60;
	static constexpr qint64 MinimumRetryAfterSeconds = 60;
	static constexpr qint64 MaximumRetryAfterSeconds = PkiEnrollmentProtocol::MaximumRetryAfterSeconds;
	static constexpr qint64 RenewalGraceSeconds = 180LL * 24 * 60 * 60;
	// a renewal the enrollment server refused twice is tried again after this time: what the server
	// refused it for may be over (e.g. a CA restored from an older backup and corrected since)
	static constexpr qint64 RenewalDenialRetrySeconds = 24 * 60 * 60;
	static constexpr qint64 ClockToleranceSeconds = 5 * 60;
	static constexpr double Jitter = 0.2;
	// step() of another process (veyon-service, `veyon-cli tls enroll`, "Enroll now"): interactive
	// callers wait this long, the service retries after BusyRetrySeconds
	static constexpr int DefaultStepLockTimeoutMs = 2 * 60 * 1000;
	static constexpr qint64 BusyRetrySeconds = 60;
	// a lock file without readable owner (written incompletely) older than this is removed
	static constexpr qint64 AbandonedLockSeconds = 5 * 60;
	// longest delay between two steps (denied backoff or Retry-After plus jitter)
	static constexpr qint64 MaximumDelaySeconds = qint64(DeniedBackoffMaximumSeconds * (1 + Jitter)) + 1;

	// the HTTPS exchange with the enrollment server (PkiEnrollmentHttpClient in production)
	class Transport
	{
	public:
		virtual ~Transport() = default;
		[[nodiscard]] virtual PkiEnrollmentHttpClient::Result exchange(const VeyonConfiguration& configuration,
																	   const PkiEnrollmentHttpClient::Url& url,
																	   const PkiEnrollmentHttpClient::Request& request) = 0;
	};

	// PkiAuthority of the CA host (veyon-pki-authority, which veyon-core must not link)
	class LocalAuthority
	{
	public:
		virtual ~LocalAuthority() = default;
		// std::nullopt if it can't be determined (SecretStore unavailable)
		[[nodiscard]] virtual std::optional<bool> isCaHost() = 0;
		[[nodiscard]] virtual std::optional<Veyon::Crypto::Certificate> caCertificate() = 0;
		// TLS/RevokedSerials plus the serials revoked in the issue log
		[[nodiscard]] virtual std::optional<QStringList> revokedSerials(const QStringList& configured) = 0;
		// chain (certificate + CA) for tls/hostKey or the given key
		[[nodiscard]] virtual std::optional<QByteArray> issueLocalHostCertificate(const VeyonConfiguration& configuration,
																				  const Veyon::Crypto::PrivateKey* key) = 0;
		virtual QString lastError() const = 0;
	};

	struct Dependencies
	{
		Transport* transport = nullptr;
		LocalAuthority* localAuthority = nullptr; // optional
		std::function<QDateTime()> clock = {};	  // default: current time (UTC)
		std::function<double()> random = {};	  // 0..1, default: QRandomGenerator
		std::function<QString()> hostName = {};	  // default: defaultHostName()
		std::function<void()> installed = {};	  // optional: new host credentials were installed
		// names and addresses of this computer, default: TlsDefaultHostCertificate::currentHostIdentity()
		std::function<TlsDefaultHostCertificate::HostIdentity()> hostIdentity = {};
		std::function<qint64()> monotonicClock = {}; // milliseconds, default: QElapsedTimer
		int stepLockTimeoutMs = DefaultStepLockTimeoutMs;
	};

	explicit PkiEnrollmentClient(const Dependencies& dependencies);

	// one step: reads enrollment.json and the configuration, does what is due and returns the number
	// of seconds until the next step is due; force ignores the scheduled time of the next attempt
	// ("Enroll now", configuration change)
	qint64 step(const VeyonConfiguration& configuration, bool force = false);

	// the state written by the last step()
	const State& state() const
	{
		return m_state;
	}

	// the last step() did nothing: a step of another process was running (enrollment.json.lock)
	bool wasBusy() const
	{
		return m_busy;
	}

	// FQDN of this computer (normalised DNS name), else its host name, else empty; determined anew
	static QString defaultHostName();
	// TlsDefaultHostCertificate::currentHostIdentity() with the FQDN determined anew
	static TlsDefaultHostCertificate::HostIdentity currentHostIdentity();
	// empty, an IP address or a placeholder like "localhost" (before DHCP has set the name)
	static bool isUnknownHostName(const QString& hostName);

	// whether a DNS name of the certificate is the host name or FQDN of the identity (or one of them
	// is the first label of the other, like the name binding of the enrollment server, 06-pki.md §7)
	// or an IP address of it is an address of the identity; true for an empty identity (unknown)
	static bool isCertificateForHost(const Veyon::Crypto::Certificate& certificate,
									 const TlsDefaultHostCertificate::HostIdentity& identity);
	// same first label, case-insensitive (a host name with or without its domain)
	static bool isSameHostName(const QString& name, const QString& otherName);

	// notAfter - min(renewBeforeDays, lifetime / 2)
	static QDateTime renewalTime(const Veyon::Crypto::Certificate& certificate, int renewBeforeDays);

	// 06-pki.md §10 (design §5.1): the chain parses (≤ Certificate::MaximumChainLength), its first
	// certificate belongs to key, is no CA certificate, has a subjectAltName and chains to one of the
	// CA certificates of policy (signatures, validity at time ± 5 min, serverAuth, not in its revoked
	// serials; pins of policy are ignored)
	[[nodiscard]] static bool isAcceptableChain(const QByteArray& certificateChainPem, const Veyon::Crypto::PublicKey& key,
												const TlsClientPolicy& policy, const QDateTime& time, QString* reason = nullptr);

private:
	enum class Action {
		None,
		Enroll,
		Renew,
	};

	struct Installed
	{
		Action action = Action::None;
		bool clockSkew = false;
		bool localError = false;
		std::optional<Veyon::Crypto::Certificate> leaf = {};
		QDateTime nextCheck = {};
		bool foreignUndecided = false; // whether it is another computer's isn't decided yet
		bool foreignMismatch = false;  // undecided because of a mismatch (not an unknown host name)
		bool requestInstalled = false; // the certificate of the last request is installed
	};

	qint64 localStep(const VeyonConfiguration& configuration, bool force);
	// requires TlsHostCredentialInstaller::lock()
	Installed classify(const VeyonConfiguration& configuration, const TlsClientPolicy& policy, const QDateTime& now);

	void enroll(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url, const TlsClientPolicy& policy);
	void renew(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url, const TlsClientPolicy& policy,
			   const Veyon::Crypto::Certificate& leaf);
	void poll(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url, const TlsClientPolicy& policy,
			  const QString& renewedSerial);

	// transport errors and error responses; false if the response is to be handled as issuance response
	bool handleFailure(const PkiEnrollmentHttpClient::Result& result, PkiEnrollmentProtocol::Endpoint endpoint);
	void handleResponse(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Result& result,
						PkiEnrollmentProtocol::Endpoint endpoint, const TlsClientPolicy& policy, const QString& renewedSerial);
	// validates and installs the chain for tls/hostKey.next (nextKey) or tls/hostKey
	bool install(const VeyonConfiguration& configuration, const QByteArray& certificateChainPem,
				 const TlsClientPolicy& policy, bool nextKey);

	// tls/hostKey.next, created (EC P-256) if missing or not EC P-256
	std::optional<Veyon::Crypto::PrivateKey> nextKey();
	void dropNextKey();
	void clearPending();
	enum class ForeignCheck {
		NotForeign,
		Foreign,
		Undecided, // no usable host name
		Mismatch,  // a mismatch that hasn't lasted long enough yet
	};
	ForeignCheck checkForeignCertificate(const Veyon::Crypto::Certificate& leaf, bool wasForeign);
	bool isPersistentMismatch(const QString& serial, const QString& hostName);
	void clearMismatch();
	QStringList knownHostNames(const TlsDefaultHostCertificate::HostIdentity& identity) const;
	void rememberRequest(const Veyon::Crypto::PrivateKey& key, const QString& hostName);
	QString currentHostName() const;
	bool isRecorded(const Veyon::Crypto::Certificate& leaf) const;
	bool isRequestedKey(const Veyon::Crypto::PublicKey& key) const;
	void recordInstalled(const Veyon::Crypto::Certificate& leaf);
	static QString recordableHostName(const QString& hostName);
	// the id of the pending request in the SecretStore (enrollment.json has its first digits only)
	void storePendingId();
	// false if the SecretStore can't be read right now
	[[nodiscard]] bool restorePendingId();

	static std::optional<Veyon::Crypto::SecureBuffer> readToken(const VeyonConfiguration& configuration);
	static QString commonName(const QString& hostName);

	void setPhase(State::Phase phase);
	void setResult(State::Result result, const QString& error = {});
	void notifyInstalled();
	void retryAfter(State::Backoff backoff);
	bool isDue() const;
	qint64 inactive(const VeyonConfiguration& configuration);
	void setEnrolledResult(const Installed& installed);
	void retryIn(qint64 seconds);
	qint64 jittered(qint64 seconds);
	qint64 save(const VeyonConfiguration& configuration);

	static QString shortId(const QString& id);
	static bool isAbandonedLockFile(const QLockFile& lock, const QString& lockFilePath);

	Dependencies m_dependencies;
	QDateTime m_now;
	State m_state;
	bool m_hasState = false;
	QByteArray m_localChain;			// CA host: issued, not installed yet (install() failed)
	QString m_foreignCertificateLogged; // serial of an installed certificate of another computer, logged once
	// the last step of this process that saw the mismatch in the state (monotonicClock())
	std::optional<qint64> m_mismatchSeenAt;
	QByteArray m_fileJson;	 // content of enrollment.json as last read or written
	QByteArray m_failedJson; // last state that could not be written
	bool m_stateFileWarningLogged = false;
	QString m_storedPendingId; // pendingId as written to the SecretStore
	bool m_lockWarningLogged = false;
	bool m_busy = false;
};



// production transport of PkiEnrollmentClient: PkiEnrollmentHttpClient with the server policy of
// PkiEnrollmentHttpClient::serverPolicy(); with TLS/Enrollment/ServerNameCheck IpTargetPolicy and an
// IP-literal URL the name check follows TLS/IpTargetPolicy (directory host name of an authoritative
// directory entry with this address, or the forward-confirmed reverse DNS name)
class VEYON_CORE_EXPORT PkiEnrollmentHttpTransport : public PkiEnrollmentClient::Transport
{
public:
	// DNS name of the directory entry for an address (empty if none or ambiguous)
	using DirectoryHostNameResolver = std::function<QString(const QHostAddress& address)>;

	explicit PkiEnrollmentHttpTransport(const DirectoryHostNameResolver& directoryHostNameResolver = {});

	[[nodiscard]] PkiEnrollmentHttpClient::Result exchange(const VeyonConfiguration& configuration,
														   const PkiEnrollmentHttpClient::Url& url,
														   const PkiEnrollmentHttpClient::Request& request) override;

	[[nodiscard]] static PkiEnrollmentHttpClient::Endpoint endpoint(const VeyonConfiguration& configuration,
																	const PkiEnrollmentHttpClient::Url& url,
																	const DirectoryHostNameResolver& directoryHostNameResolver);

private:
	DirectoryHostNameResolver m_directoryHostNameResolver;
};
