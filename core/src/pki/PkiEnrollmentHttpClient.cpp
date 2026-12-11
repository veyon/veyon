// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>

#include "PkiEnrollmentHttpClient.h"
#include "PkiEnrollmentProtocol.h"
#include "TlsConfiguration.h"
#include "TrustBundle.h"
#include "VeyonConfiguration.h"

namespace {

bool isTokenCharacter(char c)
{
	// RFC 9110 §5.6.2
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		QByteArrayLiteral("!#$%&'*+-.^_`|~").contains(c);
}

bool isFieldValueCharacter(char c)
{
	const auto u = static_cast<unsigned char>(c);
	return c == '\t' || (u >= 0x20 && u != 0x7f);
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

}



PkiEnrollmentHttpClient::PkiEnrollmentHttpClient(const Endpoint& endpoint) :
	m_endpoint(endpoint)
{
}



PkiEnrollmentHttpClient::Result PkiEnrollmentHttpClient::exchange(const Request& request) const
{
	Result result;

	QSslSocket socket;
	socket.setProxy(QNetworkProxy::NoProxy);
	auto sslConfiguration = socket.sslConfiguration();
	sslConfiguration.setProtocol(QSsl::TlsV1_3OrLater);
	socket.setSslConfiguration(sslConfiguration);

	QEventLoop eventLoop;
	QByteArray received;
	bool verified = false;
	bool finished = false;

	const auto finish = [&](Error error, const QString& errorString) {
		if (finished)
		{
			return;
		}
		finished = true;
		result.error = error;
		result.errorString = errorString;
		eventLoop.quit();
	};

	TlsPeerVerifier(m_endpoint.policy).attach(&socket, m_endpoint.target, [&](const TlsPeerVerifier::Result& verification) {
		// with a CA (TlsClientPolicy::hasCaCertificates()) only Verified is good enough
		if (verification.status != TlsPeerVerifier::Status::Verified)
		{
			result.tlsError = verification.error;
			finish(verification.error == TlsError::HandshakeFailed ? Error::Unreachable : Error::Verification,
				   verification.reason.isEmpty() ? tlsErrorCode(verification.error) : verification.reason);
			// not from within the socket's signal (like TlsPeerVerifier::attach()); the socket
			// outlives the queued call, exchange() aborts it on return anyway
			QMetaObject::invokeMethod(&socket, [&socket]() { socket.abort(); }, Qt::QueuedConnection);
			return;
		}
		verified = true;
		socket.write(encodeRequest(m_endpoint, request));
	});

	QObject::connect(&socket, &QSslSocket::readyRead, &socket, [&]() {
		if (verified == false)
		{
			// nothing is accepted before the server has been verified
			socket.readAll();
			return;
		}
		received += socket.read(MaximumHeaderSize + PkiEnrollmentProtocol::MaximumResponseBodySize + 1 - received.size());
		const auto parsed = parseResponse(received);
		if (parsed.status == ParseStatus::Invalid ||
			(parsed.status == ParseStatus::Incomplete &&
			 received.size() > MaximumHeaderSize + PkiEnrollmentProtocol::MaximumResponseBodySize))
		{
			finish(Error::InvalidResponse, QStringLiteral("invalid response"));
			socket.abort();
		}
		else if (parsed.status == ParseStatus::Complete)
		{
			result.response = parsed.response;
			finish(Error::None, {});
			socket.abort();
		}
	});

	QObject::connect(&socket, &QSslSocket::disconnected, &socket, [&]() {
		const auto parsed = parseResponse(received);
		if (parsed.status == ParseStatus::Complete)
		{
			result.response = parsed.response;
			finish(Error::None, {});
		}
		else
		{
			finish(verified ? Error::InvalidResponse : Error::Unreachable, QStringLiteral("connection closed"));
		}
	});

	QObject::connect(&socket, &QAbstractSocket::errorOccurred, &socket, [&](QAbstractSocket::SocketError error) {
		if (error == QAbstractSocket::RemoteHostClosedError)
		{
			return; // disconnected() decides
		}
		finish(verified ? Error::InvalidResponse : Error::Unreachable, socket.errorString());
	});

	QTimer connectTimer;
	connectTimer.setSingleShot(true);
	QObject::connect(&connectTimer, &QTimer::timeout, &socket, [&]() {
		if (verified == false)
		{
			finish(Error::Timeout, QStringLiteral("connection timed out"));
			socket.abort();
		}
	});

	QTimer exchangeTimer;
	exchangeTimer.setSingleShot(true);
	QObject::connect(&exchangeTimer, &QTimer::timeout, &socket, [&]() {
		finish(Error::Timeout, QStringLiteral("request timed out"));
		socket.abort();
	});

	connectTimer.start(ConnectTimeoutMs);
	exchangeTimer.start(ExchangeTimeoutMs);
	socket.connectToHostEncrypted(m_endpoint.host, m_endpoint.port);

	if (finished == false)
	{
		eventLoop.exec();
	}
	if (finished == false)
	{
		// the thread is being stopped (QThread::quit() exits nested event loops)
		result.error = Error::Timeout;
		result.errorString = QStringLiteral("aborted");
	}

	// nothing may reach the handlers above after this function returned
	socket.disconnect();
	socket.abort();

	return result;
}



PkiEnrollmentHttpClient::ParseResult PkiEnrollmentHttpClient::parseResponse(const QByteArray& data)
{
	const auto invalid = ParseResult{ParseStatus::Invalid, {}};

	const auto headerEnd = data.indexOf("\r\n\r\n");
	if (headerEnd < 0)
	{
		return data.size() > MaximumHeaderSize + 4 ? invalid : ParseResult{ParseStatus::Incomplete, {}};
	}
	if (headerEnd > MaximumHeaderSize)
	{
		return invalid;
	}

	const auto lines = data.left(headerEnd).split('\n');
	if (lines.size() > MaximumHeaderFields + 1)
	{
		return invalid;
	}

	Response response;
	std::optional<qint64> contentLength;
	bool hasContentType = false;
	bool hasRetryAfter = false;

	for (int index = 0; index < lines.size(); ++index)
	{
		auto line = lines.at(index);
		// CRLF only, no bare CR or LF
		if (index < lines.size() - 1)
		{
			if (line.endsWith('\r') == false)
			{
				return invalid;
			}
			line.chop(1);
		}
		if (line.contains('\r') || line.contains('\0'))
		{
			return invalid;
		}

		if (index == 0)
		{
			// HTTP/1.x SP 3DIGIT [SP reason-phrase]
			if ((line.startsWith("HTTP/1.1 ") == false && line.startsWith("HTTP/1.0 ") == false) || line.size() < 12 ||
				(line.size() > 12 && line.at(12) != ' '))
			{
				return invalid;
			}
			const auto statusCode = parseDigits(line.mid(9, 3), 3);
			if (statusCode.has_value() == false || *statusCode < 100 || *statusCode > 599)
			{
				return invalid;
			}
			for (const auto c : line.mid(12))
			{
				if (isFieldValueCharacter(c) == false)
				{
					return invalid;
				}
			}
			response.statusCode = int(*statusCode);
			continue;
		}

		const auto colon = line.indexOf(':');
		if (colon <= 0)
		{
			return invalid; // also obsolete line folding (leading white space) and empty names
		}
		const auto name = line.left(colon).toLower();
		for (const auto c : name)
		{
			if (isTokenCharacter(c) == false)
			{
				return invalid;
			}
		}
		const auto value = line.mid(colon + 1).trimmed();
		for (const auto c : value)
		{
			if (isFieldValueCharacter(c) == false)
			{
				return invalid;
			}
		}

		if (name == "content-length")
		{
			const auto length = parseDigits(value, 6);
			if (contentLength.has_value() || length.has_value() == false ||
				*length > PkiEnrollmentProtocol::MaximumResponseBodySize)
			{
				return invalid;
			}
			contentLength = length;
		}
		else if (name == "transfer-encoding")
		{
			return invalid;
		}
		else if (name == "content-type")
		{
			if (hasContentType)
			{
				return invalid;
			}
			hasContentType = true;
			response.contentType = value;
		}
		else if (name == "retry-after")
		{
			if (hasRetryAfter)
			{
				return invalid;
			}
			hasRetryAfter = true;
			// the HTTP-date form is not used by the enrollment server and ignored
			const auto seconds = parseDigits(value, MaximumRetryAfterDigits);
			if (seconds.has_value())
			{
				response.retryAfterSeconds = int(*seconds);
			}
		}
	}

	if (contentLength.has_value() == false)
	{
		return invalid;
	}

	const auto bodyStart = headerEnd + 4;
	const auto available = data.size() - bodyStart;
	if (available < *contentLength)
	{
		return {ParseStatus::Incomplete, {}};
	}
	if (available > *contentLength)
	{
		return invalid;
	}

	response.body = data.mid(bodyStart);
	return {ParseStatus::Complete, response};
}



QByteArray PkiEnrollmentHttpClient::encodeRequest(const Endpoint& endpoint, const Request& request)
{
	const auto isIpv6 = QHostAddress(endpoint.host).protocol() == QAbstractSocket::IPv6Protocol;
	auto host = isIpv6 ? QByteArray("[" + endpoint.host.toLatin1() + "]") : endpoint.host.toLatin1();
	if (endpoint.port != 443)
	{
		host += ':' + QByteArray::number(endpoint.port);
	}

	QByteArray data = request.method + ' ' + request.path + " HTTP/1.1\r\n"
															"Host: " +
		host +
		"\r\n"
		"User-Agent: Veyon\r\n"
		"Accept: application/json\r\n"
		"Connection: close\r\n";
	if (request.method == "POST")
	{
		data += "Content-Type: application/json\r\n"
				"Content-Length: " +
			QByteArray::number(request.body.size()) + "\r\n";
	}
	data += "\r\n";
	if (request.method == "POST")
	{
		data += request.body;
	}
	return data;
}



std::optional<PkiEnrollmentHttpClient::Url> PkiEnrollmentHttpClient::parseUrl(const QString& url)
{
	const auto normalized = TrustBundle::normalizedEnrollmentUrl(url);
	if (normalized.isEmpty())
	{
		return std::nullopt;
	}

	const QUrl parsedUrl(normalized, QUrl::StrictMode);
	const auto port = parsedUrl.port(DefaultPort);
	if (parsedUrl.isValid() == false || parsedUrl.host().isEmpty() || port < 1 || port > 65535)
	{
		return std::nullopt;
	}

	return Url{parsedUrl.host(), quint16(port)};
}



TlsClientPolicy PkiEnrollmentHttpClient::serverPolicy(const VeyonConfiguration& configuration)
{
	auto policy = TlsClientPolicy::fromConfiguration(configuration);
	policy.mode = VeyonCore::TlsClientMode::Required;
	// the CA path only: a pin would verify a host regardless of its certificate
	policy.pins.clear();
	policy.hasIgnoredPinEntries = false;
	policy.acceptEphemeralHostKey = false;
	if (TlsConfiguration::enrollmentServerNameCheck(configuration) == VeyonCore::TlsEnrollmentServerNameCheck::Strict)
	{
		policy.ipTargetPolicy = VeyonCore::TlsIpTargetPolicy::RequireIpSan;
	}
	return policy;
}
