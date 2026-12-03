// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "CertificateBuilder.h"
#include "SelfSignedCertificate.h"

#include <algorithm>

namespace Veyon::Crypto {

using namespace Internal;



std::optional<Certificate> SelfSignedCertificate::create(const PrivateKey& key, const Parameters& parameters)
{
	static constexpr auto Operation = "SelfSignedCertificate::create";

	if (key.algorithm() != KeyAlgorithm::EcP256 && key.algorithm() != KeyAlgorithm::Rsa)
	{
		setError(Operation, "key must be EC P-256 or RSA");
		return std::nullopt;
	}

	if (parameters.validityDays < 1 || parameters.validityDays > MaximumValidityDays)
	{
		setError(Operation, "invalid validity");
		return std::nullopt;
	}

	const auto sanCount = parameters.dnsNames.size() + parameters.ipAddresses.size();
	if (sanCount > MaximumSubjectAlternativeNames ||
		std::all_of(parameters.dnsNames.begin(), parameters.dnsNames.end(), isValidDnsName) == false ||
		std::all_of(parameters.ipAddresses.begin(), parameters.ipAddresses.end(), Internal::isValidIpAddress) == false)
	{
		setError(Operation, "invalid subject alternative names");
		return std::nullopt;
	}

	const auto subject = createName(parameters.commonName);
	if (subject == nullptr)
	{
		setError(Operation, "invalid subject");
		return std::nullopt;
	}

	const auto keyUsage = key.algorithm() == KeyAlgorithm::Rsa ? "critical,digitalSignature,keyEncipherment" : "critical,digitalSignature";

	auto certificate = createCertificate(subject.get(), Access::nativeHandle(key), effectiveTime(parameters.currentTime),
										 NotBeforeBackdateSeconds, parameters.validityDays, SerialNumberSize);
	if (certificate == nullptr ||
		X509_set_issuer_name(certificate.get(), subject.get()) != 1 ||
		addExtension(certificate.get(), certificate.get(), NID_basic_constraints, "critical,CA:FALSE") == false ||
		addExtension(certificate.get(), certificate.get(), NID_key_usage, keyUsage) == false ||
		addExtension(certificate.get(), certificate.get(), NID_ext_key_usage, "serverAuth") == false ||
		addExtension(certificate.get(), certificate.get(), NID_subject_key_identifier, "hash") == false)
	{
		setOpenSslError(Operation);
		return std::nullopt;
	}

	if (sanCount > 0)
	{
		const auto subjectAlternativeNames = createSubjectAlternativeNames(parameters.dnsNames, parameters.ipAddresses);
		if (subjectAlternativeNames == nullptr ||
			X509_add1_ext_i2d(certificate.get(), NID_subject_alt_name, subjectAlternativeNames.get(), 0, X509V3_ADD_DEFAULT) != 1)
		{
			setOpenSslError(Operation);
			return std::nullopt;
		}
	}

	return signCertificate(Operation, std::move(certificate), key);
}



bool SelfSignedCertificate::isValidDnsName(const QString& name)
{
	return Internal::isValidDnsName(name, DnsNameSyntax::LdhWithUnderscore);
}



bool SelfSignedCertificate::isValidIpAddress(const QHostAddress& address)
{
	return Internal::isValidIpAddress(address);
}

} // namespace Veyon::Crypto
