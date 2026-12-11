// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QSaveFile>
#include <QThread>
#include <QUrl>

#include "CryptoError.h"
#include "HostAddress.h"
#include "PrivateKey.h"
#include "SecretStore.h"
#include "SelfSignedCertificate.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsConfiguration.h"

#include <algorithm>

using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SelfSignedCertificate;


// an existing usable host key (EC P-256 or RSA, TlsHostCredentials::check()) is kept, so that a pin of
// it (05-tls.md §5.5) and a certificate issued for it stay valid when only the certificate was lost
// or damaged; nothing is decided if the key exists but can't be read
enum class HostKeyState {
	Usable,
	Replaceable, // absent, damaged or of an unsupported type
	Unreadable,
};

static HostKeyState existingHostKey(std::optional<PrivateKey>& hostKey)
{
	const auto privateKeyDer = SecretStore::read(TlsHostCredentials::PrivateKeySecret);
	if (privateKeyDer.has_value() == false)
	{
		const auto exists = SecretStore::exists(TlsHostCredentials::PrivateKeySecret);
		return exists.has_value() && *exists == false ? HostKeyState::Replaceable : HostKeyState::Unreadable;
	}

	hostKey = PrivateKey::fromPkcs8Der(*privateKeyDer);
	if (hostKey.has_value() == false ||
		(hostKey->algorithm() != KeyAlgorithm::EcP256 && hostKey->algorithm() != KeyAlgorithm::Rsa))
	{
		hostKey.reset();
		return HostKeyState::Replaceable;
	}

	return HostKeyState::Usable;
}



static bool isUsableHostAddress(const QHostAddress& address)
{
	return (address.protocol() == QAbstractSocket::IPv4Protocol || address.protocol() == QAbstractSocket::IPv6Protocol) &&
		address.isLoopback() == false && address.isLinkLocal() == false && address.isMulticast() == false &&
		address.isBroadcast() == false && address != QHostAddress(QHostAddress::AnyIPv4) &&
		address != QHostAddress(QHostAddress::AnyIPv6);
}



TlsDefaultHostCertificate::Result TlsDefaultHostCertificate::provision(const VeyonConfiguration& configuration,
																	   const std::optional<HostIdentity>& hostIdentity,
																	   const QDateTime& now)
{
	if (TlsConfiguration::serverMode(configuration) == VeyonCore::TlsServerMode::Disabled)
	{
		return Result::Disabled;
	}

	// before anything is read from it (Windows: a directory pre-created by a user is moved aside)
	if (QFileInfo(TlsHostCredentials::certificateFilePath(configuration)).absoluteFilePath() ==
			QFileInfo(TlsHostCredentials::defaultCertificateFilePath()).absoluteFilePath() &&
		prepareDefaultCertificateDirectory() == false)
	{
		return Result::Failed;
	}

	const auto status = TlsHostCredentials::status(configuration, now);
	if (status.keyChecked == false)
	{
		vCritical() << "tls: secret store not available - can't check or create the host key";
		return Result::Failed;
	}

	if (TlsHostCredentials::isUsable(status.error))
	{
		if (status.kind == TlsHostCredentials::CertificateKind::SelfSigned)
		{
			logSelfSignedCertificate(configuration, status.certificateFilePath, status.spkiFingerprint);
		}
		return Result::Usable;
	}

	const auto reason = TlsHostCredentials::errorString(status.error);

	// might be a CA-issued certificate
	if (status.fileState == TlsHostCredentials::FileState::Unreadable ||
		status.fileState == TlsHostCredentials::FileState::Oversized)
	{
		vCritical() << "tls: host certificate file" << status.certificateFilePath
					<< "can't be read or is too large - not replacing it";
		return Result::Failed;
	}

	if (status.kind == TlsHostCredentials::CertificateKind::CaIssued)
	{
		vCritical() << "tls:" << qUtf8Printable(reason) << "- not replacing the CA-issued host certificate"
					<< status.certificateFilePath;
		return Result::KeptCaIssued;
	}

	// the enrollment client (06-pki.md §10) provisions the host then; a self-signed certificate
	// would only make masters with this trust anchor fail with untrusted-ca instead of falling back
	const auto caCertificate = configuration.tlsCaCertificate();
	if (caCertificate.trimmed().isEmpty() == false)
	{
		if (TlsClientPolicy::parseCaCertificates(caCertificate.toUtf8()).has_value() == false)
		{
			vWarning() << "tls: TLS/CaCertificate is set but invalid";
		}
		vWarning() << "tls:" << qUtf8Printable(reason)
				   << "- not creating a self-signed host certificate since a trust anchor (TLS/CaCertificate) is configured";
		return Result::TrustAnchorConfigured;
	}

	if (QDir::isAbsolutePath(status.certificateFilePath) == false)
	{
		vCritical() << "tls: host certificate file path" << status.certificateFilePath << "is not absolute";
		return Result::Failed;
	}

	std::optional<PrivateKey> hostKey;
	const auto hostKeyState = existingHostKey(hostKey);
	if (hostKeyState == HostKeyState::Unreadable)
	{
		vCritical() << "tls: the host key" << TlsHostCredentials::PrivateKeySecret
					<< "exists but can't be read - leaving key and certificate unchanged; repair the secret store "
					   "(see the preceding log lines) or remove the secret"
					<< TlsHostCredentials::PrivateKeySecret
					<< "to let the service create a new host identity (pins of this computer have to be collected again)";
		return Result::Failed;
	}

	vInfo() << "tls:" << qUtf8Printable(reason) << "- creating a self-signed host certificate" << status.certificateFilePath;

	const auto isNewKey = hostKeyState != HostKeyState::Usable;
	if (isNewKey)
	{
		hostKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		if (hostKey.has_value() == false)
		{
			vCritical() << "tls: failed to generate the host key:" << Veyon::Crypto::lastError();
			return Result::Failed;
		}
	}

	const auto certificate = createCertificate(*hostKey, hostIdentity.has_value() ? *hostIdentity : currentHostIdentity(), now);
	if (certificate.has_value() == false)
	{
		vCritical() << "tls: failed to create the self-signed host certificate:" << Veyon::Crypto::lastError();
		return Result::Failed;
	}

	// the certificate first: writing it fails if TLS/HostCertificateFile is not writable, and then
	// nothing has changed; if storing the key fails afterwards, certificate and key don't match and
	// the next start creates both again
	if (writeCertificateFile(status.certificateFilePath, certificate->toPem()) == false)
	{
		return Result::Failed;
	}

	if (isNewKey)
	{
		const auto privateKeyDer = hostKey->toPkcs8Der();
		if (privateKeyDer.has_value() == false || SecretStore::write(TlsHostCredentials::PrivateKeySecret, *privateKeyDer) == false)
		{
			vCritical() << "tls: failed to store the host key - certificate and key will be created again at the next start";
			return Result::Failed;
		}
	}

	// self-check: exactly what GetTlsHostKey will load
	const auto newStatus = TlsHostCredentials::status(configuration, now);
	if (newStatus.error != TlsHostCredentials::Error::None ||
		newStatus.kind != TlsHostCredentials::CertificateKind::SelfSigned ||
		newStatus.spkiFingerprint != certificate->spkiFingerprint())
	{
		vCritical() << "tls: self-signed host certificate" << status.certificateFilePath << "not usable after writing:"
					<< qUtf8Printable(TlsHostCredentials::errorString(newStatus.error));
		return Result::Failed;
	}

	vInfo() << "tls: created self-signed host certificate" << status.certificateFilePath << "for"
			<< certificate->dnsNames() << certificate->ipAddresses() << "valid until"
			<< certificate->notAfter().toString(Qt::ISODate) << (isNewKey ? "with a new key" : "for the existing key");
	logSelfSignedCertificate(configuration, status.certificateFilePath, certificate->spkiFingerprint());

	return Result::Created;
}



TlsDefaultHostCertificate::HostIdentity TlsDefaultHostCertificate::currentHostIdentity()
{
	HostIdentity hostIdentity;
	hostIdentity.hostName = QHostInfo::localHostName();
	hostIdentity.fullyQualifiedDomainName = HostAddress::localFQDN();

	const auto interfaces = QNetworkInterface::allInterfaces();
	for (const auto& networkInterface : interfaces)
	{
		const auto flags = networkInterface.flags();
		if (flags.testFlag(QNetworkInterface::IsUp) == false || flags.testFlag(QNetworkInterface::IsLoopBack))
		{
			continue;
		}

		const auto entries = networkInterface.addressEntries();
		for (const auto& entry : entries)
		{
			hostIdentity.ipAddresses.append(entry.ip());
		}
	}

	return hostIdentity;
}



std::optional<Veyon::Crypto::Certificate> TlsDefaultHostCertificate::createCertificate(const PrivateKey& key,
																					   const HostIdentity& hostIdentity,
																					   const QDateTime& now)
{
	SelfSignedCertificate::Parameters parameters;
	parameters.validityDays = ValidityDays;
	parameters.currentTime = now;

	for (const auto& name : {hostIdentity.hostName, hostIdentity.fullyQualifiedDomainName})
	{
		auto dnsName = QString::fromLatin1(QUrl::toAce(name.trimmed())).toLower();
		if (dnsName.endsWith(QLatin1Char('.')))
		{
			dnsName.chop(1);
		}
		if (dnsName.isEmpty() || parameters.dnsNames.contains(dnsName))
		{
			continue;
		}
		if (SelfSignedCertificate::isValidDnsName(dnsName) == false)
		{
			vWarning() << "tls: name" << name << "is not a valid DNS name - not added to the host certificate";
			continue;
		}
		parameters.dnsNames.append(dnsName);
	}

	for (auto address : hostIdentity.ipAddresses)
	{
		address.setScopeId({});
		if (isUsableHostAddress(address) && parameters.ipAddresses.contains(address) == false &&
			SelfSignedCertificate::isValidIpAddress(address))
		{
			parameters.ipAddresses.append(address);
		}
	}

	const auto maximumIpAddresses = qMax(0, SelfSignedCertificate::MaximumSubjectAlternativeNames - int(parameters.dnsNames.size()));
	if (parameters.ipAddresses.size() > maximumIpAddresses)
	{
		vWarning() << "tls: too many addresses - only the first" << maximumIpAddresses << "are added to the host certificate";
		parameters.ipAddresses = parameters.ipAddresses.mid(0, maximumIpAddresses);
	}

	// CN: informational only (names are checked against the SAN, never the CN, 05-tls.md §5.2)
	parameters.commonName = parameters.dnsNames.value(0);
	if (parameters.commonName.isEmpty() || parameters.commonName.size() > 64)
	{
		parameters.commonName = QStringLiteral("Veyon host");
	}

	return SelfSignedCertificate::create(key, parameters);
}



bool TlsDefaultHostCertificate::writeCertificateFile(const QString& path, const QByteArray& certificatePem)
{
	return withCertificateFile(path, [&certificatePem](const QString& verifiedPath) {
		// e.g. on Windows the replacement fails while another process reads the file without
		// FILE_SHARE_DELETE
		static constexpr int Attempts = 3;
		static constexpr int RetryDelayMs = 200;

		QString errorString;
		for (int attempt = 0; attempt < Attempts; ++attempt)
		{
			if (attempt > 0)
			{
				QThread::msleep(RetryDelayMs);
			}

			// no direct write fallback: either the complete new file or the old one
			QSaveFile file(verifiedPath);
			file.setDirectWriteFallback(false);
			if (file.open(QFile::WriteOnly) &&
				file.write(certificatePem) == certificatePem.size() &&
				file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser |
									QFile::ReadGroup | QFile::ReadOther) &&
				file.commit())
			{
				return true;
			}

			errorString = file.errorString();
			file.cancelWriting();
		}

		vCritical() << "tls: failed to write the host certificate" << verifiedPath << "-" << errorString;
		return false;
	});
}



bool TlsDefaultHostCertificate::removeCertificateFile(const QString& path)
{
	if (QFileInfo::exists(path) == false)
	{
		return true;
	}

	return withCertificateFile(path, [](const QString& verifiedPath) {
		QFile file(verifiedPath);
		if (file.exists() && file.remove() == false)
		{
			vCritical() << "tls: failed to remove" << verifiedPath << "-" << file.errorString();
			return false;
		}
		return true;
	});
}



void TlsDefaultHostCertificate::logSelfSignedCertificate(const VeyonConfiguration& configuration, const QString& path,
														 const QString& spkiFingerprint)
{
	// the pins of the masters are not known here; this computer's configuration is usually the same
	// (export, GPO), so an entry for its own key shows that the administrator collected it
	const auto ownSpkiSha256 = TlsClientPolicy::parseFingerprint(spkiFingerprint);
	const auto pinnedFingerprints = configuration.tlsPinnedFingerprints();
	const auto isPinned = std::any_of(pinnedFingerprints.begin(), pinnedFingerprints.end(), [&](const QString& entry) {
		const auto pin = TlsClientPolicy::parsePinEntry(entry);
		return pin.has_value() && ownSpkiSha256.has_value() && pin->spkiSha256 == *ownSpkiSha256;
	});

	if (isPinned)
	{
		vInfo() << "tls: this computer uses the self-signed host certificate" << path << "with the key" << spkiFingerprint
				<< "pinned in this computer's TLS/PinnedFingerprints";
		return;
	}

	vWarning() << "tls: this computer uses the self-signed, unpinned host certificate" << path << "with the key"
			   << spkiFingerprint << "- connections are encrypted, but masters can't verify this computer"
			   << "until its key is pinned or a certificate authority is set up";
}
