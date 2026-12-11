// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QSslCertificate>
#include <QSslKey>

#include "Certificate.h"
#include "IpcMessage.h"
#include "SecureBuffer.h"

#include <optional>

class VeyonConfiguration;

// The TLS identity of this host (05-tls.md §2, 06-pki.md §3): the private key in the SecretStore
// (tls/hostKey, PKCS#8 DER) and the public certificate chain (leaf first) in
// TLS/HostCertificateFile or the default path. veyon-service loads and checks both and hands them
// to its session servers via IPC GetTlsHostKey (02-ipc.md §6), which keep them in memory only.
// Never logs key material.
class VEYON_CORE_EXPORT TlsHostCredentials
{
public:
	static constexpr auto PrivateKeySecret = QLatin1String("tls/hostKey");
	// warn about the expiry of the host certificate this many days ahead
	static constexpr int ExpiryWarningDays = 60;
	// notBefore tolerance for clocks that are slightly behind the issuing CA host (05-tls.md §5.2)
	static constexpr int NotYetValidToleranceSeconds = 5 * 60;
	// load() waits at most this long for TlsHostCredentialInstaller::lock()
	static constexpr int LoadLockTimeoutMs = 5 * 1000;

	enum class Error {
		None,
		MissingKey,
		InvalidKey,
		UnsupportedKeyAlgorithm,
		MissingCertificate,
		InvalidCertificate,
		KeyMismatch,
		NotYetValid,
		Expired,
	};

	// SelfSigned: the leaf is self-signed (05-tls.md §2a), CaIssued: issued by someone else, Unknown:
	// no certificate or one that can't be parsed
	enum class CertificateKind {
		Unknown,
		SelfSigned,
		CaIssued,
	};

	// the certificate file as found by status()
	enum class FileState {
		Missing,
		Readable,
		Unreadable, // exists, but can't be opened or read
		Oversized,	// larger than Certificate::MaximumPemSize
	};

	// as stored and as transferred via IPC
	struct Encoded
	{
		Veyon::Crypto::SecureBuffer privateKeyDer;
		QByteArray certificateChainPem;
	};

	// state of this host's credentials for display (configurator, 09-ui.md §2.1) and for the
	// provisioning of the self-signed default certificate (TlsDefaultHostCertificate); public data only
	struct CredentialStatus
	{
		QString certificateFilePath;
		FileState fileState = FileState::Missing;
		// MissingCertificate (missing, unreadable or empty) or InvalidCertificate (oversized) for the
		// file, otherwise the result of check(); with checkKey false or without access to the
		// SecretStore (keyChecked false) only the certificate is checked (MissingCertificate,
		// InvalidCertificate, NotYetValid, Expired, None)
		Error error = Error::MissingCertificate;
		bool keyChecked = false;
		// classified by the leaf (the first certificate), also if a later part of the chain is
		// defective, so that a damaged CA-issued chain is never taken for a replaceable file
		CertificateKind kind = CertificateKind::Unknown;
		// the leaf is self-signed although kind is CaIssued because more (or something damaged)
		// follows it in the file; for display only, the file is never replaced
		bool isLeafSelfSigned = false;
		// of the leaf certificate (unset for CertificateKind::Unknown); display-safe
		QString issuer;
		QDateTime notBefore;
		QDateTime notAfter;
		QString spkiFingerprint;
	};

	TlsHostCredentials() = default;

	const QList<QSslCertificate>& certificateChain() const
	{
		return m_certificateChain;
	}

	const QSslKey& privateKey() const
	{
		return m_privateKey;
	}

	// key is PKCS#8 (EC P-256 or RSA, the host key types of 06-pki.md §11), the chain 1..16 PEM
	// certificates, the key belongs to the first one, which is valid at the given time (NotYetValid
	// and Expired are reported, but see isUsable())
	[[nodiscard]] static Error check(const Veyon::Crypto::SecureBuffer& privateKeyDer, const QByteArray& certificateChainPem,
									 const QDateTime& now);
	[[nodiscard]] static QString errorString(Error error);

	// the credentials can be used for TLS: also with a certificate outside its validity period,
	// since the verifying peer decides about it (CA: expired, pins ignore the validity, 05-tls.md §5)
	[[nodiscard]] static bool isUsable(Error error);

	// service side: reads and checks tls/hostKey and the certificate file; logs why nothing was
	// returned, warns about an upcoming expiry and complains about a certificate outside its
	// validity period, which is returned nevertheless
	[[nodiscard]] static std::optional<Encoded> load(const VeyonConfiguration& configuration,
													 const QDateTime& now = QDateTime::currentDateTimeUtc());

	// reads the certificate file and, if checkKey is set and the SecretStore is available, the key;
	// never logs
	[[nodiscard]] static CredentialStatus status(const VeyonConfiguration& configuration,
												 const QDateTime& now = QDateTime::currentDateTimeUtc(),
												 bool checkKey = true);

	// SPKI SHA-256 of the first certificate in the given file (the own-certificate pin for loopback
	// connections, 05-tls.md §4.6a); unset if the file can't be read or has no certificate; never logs
	[[nodiscard]] static std::optional<QByteArray> leafSpkiSha256(const QString& certificateFilePath);

	// the Veyon Server of this computer speaks TLS if it has a host certificate: TLS/ServerMode is not
	// Disabled and veyon-service does not withhold the host key from it; with Required it never speaks
	// plain, whether it got the key or not; a plain answer from the own port then is a downgrade
	// (05-tls.md §4, WP7 details)
	[[nodiscard]] static bool isLocalServerTlsEnabled(const VeyonConfiguration& configuration);
	[[nodiscard]] static bool isLocalServerTlsEnabled(VeyonCore::TlsServerMode serverMode, bool hostKeyPossiblyWithheld);

	[[nodiscard]] static CertificateKind certificateKind(const QList<Veyon::Crypto::Certificate>& chain);
	// the same for a chain of a TlsServerPolicy; QSslCertificate::isSelfSigned() is false for the
	// self-signed host certificates of Veyon (keyUsage without keyCertSign)
	[[nodiscard]] static CertificateKind certificateKind(const QList<QSslCertificate>& chain);

	// TLS/HostCertificateFile or, if empty, defaultCertificateFilePath()
	static QString certificateFilePath(const VeyonConfiguration& configuration);
	// /var/lib/veyon/tls/host-cert.pem, %ProgramData%\Veyon\tls\host-cert.pem (06-pki.md §3)
	static QString defaultCertificateFilePath();

	// checked credentials for QSslSocket
	[[nodiscard]] static std::optional<TlsHostCredentials> fromEncoded(const Encoded& encoded,
																	   const QDateTime& now = QDateTime::currentDateTimeUtc());

	// session server side: the result of GetTlsHostKey
	[[nodiscard]] static std::optional<TlsHostCredentials> fromServiceResponse(const IpcMessage::Response& response,
																			   const QDateTime& now = QDateTime::currentDateTimeUtc());

private:
	friend class TlsHostCredentialInstaller;
	friend class PkiEnrollmentClient;

	// reads at most Certificate::MaximumPemSize bytes
	[[nodiscard]] static FileState readCertificateFile(const QString& path, QByteArray& certificateChainPem);
	// the first CERTIFICATE block of a PEM text, if it can be parsed on its own
	[[nodiscard]] static std::optional<Veyon::Crypto::Certificate> leafCertificate(const QByteArray& certificateChainPem);
	[[nodiscard]] static Error checkValidity(const Veyon::Crypto::Certificate& certificate, const QDateTime& now);

	QList<QSslCertificate> m_certificateChain;
	QSslKey m_privateKey;
};
