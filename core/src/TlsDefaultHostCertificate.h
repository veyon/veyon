// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QHostAddress>

#include "Certificate.h"
#include "VeyonCore.h"

#include <functional>
#include <optional>
#include <veyonconfig.h>

class VeyonConfiguration;

namespace Veyon::Crypto {
class PrivateKey;
}

// The self-signed default host certificate (05-tls.md §2a, WP24): veyon-service calls provision()
// once per start, before it starts any server. Without a usable host key and certificate
// (TlsHostCredentials) it creates a self-signed certificate in TLS/HostCertificateFile or the default
// path (06-pki.md §3) for the existing host key (EC P-256 or RSA, so that pins of it stay valid) or a
// new EC P-256 key in the SecretStore (tls/hostKey), so that TLS is available without any rollout.
// It never overwrites a host key that exists but can't be read, nor a certificate file that can't be
// read or is too large, never replaces a CA-issued certificate, never runs while a
// trust anchor is configured (the enrollment client, 06-pki.md §10, provisions CA-issued
// credentials then and replaces the self-signed ones) and never renews: an expired or not yet valid
// self-signed certificate stays usable (pins ignore the validity, 05-tls.md §5.1), so its pin stays
// valid. All session servers of the computer share it via IPC GetTlsHostKey.
//
// Never logs key material; the certificate file is public.
class VEYON_CORE_EXPORT TlsDefaultHostCertificate
{
public:
	static constexpr int ValidityDays = 3650;

	enum class Result {
		Disabled,			   // TLS/ServerMode=Disabled: nothing to do
		Usable,				   // usable host key and certificate present, kept
		KeptCaIssued,		   // unusable CA-issued certificate, not replaced (enrollment client's job)
		TrustAnchorConfigured, // no usable certificate, but TLS/CaCertificate is set (enrollment client's job)
		Created,			   // self-signed certificate (and key, if needed) written
		Failed,				   // SecretStore unavailable, key or certificate file unreadable, writing failed
	};

	// names and addresses of this computer at creation time (SAN entries)
	struct HostIdentity
	{
		QString hostName;
		QString fullyQualifiedDomainName;
		QList<QHostAddress> ipAddresses;
	};

	// hostIdentity: currentHostIdentity() (determined only if a certificate is created)
	[[nodiscard]] static Result provision(const VeyonConfiguration& configuration,
										  const std::optional<HostIdentity>& hostIdentity = std::nullopt,
										  const QDateTime& now = QDateTime::currentDateTimeUtc());

	// QHostInfo::localHostName(), HostAddress::localFQDN() and the addresses of all interfaces
	// which are up, except loopback, link-local and multicast addresses
	[[nodiscard]] static HostIdentity currentHostIdentity();

	// subjectAltName: host name and FQDN (ACE form, lower case, without trailing dot, invalid names
	// skipped; "_" is allowed)
	// and the IP addresses (unicast, without loopback, link-local and scope id), at most
	// SelfSignedCertificate::MaximumSubjectAlternativeNames entries; CN: host name
	[[nodiscard]] static std::optional<Veyon::Crypto::Certificate> createCertificate(const Veyon::Crypto::PrivateKey& key,
																					 const HostIdentity& hostIdentity,
																					 const QDateTime& now);

#if defined(VEYON_WITH_TESTS)
	// Windows: unit tests can't create directories owned by SYSTEM or Administrators, so they skip
	// the directory checks of withCertificateFile() (WindowsTrustedDirectoryTest covers them)
	static void setSkipWindowsDirectoryChecks(bool skip);
#endif

private:
	// share the file functions below (06-pki.md §3, §9.4)
	friend class TlsHostCredentialInstaller;
	friend class PkiEnrollmentClientState;

	// atomic replacement (temporary file + rename) with mode 0644 in a directory that only the
	// service can write to (created if missing)
	[[nodiscard]] static bool writeCertificateFile(const QString& path, const QByteArray& certificatePem);
	// removes the file (true if it does not exist) after the same directory checks
	[[nodiscard]] static bool removeCertificateFile(const QString& path);

	using CertificateFileWriter = std::function<bool(const QString& verifiedPath)>;

	// platform part (TlsDefaultHostCertificateUnix.cpp, ...Windows.cpp): verifies the directory of the
	// certificate file (creating missing ones as below) and that the file, if it exists, is a regular
	// file; then calls writer with the path to write to and returns its result, false if refused.
	// Unix: the path is resolved from the root by descriptor; a symbolic link is followed only if it
	// lies in a trusted directory (and, in a sticky one like /tmp, belongs to root or the service
	// user), so /var -> /private/var (macOS) or a relocated /var/lib work; every directory on the
	// resolved path must belong to root or the service user and must not be writable by others
	// (ancestors: unless sticky); missing directories are created with mode 0755.
	// Windows: the parent of the directory must belong to SYSTEM or Administrators, the directory
	// itself must belong to SYSTEM or Administrators and have a protected DACL that grants others at
	// most read and execute access (configured directories have to be prepared accordingly, e.g. with
	// "icacls <dir> /inheritance:r /grant:r *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F
	// *S-1-5-32-545:(OI)(CI)RX" and an owner change to Administrators; directories below
	// C:\Program Files belong to TrustedInstaller and are refused); no reparse point is followed;
	// the default directory is created or moved aside as in prepareDefaultCertificateDirectory(), a
	// configured one must exist; both handles are held until writer returned
	[[nodiscard]] static bool withCertificateFile(const QString& path, const CertificateFileWriter& writer);

	// platform part, at every start before the certificate is read: Windows creates
	// %ProgramData%\Veyon\tls (SYSTEM/Administrators full access, users read) or moves an existing
	// one aside that is untrusted, a reparse point or can't be opened, so that nobody but the service
	// controls the file the TLS identity is read from; Unix has nothing to do (/var/lib is root's)
	[[nodiscard]] static bool prepareDefaultCertificateDirectory();

	// once per start (05-tls.md §2a); public data only
	static void logSelfSignedCertificate(const VeyonConfiguration& configuration, const QString& path,
										 const QString& spkiFingerprint);
};
