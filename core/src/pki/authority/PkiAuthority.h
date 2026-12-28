// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QJsonObject>

#include "Certificate.h"
#include "CertificateAuthority.h"
#include "CertificateRequest.h"
#include "PkiIssueLog.h"
#include "PkiRequestStore.h"
#include "PkiState.h"
#include "SecretExport.h"

#include <functional>
#include <optional>
#include <veyonconfig.h>

// PkiAuthorityApi (06-pki.md §1, §11): the CA of the CA host - CA creation, issuance, revocation,
// issue log, PKI state and the encrypted CA key backup.
//
// CAPABILITY BOUNDARY (06-pki.md §1): part of the static library veyon-pki-authority, which only
// veyon-service and the authority plugin (CLI/configurator, loaded in these components only) may
// link (configure-time check in the top-level CMakeLists.txt).
//
// Storage (06-pki.md §3): everything lives in the SecretStore scope "pki" (reserved for core, never
// part of configuration exports, never removed by "config clear"), so it is accessible to
// root/SYSTEM/elevated administrators only:
//   pki/caKey             CA private key, PKCS#8 DER; its presence makes a host the CA host
//   pki/caCertificate     the issuing CA certificate, PEM
//   pki/tokenSigningKey   Ed25519 enrollment token key, PKCS#8 DER (used by WP11d)
//   pki/issueLog          PkiIssueLog JSON
//   pki/state             PkiState JSON
//   pki/requests          PkiRequestStore JSON (enrollment requests, pre-approvals, WP11d)
// Every read-modify-write runs under SecretStore::lockScope("pki"), so veyon-service and an
// elevated CLI/configurator can change the state concurrently. The CA key is read from the
// SecretStore for each operation that needs it and dropped afterwards (06-pki.md §6); no function
// returns key material except the passphrase-encrypted backup document.
//
// Fail closed: a missing or unusable SecretStore, a damaged issue log or state, or a CA
// certificate that doesn't match the CA key make the operations fail; an empty issue log is never
// assumed in place of an unreadable one.
//
// Not thread-safe (lastError()): use one instance per thread.
class PkiAuthority
{
public:
	using Clock = std::function<QDateTime()>;
	using Certificate = Veyon::Crypto::Certificate;
	using CertificateRequest = Veyon::Crypto::CertificateRequest;
	using PrivateKey = Veyon::Crypto::PrivateKey;
	using NameSource = PkiIssueLogEntry::NameSource;

	static constexpr auto Scope = "pki";
	static constexpr auto CaKeySecret = "pki/caKey";
	static constexpr auto CaCertificateSecret = "pki/caCertificate";
	static constexpr auto TokenSigningKeySecret = "pki/tokenSigningKey";
	static constexpr auto IssueLogSecret = "pki/issueLog";
	static constexpr auto StateSecret = "pki/state";
	static constexpr auto RequestsSecret = "pki/requests";
	static constexpr auto HostKeySecret = "tls/hostKey";

	static constexpr int MinimumValidityDays = 30;
	static constexpr int MaximumValidityDays = Veyon::Crypto::CertificateAuthority::MaximumEndEntityValidityDays;
	static constexpr int DefaultValidityDays = Veyon::Crypto::CertificateAuthority::DefaultEndEntityValidityDays;
	static constexpr int MaximumCaNameLength = 55; // "Veyon CA " + name <= 64 characters
	static constexpr int MaximumOrganizationLength = 64;
	static constexpr qint64 ClockRollbackToleranceSeconds = 5 * 60;
	// retention is skipped if the newest issuance is older than this (clock far ahead, 06-pki.md §3)
	static constexpr qint64 MaximumRetentionClockJumpSeconds = 400LL * 24 * 60 * 60;
	static constexpr int MaximumSerialAttempts = 4;
	static constexpr qint64 MaximumEnrollmentWindowSeconds = 30LL * 24 * 60 * 60;

	enum class IssueKind {
		New,	 // no valid issued or revoked certificate for any of the names yet (a revoked host
				 // comes back only through Replace)
		Replace, // approved replacement: earlier certificates of the names are revoked (06-pki.md §8)
		Renew,	 // renewal with proof of the current key (checked by the caller, 06-pki.md §9):
				 // the renewed serial must still be the current certificate of its names
		Local,	 // the CA host's own host certificate (06-pki.md §11.1): supersedes earlier local
				 // certificates of the names; refused while another host has a valid certificate
				 // for one of them
	};

	struct CaParameters
	{
		QString name;		  // CN = "Veyon CA <name>" (06-pki.md §11.1)
		QString organization; // O, optional
		int validityDays = Veyon::Crypto::CertificateAuthority::DefaultCaValidityDays;
	};

	// a CA key and certificate in memory only (trust setup wizard and `veyon-cli tls ca create`,
	// 09-ui.md §3): the backup is written and verified before anything is stored
	struct PreparedCa
	{
		PrivateKey key;
		Certificate certificate;
	};

	struct IssueRequest
	{
		IssueKind kind = IssueKind::New;
		CertificateRequest request;		 // only its public key is used
		QStringList dnsNames;			 // derived by the caller (06-pki.md §7, §9), never from the request
		QList<QHostAddress> ipAddresses; // without scope id
		QString commonName;				 // empty: first name of at most 64 characters, else the first
										 // label of the first DNS name
		QHostAddress sourceAddress;		 // requester, null for local issuance
		QString approver;				 // "auto", "renew", "local" or the admin's user name
		NameSource nameSource = NameSource::Directory;
		QString renewedSerial; // IssueKind::Renew only
		// IssueKind::Renew: renewedSerial is itself a renewal for the key of the request whose
		// certificate never reached the host (issued, but the answer was neither sent nor recorded):
		// it is superseded by another certificate for the same key
		bool repeatedRenewal = false;
		int validityDays = DefaultValidityDays;
	};

	// what a failed issue() says about its request (lastFailureKind())
	enum class FailureKind {
		// nothing in particular (also the kind of failures of all other calls)
		Other,
		// nothing: the CA can't issue right now (lock, storage, clock, CA certificate, full issue
		// log); the same request may succeed later
		Unavailable,
		// the request conflicts with the issue log (key certified already, names taken, renewed
		// serial not current): repeating it doesn't help
		Refused,
	};

	// 06-pki.md §8 for an enrollment request with the given names (WP11c F5): New iff
	// issue(IssueKind::New) would accept the names now (the same rule), otherwise Replace with the
	// serials of the names that are not revoked yet
	struct Classification
	{
		IssueKind kind = IssueKind::New;
		QStringList affectedSerials;
	};

	struct IssueResult
	{
		Certificate certificate;
		QByteArray chainPem; // certificate followed by the CA certificate
		PkiIssueLogEntry entry;
		QStringList revokedSerials;	   // IssueKind::Replace: to be added to TLS/RevokedSerials
		QStringList supersededSerials; // IssueKind::Renew/Local
	};

	explicit PkiAuthority(Clock clock = {});

	// whether pki/caKey exists (06-pki.md §3); std::nullopt if the SecretStore is not available
	// (callers must check has_value() and the value: `if (isCaHost())` is wrong)
	[[nodiscard]] static std::optional<bool> isCaHost();

	// 06-pki.md §11.1: EC P-256 CA key, self-signed CA certificate, Ed25519 token signing key,
	// empty issue log and a fresh PKI state; refuses if pki/caKey exists or the issue log of an
	// earlier CA is left (it has to be archived and removed first, 06-pki.md §11.4). Doesn't touch the configuration (TLS/CaCertificate) and doesn't
	// issue the CA host's own certificate (issueLocalHostCertificate()).
	[[nodiscard]] std::optional<Certificate> createCa(const CaParameters& parameters);

	// the steps of createCa() for a CA whose backup is made before it is stored (09-ui.md §3):
	// prepareCa() checks the parameters and creates key and certificate in memory (no SecretStore
	// access), exportCaBackup()/verifyCaBackup() of the prepared CA work in memory as well, and
	// createCa(prepared) stores it with the checks of createCa() and a PKI state with the given
	// backup verification time and policy
	[[nodiscard]] std::optional<PreparedCa> prepareCa(const CaParameters& parameters);
	[[nodiscard]] std::optional<Certificate> createCa(const PreparedCa& prepared, qint64 backupVerifiedAt,
													  PkiState::Policy policy);

	// the issuing CA certificate (pki/caCertificate, a self-signed CA certificate); doesn't read the CA
	// key, so it is no proof that the CA key matches (checkCaKey(), issue())
	[[nodiscard]] std::optional<Certificate> caCertificate();
	// whether pki/caKey is readable and matches pki/caCertificate (reads the CA key and drops it
	// again); for the start of the enrollment server, issue() checks this itself
	[[nodiscard]] bool checkCaKey();

	// 06-pki.md §11.2, one transaction under the scope lock (see IssueKind); the certificate is
	// returned only if the issue log has been written
	[[nodiscard]] std::optional<IssueResult> issue(const IssueRequest& request);

	// see Classification; reads the issue log without the scope lock (the caller issues afterwards,
	// and issue() checks again under the lock)
	[[nodiscard]] std::optional<Classification> classify(const QStringList& dnsNames, const QList<QHostAddress>& ipAddresses);

	// public key of pki/tokenSigningKey (06-pki.md §5)
	[[nodiscard]] std::optional<Veyon::Crypto::PublicKey> tokenVerificationKey();
	// enrollment token for the current window (exp = openUntil) and token generation; fails if the
	// window is closed
	[[nodiscard]] std::optional<QByteArray> createEnrollmentToken();

	// pki/requests (empty if missing, std::nullopt if damaged or unreadable)
	[[nodiscard]] std::optional<PkiRequestStore> requestStore();
	// read-modify-write under the scope lock, after PkiRequestStore::applyExpiry(); modifier
	// returns false to abort
	[[nodiscard]] bool updateRequestStore(const std::function<bool(PkiRequestStore&)>& modifier);

	// admin operations (06-pki.md §6, §8; CLI/configurator, WP11f): issue a pending request (names
	// as derived/claimed unless overridden; a new request whose names have a certificate now is
	// issued as replacement, revoking the earlier certificates: IssueResult::revokedSerials go into
	// TLS/RevokedSerials), deny it, or pre-approve the next new/replace request of a name for 24 h;
	// the admin's user name must not be one of the approvers of the server (isReservedApprover())
	[[nodiscard]] std::optional<IssueResult> approveRequest(int number, const QString& approver,
															const std::optional<QStringList>& dnsNames = std::nullopt,
															const std::optional<QList<QHostAddress>>& ipAddresses = std::nullopt,
															int validityDays = DefaultValidityDays);
	[[nodiscard]] bool denyRequest(int number, const QString& approver);
	[[nodiscard]] bool addPreApproval(const QString& name, const QString& approver);
	// "auto", "renew" and "local" (any case): the issue log tells issuances of the server by them,
	// e.g. renewals for their limits
	static bool isReservedApprover(const QString& approver);

	// 06-pki.md §11.1: certificate for tls/hostKey (or key, e.g. a new key when the earlier one has
	// been revoked) and the names of this host (dnsNames, by default localHostNames()); earlier
	// certificates of these names are superseded. Installing it is up to the caller (WP11e,
	// TlsHostCredentialInstaller).
	[[nodiscard]] std::optional<IssueResult> issueLocalHostCertificate(int validityDays = DefaultValidityDays,
																	   const std::optional<QStringList>& dnsNames = std::nullopt,
																	   const PrivateKey* key = nullptr);
	// host name and FQDN of this computer (TlsDefaultHostCertificate::currentHostIdentity()),
	// normalised, invalid names skipped
	[[nodiscard]] static QStringList localHostNames();

	// 06-pki.md §11.3: marks the entry revoked; returns the newly revoked serials (empty if it was
	// revoked already), std::nullopt on errors including a serial missing from the issue log
	[[nodiscard]] std::optional<QStringList> revokeSerial(const QString& serial);
	// revokes all certificates with the given DNS name or IP address
	[[nodiscard]] std::optional<QStringList> revokeHost(const QString& name);
	// removes the superseded entries of a host (DNS name or IP address) from the issue log, e.g. after
	// many renewals filled it (no other way to free it before the retention time). The removed
	// certificates can't be revoked through the issue log any more: if their keys may be in other
	// hands (renewals the host didn't make), add the returned serials of the unexpired ones to
	// TLS/RevokedSerials or revoke the host instead. std::nullopt on errors.
	struct Compaction
	{
		int removedEntries = 0;
		QStringList unexpiredSerials; // removed entries whose certificates are still valid
	};
	[[nodiscard]] std::optional<Compaction> compactIssueLog(const QString& name);
	// configured (TLS/RevokedSerials, kept as is) followed by the revoked serials of the issue log
	// missing from it (06-pki.md §3, T-PKI-17): what the CLI/configurator write back to the config
	[[nodiscard]] std::optional<QStringList> effectiveRevokedSerials(const QStringList& configured);

	[[nodiscard]] std::optional<PkiIssueLog> issueLog();
	[[nodiscard]] std::optional<PkiState> state();
	// opens a new enrollment window until now + durationSeconds (1 s to MaximumEnrollmentWindowSeconds)
	// and returns its token; the token generation is incremented, so tokens of earlier windows
	// stop working even if they haven't expired yet (06-pki.md §5). Refused while the clock is
	// rolled back (isClockRolledBack()).
	[[nodiscard]] std::optional<QByteArray> openEnrollmentWindow(qint64 durationSeconds);
	// closes the window now and invalidates its tokens (token generation incremented)
	[[nodiscard]] bool closeEnrollmentWindow();
	// read-modify-write of the PKI state under the scope lock; modifier returns false to abort
	// (window changes go through openEnrollmentWindow()/closeEnrollmentWindow(); a modifier that
	// changes openUntil without changing tokenGeneration gets it incremented as well)
	[[nodiscard]] bool updateState(const std::function<bool(PkiState&)>& modifier);
	// key-theft alarms (PkiState::KeyTheftAlarm, 06-pki.md §9, T-PKI-06): raised by the enrollment
	// server for a renewal with a valid proof of the key of a superseded certificate, shown by the
	// configurator and the CLI until an admin acknowledges them; nothing is blocked automatically
	[[nodiscard]] std::optional<QList<PkiState::KeyTheftAlarm>> keyTheftAlarms();
	// records the attempts (a further attempt with the key of an alarm updates it), now as their time
	[[nodiscard]] bool raiseKeyTheftAlarm(const QStringList& names, const QString& serial, const QString& currentSerial,
										  const QHostAddress& sourceAddress, int attempts = 1);
	// removes the alarm of the superseded serial (e.g. after the host has been revoked and reset,
	// or the admin knows the host lost a renewal answer); false on errors or if there is no such alarm
	[[nodiscard]] bool acknowledgeKeyTheftAlarm(const QString& serial);
	// 06-pki.md §3: now earlier than the newest issue-log entry minus 5 minutes, unless an admin
	// accepted the clock since that entry was written (acceptClock()); true (fail closed) if the
	// issue log or the state can't be read
	[[nodiscard]] bool isClockRolledBack();
	// for an issue log with entries from the future, written while the clock of the CA host was
	// ahead (e.g. one renewal served with a wrong date): the admin declares the current clock right,
	// and these entries no longer count as a clock rollback (PkiState::clockAcceptedIssueTime). An
	// entry issued later than them counts again, and so does a clock earlier than the time of the
	// acceptance (PkiState::clockAcceptedAt). Nothing changes if the clock is not rolled back.
	[[nodiscard]] bool acceptClock();
	// 06-pki.md §3/§5: window open and no clock rollback; an expired window is persisted as 0;
	// std::nullopt if the state can't be locked, read or written (no statement about the window)
	[[nodiscard]] std::optional<bool> checkEnrollmentWindow();
	// checkEnrollmentWindow(), false (fail closed) on errors
	[[nodiscard]] bool isEnrollmentWindowOpen()
	{
		return checkEnrollmentWindow().value_or(false);
	}
	// 06-pki.md §3 retention; returns the number of removed entries
	[[nodiscard]] std::optional<int> applyRetention();

	// 06-pki.md §11.1 forced backup: SecretExport document of kind "veyon-ca-key" with pki/caKey,
	// pki/caCertificate and, if includeIssueLog, a snapshot of pki/issueLog
	[[nodiscard]] std::optional<QJsonObject> exportCaBackup(Veyon::Crypto::ByteView passphrase, bool includeIssueLog,
															SecretExport::Kdf kdf = SecretExport::Kdf::Scrypt);
	// decrypts the backup in memory and compares key and certificate with the stored ones; on
	// success records caBackupVerifiedAt in the PKI state
	[[nodiscard]] bool verifyCaBackup(const QJsonObject& document, Veyon::Crypto::ByteView passphrase);
	// the same for a prepared CA (no issue log: it has none yet; nothing is stored)
	[[nodiscard]] std::optional<QJsonObject> exportCaBackup(const PreparedCa& prepared, Veyon::Crypto::ByteView passphrase,
															SecretExport::Kdf kdf = SecretExport::Kdf::Scrypt);
	[[nodiscard]] bool verifyCaBackup(const PreparedCa& prepared, const QJsonObject& document,
									  Veyon::Crypto::ByteView passphrase);
	// restores a backup on a host without pki/caKey (never overwrites a CA): CA key and certificate,
	// a new token signing key (the token generation is incremented) and the issue log of the backup
	// unless one of the same CA is stored already (one of another CA is refused); without any issue
	// log, PkiState::issueLogIncompleteSince is set and an empty log is written
	[[nodiscard]] bool importCaBackup(const QJsonObject& document, Veyon::Crypto::ByteView passphrase);

	const QString& lastError() const
	{
		return m_lastError;
	}

	// of the last failed call
	FailureKind lastFailureKind() const
	{
		return m_lastFailureKind;
	}

#if defined(VEYON_WITH_TESTS)
	using CertificateIssuer = std::function<std::optional<Certificate>(
		const Certificate&, const PrivateKey&, const CertificateRequest&,
		const Veyon::Crypto::CertificateAuthority::IssuanceProfile&)>;
	// replaces CertificateAuthority::issue() (e.g. to provoke serial collisions)
	void setCertificateIssuer(const CertificateIssuer& issuer)
	{
		m_certificateIssuer = issuer;
	}
#endif

private:
	struct CaMaterial
	{
		PrivateKey key;
		Certificate certificate;
	};

	struct BackupContent
	{
		PrivateKey key;
		Certificate certificate;
		std::optional<Veyon::Crypto::SecureBuffer> issueLog;
	};

	QDateTime now() const;
	std::nullopt_t fail(const QString& error, FailureKind kind = FailureKind::Other);
	static bool isClockRolledBack(const PkiIssueLog& log, const PkiState& state, qint64 currentSeconds);

	std::optional<CaMaterial> loadCa();
	static bool isUsableCaCertificate(const Certificate& certificate);
	std::optional<PrivateKey> loadTokenSigningKey();
	// the name rules of issue() for IssueKind::New/Renew; an error text or empty
	static QString nameConflict(PkiIssueLog& log, const QStringList& dnsNames, const QStringList& ipAddressNames,
								qint64 currentSeconds, IssueKind kind, const PkiIssueLogEntry* renewedEntry);
	// std::nullopt: error; inner std::nullopt: no such secret
	std::optional<std::optional<Veyon::Crypto::SecureBuffer>> readOptionalSecret(const char* key);
	// a missing issue log or state is empty/default only on hosts without CA key (06-pki.md §3)
	std::optional<PkiIssueLog> loadIssueLog();
	std::optional<PkiState> loadState();
	std::optional<bool> isMissingAllowed(const char* key);
	// PkiIssueLog::applyRetention() unless the clock jumped ahead (see .cpp)
	int applyRetention(PkiIssueLog& log, qint64 currentSeconds);
	bool writeIssueLog(const PkiIssueLog& log);
	bool writeState(const PkiState& state);

	std::optional<BackupContent> decryptBackup(const QJsonObject& document, Veyon::Crypto::ByteView passphrase);

	Clock m_clock;
	QString m_lastError;
	FailureKind m_lastFailureKind = FailureKind::Other;

#if defined(VEYON_WITH_TESTS)
	CertificateIssuer m_certificateIssuer{};
#endif
};
