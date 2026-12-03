// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QRegularExpression>
#include <QtEndian>

#include "CertificateBuilder.h"
#include "Random.h"

namespace Veyon::Crypto::Internal {

bool isValidDnsName(const QString& name, DnsNameSyntax syntax)
{
	// anchoredPattern(): "$" would also match before a trailing newline
	static const QRegularExpression ldhLabelPattern(
		QRegularExpression::anchoredPattern(QStringLiteral("[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?")));
	static const QRegularExpression underscoreLabelPattern(
		QRegularExpression::anchoredPattern(QStringLiteral("[a-z0-9_]([a-z0-9_-]{0,61}[a-z0-9_])?")));
	const auto& labelPattern = syntax == DnsNameSyntax::Ldh ? ldhLabelPattern : underscoreLabelPattern;

	if (name.isEmpty() || name.size() > 253 || QHostAddress(name).isNull() == false)
	{
		return false;
	}

	const auto labels = name.split(QLatin1Char('.'));
	for (const auto& label : labels)
	{
		if (labelPattern.match(label).hasMatch() == false)
		{
			return false;
		}
	}

	return true;
}



bool isValidIpAddress(const QHostAddress& address)
{
	return address.isNull() == false && address.scopeId().isEmpty() &&
		(address.protocol() == QAbstractSocket::IPv4Protocol || address.protocol() == QAbstractSocket::IPv6Protocol);
}



GeneralNamesPtr createSubjectAlternativeNames(const QStringList& dnsNames, const QList<QHostAddress>& ipAddresses)
{
	GeneralNamesPtr names(GENERAL_NAMES_new());
	if (names == nullptr)
	{
		return {};
	}

	const auto append = [&names](int type, ASN1_STRING* value) {
		GeneralNamePtr name(GENERAL_NAME_new());
		if (name == nullptr || value == nullptr)
		{
			ASN1_STRING_free(value);
			return false;
		}
		GENERAL_NAME_set0_value(name.get(), type, value);
		if (sk_GENERAL_NAME_push(names.get(), name.get()) <= 0)
		{
			return false;
		}
		name.release();
		return true;
	};

	for (const auto& dnsName : dnsNames)
	{
		const auto ascii = dnsName.toLatin1();
		auto value = ASN1_IA5STRING_new();
		if (value && ASN1_STRING_set(value, ascii.constData(), ascii.size()) != 1)
		{
			ASN1_STRING_free(value);
			value = nullptr;
		}
		if (append(GEN_DNS, value) == false)
		{
			return {};
		}
	}

	for (const auto& ipAddress : ipAddresses)
	{
		QByteArray octets;
		if (ipAddress.protocol() == QAbstractSocket::IPv4Protocol)
		{
			octets.resize(4);
			qToBigEndian<quint32>(ipAddress.toIPv4Address(), octets.data());
		}
		else
		{
			const auto ipv6 = ipAddress.toIPv6Address();
			octets = QByteArray(reinterpret_cast<const char*>(&ipv6), sizeof(ipv6));
		}
		auto value = ASN1_OCTET_STRING_new();
		if (value && ASN1_OCTET_STRING_set(value, reinterpret_cast<const unsigned char*>(octets.constData()), octets.size()) != 1)
		{
			ASN1_STRING_free(value);
			value = nullptr;
		}
		if (append(GEN_IPADD, value) == false)
		{
			return {};
		}
	}

	return names;
}



X509Ptr createCertificate(X509_NAME* subject, EVP_PKEY* subjectKey, const QDateTime& currentTime,
						  qint64 notBeforeBackdateSeconds, int validityDays, qsizetype serialNumberSize)
{
	const auto serialBytes = Random::bytes(serialNumberSize);
	if (serialBytes.has_value() == false)
	{
		return {};
	}

	// unsigned random value: always positive, DER encoding at most serialNumberSize + 1 bytes
	BigNumPtr serial(BN_bin2bn(serialBytes->bytes(), int(serialBytes->size()), nullptr));
	Asn1IntegerPtr serialInteger(serial && BN_is_zero(serial.get()) == false ? BN_to_ASN1_INTEGER(serial.get(), nullptr) : nullptr);

	const auto now = time_t(currentTime.toSecsSinceEpoch());
	Asn1TimePtr notBefore(ASN1_TIME_adj(nullptr, now, 0, -long(notBeforeBackdateSeconds)));
	Asn1TimePtr notAfter(ASN1_TIME_adj(nullptr, now, validityDays, 0));

	X509Ptr certificate(X509_new());
	if (serialInteger == nullptr || notBefore == nullptr || notAfter == nullptr || certificate == nullptr ||
		X509_set_version(certificate.get(), 2) != 1 ||
		X509_set_serialNumber(certificate.get(), serialInteger.get()) != 1 ||
		X509_set1_notBefore(certificate.get(), notBefore.get()) != 1 ||
		X509_set1_notAfter(certificate.get(), notAfter.get()) != 1 ||
		X509_set_subject_name(certificate.get(), subject) != 1 ||
		X509_set_pubkey(certificate.get(), subjectKey) != 1)
	{
		return {};
	}

	return certificate;
}



bool addExtension(X509* certificate, X509* issuer, int nid, const char* value)
{
	X509V3_CTX context;
	X509V3_set_ctx_nodb(&context);
	X509V3_set_ctx(&context, issuer, certificate, nullptr, nullptr, 0);

	X509ExtensionPtr extension(X509V3_EXT_conf_nid(nullptr, &context, nid, value));
	return extension && X509_add_ext(certificate, extension.get(), -1) == 1;
}



std::optional<Certificate> signCertificate(const char* operation, X509Ptr certificate, const PrivateKey& signingKey)
{
	EvpMdContextPtr context(EVP_MD_CTX_new());
	if (context == nullptr ||
		initializeSignatureContext(context.get(), Access::nativeHandle(signingKey), signingKey.algorithm(), true) == false ||
		X509_sign_ctx(certificate.get(), context.get()) <= 0)
	{
		setOpenSslError(operation);
		return std::nullopt;
	}

	unsigned char* der = nullptr;
	const auto derSize = i2d_X509(certificate.get(), &der);
	if (derSize <= 0)
	{
		setOpenSslError(operation);
		return std::nullopt;
	}
	auto result = Certificate::fromDer(ByteView(reinterpret_cast<const char*>(der), derSize));
	OPENSSL_free(der);

	if (result.has_value() == false || result->isSignedBy(signingKey.publicKey()) == false)
	{
		setError(operation, "issued certificate failed self-check");
		return std::nullopt;
	}

	return result;
}



QDateTime effectiveTime(const QDateTime& currentTime)
{
	return currentTime.isValid() ? currentTime : QDateTime::currentDateTimeUtc();
}

} // namespace Veyon::Crypto::Internal
