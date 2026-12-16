// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiEnrollmentHttpServerProtocol.h"

#include <cstdlib>

using HttpProtocol = PkiEnrollmentHttpServerProtocol;
using Protocol = PkiEnrollmentProtocol;

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



// HTTP requests as parsed by the minimal transport of the enrollment server on the CA host
// (06-pki.md §6, WP11h; unauthenticated input from the LAN, in the root process that can read the
// CA key): PkiEnrollmentHttpServerProtocol::parseRequest() and the invariants the connection relies
// on (limits, sizes, no complete proper prefix).
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	const auto input = QByteArray(data, qsizetype(size));
	const auto result = HttpProtocol::parseRequest(input);

	const auto headerEnd = HttpProtocol::headerSectionEnd(input, 0);

	// the connection parses only after hasLineEndOrInvalidByte() or once the buffer exceeds
	// MaximumHeaderSectionSize: without either, parseRequest() can't have completed a request or
	// announced its size (refusing earlier is fine)
	if (input.size() <= HttpProtocol::MaximumHeaderSectionSize &&
		HttpProtocol::hasLineEndOrInvalidByte(input, 0) == false &&
		(result.status == HttpProtocol::ParseStatus::Complete || result.size != 0))
	{
		abort();
	}
	// chunk boundaries don't matter: scanning in two steps finds what one scan finds
	const auto split = input.size() / 2;
	if (HttpProtocol::hasLineEndOrInvalidByte(input, 0) !=
		(HttpProtocol::hasLineEndOrInvalidByte(input.left(split), 0) || HttpProtocol::hasLineEndOrInvalidByte(input, split)))
	{
		abort();
	}

	switch (result.status)
	{
	case HttpProtocol::ParseStatus::Invalid:
		if (result.errorStatus != 400 && result.errorStatus != 413 && result.errorStatus != 414 && result.errorStatus != 431)
		{
			abort();
		}
		break;
	case HttpProtocol::ParseStatus::Incomplete:
		// never more than one request is buffered
		if (input.size() >= HttpProtocol::MaximumRequestSize ||
			(headerEnd < 0 && input.size() > HttpProtocol::MaximumHeaderSectionSize) ||
			(result.size != 0 && (result.size <= input.size() || result.size > HttpProtocol::MaximumRequestSize)) ||
			(result.size == 0 && headerEnd >= 0))
		{
			abort();
		}
		break;
	case HttpProtocol::ParseStatus::Complete:
	{
		const auto& request = result.request;
		if (headerEnd < 0 || result.size < headerEnd || result.size > input.size() ||
			result.size > HttpProtocol::MaximumRequestSize || headerEnd > HttpProtocol::MaximumHeaderSectionSize ||
			request.body.size() > Protocol::MaximumRequestBodySize || request.body.size() != result.size - headerEnd ||
			request.target.size() > Protocol::MaximumUrlSize || request.target.startsWith('/') == false ||
			request.contentTypes.size() > Protocol::MaximumHeaderFields)
		{
			abort();
		}
		// the connection reads until the first complete parse: no proper prefix may be complete
		// (or a request would be cut short), and the request does not depend on what follows it
		for (const auto length : {result.size - 1, qsizetype(headerEnd - 1), result.size / 2})
		{
			if (length >= 0 && HttpProtocol::parseRequest(input.left(length)).status == HttpProtocol::ParseStatus::Complete)
			{
				abort();
			}
		}
		const auto alone = HttpProtocol::parseRequest(input.left(result.size));
		if (alone.status != HttpProtocol::ParseStatus::Complete || alone.size != result.size ||
			alone.request.body != request.body || alone.request.target != request.target)
		{
			abort();
		}
		break;
	}
	}

	return 0;
}
