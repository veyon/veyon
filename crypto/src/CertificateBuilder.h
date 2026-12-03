// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "CryptoPrivate.h"

// Internal header of the VeyonCrypto layer: building blocks for creating certificates, shared by
// SelfSignedCertificate (veyon-crypto) and CertificateAuthority (veyon-crypto-authority). They
// create and sign certificates for a given key but contain no CA policy: CA certificates and the
// issuance profile stay in veyon-crypto-authority (capability boundary, 06-pki.md §1). Never
// include it from a public header.

namespace Veyon::Crypto::Internal {

// Ldh: lower-case LDH labels (RFC 1123), 1..63 characters per label, at most 253 characters, no
// trailing dot, no wildcard, no IP literal (CA-issued certificates). LdhWithUnderscore: also "_"
// inside labels, which host names (e.g. Windows computer names) contain and the TLS name check of
// Veyon accepts (TlsPeerVerifier::normalizedHost()); only for self-signed certificates, whose
// identity is the key
enum class DnsNameSyntax {
	Ldh,
	LdhWithUnderscore,
};
[[nodiscard]] VEYON_CRYPTO_EXPORT bool isValidDnsName(const QString& name, DnsNameSyntax syntax = DnsNameSyntax::Ldh);

// IPv4 or IPv6 address without scope id
[[nodiscard]] VEYON_CRYPTO_EXPORT bool isValidIpAddress(const QHostAddress& address);

// subjectAltName value with the given DNS names and IP addresses (validated by the caller)
[[nodiscard]] VEYON_CRYPTO_EXPORT GeneralNamesPtr createSubjectAlternativeNames(const QStringList& dnsNames,
																				const QList<QHostAddress>& ipAddresses);

// unsigned X.509 v3 certificate with a random positive serial number of serialNumberSize bytes,
// notBefore = currentTime - notBeforeBackdateSeconds, notAfter = currentTime + validityDays, the
// given subject and subject key; the issuer name and the extensions are set by the caller
[[nodiscard]] VEYON_CRYPTO_EXPORT X509Ptr createCertificate(X509_NAME* subject, EVP_PKEY* subjectKey,
															const QDateTime& currentTime, qint64 notBeforeBackdateSeconds,
															int validityDays, qsizetype serialNumberSize);

// adds an extension in OpenSSL's configuration syntax; value must be a constant string, never
// caller-provided data
[[nodiscard]] VEYON_CRYPTO_EXPORT bool addExtension(X509* certificate, X509* issuer, int nid, const char* value);

// signs the certificate with signingKey and returns it parsed from its DER encoding (exactly what a
// relying party will parse) after verifying the signature
[[nodiscard]] VEYON_CRYPTO_EXPORT std::optional<Certificate> signCertificate(const char* operation, X509Ptr certificate,
																			 const PrivateKey& signingKey);

// currentTime if valid, otherwise the current time (UTC)
[[nodiscard]] VEYON_CRYPTO_EXPORT QDateTime effectiveTime(const QDateTime& currentTime);

} // namespace Veyon::Crypto::Internal
