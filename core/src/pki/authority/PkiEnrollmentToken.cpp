// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonObject>

#include "Hash.h"
#include "PkiEnrollmentToken.h"
#include "Random.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <cmath>

using Protocol = PkiEnrollmentProtocol;
using Veyon::Crypto::KeyAlgorithm;

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentTokenPrivate {

constexpr auto Algorithm = "EdDSA";
constexpr auto Type = "JWT";
constexpr auto Issuer = "veyon-pki";
constexpr auto Audience = "veyon-pki/enroll";
constexpr auto Scope = "enroll";
constexpr qint64 MaximumGeneration = qint64(1) << 52;



bool hasString(const QJsonObject& object, const char* name, const QString& expected)
{
	const auto value = object.value(QLatin1String(name));
	return value.isString() && value.toString() == expected;
}



std::optional<qint64> integer(const QJsonObject& object, const char* name, qint64 minimum, qint64 maximum)
{
	const auto value = object.value(QLatin1String(name));
	if (value.isDouble() == false)
	{
		return std::nullopt;
	}

	const auto number = value.toDouble();
	if (std::isfinite(number) == false || std::floor(number) != number || number < double(minimum) ||
		number > double(maximum))
	{
		return std::nullopt;
	}

	return qint64(number);
}

} // namespace PkiEnrollmentTokenPrivate

namespace TokenDetail = PkiEnrollmentTokenPrivate;



QString PkiEnrollmentToken::keyId(const Veyon::Crypto::PublicKey& tokenKey)
{
	return QString::fromLatin1(tokenKey.spkiSha256().toHex().left(16));
}



QString PkiEnrollmentToken::subject(const Veyon::Crypto::Certificate& caCertificate)
{
	const auto digest = Veyon::Crypto::Hash::sha256(caCertificate.toDer());
	return digest.has_value() && caCertificate.isNull() == false ? QString::fromLatin1(digest->toHex()) : QString{};
}



std::optional<QByteArray> PkiEnrollmentToken::create(const Veyon::Crypto::PrivateKey& tokenKey,
													 const Veyon::Crypto::Certificate& caCertificate,
													 qint64 generation, qint64 now, qint64 expiresAt)
{
	const auto kid = keyId(tokenKey.publicKey());
	const auto sub = subject(caCertificate);
	const auto jti = Veyon::Crypto::Random::hex(16);
	if (tokenKey.algorithm() != KeyAlgorithm::Ed25519 || kid.isEmpty() || sub.isEmpty() || jti.has_value() == false ||
		now < 0 || expiresAt <= now || expiresAt > MaximumTime || generation < 1 || generation > TokenDetail::MaximumGeneration)
	{
		return std::nullopt;
	}

	const auto header = QStringLiteral(R"({"alg":"%1","typ":"%2","kid":"%3"})")
							.arg(QLatin1String(TokenDetail::Algorithm), QLatin1String(TokenDetail::Type), kid)
							.toLatin1();
	const auto claims = QStringLiteral(R"({"iss":"%1","aud":"%2","sub":"%3","iat":%4,"nbf":%4,"exp":%5,"jti":"%6","gen":%7,"scp":"%8"})")
							.arg(QLatin1String(TokenDetail::Issuer), QLatin1String(TokenDetail::Audience), sub)
							.arg(now)
							.arg(expiresAt)
							.arg(*jti)
							.arg(generation)
							.arg(QLatin1String(TokenDetail::Scope))
							.toLatin1();

	const QByteArray signingInput = Protocol::toBase64Url(header) + '.' + Protocol::toBase64Url(claims);
	const auto signature = tokenKey.sign(signingInput);
	if (signature.has_value() == false || signature->size() != Ed25519SignatureSize)
	{
		return std::nullopt;
	}

	return signingInput + '.' + Protocol::toBase64Url(*signature);
}



std::optional<PkiEnrollmentToken::Claims> PkiEnrollmentToken::verify(const QByteArray& token,
																	 const Veyon::Crypto::PublicKey& tokenKey,
																	 const Veyon::Crypto::Certificate& caCertificate,
																	 qint64 generation, qint64 now)
{
	if (Protocol::isTokenSyntaxValid(token) == false || tokenKey.algorithm() != KeyAlgorithm::Ed25519)
	{
		return std::nullopt;
	}

	const auto segments = token.split('.');
	if (segments.size() != 3)
	{
		return std::nullopt;
	}

	// header: exactly alg, typ and kid
	const auto headerJson = Protocol::fromBase64Url(segments[0], MaximumHeaderSize);
	const auto header = headerJson.has_value() ? Protocol::parseJsonObject(*headerJson, MaximumHeaderSize) : std::nullopt;
	if (header.has_value() == false || header->size() != 3 ||
		TokenDetail::hasString(*header, "alg", QLatin1String(TokenDetail::Algorithm)) == false ||
		TokenDetail::hasString(*header, "typ", QLatin1String(TokenDetail::Type)) == false ||
		TokenDetail::hasString(*header, "kid", keyId(tokenKey)) == false)
	{
		return std::nullopt;
	}

	// signature over the received bytes before anything of the payload is looked at
	const auto signature = Protocol::fromBase64Url(segments[2], Ed25519SignatureSize);
	if (signature.has_value() == false || signature->size() != Ed25519SignatureSize ||
		tokenKey.verify(QByteArray(segments[0] + '.' + segments[1]), *signature) == false)
	{
		return std::nullopt;
	}

	const auto claimsJson = Protocol::fromBase64Url(segments[1], Protocol::MaximumTokenSize);
	const auto claims = claimsJson.has_value() ? Protocol::parseJsonObject(*claimsJson, Protocol::MaximumTokenSize) : std::nullopt;
	if (claims.has_value() == false)
	{
		return std::nullopt;
	}

	const auto sub = subject(caCertificate);
	const auto jti = claims->value(QLatin1String("jti"));
	const auto issuedAt = TokenDetail::integer(*claims, "iat", 0, MaximumTime);
	const auto notBefore = TokenDetail::integer(*claims, "nbf", 0, MaximumTime);
	const auto expiresAt = TokenDetail::integer(*claims, "exp", 0, MaximumTime);
	const auto tokenGeneration = TokenDetail::integer(*claims, "gen", 1, TokenDetail::MaximumGeneration);
	if (TokenDetail::hasString(*claims, "iss", QLatin1String(TokenDetail::Issuer)) == false ||
		TokenDetail::hasString(*claims, "aud", QLatin1String(TokenDetail::Audience)) == false ||
		sub.isEmpty() || TokenDetail::hasString(*claims, "sub", sub) == false ||
		TokenDetail::hasString(*claims, "scp", QLatin1String(TokenDetail::Scope)) == false ||
		jti.isString() == false || Protocol::isValidRequestId(jti.toString()) == false ||
		issuedAt.has_value() == false || notBefore.has_value() == false || expiresAt.has_value() == false ||
		tokenGeneration.has_value() == false || *tokenGeneration != generation)
	{
		return std::nullopt;
	}

	if (now < *notBefore - ClockLeewaySeconds || now >= *expiresAt + ClockLeewaySeconds)
	{
		return std::nullopt;
	}

	return Claims{jti.toString(), *issuedAt, *notBefore, *expiresAt, *tokenGeneration};
}
