// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Certificate.h"
#include "pki/PkiEnrollmentHttpClient.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <cstdlib>

using Http = PkiEnrollmentHttpClient;
using Protocol = PkiEnrollmentProtocol;

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



// HTTP responses of the enrollment server as parsed by the enrollment client of every host
// (06-pki.md §10, WP11e; hostile input, received only after the server has been verified, but from
// a server that may be compromised): PkiEnrollmentHttpClient::parseResponse() and the documents of
// the endpoints. The first byte selects the endpoint, the rest is the response.
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	if (size < 1)
	{
		return 0;
	}

	const auto selector = data[0] % 4;
	const auto input = QByteArray(data + 1, qsizetype(size - 1));

	const auto parsed = Http::parseResponse(input);
	if (parsed.status != Http::ParseStatus::Complete)
	{
		return 0;
	}

	const auto& response = parsed.response;
	if (response.statusCode < 100 || response.statusCode > 599 ||
		response.body.size() > Protocol::MaximumResponseBodySize ||
		response.retryAfterSeconds.value_or(0) < 0)
	{
		abort();
	}

	// exchange() reads until the first complete parse: no proper prefix of a complete response may
	// be complete (or the client would act on a truncated body)
	for (const auto length : {input.size() - 1, input.indexOf("\r\n\r\n") + 3, input.size() / 2})
	{
		if (length >= 0 && length < input.size() &&
			Http::parseResponse(input.left(length)).status == Http::ParseStatus::Complete)
		{
			abort();
		}
	}

	const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
	if (object.has_value() == false)
	{
		return 0;
	}

	(void)Protocol::parseErrorDocument(*object);

	if (selector == 3)
	{
		const auto challenge = Protocol::ChallengeResponse::fromJson(*object);
		if (challenge.has_value() && challenge->nonce.size() != Protocol::NonceSize)
		{
			abort();
		}
		return 0;
	}

	const auto endpoint = selector == 0 ? Protocol::Endpoint::Enroll : (selector == 1 ? Protocol::Endpoint::Renew : Protocol::Endpoint::Request);
	const auto issuance = Protocol::IssuanceResponse::fromJson(*object, endpoint);
	if (issuance.has_value() == false)
	{
		return 0;
	}

	switch (issuance->state)
	{
	case Protocol::State::Issued:
	{
		// the client parses the chain before validating it
		const auto chain = Veyon::Crypto::Certificate::chainFromPem(issuance->certificateChain);
		if (chain.has_value() && chain->size() > Veyon::Crypto::Certificate::MaximumChainLength)
		{
			abort();
		}
		break;
	}
	case Protocol::State::Pending:
		// the id becomes part of a request path and of enrollment.json
		if (endpoint != Protocol::Endpoint::Request &&
			(Protocol::isValidRequestId(issuance->id) == false ||
			 Protocol::requestIdFromPath(Protocol::requestPath(issuance->id)) != issuance->id))
		{
			abort();
		}
		break;
	case Protocol::State::Denied:
	case Protocol::State::Expired:
		break;
	}

	return 0;
}
