// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonObject>

#include "Hash.h"
#include "Jws.h"
#include "PkiEnrollmentToken.h"
#include "Random.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <cmath>

using Protocol = PkiEnrollmentProtocol;
using Veyon::Crypto::KeyAlgorithm;

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentTokenPrivate {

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
	return Veyon::Crypto::Jws::keyId(tokenKey);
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
	const auto sub = subject(caCertificate);
	const auto jti = Veyon::Crypto::Random::hex(16);
	if (tokenKey.algorithm() != KeyAlgorithm::Ed25519 || sub.isEmpty() || jti.has_value() == false ||
		now < 0 || expiresAt <= now || expiresAt > MaximumTime || generation < 1 || generation > TokenDetail::MaximumGeneration)
	{
		return std::nullopt;
	}

	const auto claims = QStringLiteral(R"({"iss":"%1","aud":"%2","sub":"%3","iat":%4,"nbf":%4,"exp":%5,"jti":"%6","gen":%7,"scp":"%8"})")
							.arg(QLatin1String(TokenDetail::Issuer), QLatin1String(TokenDetail::Audience), sub)
							.arg(now)
							.arg(expiresAt)
							.arg(*jti)
							.arg(generation)
							.arg(QLatin1String(TokenDetail::Scope))
							.toLatin1();

	return Veyon::Crypto::Jws::sign(tokenKey, claims);
}



std::optional<PkiEnrollmentToken::Claims> PkiEnrollmentToken::verify(const QByteArray& token,
																	 const Veyon::Crypto::PublicKey& tokenKey,
																	 const Veyon::Crypto::Certificate& caCertificate,
																	 qint64 generation, qint64 now)
{
	const auto claimsJson = Veyon::Crypto::Jws::verify(token, tokenKey, Protocol::MaximumTokenSize, Protocol::MaximumTokenSize);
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
