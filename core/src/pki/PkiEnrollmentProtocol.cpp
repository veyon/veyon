// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonDocument>

#include "Hash.h"
#include "PkiEnrollmentProtocol.h"

#include <cmath>

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentProtocolPrivate {

namespace Keys {
constexpr auto ApiVersion = "apiVersion";
constexpr auto CaCertificates = "caCertificates";
constexpr auto Certificate = "certificate";
constexpr auto Code = "code";
constexpr auto Csr = "csr";
constexpr auto Error = "error";
constexpr auto ExpiresIn = "expiresIn";
constexpr auto Hostname = "hostname";
constexpr auto Id = "id";
constexpr auto Message = "message";
constexpr auto Nonce = "nonce";
constexpr auto Policy = "policy";
constexpr auto Signature = "signature";
constexpr auto State = "state";
constexpr auto Token = "token";
} // namespace Keys

constexpr auto CertificateLabel = "CERTIFICATE";
constexpr auto CertificateRequestLabel = "CERTIFICATE REQUEST";
constexpr int MaximumExpiresIn = 60 * 60;



QJsonValue member(const QJsonObject& object, const char* name)
{
	return object.value(QLatin1String(name));
}



// a string member; std::nullopt if missing or of another type
std::optional<QString> stringMember(const QJsonObject& object, const char* name)
{
	const auto value = member(object, name);
	if (value.isString() == false)
	{
		return std::nullopt;
	}
	return value.toString();
}



// a string member that must consist of ASCII characters only (PEM, base64url, JWT)
std::optional<QByteArray> asciiMember(const QJsonObject& object, const char* name, qsizetype maximumSize)
{
	const auto value = stringMember(object, name);
	if (value.has_value() == false || value->size() > maximumSize)
	{
		return std::nullopt;
	}

	for (const auto character : *value)
	{
		if (character.unicode() > 0x7f)
		{
			return std::nullopt;
		}
	}

	return value->toLatin1();
}



std::optional<qint64> integerMember(const QJsonObject& object, const char* name, qint64 minimum, qint64 maximum)
{
	const auto value = member(object, name);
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



bool isBase64UrlCharacter(char character)
{
	return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
		(character >= '0' && character <= '9') || character == '-' || character == '_';
}



bool isPemWhitespace(char character)
{
	return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}



bool isValidHostnameText(const QString& hostname)
{
	if (hostname.isEmpty() || hostname.toUtf8().size() > PkiEnrollmentProtocol::MaximumHostnameSize)
	{
		return false;
	}

	for (const auto character : hostname)
	{
		const auto category = character.category();
		if (character.isSpace() || category == QChar::Other_Control || category == QChar::Other_Format ||
			category == QChar::Other_Surrogate || category == QChar::Other_NotAssigned ||
			category == QChar::Other_PrivateUse)
		{
			return false;
		}
	}

	return true;
}



bool isValidChain(const QByteArray& chain)
{
	return chain.isEmpty() == false && chain.size() <= PkiEnrollmentProtocol::MaximumChainPemSize &&
		chain.trimmed().startsWith("-----BEGIN CERTIFICATE-----");
}



// depth counts nested objects and arrays (the top-level object is 1)
bool checkStructure(const QJsonValue& value, int depth)
{
	if ((value.isObject() || value.isArray()) && depth > PkiEnrollmentProtocol::MaximumJsonDepth)
	{
		return false;
	}

	if (value.isObject())
	{
		const auto object = value.toObject();
		if (object.size() > PkiEnrollmentProtocol::MaximumJsonMembers)
		{
			return false;
		}
		for (auto it = object.constBegin(); it != object.constEnd(); ++it)
		{
			if (checkStructure(it.value(), depth + 1) == false)
			{
				return false;
			}
		}
	}
	else if (value.isArray())
	{
		const auto array = value.toArray();
		if (array.size() > PkiEnrollmentProtocol::MaximumJsonMembers)
		{
			return false;
		}
		for (const auto& element : array)
		{
			if (checkStructure(element, depth + 1) == false)
			{
				return false;
			}
		}
	}

	return true;
}



// strict UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing above U+10FFFF; QJsonDocument
// replaces invalid sequences instead of failing
bool isValidUtf8(const QByteArray& data)
{
	const auto* bytes = reinterpret_cast<const unsigned char*>(data.constData());
	const auto size = data.size();
	qsizetype i = 0;
	while (i < size)
	{
		const auto lead = bytes[i];
		if (lead < 0x80)
		{
			++i;
			continue;
		}

		int length = 0;
		unsigned char minimum = 0x80;
		unsigned char maximum = 0xbf;
		if (lead >= 0xc2 && lead <= 0xdf)
		{
			length = 2;
		}
		else if (lead >= 0xe0 && lead <= 0xef)
		{
			length = 3;
			minimum = lead == 0xe0 ? 0xa0 : 0x80; // overlong
			maximum = lead == 0xed ? 0x9f : 0xbf; // surrogates
		}
		else if (lead >= 0xf0 && lead <= 0xf4)
		{
			length = 4;
			minimum = lead == 0xf0 ? 0x90 : 0x80; // overlong
			maximum = lead == 0xf4 ? 0x8f : 0xbf; // above U+10FFFF
		}
		else
		{
			return false;
		}

		if (size - i < length || bytes[i + 1] < minimum || bytes[i + 1] > maximum)
		{
			return false;
		}
		for (int j = 2; j < length; ++j)
		{
			if (bytes[i + j] < 0x80 || bytes[i + j] > 0xbf)
			{
				return false;
			}
		}
		i += length;
	}

	return true;
}



QByteArray compactJson(const QJsonObject& object)
{
	return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace PkiEnrollmentProtocolPrivate



std::optional<PkiEnrollmentProtocol::EnrollRequest> PkiEnrollmentProtocol::EnrollRequest::fromJson(const QJsonObject& object)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const auto token = asciiMember(object, Keys::Token, MaximumTokenSize);
	const auto hostname = stringMember(object, Keys::Hostname);
	const auto csr = asciiMember(object, Keys::Csr, MaximumPemSize);

	if (token.has_value() == false || isTokenSyntaxValid(*token) == false ||
		hostname.has_value() == false || isValidHostnameText(*hostname) == false ||
		csr.has_value() == false || isSinglePemBlock(*csr, CertificateRequestLabel, MaximumPemSize) == false)
	{
		return std::nullopt;
	}

	return EnrollRequest{*token, *hostname, *csr};
}



QByteArray PkiEnrollmentProtocol::EnrollRequest::toJson() const
{
	using namespace PkiEnrollmentProtocolPrivate;

	return compactJson({
		{QLatin1String(Keys::Token), QString::fromLatin1(token)},
		{QLatin1String(Keys::Hostname), hostname},
		{QLatin1String(Keys::Csr), QString::fromLatin1(csr)},
	});
}



std::optional<PkiEnrollmentProtocol::RenewRequest> PkiEnrollmentProtocol::RenewRequest::fromJson(const QJsonObject& object)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const auto certificate = asciiMember(object, Keys::Certificate, MaximumPemSize);
	const auto csr = asciiMember(object, Keys::Csr, MaximumPemSize);
	const auto encodedNonce = asciiMember(object, Keys::Nonce, EncodedNonceSize);
	const auto encodedSignature = asciiMember(object, Keys::Signature, MaximumEncodedSignatureSize);

	if (certificate.has_value() == false || isSinglePemBlock(*certificate, CertificateLabel, MaximumPemSize) == false ||
		csr.has_value() == false || isSinglePemBlock(*csr, CertificateRequestLabel, MaximumPemSize) == false ||
		encodedNonce.has_value() == false || encodedSignature.has_value() == false)
	{
		return std::nullopt;
	}

	const auto nonce = fromBase64Url(*encodedNonce, NonceSize);
	const auto signature = fromBase64Url(*encodedSignature, MaximumSignatureSize);
	if (nonce.has_value() == false || nonce->size() != NonceSize ||
		signature.has_value() == false || signature->isEmpty())
	{
		return std::nullopt;
	}

	return RenewRequest{*certificate, *csr, *nonce, *signature};
}



QByteArray PkiEnrollmentProtocol::RenewRequest::toJson() const
{
	using namespace PkiEnrollmentProtocolPrivate;

	return compactJson({
		{QLatin1String(Keys::Certificate), QString::fromLatin1(certificate)},
		{QLatin1String(Keys::Csr), QString::fromLatin1(csr)},
		{QLatin1String(Keys::Nonce), QString::fromLatin1(toBase64Url(nonce))},
		{QLatin1String(Keys::Signature), QString::fromLatin1(toBase64Url(signature))},
	});
}



std::optional<PkiEnrollmentProtocol::IssuanceResponse> PkiEnrollmentProtocol::IssuanceResponse::fromJson(
	const QJsonObject& object, Endpoint endpoint)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const auto stateText = stringMember(object, Keys::State);
	if (stateText.has_value() == false)
	{
		return std::nullopt;
	}

	IssuanceResponse response;
	if (*stateText == stateName(State::Issued))
	{
		const auto chain = asciiMember(object, Keys::Certificate, MaximumChainPemSize);
		if (chain.has_value() == false || isValidChain(*chain) == false)
		{
			return std::nullopt;
		}
		response.state = State::Issued;
		response.certificateChain = *chain;
	}
	else if (*stateText == stateName(State::Pending))
	{
		response.state = State::Pending;
		if (endpoint != Endpoint::Request)
		{
			const auto id = stringMember(object, Keys::Id);
			if (id.has_value() == false || isValidRequestId(*id) == false)
			{
				return std::nullopt;
			}
			response.id = *id;
		}
	}
	else if (*stateText == stateName(State::Denied))
	{
		response.state = State::Denied;
	}
	else if (*stateText == stateName(State::Expired) && endpoint == Endpoint::Request)
	{
		response.state = State::Expired;
	}
	else
	{
		return std::nullopt;
	}

	return response;
}



QByteArray PkiEnrollmentProtocol::IssuanceResponse::toJson(Endpoint endpoint) const
{
	using namespace PkiEnrollmentProtocolPrivate;

	QJsonObject object{{QLatin1String(Keys::State), stateName(state)}};
	if (state == State::Issued)
	{
		object[QLatin1String(Keys::Certificate)] = QString::fromLatin1(certificateChain);
	}
	else if (state == State::Pending && endpoint != Endpoint::Request)
	{
		object[QLatin1String(Keys::Id)] = id;
	}
	return compactJson(object);
}



std::optional<PkiEnrollmentProtocol::StatusResponse> PkiEnrollmentProtocol::StatusResponse::fromJson(const QJsonObject& object)
{
	using namespace PkiEnrollmentProtocolPrivate;

	// later API versions keep the v1 paths and members (06-pki.md §16)
	const auto apiVersion = integerMember(object, Keys::ApiVersion, ApiVersion, 1000);
	const auto policy = stringMember(object, Keys::Policy);
	const auto caCertificates = asciiMember(object, Keys::CaCertificates, MaximumChainPemSize);

	if (apiVersion.has_value() == false || policy.has_value() == false ||
		(*policy != QLatin1String("Auto") && *policy != QLatin1String("Approve") && *policy != QLatin1String("Closed")) ||
		caCertificates.has_value() == false || isValidChain(*caCertificates) == false)
	{
		return std::nullopt;
	}

	return StatusResponse{*policy, *caCertificates};
}



QByteArray PkiEnrollmentProtocol::StatusResponse::toJson() const
{
	using namespace PkiEnrollmentProtocolPrivate;

	return compactJson({
		{QLatin1String(Keys::ApiVersion), ApiVersion},
		{QLatin1String(Keys::Policy), policy},
		{QLatin1String(Keys::CaCertificates), QString::fromLatin1(caCertificates)},
	});
}



std::optional<PkiEnrollmentProtocol::ChallengeResponse> PkiEnrollmentProtocol::ChallengeResponse::fromJson(const QJsonObject& object)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const auto encodedNonce = asciiMember(object, Keys::Nonce, EncodedNonceSize);
	const auto expiresIn = integerMember(object, Keys::ExpiresIn, 1, MaximumExpiresIn);
	if (encodedNonce.has_value() == false || expiresIn.has_value() == false)
	{
		return std::nullopt;
	}

	const auto nonce = fromBase64Url(*encodedNonce, NonceSize);
	if (nonce.has_value() == false || nonce->size() != NonceSize)
	{
		return std::nullopt;
	}

	return ChallengeResponse{*nonce, int(*expiresIn)};
}



QByteArray PkiEnrollmentProtocol::ChallengeResponse::toJson() const
{
	using namespace PkiEnrollmentProtocolPrivate;

	return compactJson({
		{QLatin1String(Keys::Nonce), QString::fromLatin1(toBase64Url(nonce))},
		{QLatin1String(Keys::ExpiresIn), expiresIn},
	});
}



std::optional<QJsonObject> PkiEnrollmentProtocol::parseJsonObject(const QByteArray& data, qsizetype maximumSize)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (data.isEmpty() || data.size() > maximumSize || data.startsWith("\xEF\xBB\xBF") || isValidUtf8(data) == false)
	{
		return std::nullopt;
	}

	QJsonParseError error;
	const auto document = QJsonDocument::fromJson(data, &error);
	if (error.error != QJsonParseError::NoError || document.isObject() == false)
	{
		return std::nullopt;
	}

	const auto object = document.object();
	if (checkStructure(object, 1) == false)
	{
		return std::nullopt;
	}

	return object;
}



QString PkiEnrollmentProtocol::errorCodeName(ErrorCode code)
{
	using namespace PkiEnrollmentProtocolPrivate;

	switch (code)
	{
	case ErrorCode::BadRequest: return QStringLiteral("bad-request");
	case ErrorCode::InvalidToken: return QStringLiteral("invalid-token");
	case ErrorCode::EnrollmentClosed: return QStringLiteral("enrollment-closed");
	case ErrorCode::Forbidden: return QStringLiteral("forbidden");
	case ErrorCode::NotFound: return QStringLiteral("not-found");
	case ErrorCode::TooLarge: return QStringLiteral("too-large");
	case ErrorCode::RateLimited: return QStringLiteral("rate-limited");
	case ErrorCode::Internal: return QStringLiteral("internal");
	}
	return QStringLiteral("internal");
}



std::optional<PkiEnrollmentProtocol::ErrorCode> PkiEnrollmentProtocol::errorCodeFromName(const QString& name)
{
	using namespace PkiEnrollmentProtocolPrivate;

	for (const auto code : {ErrorCode::BadRequest, ErrorCode::InvalidToken, ErrorCode::EnrollmentClosed,
							ErrorCode::Forbidden, ErrorCode::NotFound, ErrorCode::TooLarge, ErrorCode::RateLimited,
							ErrorCode::Internal})
	{
		if (errorCodeName(code) == name)
		{
			return code;
		}
	}
	return std::nullopt;
}



int PkiEnrollmentProtocol::httpStatus(ErrorCode code)
{
	using namespace PkiEnrollmentProtocolPrivate;

	switch (code)
	{
	case ErrorCode::BadRequest: return 400;
	case ErrorCode::InvalidToken: return 401;
	case ErrorCode::EnrollmentClosed:
	case ErrorCode::Forbidden: return 403;
	case ErrorCode::NotFound: return 404;
	case ErrorCode::TooLarge: return 413;
	case ErrorCode::RateLimited: return 429;
	case ErrorCode::Internal: return 500;
	}
	return 500;
}



QByteArray PkiEnrollmentProtocol::errorDocument(ErrorCode code, const QString& message)
{
	using namespace PkiEnrollmentProtocolPrivate;

	return compactJson({
		{QLatin1String(Keys::Error), QJsonObject{
										 {QLatin1String(Keys::Code), errorCodeName(code)},
										 {QLatin1String(Keys::Message), message},
									 }},
	});
}



std::optional<PkiEnrollmentProtocol::ErrorCode> PkiEnrollmentProtocol::parseErrorDocument(const QJsonObject& object)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const auto error = member(object, Keys::Error);
	if (error.isObject() == false)
	{
		return std::nullopt;
	}

	const auto code = stringMember(error.toObject(), Keys::Code);
	if (code.has_value() == false)
	{
		return std::nullopt;
	}

	return errorCodeFromName(*code);
}



QString PkiEnrollmentProtocol::stateName(State state)
{
	using namespace PkiEnrollmentProtocolPrivate;

	switch (state)
	{
	case State::Issued: return QStringLiteral("issued");
	case State::Pending: return QStringLiteral("pending");
	case State::Denied: return QStringLiteral("denied");
	case State::Expired: return QStringLiteral("expired");
	}
	return QStringLiteral("denied");
}



QString PkiEnrollmentProtocol::requestPath(const QString& id)
{
	using namespace PkiEnrollmentProtocolPrivate;

	return QLatin1String(RequestsPathPrefix) + id;
}



std::optional<QString> PkiEnrollmentProtocol::requestIdFromPath(const QString& path)
{
	using namespace PkiEnrollmentProtocolPrivate;

	const QLatin1String prefix(RequestsPathPrefix);
	if (path.startsWith(prefix) == false)
	{
		return std::nullopt;
	}

	const auto id = path.mid(prefix.size());
	if (isValidRequestId(id) == false)
	{
		return std::nullopt;
	}

	return id;
}



bool PkiEnrollmentProtocol::isValidRequestId(const QString& id)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (id.size() != RequestIdSize)
	{
		return false;
	}

	for (const auto character : id)
	{
		const auto c = character.unicode();
		if ((c >= '0' && c <= '9') == false && (c >= 'a' && c <= 'f') == false)
		{
			return false;
		}
	}

	return true;
}



QByteArray PkiEnrollmentProtocol::toBase64Url(const QByteArray& data)
{
	using namespace PkiEnrollmentProtocolPrivate;

	return data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}



std::optional<QByteArray> PkiEnrollmentProtocol::fromBase64Url(const QByteArray& text, qsizetype maximumDecodedSize)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (maximumDecodedSize < 0 || text.size() > (maximumDecodedSize * 4 + 2) / 3 || text.size() % 4 == 1)
	{
		return std::nullopt;
	}

	for (const auto character : text)
	{
		if (isBase64UrlCharacter(character) == false)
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



bool PkiEnrollmentProtocol::isSinglePemBlock(const QByteArray& pem, const char* label, qsizetype maximumSize)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (pem.isEmpty() || pem.size() > maximumSize)
	{
		return false;
	}

	const QByteArray begin = QByteArrayLiteral("-----BEGIN ") + label + QByteArrayLiteral("-----");
	const QByteArray end = QByteArrayLiteral("-----END ") + label + QByteArrayLiteral("-----");

	qsizetype first = 0;
	qsizetype last = pem.size();
	while (first < last && isPemWhitespace(pem.at(first)))
	{
		++first;
	}
	while (last > first && isPemWhitespace(pem.at(last - 1)))
	{
		--last;
	}

	const auto block = pem.mid(first, last - first);
	if (block.size() < begin.size() + end.size() || block.startsWith(begin) == false || block.endsWith(end) == false)
	{
		return false;
	}

	qsizetype base64Characters = 0;
	qsizetype padding = 0;
	for (qsizetype i = begin.size(); i < block.size() - end.size(); ++i)
	{
		const auto character = block.at(i);
		if (isPemWhitespace(character))
		{
			continue;
		}
		if (character == '=')
		{
			++padding;
		}
		else if (padding > 0 || ((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '+' || character == '/') == false)
		{
			// headers (':'), a second block ('-') and characters after the padding
			return false;
		}
		++base64Characters;
	}

	return base64Characters > 0 && base64Characters % 4 == 0 && padding <= 2;
}



bool PkiEnrollmentProtocol::isTokenSyntaxValid(const QByteArray& token)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (token.isEmpty() || token.size() > MaximumTokenSize)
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
		else if (isBase64UrlCharacter(character))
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



std::optional<QByteArray> PkiEnrollmentProtocol::renewalSignatureMessage(const QByteArray& nonce,
																		 const QByteArray& csrDer,
																		 const QByteArray& certificateDer)
{
	using namespace PkiEnrollmentProtocolPrivate;

	if (nonce.size() != NonceSize || csrDer.isEmpty() || certificateDer.isEmpty())
	{
		return std::nullopt;
	}

	const auto csrHash = Veyon::Crypto::Hash::sha256(csrDer);
	const auto certificateHash = Veyon::Crypto::Hash::sha256(certificateDer);
	if (csrHash.has_value() == false || certificateHash.has_value() == false)
	{
		return std::nullopt;
	}

	QByteArray message(RenewalSignatureContext);
	message.append('\0');
	message.append(nonce);
	message.append(*csrHash);
	message.append(*certificateHash);

	if (message.size() != RenewalSignatureMessageSize)
	{
		return std::nullopt;
	}

	return message;
}
