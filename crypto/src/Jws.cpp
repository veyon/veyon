// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include "Jws.h"

#include <limits>

namespace Veyon::Crypto {

// named instead of anonymous: unique within unity builds
namespace JwsPrivate {

constexpr auto Algorithm = "EdDSA";
constexpr auto Type = "JWT";
constexpr qsizetype KeyIdSize = 16;



bool isBase64UrlCharacter(char character)
{
	return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
		(character >= '0' && character <= '9') || character == '-' || character == '_';
}



bool hasString(const QJsonObject& object, const char* name, const QString& expected)
{
	const auto value = object.value(QLatin1String(name));
	return value.isString() && value.toString() == expected;
}



// the header JSON: exactly the members alg, typ and kid; returns the kid
std::optional<QString> parseHeader(const QByteArray& json)
{
	// ASCII only (no BOM, no invalid UTF-8 which QJsonDocument would silently replace)
	if (json.isEmpty() || json.size() > Jws::MaximumHeaderSize)
	{
		return std::nullopt;
	}
	for (const auto character : json)
	{
		if (static_cast<unsigned char>(character) >= 0x80)
		{
			return std::nullopt;
		}
	}

	QJsonParseError error;
	const auto document = QJsonDocument::fromJson(json, &error);
	if (error.error != QJsonParseError::NoError || document.isObject() == false)
	{
		return std::nullopt;
	}

	const auto header = document.object();
	if (header.size() != 3 || hasString(header, "alg", QLatin1String(Algorithm)) == false ||
		hasString(header, "typ", QLatin1String(Type)) == false)
	{
		return std::nullopt;
	}

	const auto kidValue = header.value(QLatin1String("kid"));
	if (kidValue.isString() == false)
	{
		return std::nullopt;
	}

	// always derived: exactly 16 lower-case hex characters
	const auto kid = kidValue.toString();
	if (kid.size() != KeyIdSize)
	{
		return std::nullopt;
	}
	for (const auto character : kid)
	{
		const auto code = character.unicode();
		if ((code >= '0' && code <= '9') == false && (code >= 'a' && code <= 'f') == false)
		{
			return std::nullopt;
		}
	}

	return kid;
}

} // namespace JwsPrivate



QByteArray Jws::toBase64Url(const QByteArray& data)
{
	return data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}



std::optional<QByteArray> Jws::fromBase64Url(const QByteArray& text, qsizetype maximumDecodedSize)
{
	if (maximumDecodedSize < 0)
	{
		return std::nullopt;
	}

	// encoded size of the maximum (clamped, so that the arithmetic cannot overflow)
	const auto bound = qMin(maximumDecodedSize, std::numeric_limits<qsizetype>::max() / 4);
	const auto maximumEncodedSize = bound / 3 * 4 + (bound % 3 == 0 ? 0 : bound % 3 + 1);
	if (text.size() > maximumEncodedSize || text.size() % 4 == 1)
	{
		return std::nullopt;
	}

	for (const auto character : text)
	{
		if (JwsPrivate::isBase64UrlCharacter(character) == false)
		{
			return std::nullopt;
		}
	}

	const auto decoded = QByteArray::fromBase64(text, QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
	// canonical form only: unused trailing bits must be zero
	if (decoded.size() > maximumDecodedSize || toBase64Url(decoded) != text)
	{
		return std::nullopt;
	}

	return decoded;
}



bool Jws::isCompactSyntaxValid(const QByteArray& token, qsizetype maximumTokenSize)
{
	if (token.isEmpty() || token.size() > maximumTokenSize)
	{
		return false;
	}

	int separators = 0;
	qsizetype segmentSize = 0;
	for (const auto character : token)
	{
		if (character == '.')
		{
			if (segmentSize == 0)
			{
				return false;
			}
			++separators;
			segmentSize = 0;
		}
		else if (JwsPrivate::isBase64UrlCharacter(character))
		{
			++segmentSize;
		}
		else
		{
			return false;
		}
	}

	return separators == 2 && segmentSize > 0;
}



QString Jws::keyId(const PublicKey& key)
{
	return QString::fromLatin1(key.spkiSha256().toHex().left(16));
}



std::optional<QByteArray> Jws::sign(const PrivateKey& key, const QByteArray& payload)
{
	const auto kid = keyId(key.publicKey());
	if (key.algorithm() != KeyAlgorithm::Ed25519 || kid.isEmpty() || payload.isEmpty())
	{
		return std::nullopt;
	}

	const auto header = QStringLiteral(R"({"alg":"%1","typ":"%2","kid":"%3"})")
							.arg(QLatin1String(JwsPrivate::Algorithm), QLatin1String(JwsPrivate::Type), kid)
							.toLatin1();

	const QByteArray signingInput = toBase64Url(header) + '.' + toBase64Url(payload);
	const auto signature = key.sign(signingInput);
	if (signature.has_value() == false || signature->size() != Ed25519SignatureSize)
	{
		return std::nullopt;
	}

	return signingInput + '.' + toBase64Url(*signature);
}



std::optional<QString> Jws::keyIdOf(const QByteArray& token, qsizetype maximumTokenSize)
{
	if (isCompactSyntaxValid(token, maximumTokenSize) == false)
	{
		return std::nullopt;
	}

	const auto headerJson = fromBase64Url(token.left(token.indexOf('.')), MaximumHeaderSize);
	if (headerJson.has_value() == false)
	{
		return std::nullopt;
	}

	return JwsPrivate::parseHeader(*headerJson);
}



std::optional<QByteArray> Jws::verify(const QByteArray& token, const PublicKey& key, qsizetype maximumTokenSize,
									  qsizetype maximumPayloadSize)
{
	if (key.algorithm() != KeyAlgorithm::Ed25519 || isCompactSyntaxValid(token, maximumTokenSize) == false)
	{
		return std::nullopt;
	}

	const auto segments = token.split('.');
	if (segments.size() != 3)
	{
		return std::nullopt;
	}

	// header: exactly alg, typ and kid
	const auto headerJson = fromBase64Url(segments[0], MaximumHeaderSize);
	const auto kid = headerJson.has_value() ? JwsPrivate::parseHeader(*headerJson) : std::nullopt;
	if (kid.has_value() == false || *kid != keyId(key))
	{
		return std::nullopt;
	}

	// signature over the received bytes before anything of the payload is looked at
	const auto signature = fromBase64Url(segments[2], Ed25519SignatureSize);
	if (signature.has_value() == false || signature->size() != Ed25519SignatureSize ||
		key.verify(QByteArray(segments[0] + '.' + segments[1]), *signature) == false)
	{
		return std::nullopt;
	}

	return fromBase64Url(segments[1], maximumPayloadSize);
}

} // namespace Veyon::Crypto
