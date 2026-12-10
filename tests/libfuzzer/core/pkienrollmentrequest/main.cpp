// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "pki/PkiEnrollmentProtocol.h"

#include <cstdlib>

using Protocol = PkiEnrollmentProtocol;

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



template<class Parse>
static void checkRoundTrip(const QByteArray& document, qsizetype maximumSize, Parse parse)
{
	const auto object = Protocol::parseJsonObject(document, maximumSize);
	if (object.has_value() == false)
	{
		return;
	}

	const auto encoded = parse(*object);
	if (encoded.has_value() == false)
	{
		return;
	}

	// accepted documents re-encode to documents with the same content
	const auto reparsedObject = Protocol::parseJsonObject(*encoded, Protocol::MaximumResponseBodySize);
	const auto reencoded = reparsedObject.has_value() ? parse(*reparsedObject) : std::nullopt;
	if (reencoded.has_value() == false || *reencoded != *encoded)
	{
		abort();
	}
}



// JSON parsers of the PKI enrollment API (06-pki.md §6, §15): requests parsed by the enrollment
// server in the root process of the CA host, responses parsed by the enrollment client. The first
// byte selects the parser, the rest is the document.
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	if (size < 1)
	{
		return 0;
	}

	const auto selector = data[0] % 8;
	const auto document = QByteArray(data + 1, qsizetype(size - 1));

	switch (selector)
	{
	case 0:
		checkRoundTrip(document, Protocol::MaximumRequestBodySize, [](const QJsonObject& object) {
			const auto request = Protocol::EnrollRequest::fromJson(object);
			return request.has_value() ? std::optional(request->toJson()) : std::nullopt;
		});
		break;
	case 1:
		checkRoundTrip(document, Protocol::MaximumRequestBodySize, [](const QJsonObject& object) {
			const auto request = Protocol::RenewRequest::fromJson(object);
			if (request.has_value() && (request->nonce.size() != Protocol::NonceSize || Protocol::renewalSignatureMessage(request->nonce, "c", "d").has_value() == false))
			{
				abort();
			}
			return request.has_value() ? std::optional(request->toJson()) : std::nullopt;
		});
		break;
	case 2:
	case 3:
	case 4:
	{
		const auto endpoint = selector == 2 ? Protocol::Endpoint::Enroll : selector == 3 ? Protocol::Endpoint::Request :
																						   Protocol::Endpoint::Renew;
		checkRoundTrip(document, Protocol::MaximumResponseBodySize, [endpoint](const QJsonObject& object) {
			const auto response = Protocol::IssuanceResponse::fromJson(object, endpoint);
			return response.has_value() ? std::optional(response->toJson(endpoint)) : std::nullopt;
		});
		break;
	}
	case 5:
		checkRoundTrip(document, Protocol::MaximumResponseBodySize, [](const QJsonObject& object) {
			const auto response = Protocol::StatusResponse::fromJson(object);
			return response.has_value() ? std::optional(response->toJson()) : std::nullopt;
		});
		break;
	case 6:
		checkRoundTrip(document, Protocol::MaximumResponseBodySize, [](const QJsonObject& object) {
			const auto response = Protocol::ChallengeResponse::fromJson(object);
			return response.has_value() ? std::optional(response->toJson()) : std::nullopt;
		});
		break;
	default:
	{
		const auto path = QString::fromUtf8(document);
		const auto id = Protocol::requestIdFromPath(path);
		if (id.has_value() && Protocol::requestPath(*id) != path)
		{
			abort();
		}
		checkRoundTrip(document, Protocol::MaximumResponseBodySize, [](const QJsonObject& object) {
			const auto code = Protocol::parseErrorDocument(object);
			return code.has_value() ? std::optional(Protocol::errorDocument(*code, QStringLiteral("m"))) : std::nullopt;
		});
		break;
	}
	}

	return 0;
}
