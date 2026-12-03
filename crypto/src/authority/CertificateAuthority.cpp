// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "CertificateAuthority.h"
#include "CertificateBuilder.h"

#include <algorithm>

namespace Veyon::Crypto {

using namespace Internal;



std::optional<Certificate> CertificateAuthority::createCaCertificate(const PrivateKey& caKey, const CaParameters& parameters)
{
	static constexpr auto Operation = "CertificateAuthority::createCaCertificate";

	if (caKey.algorithm() != KeyAlgorithm::EcP256)
	{
		setError(Operation, "CA key must be EC P-256");
		return std::nullopt;
	}
	if (parameters.validityDays < 1 || parameters.validityDays > MaximumCaValidityDays)
	{
		setError(Operation, "invalid validity");
		return std::nullopt;
	}

	const auto subject = createName(parameters.commonName, parameters.organization);
	if (subject == nullptr)
	{
		return std::nullopt;
	}

	auto certificate = createCertificate(subject.get(), Access::nativeHandle(caKey), effectiveTime(parameters.currentTime),
										 NotBeforeBackdateSeconds, parameters.validityDays, SerialNumberSize);
	if (certificate == nullptr ||
		X509_set_issuer_name(certificate.get(), subject.get()) != 1 ||
		addExtension(certificate.get(), certificate.get(), NID_basic_constraints, "critical,CA:TRUE,pathlen:0") == false ||
		addExtension(certificate.get(), certificate.get(), NID_key_usage, "critical,keyCertSign,cRLSign") == false ||
		addExtension(certificate.get(), certificate.get(), NID_subject_key_identifier, "hash") == false)
	{
		setOpenSslError(Operation);
		return std::nullopt;
	}

	return signCertificate(Operation, std::move(certificate), caKey);
}



std::optional<Certificate> CertificateAuthority::issue(const Certificate& caCertificate, const PrivateKey& caKey,
													   const CertificateRequest& request, const IssuanceProfile& profile)
{
	static constexpr auto Operation = "CertificateAuthority::issue";

	// CA: must be a CA certificate matching the EC P-256 CA key
	if (caKey.algorithm() != KeyAlgorithm::EcP256 || caCertificate.isCa() == false ||
		caCertificate.hasKeyUsage(Certificate::KeyUsage::KeyCertSign) == false ||
		caCertificate.publicKey().isNull() || caCertificate.publicKey() != caKey.publicKey())
	{
		setError(Operation, "CA certificate and key do not form a valid CA");
		return std::nullopt;
	}

	// request: re-validated from its encoding (key policy and self-signature); EC P-256 or RSA only
	const auto validatedRequest = CertificateRequest::fromDer(request.toDer());
	const auto subjectKeyAlgorithm = validatedRequest ? validatedRequest->publicKey().algorithm() : KeyAlgorithm::Invalid;
	if (subjectKeyAlgorithm != KeyAlgorithm::EcP256 && subjectKeyAlgorithm != KeyAlgorithm::Rsa)
	{
		setError(Operation, "invalid request or unsupported key type");
		return std::nullopt;
	}

	// profile
	const auto sanCount = profile.dnsNames.size() + profile.ipAddresses.size();
	if (sanCount < 1 || sanCount > MaximumSubjectAlternativeNames ||
		std::all_of(profile.dnsNames.begin(), profile.dnsNames.end(), [](const QString& name) { return isValidDnsName(name); }) == false ||
		std::all_of(profile.ipAddresses.begin(), profile.ipAddresses.end(), isValidIpAddress) == false)
	{
		setError(Operation, "invalid subject alternative names");
		return std::nullopt;
	}

	const auto now = effectiveTime(profile.currentTime);
	if (profile.validityDays < 1 || profile.validityDays > MaximumEndEntityValidityDays ||
		caCertificate.isValidAt(now) == false || now.addDays(profile.validityDays) > caCertificate.notAfter())
	{
		setError(Operation, "invalid validity or validity exceeds the CA certificate");
		return std::nullopt;
	}

	const auto subject = createName(profile.commonName);
	const auto subjectAlternativeNames = createSubjectAlternativeNames(profile.dnsNames, profile.ipAddresses);
	const auto caX509 = Access::nativeHandle(caCertificate);
	if (subject == nullptr || subjectAlternativeNames == nullptr)
	{
		setError(Operation, "invalid subject");
		return std::nullopt;
	}

	const auto keyUsage = subjectKeyAlgorithm == KeyAlgorithm::Rsa ? "critical,digitalSignature,keyEncipherment" : "critical,digitalSignature";

	auto certificate = createCertificate(subject.get(), Access::nativeHandle(validatedRequest->publicKey()), now,
										 NotBeforeBackdateSeconds, profile.validityDays, SerialNumberSize);
	if (certificate == nullptr ||
		X509_set_issuer_name(certificate.get(), X509_get_subject_name(caX509)) != 1 ||
		addExtension(certificate.get(), caX509, NID_basic_constraints, "critical,CA:FALSE") == false ||
		addExtension(certificate.get(), caX509, NID_key_usage, keyUsage) == false ||
		addExtension(certificate.get(), caX509, NID_ext_key_usage, "serverAuth") == false ||
		addExtension(certificate.get(), caX509, NID_subject_key_identifier, "hash") == false ||
		addExtension(certificate.get(), caX509, NID_authority_key_identifier, "keyid:always") == false ||
		X509_add1_ext_i2d(certificate.get(), NID_subject_alt_name, subjectAlternativeNames.get(), 0, X509V3_ADD_DEFAULT) != 1)
	{
		setOpenSslError(Operation);
		return std::nullopt;
	}

	return signCertificate(Operation, std::move(certificate), caKey);
}

} // namespace Veyon::Crypto
