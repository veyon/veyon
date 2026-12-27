// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>
#include <QHostAddress>

#include "PkiAuthority.h"
#include "pki/TrustBundle.h"

#include <functional>

class VeyonConfiguration;

// The CA operations of `veyon-cli tls` and the configurator tabs (06-pki.md §12, 09-ui.md §2.3-§3),
// shared so that both front ends behave the same: privilege and CA-host checks, the approver name,
// writing TLS/RevokedSerials after a revocation, creating and importing trust bundles and the steps
// of creating a CA with a verified backup. Error texts are translated and safe to show (untrusted
// names are made printable by the callers).
class PkiAuthorityOperations
{
	Q_DECLARE_TR_FUNCTIONS(PkiAuthorityOperations)
public:
	enum class Status {
		Ok,
		Failed,
		InvalidArguments,
		InsufficientPrivileges,
		NotCaHost,
	};

	struct Result
	{
		Status status = Status::Ok;
		QString error = {};
		// Failed after the configuration was saved (applying it failed, e.g. the firewall exception)
		bool saved = false;

		bool isOk() const
		{
			return status == Status::Ok;
		}
	};

	// saves the configuration; Written, or an error text and whether it lacked privileges
	enum class WriteResult {
		Written,
		SavedNotApplied,
		InsufficientPrivileges,
		Failed,
	};
	// test seams: the whole configuration (TLS/CaCertificate, URL, modes) and TLS/RevokedSerials
	// alone (written right away, without the pending changes of other configurator pages)
	using ConfigurationWriter = std::function<WriteResult(QString& errorString)>;
	using RevokedSerialsWriter = std::function<WriteResult(const QStringList& serials, QString& errorString)>;
	// TLS/RevokedSerials as saved (std::nullopt if it can't be read)
	using RevokedSerialsReader = std::function<std::optional<QStringList>()>;

	static constexpr int MinimumWindowHours = 1;
	static constexpr int MaximumWindowHours = 168;
	static constexpr int DefaultWindowHours = 24;
	static constexpr auto DefaultBundleFileName = "veyon-trust-bundle.json";
	// encrypted CA key backup with issue log (base64 of at most MaximumCaKeyPlaintextSize, JSON)
	static constexpr qsizetype MaximumBackupFileSize = 2 * SecretExport::MaximumCaKeyPlaintextSize;

	explicit PkiAuthorityOperations(PkiAuthority::Clock clock = {});

	PkiAuthority& authority()
	{
		return m_authority;
	}

	QDateTime now() const;

	void setConfigurationWriter(const ConfigurationWriter& writer)
	{
		m_configurationWriter = writer;
	}

	void setRevokedSerialsWriter(const RevokedSerialsWriter& writer)
	{
		m_revokedSerialsWriter = writer;
	}

	void setRevokedSerialsReader(const RevokedSerialsReader& reader)
	{
		m_revokedSerialsReader = reader;
	}

	// whether the system configuration is writable (test seam; default: isSystemConfigurationWritable())
	void setConfigurationWritableCheck(const std::function<bool()>& check)
	{
		m_configurationWritable = check;
	}

	// the SecretStore is available (else InsufficientPrivileges)
	static Result checkPrivileges();
	// checkPrivileges() and this is the CA host (else NotCaHost)
	static Result checkCaHost();
	// the system configuration is writable
	Result checkConfigurationWritable() const;
	static bool isSystemConfigurationWritable();

	// the logged-on user (approver of requests, issue log), printable and at most
	// PkiIssueLog::MaximumApproverLength characters; "admin" if unknown
	static QString approver();

	// --- CA host ---

	// opens the enrollment window for hours (MinimumWindowHours..MaximumWindowHours) from now, or
	// closes it (hours = 0); acceptClock: the admin declares the clock of this computer right, so
	// that certificates issued while it was ahead don't keep the window closed
	// (PkiAuthority::acceptClock())
	Result setEnrollmentWindow(int hours, bool acceptClock = false);
	Result setPolicy(PkiState::Policy policy);
	// increments the token generation: every bundle created so far is invalid (06-pki.md §5)
	Result revokeAllTokens();

	// approvals under the user name of the logged-on user (approver()); refused for the names the
	// enrollment server records (PkiAuthority::isReservedApprover())
	Result checkApprover() const;

	// approve/deny a pending request; approve writes TLS/RevokedSerials if serials got revoked
	// (approved replacement, 06-pki.md §8)
	Result approveRequest(int number, const std::optional<QStringList>& dnsNames,
						  const std::optional<QList<QHostAddress>>& ipAddresses, QStringList* revokedSerials = nullptr);
	Result denyRequest(int number);
	Result resetHost(const QString& name);
	// a serial of the issue log, else all certificates of a host name or IP address; then
	// TLS/RevokedSerials (06-pki.md §11.3)
	Result revoke(const QString& serialOrHost, QStringList* revokedSerials = nullptr);
	// revoke() for all certificates of the name, then resetHost(); the approver is checked first, so
	// that a refused approver doesn't leave the host revoked without pre-approval
	Result revokeAndResetHost(const QString& name, QStringList* revokedSerials = nullptr);
	// key-theft alarm of the superseded serial (06-pki.md §9): removed once the admin has decided;
	// InvalidArguments for a malformed serial, Failed if there is no such alarm
	Result acknowledgeKeyTheftAlarm(const QString& serial);
	// the admin action of a key-theft alarm (06-pki.md §9): revokes the certificates of all its names,
	// writes TLS/RevokedSerials with the superseded and the current serial also if the issue log
	// lacks them (compacted, restored without issue log), pre-approves the next request of the first
	// name and acknowledges the alarm (an alarm acknowledged meanwhile is no error); revokedSerials is
	// set once TLS/RevokedSerials has been written, also if a later step fails
	Result revokeAndResetKeyTheftHost(const PkiState::KeyTheftAlarm& alarm, QStringList* revokedSerials = nullptr);
	// writes TLS/RevokedSerials = effectiveRevokedSerials(configured + additionalSerials)
	Result writeRevokedSerials(const QStringList& additionalSerials = {});
	// entries of TLS/PinnedFingerprints for one of the names (normalised host names or addresses):
	// revocation doesn't affect a pin of a self-signed key (06-pki.md §11.3), the admin removes or
	// replaces these pins
	static QStringList pinnedEntriesForNames(const QStringList& names);
	// the names of the certificates with these serials (issue log)
	QStringList namesOfSerials(const QStringList& serials);
	// removes the superseded entries of a host name or IP address from the issue log (06-pki.md
	// §11.2); with revokeUnexpired the serials of removed certificates that are still valid go into
	// TLS/RevokedSerials
	Result compactIssueLog(const QString& name, bool revokeUnexpired, PkiAuthority::Compaction* compaction = nullptr);

	// trust bundle for the current enrollment window (06-pki.md §4): TLS/CaCertificate if set (CA
	// rotation), else the issuing CA; TLS/Enrollment/Url; validity and renewal days of the
	// configuration; with withModes the current TLS modes
	std::optional<TrustBundle> createTrustBundle(bool withModes, Result* result);
	// createTrustBundle() written to a private file (it contains the enrollment token)
	Result writeTrustBundle(const QString& fileName, bool withModes);

	// --- any host ---

	// applies a trust bundle to the configuration and the SecretStore (enrollment token) and saves
	// the configuration (`tls bundle import`, NSIS /TrustBundle=)
	Result importTrustBundle(TrustBundle& bundle);

	// --- CA creation (trust setup wizard, `tls ca create`, 09-ui.md §3) ---

	// "https://<FQDN or host name>:<TLS/Enrollment/Port>"
	static QString defaultEnrollmentUrl();
	// refuses where no CA can be created: build without enrollment server, no privileges, CA exists
	Result checkCaCreation();
	// writes the backup of the prepared CA to fileName (private file), reads it back and verifies it;
	// returns the verification time
	std::optional<qint64> writeVerifiedBackup(const PkiAuthority::PreparedCa& prepared, const QString& fileName,
											  Veyon::Crypto::ByteView passphrase, SecretExport::Kdf kdf, Result* result);
	// stores the CA (PkiAuthority::createCa()), then sets TLS/CaCertificate and TLS/Enrollment/Url
	// and saves the configuration; the CA stays if saving fails (it is retried by the caller)
	Result createCa(const PkiAuthority::PreparedCa& prepared, qint64 backupVerifiedAt, PkiState::Policy policy,
					const QString& enrollmentUrl);
	struct RestoreResult
	{
		Result result = {};
		bool imported = false;			 // the CA is stored (also if the configuration failed)
		bool issueLogIncomplete = false; // the backup contains no issue log
	};
	// restores the CA from a backup file on a computer without CA (`tls ca import-key`, "Restore CA
	// from backup"): checkCaCreation(), import, then configureCaHost(effectiveEnrollmentUrl())
	RestoreResult restoreCaBackup(const QString& fileName, Veyon::Crypto::ByteView passphrase);
	// a restore or creation whose configuration couldn't be saved (isCaHostConfigured() == false):
	// decrypts the backup, refuses it unless it contains the stored CA, then configureCaHost()
	Result completeCaHostConfiguration(const QString& fileName, Veyon::Crypto::ByteView passphrase);

	// TLS/CaCertificate contains the stored CA and TLS/Enrollment/Url is a valid address (a CA
	// creation or restore whose configuration couldn't be saved leaves this incomplete)
	bool isCaHostConfigured();
	// a valid TLS/Enrollment/Url, else defaultEnrollmentUrl()
	static QString effectiveEnrollmentUrl();
	// what to do after the configuration of a stored CA failed: apply the saved configuration again
	// (failure.saved, e.g. the firewall exception failed) or run the command again (not saved)
	static QString configurationRecoveryHint(const Result& failure, const QString& command);
	// TLS/CaCertificate (the CA, unless it is configured already) and TLS/Enrollment/Url, saved
	Result configureCaHost(const QString& enrollmentUrl);
	// saves VeyonCore::config() with the configuration writer (trust setup wizard, harden)
	Result saveConfiguration();
	// this host's certificate (enrollment client step with the local authority, 06-pki.md §11.1)
	Result issueLocalCertificate(VeyonConfiguration& configuration);

	// writes a backup of the stored CA to fileName and verifies it (`tls ca export-key`)
	Result exportVerifiedBackup(const QString& fileName, Veyon::Crypto::ByteView passphrase, bool includeIssueLog,
								SecretExport::Kdf kdf);

	static WriteResult writeSystemConfiguration(QString& errorString);
	static std::optional<QStringList> readRevokedSerialsFromSystemConfiguration();
	static WriteResult writeRevokedSerialsToSystemConfiguration(const QStringList& serials, QString& errorString);

	// RFC 4180 field; a leading =, +, - or @ is quoted with ' so spreadsheets don't evaluate it
	static QString csvField(QString value);
	static QString csvLine(const QStringList& fields);

	// reads a JSON object file of at most maximumSize bytes; the buffer is zeroed afterwards
	static std::optional<QJsonObject> readJsonObjectFile(const QString& fileName, qsizetype maximumSize, QString* error);

private:
	Result fail(Status status, const QString& error) const;
	Result authorityError(const QString& action) const;
	Result write(WriteResult writeResult, const QString& errorString) const;

	PkiAuthority m_authority;
	PkiAuthority::Clock m_clock;
	ConfigurationWriter m_configurationWriter;
	RevokedSerialsWriter m_revokedSerialsWriter;
	RevokedSerialsReader m_revokedSerialsReader;
	std::function<bool()> m_configurationWritable;
};
