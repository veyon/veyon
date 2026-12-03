// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Certificate.h"

namespace Veyon::Crypto {

class PrivateKey;

// Self-signed end-entity TLS server certificates for a key of this computer (06-pki.md §2): the
// self-signed default host certificate of veyon-service (05-tls.md §2a, WP24) and the ephemeral
// demo server certificate (05-tls.md §8a.1, which limits itself to one day). No CA functions: the
// certificate can never sign other certificates. Its identity is the key (SPKI pin, 05-tls.md §5.1),
// not a CA signature.
class VEYON_CRYPTO_EXPORT SelfSignedCertificate
{
public:
	static constexpr int MaximumValidityDays = 3653;
	static constexpr qint64 NotBeforeBackdateSeconds = 5 * 60;
	static constexpr qsizetype SerialNumberSize = 16;
	static constexpr int MaximumSubjectAlternativeNames = 32;

	struct Parameters
	{
		QString commonName;				 // 1..64 characters
		QStringList dnsNames;			 // see isValidDnsName()
		QList<QHostAddress> ipAddresses; // see isValidIpAddress()
		int validityDays = 1;			 // 1..MaximumValidityDays
		QDateTime currentTime = {};		 // invalid: current time
	};

	// EC P-256 or RSA key (usable with QSslKey); issuer = subject = CN commonName, basicConstraints
	// critical CA:FALSE, keyUsage critical digitalSignature (+keyEncipherment for RSA),
	// extendedKeyUsage serverAuth, SKI, subjectAltName with the given names (omitted if there are
	// none, at most MaximumSubjectAlternativeNames), random positive 128-bit serial,
	// notBefore = now - 5 min, notAfter = now + validityDays
	[[nodiscard]] static std::optional<Certificate> create(const PrivateKey& key, const Parameters& parameters);

	// DNS name usable in a subjectAltName: lower-case LDH labels (RFC 1123) that may also contain
	// "_" (host names such as Windows computer names; Veyon's name check accepts it, public CAs
	// would not), without trailing dot, wildcard or IP literal, at most 253 characters; IDNs in
	// their ACE form
	[[nodiscard]] static bool isValidDnsName(const QString& name);
	// IPv4 or IPv6 address without scope id
	[[nodiscard]] static bool isValidIpAddress(const QHostAddress& address);
};

} // namespace Veyon::Crypto
