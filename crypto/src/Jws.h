// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QString>

#include "PrivateKey.h"
#include "PublicKey.h"
#include "VeyonCryptoExport.h"

#include <optional>

namespace Veyon::Crypto {

// Strict JWS compact serialisation (RFC 7515) with EdDSA/Ed25519 only. A deliberately small
// implementation instead of a general JWT library: one algorithm, exactly the header members
//   {"alg":"EdDSA","typ":"JWT","kid":"<first 16 hex of SHA-256(SPKI of the key)>"}
// (anything else, e.g. "crit", "jku" or "x5u", is refused), canonical base64url without padding,
// and the signature is verified over the received ASCII "header.payload" before the payload is
// decoded. The kid is always derived (keyId() of the key), never chosen. The payload is returned
// as raw bytes: the profile must parse it with its own size, depth and member limits (e.g.
// PkiEnrollmentProtocol::parseJsonObject) and check the claims.
// The header is parsed by QJsonDocument: duplicate members collapse and \u escapes are decoded.
// This is harmless because alg, typ and kid are compared after decoding and the algorithm is fixed.
class VEYON_CRYPTO_EXPORT Jws
{
public:
	static constexpr qsizetype MaximumHeaderSize = 256;
	static constexpr qsizetype Ed25519SignatureSize = 64;

	// base64url without padding (RFC 4648 §5); decoding is strict: only the URL alphabet, no
	// padding, no whitespace, canonical trailing bits, decoded size <= maximumDecodedSize
	static QByteArray toBase64Url(const QByteArray& data);
	[[nodiscard]] static std::optional<QByteArray> fromBase64Url(const QByteArray& text, qsizetype maximumDecodedSize);

	// printable ASCII base64url alphabet, <= maximumTokenSize, three non-empty segments
	static bool isCompactSyntaxValid(const QByteArray& token, qsizetype maximumTokenSize);

	// first 16 hex characters of the SHA-256 of the key's SPKI; empty for a null key
	static QString keyId(const PublicKey& key);

	// Ed25519 keys only; std::nullopt for any failure or an empty payload
	[[nodiscard]] static std::optional<QByteArray> sign(const PrivateKey& key, const QByteArray& payload);

	// The "kid" (16 lower-case hex characters, i.e. a keyId()) of the header of a syntactically
	// valid token. UNAUTHENTICATED: the result is untrusted and may only be used to select a key
	// for verify(), which compares it with keyId(key) again.
	[[nodiscard]] static std::optional<QString> keyIdOf(const QByteArray& token, qsizetype maximumTokenSize);

	// the raw payload of a token signed by the key; std::nullopt for every invalid token
	[[nodiscard]] static std::optional<QByteArray> verify(const QByteArray& token, const PublicKey& key,
														  qsizetype maximumTokenSize, qsizetype maximumPayloadSize);
};

} // namespace Veyon::Crypto
