// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Certificate.h"
#include "PrivateKey.h"
#include "SelfSignedCertificate.h"
#include "TlsEphemeralCredentials.h"


std::optional<TlsEphemeralCredentials::Generated> TlsEphemeralCredentials::generate(const QString& commonName,
																					int validityDays,
																					const QDateTime& currentTime,
																					int backdateSeconds)
{
	const auto now = currentTime.isValid() ? currentTime : QDateTime::currentDateTimeUtc();

	auto key = Veyon::Crypto::PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
	if (key.has_value() == false)
	{
		vCritical() << "failed to generate an ephemeral key";
		return std::nullopt;
	}

	Veyon::Crypto::SelfSignedCertificate::Parameters parameters;
	parameters.commonName = commonName;
	parameters.validityDays = validityDays;
	parameters.currentTime = now.addSecs(-backdateSeconds);

	const auto certificate = Veyon::Crypto::SelfSignedCertificate::create(*key, parameters);
	auto privateKeyDer = key->toPkcs8Der();
	if (certificate.has_value() == false || privateKeyDer.has_value() == false)
	{
		vCritical() << "failed to create the certificate of an ephemeral key";
		return std::nullopt;
	}

	TlsHostCredentials::Encoded encoded;
	encoded.privateKeyDer = std::move(*privateKeyDer);
	encoded.certificateChainPem = certificate->toPem();

	auto credentials = TlsHostCredentials::fromEncoded(encoded, now);
	if (credentials.has_value() == false)
	{
		return std::nullopt;
	}

	return Generated{std::move(*credentials), certificate->spkiFingerprint()};
}



std::optional<TlsEphemeralCredentials::Generated> TlsEphemeralCredentials::generateHostKey(const QDateTime& currentTime)
{
	return generate(HostKeyCommonName, Veyon::Crypto::SelfSignedCertificate::MaximumValidityDays - 7, currentTime,
					HostKeyBackdateSeconds);
}



bool TlsEphemeralCredentials::isEphemeralHostCertificate(const Veyon::Crypto::Certificate& certificate)
{
	return certificate.subjectCommonName() == HostKeyCommonName && certificate.isCa() == false &&
		certificate.hasUnsupportedCriticalExtension() == false && certificate.dnsNames().isEmpty() &&
		certificate.ipAddresses().isEmpty() && certificate.isSelfSigned();
}
