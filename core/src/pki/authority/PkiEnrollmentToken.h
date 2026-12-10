// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QString>

#include "Certificate.h"
#include "PrivateKey.h"
#include "PublicKey.h"

#include <optional>

// Enrollment token (06-pki.md §5): a JWS compact serialisation signed with the Ed25519 token signing
// key of the CA host (pki/tokenSigningKey).
//   header  {"alg":"EdDSA","typ":"JWT","kid":"<first 16 hex of SHA-256(SPKI of the token key)>"}
//   claims  {"iss":"veyon-pki","aud":"veyon-pki/enroll","sub":"<SHA-256 hex of the CA certificate DER>",
//            "iat":…,"nbf":…,"exp":<openUntil>,"jti":"<32 hex>","gen":<tokenGeneration>,"scp":"enroll"}
//
// A deliberately small, strict implementation instead of a general JWT library (maintainer
// decision Q2 of WP11d): one algorithm, one key, exactly the header members above (anything else,
// e.g. "crit", "jku" or "x5u", is refused), the signature is verified over the received ASCII
// "header.payload" before the payload is parsed, and every claim must have the documented type.
// The enrollment window (PkiState::openUntil, clock rollback) is not part of the token check: the
// caller checks it last (PkiAuthority::isEnrollmentWindowOpen()), so a valid token while the window
// is closed can be answered with "enrollment-closed" instead of "invalid-token".
class PkiEnrollmentToken
{
public:
	static constexpr qint64 ClockLeewaySeconds = 5 * 60;
	static constexpr qsizetype MaximumHeaderSize = 256;
	static constexpr qsizetype Ed25519SignatureSize = 64;
	static constexpr qint64 MaximumTime = qint64(1) << 52; // exact in a JSON double

	struct Claims
	{
		QString jti;
		qint64 issuedAt = 0;
		qint64 notBefore = 0;
		qint64 expiresAt = 0;
		qint64 generation = 0;
	};

	// first 16 hex characters of the SHA-256 of the key's SPKI; empty for a null key
	static QString keyId(const Veyon::Crypto::PublicKey& tokenKey);
	// SHA-256 (lower-case hex) of the DER encoding of the CA certificate
	static QString subject(const Veyon::Crypto::Certificate& caCertificate);

	// iat = nbf = now; fails for keys other than Ed25519, expiresAt <= now or times out of range
	[[nodiscard]] static std::optional<QByteArray> create(const Veyon::Crypto::PrivateKey& tokenKey,
														  const Veyon::Crypto::Certificate& caCertificate,
														  qint64 generation, qint64 now, qint64 expiresAt);

	// signature, header and claims (incl. nbf - leeway <= now < exp + leeway and gen == generation);
	// std::nullopt for every invalid token
	[[nodiscard]] static std::optional<Claims> verify(const QByteArray& token,
													  const Veyon::Crypto::PublicKey& tokenKey,
													  const Veyon::Crypto::Certificate& caCertificate,
													  qint64 generation, qint64 now);
};
