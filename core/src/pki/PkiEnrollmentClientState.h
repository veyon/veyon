// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QString>

#include "VeyonCore.h"

#include <optional>

class VeyonConfiguration;

// State of the enrollment client of this host (06-pki.md §3, §10, WP11e): enrollment.json next to the
// host certificate file (default /var/lib/veyon/tls/enrollment.json,
// %ProgramData%\Veyon\tls\enrollment.json), written by veyon-service, readable by everyone (no
// secrets: the id of a pending request, which allows fetching its result, is kept in the SecretStore,
// the file has its first digits only), for the configurator status (09-ui.md §2.1) and the
// scheduling across restarts.
// Strict parser (fuzz target pkienrollmentstate): unknown members are ignored, known members must
// have the documented type and range.
class VEYON_CORE_EXPORT PkiEnrollmentClientState
{
public:
	static constexpr int Version = 1;
	static constexpr qsizetype MaximumSize = 16 * 1024;
	static constexpr int MaximumMembers = 32;
	static constexpr qsizetype MaximumErrorSize = 256;
	static constexpr int MaximumAttempt = 64;
	static constexpr int MaximumRenewalDenials = 2;
	static constexpr qint64 MaximumMismatchSeconds = 365LL * 24 * 60 * 60;
	static constexpr int MaximumMismatchSteps = 1000;
	// file name of the state file; a function rather than a static data member, because MinGW imports
	// static data members of exported classes from the DLL, which exports a constexpr one only if
	// the DLL itself uses its address
	static QString fileName();
	// SecretStore entry with the id of the pending request (also a function, see fileName())
	static QString requestIdSecret();
	static constexpr qsizetype PendingReferenceSize = 8;

	enum class Phase {
		Inactive,  // not configured or TLS/ServerMode Disabled
		Enrolling, // no usable CA-issued certificate, requesting one
		Pending,   // waiting for an approval (pendingId)
		Enrolled,  // usable CA-issued certificate, nothing due
		Renewing,  // renewal due
		Failed,	   // local error (secret store, files); retried
	};

	// what the last attempt resulted in (for display), see resultName()
	enum class Result {
		None,
		Issued,
		Pending,
		Denied,
		Expired,
		Unreachable,
		InvalidResponse,
		InvalidCertificate,
		RateLimited,
		InvalidToken,
		EnrollmentClosed,
		BadRequest,
		NotFound,
		ServerError,
		NoToken,
		ClockSkew,
		LocalError,
		Verification, // the enrollment server's certificate is not acceptable (CA, name, revoked)
	};

	// how the delay of the next attempt grows (06-pki.md §10, maintainer decisions Q2/Q3 of WP11e)
	enum class Backoff {
		None,
		Network, // 60 s doubling to 15 min
		Pending, // 60 s doubling to 15 min
		Closed,	 // 60 s doubling to 1 h
		Denied,	 // 15 min doubling to 24 h
	};

	Phase phase = Phase::Inactive;
	qint64 since = 0;		// Unix seconds of the last phase change
	qint64 lastAttempt = 0; // last contact attempt with the enrollment server (or the local CA)
	qint64 lastContact = 0; // last answer of the enrollment server
	Result lastResult = Result::None;
	QString lastError;		// short English text, no secrets
	qint64 nextAttempt = 0; // 0: as soon as possible
	Backoff backoff = Backoff::None;
	int attempt = 0; // consecutive attempts with the same backoff
	// id of the pending request (PkiEnrollmentProtocol::isValidRequestId()): kept in the SecretStore
	// (requestIdSecret()) and never written to the file; read from the file of an earlier version
	// only, to move it into the SecretStore
	QString pendingId;
	// its first PendingReferenceSize digits: a request is pending (for display and to match the
	// SecretStore entry)
	QString pendingReference;
	qint64 pendingSince = 0;
	bool pendingRenewal = false; // pendingId belongs to a renewal (06-pki.md §9, WP11d decision Q5)
	// an enrollment request was sent with the next key and its outcome is unknown (network error,
	// internal error of the server, certificate not installed): the server may have recorded the
	// request, so the key is used for nothing else until an enrollment attempt was answered
	bool enrollmentUnanswered = false;
	// serial (normalised hex) of the installed certificate whose renewal was denied, and how often in
	// a row: renewed once more with a fresh challenge, then enrolled instead (06-pki.md §10)
	QString renewalDeniedSerial;
	int renewalDenials = 0; // 0..MaximumRenewalDenials
	// when the enrollment server refused the renewal last (Unix s): the renewal is tried again later
	// (PkiEnrollmentClient::RenewalDenialRetrySeconds); 0: refused for good (an administrator denied
	// the renewal request) or unknown
	qint64 renewalDeniedAt = 0;
	// SHA-256 (hex, first 32 digits) over TLS/Enrollment/Url, the token and TLS/CaCertificate:
	// a change resets the backoff (06-pki.md §10)
	QString configurationHash;
	// the certificate this client installed last (serial, normalised hex) and the host name of this
	// computer at that time: the certificate is taken for one of another computer (cloned or
	// renamed) only if the host name has changed since (06-pki.md §10)
	QString installedSerial;
	QString installedHostName;
	// when this client installed it (Unix s; 0: unknown, e.g. written by an earlier version): the
	// status shows it, also for a certificate of the local CA (no answer of an enrollment server)
	qint64 installedAt = 0;
	// the installed certificate is that of another computer: enrolling with a new key (for display)
	bool foreignCertificate = false;
	QString foreignSerial; // of that certificate
	// a host name mismatch of the installed certificate that isn't decided yet (06-pki.md §10):
	// the certificate (serial), the host name seen, the uptime it has lasted (summed over restarts,
	// so that computers that run for less than the period at a time decide as well) and the steps
	QString mismatchSerial;
	QString mismatchHostName;
	qint64 mismatchSeconds = 0; // 0..MaximumMismatchSeconds
	int mismatchSteps = 0;		// 0..MaximumMismatchSteps
	// the key of the last request sent (SHA-256 of its SPKI, hex) and the host name it was sent under:
	// a certificate for that key is this client's, whoever completed its installation
	QString requestedKey;
	QString requestedHostName;

	bool isPending() const
	{
		return pendingReference.isEmpty() == false || pendingId.isEmpty() == false;
	}

	[[nodiscard]] static std::optional<PkiEnrollmentClientState> fromJson(const QByteArray& json);
	QByteArray toJson() const;

	// enrollment.json in the directory of the host certificate file
	static QString filePath(const VeyonConfiguration& configuration);
	// default state if the file does not exist; std::nullopt if it can't be read or parsed
	[[nodiscard]] static std::optional<PkiEnrollmentClientState> load(const QString& path);
	// atomic, mode 0644, same directory checks as the host certificate file
	[[nodiscard]] bool save(const QString& path) const;

	static QString phaseName(Phase phase);
	static QString resultName(Result result);
	static QString backoffName(Backoff backoff);
};
