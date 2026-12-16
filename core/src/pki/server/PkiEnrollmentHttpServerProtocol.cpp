// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiEnrollmentHttpServerProtocol.h"

#include <algorithm>

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentHttpServerProtocolPrivate {

using HttpProtocol = PkiEnrollmentHttpServerProtocol;
using ParseResult = HttpProtocol::ParseResult;
using ParseStatus = HttpProtocol::ParseStatus;

bool isTokenCharacter(char c)
{
	// RFC 9110 §5.6.2
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		QByteArrayLiteral("!#$%&'*+-.^_`|~").contains(c);
}

bool isToken(const QByteArray& text)
{
	return text.isEmpty() == false && std::all_of(text.cbegin(), text.cend(), isTokenCharacter);
}

bool isFieldValueCharacter(char c)
{
	// RFC 9110 §5.5 (obs-text included)
	const auto u = static_cast<unsigned char>(c);
	return c == '\t' || (u >= 0x20 && u != 0x7f);
}

bool isTargetCharacter(char c)
{
	// visible ASCII; routing compares the target byte by byte
	return c > 0x20 && c < 0x7f;
}

// SP and HTAB only (QByteArray::trimmed() also strips CR, LF, VT and FF, which are refused before)
QByteArray trimmedValue(const QByteArray& value)
{
	qsizetype begin = 0;
	qsizetype end = value.size();
	while (begin < end && (value.at(begin) == ' ' || value.at(begin) == '\t'))
	{
		++begin;
	}
	while (end > begin && (value.at(end - 1) == ' ' || value.at(end - 1) == '\t'))
	{
		--end;
	}
	return value.mid(begin, end - begin);
}

// 1..digits decimal digits, no sign or white space
std::optional<qint64> parseDigits(const QByteArray& text, int digits)
{
	if (text.isEmpty() || text.size() > digits)
	{
		return std::nullopt;
	}
	qint64 value = 0;
	for (const auto c : text)
	{
		if (c < '0' || c > '9')
		{
			return std::nullopt;
		}
		value = value * 10 + (c - '0');
	}
	return value;
}

bool hasCloseOption(const QByteArray& value)
{
	// Connection = #connection-option (comma-separated tokens, case-insensitive)
	const auto options = value.split(',');
	return std::any_of(options.cbegin(), options.cend(),
					   [](const QByteArray& option) { return trimmedValue(option).toLower() == "close"; });
}

ParseResult invalid(int status)
{
	return {ParseStatus::Invalid, {}, 0, status};
}

} // namespace PkiEnrollmentHttpServerProtocolPrivate



PkiEnrollmentHttpServerProtocol::ParseResult PkiEnrollmentHttpServerProtocol::parseRequest(const QByteArray& data)
{
	using namespace PkiEnrollmentHttpServerProtocolPrivate;

	static constexpr int BadRequest = 400;
	static constexpr int PayloadTooLarge = 413;
	static constexpr int UriTooLong = 414;
	static constexpr int HeaderFieldsTooLarge = 431;

	const ParseResult incomplete{ParseStatus::Incomplete, {}, 0, 0};

	// request line (ASCII only: method token, visible target, version)
	const auto requestLineEnd = data.indexOf("\r\n");
	auto requestLine = data.left(requestLineEnd < 0 ? data.size() : requestLineEnd);
	if (requestLineEnd < 0 && requestLine.endsWith('\r'))
	{
		// the CR of a CRLF split between two reads
		requestLine.chop(1);
	}
	if (std::all_of(requestLine.cbegin(), requestLine.cend(), [](char c) { return c >= 0x20 && c < 0x7f; }) == false)
	{
		return invalid(BadRequest); // also a bare CR or LF
	}
	if (requestLine.size() > MaximumRequestLineSize)
	{
		// a target too long is the only way to exceed the limit with a valid method
		const auto firstSpace = requestLine.indexOf(' ');
		const auto isTargetTooLong = firstSpace > 0 && firstSpace <= MaximumMethodSize && requestLine.size() > firstSpace + 1 &&
			requestLine.at(firstSpace + 1) == '/';
		return invalid(isTargetTooLong ? UriTooLong : BadRequest);
	}
	if (requestLineEnd < 0)
	{
		return incomplete;
	}

	const auto parts = requestLine.split(' ');
	if (parts.size() != 3 || parts.at(0).size() > MaximumMethodSize || isToken(parts.at(0)) == false ||
		parts.at(2) != "HTTP/1.1")
	{
		return invalid(BadRequest);
	}
	const auto& target = parts.at(1);
	if (target.size() > Protocol::MaximumUrlSize)
	{
		return invalid(UriTooLong);
	}
	if (target.startsWith('/') == false || std::all_of(target.cbegin(), target.cend(), isTargetCharacter) == false)
	{
		return invalid(BadRequest);
	}

	Request request;
	request.target = target;
	// methods are case-sensitive (RFC 9110 §9.1)
	if (parts.at(0) == "GET")
	{
		request.method = Method::Get;
	}
	else if (parts.at(0) == "POST")
	{
		request.method = Method::Post;
	}

	// header fields
	qsizetype position = requestLineEnd + 2;
	qsizetype headersSize = 0;
	int fieldCount = 0;
	int hostCount = 0;
	std::optional<qint64> contentLength;

	while (true)
	{
		const auto lineEnd = data.indexOf("\r\n", position);
		if (lineEnd == position)
		{
			position += 2;
			break;
		}

		auto line = data.mid(position, lineEnd < 0 ? data.size() - position : lineEnd - position);
		if (lineEnd < 0 && line.endsWith('\r'))
		{
			// the CR of a CRLF split between two reads
			line.chop(1);
		}
		if (std::all_of(line.cbegin(), line.cend(), isFieldValueCharacter) == false)
		{
			return invalid(BadRequest); // also a bare CR or LF and NUL
		}
		if (lineEnd < 0 && line.isEmpty())
		{
			return incomplete; // possibly the end of the header section
		}
		const auto lineSize = line.size();
		if (lineSize > Protocol::MaximumHeaderFieldSize || headersSize + lineSize + 2 > Protocol::MaximumHeadersSize ||
			fieldCount >= Protocol::MaximumHeaderFields)
		{
			// also an incomplete field (or a further field) that can't fit any more
			return invalid(HeaderFieldsTooLarge);
		}
		if (lineEnd < 0)
		{
			return incomplete;
		}

		headersSize += lineSize + 2;
		++fieldCount;
		position = lineEnd + 2;

		const auto colon = line.indexOf(':');
		if (colon <= 0)
		{
			return invalid(BadRequest); // also obsolete line folding (leading white space) and empty names
		}
		const auto name = line.left(colon).toLower();
		if (isToken(name) == false)
		{
			return invalid(BadRequest); // also white space before the colon (RFC 9112 §5.1)
		}
		const auto value = trimmedValue(line.mid(colon + 1));

		if (name == "host")
		{
			++hostCount;
		}
		else if (name == "content-length")
		{
			if (contentLength.has_value())
			{
				return invalid(BadRequest);
			}
			contentLength = parseDigits(value, MaximumContentLengthDigits);
			if (contentLength.has_value() == false)
			{
				return invalid(BadRequest);
			}
			if (*contentLength > Protocol::MaximumRequestBodySize)
			{
				return invalid(PayloadTooLarge);
			}
		}
		else if (name == "transfer-encoding")
		{
			return invalid(BadRequest);
		}
		else if (name == "content-type")
		{
			request.contentTypes.append(value);
		}
		else if (name == "connection")
		{
			request.closeConnection |= hasCloseOption(value);
		}
	}

	// RFC 9112 §3.2
	if (hostCount != 1)
	{
		return invalid(BadRequest);
	}

	// at most MaximumRequestBodySize: no narrowing where qsizetype has 32 bits
	const auto bodySize = qsizetype(contentLength.value_or(0));
	const auto size = position + bodySize;
	if (data.size() < size)
	{
		return {ParseStatus::Incomplete, {}, size, 0};
	}

	request.body = data.mid(position, bodySize);
	return {ParseStatus::Complete, request, size, 0};
}



bool PkiEnrollmentHttpServerProtocol::hasLineEndOrInvalidByte(const QByteArray& data, qsizetype offset)
{
	// a CR at the end of the previous chunk is checked against the byte that follows it now
	for (auto i = qMax<qsizetype>(0, offset - 1); i < data.size(); ++i)
	{
		const auto c = uchar(data.at(i));
		if (c == '\n' || c == 0x7f || (c < 0x20 && c != '\r' && c != '\t') ||
			(c == '\r' && i + 1 < data.size() && data.at(i + 1) != '\n'))
		{
			return true;
		}
	}
	return false;
}



qsizetype PkiEnrollmentHttpServerProtocol::headerSectionEnd(const QByteArray& data, qsizetype offset)
{
	const auto end = data.indexOf("\r\n\r\n", qMax<qsizetype>(0, offset - 3));
	return end < 0 ? -1 : end + 4;
}



QByteArray PkiEnrollmentHttpServerProtocol::encodeResponse(int status, const QByteArray& contentType, const QByteArray& body,
														   int retryAfterSeconds, bool closeConnection)
{
	QByteArray response = "HTTP/1.1 " + QByteArray::number(status) + ' ' + reasonPhrase(status) + "\r\n";
	if (contentType.isEmpty() == false)
	{
		response += "Content-Type: " + contentType + "\r\n";
	}
	response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
	response += "Cache-Control: no-store\r\n";
	if (retryAfterSeconds > 0)
	{
		response += "Retry-After: " + QByteArray::number(retryAfterSeconds) + "\r\n";
	}
	if (closeConnection)
	{
		response += "Connection: close\r\n";
	}
	response += "\r\n";
	response += body;
	return response;
}



QByteArray PkiEnrollmentHttpServerProtocol::reasonPhrase(int status)
{
	switch (status)
	{
	case 200: return QByteArrayLiteral("OK");
	case 400: return QByteArrayLiteral("Bad Request");
	case 401: return QByteArrayLiteral("Unauthorized");
	case 403: return QByteArrayLiteral("Forbidden");
	case 404: return QByteArrayLiteral("Not Found");
	case 413: return QByteArrayLiteral("Content Too Large");
	case 414: return QByteArrayLiteral("URI Too Long");
	case 429: return QByteArrayLiteral("Too Many Requests");
	case 431: return QByteArrayLiteral("Request Header Fields Too Large");
	case 500: return QByteArrayLiteral("Internal Server Error");
	default: break;
	}
	return QByteArrayLiteral("Unknown");
}
