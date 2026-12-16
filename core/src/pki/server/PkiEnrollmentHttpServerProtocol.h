// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QList>

#include "pki/PkiEnrollmentProtocol.h"

#include <optional>

// Wire format of the minimal HTTP/1.1 transport of the enrollment server (06-pki.md §6, WP11h): used
// where no QHttpServer with size limits exists (Qt 5.15, Qt 6 < 6.11; QHttpServerConfiguration
// has them from 6.11), removed together with Qt < 6.11 in 5.0. Only what the enrollment API needs:
// origin-form GET and POST over HTTP/1.1, a body of exactly Content-Length bytes, keep-alive.
//
// parseRequest() is a pure function on untrusted input (fuzz target pkienrollmenthttprequest),
// modelled on PkiEnrollmentHttpClient::parseResponse() and stricter than RFC 9112 requires:
// - request line "<method> <origin-form target> HTTP/1.1", single spaces, target ≤ MaximumUrlSize
//   (414), no leading empty lines;
// - CRLF only (no bare CR or LF), no NUL or other control characters but HTAB in field values, no
//   obsolete line folding, no white space between field name and colon;
// - header fields ≤ MaximumHeaderFieldSize each and ≤ MaximumHeadersSize in total (CRLF included),
//   at most MaximumHeaderFields fields (431);
// - exactly one Host field; at most one Content-Length (decimal digits, ≤ MaximumRequestBodySize,
//   else 413), no Transfer-Encoding (no chunked bodies, 400);
// - the body is exactly Content-Length bytes (none without Content-Length); data after it belongs to
//   the next request of the connection.
class PkiEnrollmentHttpServerProtocol
{
public:
	using Protocol = PkiEnrollmentProtocol;

	// "POST " + target + " HTTP/1.1"; longer methods are refused
	static constexpr qsizetype MaximumMethodSize = 16;
	static constexpr qsizetype MaximumRequestLineSize = MaximumMethodSize + 1 + Protocol::MaximumUrlSize + 1 + 8;
	// request line and header fields, CRLFs included
	static constexpr qsizetype MaximumHeaderSectionSize = MaximumRequestLineSize + 2 + Protocol::MaximumHeadersSize + 2;
	// everything up to the end of the body; no incomplete request is larger
	static constexpr qsizetype MaximumRequestSize = MaximumHeaderSectionSize + Protocol::MaximumRequestBodySize;
	static constexpr int MaximumContentLengthDigits = 9;

	enum class Method {
		Get,
		Post,
		Other, // syntactically valid, answered with 404 like an unknown path
	};

	struct Request
	{
		Method method = Method::Other;
		QByteArray target;					 // as received: printable ASCII, starts with '/'
		QList<QByteArray> contentTypes = {}; // values of all Content-Type fields
		QByteArray body = {};
		bool closeConnection = false; // "Connection: close"
	};

	enum class ParseStatus {
		Incomplete,
		Complete,
		Invalid,
	};

	struct ParseResult
	{
		ParseStatus status = ParseStatus::Invalid;
		Request request = {};
		// Complete: bytes of data that belong to the request; Incomplete: total size of the request
		// once its header section is complete (more data is needed up to there), otherwise 0
		qsizetype size = 0;
		// Invalid: status code of the response before the connection is closed (400, 413, 414, 431)
		int errorStatus = 0;
	};

	// the request at the start of data; Incomplete if more data may make it complete (never for
	// more than MaximumRequestSize bytes)
	[[nodiscard]] static ParseResult parseRequest(const QByteArray& data);

	// whether data contains, from offset on, a line end or a byte never valid before the end of the
	// header section: until then parseRequest() can't complete a request or announce its size (so
	// the connection parses only once per header line, not for every byte of a slow sender; other
	// invalid input is refused at the next line end, the size limit or the connection timeout);
	// offset is the size of data at the previous call
	static bool hasLineEndOrInvalidByte(const QByteArray& data, qsizetype offset);

	// position after the header section ("\r\n\r\n") of the request at the start of data, searching
	// from offset on; -1 if it is not complete yet (cheap check before parseRequest())
	static qsizetype headerSectionEnd(const QByteArray& data, qsizetype offset);

	// complete response; an empty contentType sends a bare response (no Content-Type field)
	static QByteArray encodeResponse(int status, const QByteArray& contentType, const QByteArray& body,
									 int retryAfterSeconds, bool closeConnection);

	static QByteArray reasonPhrase(int status);
};
