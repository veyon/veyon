// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>

#include "Certificate.h"
#include "PrivateKey.h"
#include "SecretStore.h"
#include "TlsHostCredentialInstaller.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "platform/Platform.h"
#include "platform/SessionFunctions.h"


TlsHostCredentials::Error TlsHostCredentials::check(const Veyon::Crypto::SecureBuffer& privateKeyDer,
													const QByteArray& certificateChainPem, const QDateTime& now)
{
	if (privateKeyDer.isEmpty())
	{
		return Error::MissingKey;
	}

	const auto privateKey = Veyon::Crypto::PrivateKey::fromPkcs8Der(privateKeyDer);
	if (privateKey.has_value() == false)
	{
		return Error::InvalidKey;
	}

	// QSslKey supports no Ed25519 keys (reserved for 5.0, 06-pki.md §9.4)
	if (privateKey->algorithm() != Veyon::Crypto::KeyAlgorithm::EcP256 &&
		privateKey->algorithm() != Veyon::Crypto::KeyAlgorithm::Rsa)
	{
		return Error::UnsupportedKeyAlgorithm;
	}

	if (certificateChainPem.trimmed().isEmpty())
	{
		return Error::MissingCertificate;
	}

	const auto chain = Veyon::Crypto::Certificate::chainFromPem(certificateChainPem);
	if (chain.has_value() == false || chain->isEmpty())
	{
		return Error::InvalidCertificate;
	}

	const auto& certificate = chain->first();
	if (certificate.publicKey().isNull() || certificate.publicKey() != privateKey->publicKey())
	{
		return Error::KeyMismatch;
	}

	return checkValidity(certificate, now);
}



TlsHostCredentials::Error TlsHostCredentials::checkValidity(const Veyon::Crypto::Certificate& certificate,
															const QDateTime& now)
{
	if (now < certificate.notBefore().addSecs(-NotYetValidToleranceSeconds))
	{
		return Error::NotYetValid;
	}

	if (now > certificate.notAfter())
	{
		return Error::Expired;
	}

	return Error::None;
}



bool TlsHostCredentials::isUsable(Error error)
{
	return error == Error::None || error == Error::NotYetValid || error == Error::Expired;
}



QString TlsHostCredentials::errorString(Error error)
{
	switch (error)
	{
	case Error::None: return {};
	case Error::MissingKey: return QStringLiteral("no host key");
	case Error::InvalidKey: return QStringLiteral("invalid host key");
	case Error::UnsupportedKeyAlgorithm: return QStringLiteral("unsupported host key algorithm");
	case Error::MissingCertificate: return QStringLiteral("no host certificate");
	case Error::InvalidCertificate: return QStringLiteral("invalid host certificate");
	case Error::KeyMismatch: return QStringLiteral("host certificate does not match the host key");
	case Error::NotYetValid: return QStringLiteral("host certificate not yet valid");
	case Error::Expired: return QStringLiteral("host certificate expired");
	}

	return {};
}



std::optional<TlsHostCredentials::Encoded> TlsHostCredentials::load(const VeyonConfiguration& configuration,
																	const QDateTime& now)
{
	// key and certificate from the same side of a switch-over by the enrollment client; without the
	// lock (e.g. timeout) check() still refuses a mismatching pair
	const auto lock = TlsHostCredentialInstaller::lock(LoadLockTimeoutMs);
	if (lock == nullptr)
	{
		vWarning() << "tls: reading the host credentials without the lock";
	}

	auto privateKeyDer = SecretStore::read(PrivateKeySecret);
	if (privateKeyDer.has_value() == false || privateKeyDer->isEmpty())
	{
		vWarning() << "tls:" << qUtf8Printable(errorString(Error::MissingKey)) << PrivateKeySecret;
		return std::nullopt;
	}

	const auto certificateFilePath = TlsHostCredentials::certificateFilePath(configuration);
	QByteArray certificateChainPem;
	const auto fileState = readCertificateFile(certificateFilePath, certificateChainPem);
	if (fileState != FileState::Readable)
	{
		const auto fileError = fileState == FileState::Oversized ? Error::InvalidCertificate : Error::MissingCertificate;
		vWarning() << "tls:" << qUtf8Printable(errorString(fileError)) << certificateFilePath;
		return std::nullopt;
	}

	const auto error = check(*privateKeyDer, certificateChainPem, now);
	if (isUsable(error) == false)
	{
		vWarning() << "tls:" << qUtf8Printable(errorString(error)) << certificateFilePath;
		return std::nullopt;
	}

	const auto certificate = Veyon::Crypto::Certificate::chainFromPem(certificateChainPem)->first();
	if (error == Error::Expired)
	{
		vCritical() << "tls: host certificate" << certificateFilePath << "expired on"
					<< certificate.notAfter().toString(Qt::ISODate) << "- still offered";
	}
	else if (error == Error::NotYetValid)
	{
		vCritical() << "tls: host certificate" << certificateFilePath << "not valid before"
					<< certificate.notBefore().toString(Qt::ISODate) << "- still offered";
	}
	else if (now.addDays(ExpiryWarningDays) >= certificate.notAfter())
	{
		vWarning() << "tls: host certificate" << certificateFilePath << "expires on"
				   << certificate.notAfter().toString(Qt::ISODate);
	}

	return Encoded{std::move(*privateKeyDer), certificateChainPem};
}



TlsHostCredentials::CredentialStatus TlsHostCredentials::status(const VeyonConfiguration& configuration,
																const QDateTime& now, bool checkKey)
{
	CredentialStatus status;
	status.certificateFilePath = certificateFilePath(configuration);
	status.keyChecked = checkKey && SecretStore::isAvailable();

	QByteArray certificateChainPem;
	status.fileState = readCertificateFile(status.certificateFilePath, certificateChainPem);

	const auto chain = Veyon::Crypto::Certificate::chainFromPem(certificateChainPem);
	const auto leaf = chain.has_value() && chain->isEmpty() == false ? std::optional(chain->first()) : leafCertificate(certificateChainPem);
	if (leaf.has_value())
	{
		// a leaf that is followed by something unparseable is never classified as self-signed
		status.kind = chain.has_value() ? certificateKind(*chain) : CertificateKind::CaIssued;
		status.isLeafSelfSigned = leaf->isSelfSigned();
		status.issuer = leaf->issuer();
		status.notBefore = leaf->notBefore();
		status.notAfter = leaf->notAfter();
		status.spkiFingerprint = leaf->spkiFingerprint();
	}

	// a missing, unreadable, empty or oversized certificate file first: that's the state to show
	if (status.fileState == FileState::Oversized)
	{
		status.error = Error::InvalidCertificate;
	}
	else if (status.fileState != FileState::Readable || certificateChainPem.trimmed().isEmpty())
	{
		status.error = Error::MissingCertificate;
	}
	else if (status.keyChecked)
	{
		const auto privateKeyDer = SecretStore::read(PrivateKeySecret);
		const Veyon::Crypto::SecureBuffer noKey;
		status.error = check(privateKeyDer.has_value() ? *privateKeyDer : noKey, certificateChainPem, now);
	}
	else if (chain.has_value() == false || chain->isEmpty())
	{
		status.error = Error::InvalidCertificate;
	}
	else
	{
		status.error = checkValidity(chain->first(), now);
	}

	return status;
}



TlsHostCredentials::CertificateKind TlsHostCredentials::certificateKind(const QList<Veyon::Crypto::Certificate>& chain)
{
	if (chain.isEmpty() || chain.first().isNull())
	{
		return CertificateKind::Unknown;
	}

	// a chain with intermediate/CA certificates always comes from a CA, even if the leaf were
	// self-signed
	if (chain.size() == 1 && chain.first().isSelfSigned())
	{
		return CertificateKind::SelfSigned;
	}

	return CertificateKind::CaIssued;
}



TlsHostCredentials::CertificateKind TlsHostCredentials::certificateKind(const QList<QSslCertificate>& chain)
{
	QList<Veyon::Crypto::Certificate> certificates;
	certificates.reserve(chain.size());
	for (const auto& certificate : chain)
	{
		auto parsed = Veyon::Crypto::Certificate::fromDer(certificate.toDer());
		if (parsed.has_value() == false)
		{
			return CertificateKind::Unknown;
		}
		certificates.append(std::move(*parsed));
	}

	return certificateKind(certificates);
}



TlsHostCredentials::FileState TlsHostCredentials::readCertificateFile(const QString& path, QByteArray& certificateChainPem)
{
	QFile certificateFile(path);
	if (certificateFile.exists() == false)
	{
		return FileState::Missing;
	}

	if (certificateFile.open(QFile::ReadOnly) == false)
	{
		return FileState::Unreadable;
	}

	certificateChainPem = certificateFile.read(Veyon::Crypto::Certificate::MaximumPemSize + 1);
	if (certificateFile.error() != QFile::NoError)
	{
		certificateChainPem.clear();
		return FileState::Unreadable;
	}
	if (certificateChainPem.size() > Veyon::Crypto::Certificate::MaximumPemSize)
	{
		certificateChainPem.clear();
		return FileState::Oversized;
	}

	return FileState::Readable;
}



std::optional<Veyon::Crypto::Certificate> TlsHostCredentials::leafCertificate(const QByteArray& certificateChainPem)
{
	// the end of the first block with the label "CERTIFICATE" or its legacy form
	static const QByteArray endMarkers[] = {QByteArrayLiteral("-----END CERTIFICATE-----"),
											QByteArrayLiteral("-----END X509 CERTIFICATE-----")};

	qsizetype end = -1;
	for (const auto& endMarker : endMarkers)
	{
		const auto index = certificateChainPem.indexOf(endMarker);
		if (index >= 0 && (end < 0 || index + endMarker.size() < end))
		{
			end = index + endMarker.size();
		}
	}
	if (end < 0)
	{
		return std::nullopt;
	}

	return Veyon::Crypto::Certificate::fromPem(QByteArray(certificateChainPem.left(end) + '\n'));
}



std::optional<QByteArray> TlsHostCredentials::leafSpkiSha256(const QString& certificateFilePath)
{
	QByteArray certificateChainPem;
	if (readCertificateFile(certificateFilePath, certificateChainPem) != FileState::Readable)
	{
		return std::nullopt;
	}

	const auto leaf = leafCertificate(certificateChainPem);
	if (leaf.has_value() == false)
	{
		return std::nullopt;
	}

	return leaf->spkiSha256();
}



bool TlsHostCredentials::isLocalServerTlsEnabled(const VeyonConfiguration& configuration)
{
	return isLocalServerTlsEnabled(configuration.tlsServerMode(),
								   VeyonCore::platform().sessionFunctions().isServerTlsHostKeyPossiblyWithheld());
}



bool TlsHostCredentials::isLocalServerTlsEnabled(VeyonCore::TlsServerMode serverMode, bool hostKeyPossiblyWithheld)
{
	switch (serverMode)
	{
	case VeyonCore::TlsServerMode::Disabled:
		return false;
	case VeyonCore::TlsServerMode::Required:
		// speaks TLS or accepts nothing, so a plain answer is never the own server, whatever the (unsure)
		// guess about the host key says
		return true;
	case VeyonCore::TlsServerMode::Optional:
		break;
	}

	return hostKeyPossiblyWithheld == false;
}



QString TlsHostCredentials::certificateFilePath(const VeyonConfiguration& configuration)
{
	const auto configuredPath = configuration.tlsHostCertificateFile();
	if (configuredPath.isEmpty())
	{
		return defaultCertificateFilePath();
	}

	return configuredPath;
}



std::optional<TlsHostCredentials> TlsHostCredentials::fromEncoded(const Encoded& encoded, const QDateTime& now)
{
	const auto error = check(encoded.privateKeyDer, encoded.certificateChainPem, now);
	if (isUsable(error) == false)
	{
		vWarning() << "tls:" << qUtf8Printable(errorString(error));
		return std::nullopt;
	}
	if (error != Error::None)
	{
		vWarning() << "tls:" << qUtf8Printable(errorString(error)) << "- still offered";
	}

	const auto privateKey = Veyon::Crypto::PrivateKey::fromPkcs8Der(encoded.privateKeyDer);
	const auto privateKeyPem = privateKey->toPkcs8Pem();
	if (privateKeyPem.has_value() == false)
	{
		vWarning() << "tls:" << qUtf8Printable(errorString(Error::InvalidKey));
		return std::nullopt;
	}

	// QSslKey keeps its own copy (OpenSSL key object), only this temporary copy can be wiped
	auto unprotectedPem = privateKeyPem->toUnprotectedByteArray();
	TlsHostCredentials credentials;
	credentials.m_privateKey = QSslKey(unprotectedPem,
									   privateKey->algorithm() == Veyon::Crypto::KeyAlgorithm::Rsa ? QSsl::Rsa : QSsl::Ec,
									   QSsl::Pem, QSsl::PrivateKey);
	unprotectedPem.fill(0);

	const auto chain = Veyon::Crypto::Certificate::chainFromPem(encoded.certificateChainPem);
	for (const auto& certificate : *chain)
	{
		credentials.m_certificateChain.append(certificate.toQSslCertificate());
	}

	if (credentials.m_privateKey.isNull() || credentials.m_certificateChain.first().isNull())
	{
		vWarning() << "tls: host credentials not accepted by the TLS backend";
		return std::nullopt;
	}

	return credentials;
}



std::optional<TlsHostCredentials> TlsHostCredentials::fromServiceResponse(const IpcMessage::Response& response,
																		  const QDateTime& now)
{
	if (response.ok == false)
	{
		vWarning() << "tls: no host key from the service:" << response.error;
		return std::nullopt;
	}

	const auto encodedKey = response.result.value(IpcProtocol::Key::TlsKey);
	const auto certificateChain = response.result.value(IpcProtocol::Key::CertificateChain);
	if (encodedKey.isString() == false || certificateChain.isString() == false)
	{
		vWarning() << "tls: malformed host key response";
		return std::nullopt;
	}

	auto decodedKey = QByteArray::fromBase64Encoding(encodedKey.toString().toLatin1(),
													 QByteArray::AbortOnBase64DecodingErrors);
	Encoded encoded{Veyon::Crypto::SecureBuffer::fromByteArray(decodedKey.decoded),
					certificateChain.toString().toUtf8()};
	decodedKey.decoded.fill(0);

	if (decodedKey.decodingStatus != QByteArray::Base64DecodingStatus::Ok)
	{
		vWarning() << "tls: malformed host key response";
		return std::nullopt;
	}

	return fromEncoded(encoded, now);
}
