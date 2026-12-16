// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>

#include "PkiEnrollmentHttpClient.h"
#include "PkiEnrollmentProtocol.h"
#include "TlsConfiguration.h"
#include "TrustBundle.h"
#include "VeyonConfiguration.h"

#include <functional>
#include <memory>
#include <vector>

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

	// every address of the host is tried in turn, with a socket and a timeout of its own, until one
	// accepts the TCP connection and doesn't close it before the TLS handshake is complete (e.g. a
	// name with an IPv6 and an IPv4 address of which only one is reachable, or a port forwarder
	// without its target); then that connection decides, and the server is verified for the URL host
	// (target): a verification failure or a handshake timeout is final
	QList<QHostAddress> addresses;
	qsizetype nextAddress = 0;
	auto lastConnectError = Error::Unreachable;
	QString lastConnectErrorString = QStringLiteral("no address");

	// the socket of the current attempt; those of failed attempts are kept until the end, so that
	// none is deleted while one of its signals is being emitted
	QSslSocket* socket = nullptr;
	std::vector<std::unique_ptr<QSslSocket>> sockets;
	bool tcpConnected = false;

	QTimer connectTimer;
	connectTimer.setSingleShot(true);

	std::function<void()> connectNext;

	const auto connectFailed = [&](Error error, const QString& errorString) {
		connectTimer.stop();
		lastConnectError = error;
		lastConnectErrorString = errorString;
		socket->disconnect();
		// not from within a signal of the socket (like TlsPeerVerifier::attach()); the socket is kept
		// until exchange() returns
		QMetaObject::invokeMethod(socket, [failed = socket]() { failed->abort(); }, Qt::QueuedConnection);
		socket = nullptr;
		QMetaObject::invokeMethod(&eventLoop, connectNext, Qt::QueuedConnection);
	};

	connectNext = [&]() {
		if (finished)
		{
			return;
		}
		if (nextAddress >= addresses.size())
		{
			finish(lastConnectError, lastConnectErrorString);
			return;
		}
		const auto address = addresses.at(nextAddress++);

		sockets.push_back(std::make_unique<QSslSocket>());
		socket = sockets.back().get();
		tcpConnected = false;

		socket->setProxy(QNetworkProxy::NoProxy);
		auto sslConfiguration = socket->sslConfiguration();
		sslConfiguration.setProtocol(QSsl::TlsV1_3OrLater);
		socket->setSslConfiguration(sslConfiguration);

		TlsPeerVerifier(m_endpoint.policy).attach(socket, m_endpoint.target, [&, socket = socket](const TlsPeerVerifier::Result& verification) {
			if (tcpConnected == false)
			{
				return; // errorOccurred() below tries the next address
			}
			// closed or reset by the peer during the handshake (before any verification): next address
			if (verification.status == TlsPeerVerifier::Status::Rejected &&
				verification.error == TlsError::HandshakeFailed &&
				(socket->error() == QAbstractSocket::RemoteHostClosedError ||
				 socket->error() == QAbstractSocket::NetworkError))
			{
				connectFailed(Error::Unreachable, socket->errorString());
				return;
			}
			// with a CA (TlsClientPolicy::hasCaCertificates()) only Verified is good enough
			if (verification.status != TlsPeerVerifier::Status::Verified)
			{
				result.tlsError = verification.error;
				finish(verification.error == TlsError::HandshakeFailed ? Error::Unreachable : Error::Verification,
					   verification.reason.isEmpty() ? tlsErrorCode(verification.error) : verification.reason);
				// not from within the socket's signal (like TlsPeerVerifier::attach()); the socket
				// outlives the queued call, exchange() aborts it on return anyway
				QMetaObject::invokeMethod(socket, [socket]() { socket->abort(); }, Qt::QueuedConnection);
				return;
			}
			verified = true;
			connectTimer.stop();
			socket->write(encodeRequest(m_endpoint, request));
		});

		QObject::connect(socket, &QAbstractSocket::connected, socket, [&]() {
			tcpConnected = true;
			connectTimer.start(ConnectTimeoutMs);
		});

		QObject::connect(socket, &QSslSocket::readyRead, socket, [&, socket = socket]() {
			if (verified == false)
			{
				// nothing is accepted before the server has been verified
				socket->readAll();
				return;
			}
			received += socket->read(MaximumHeaderSize + PkiEnrollmentProtocol::MaximumResponseBodySize + 1 - received.size());
			const auto parsed = parseResponse(received);
			if (parsed.status == ParseStatus::Invalid ||
				(parsed.status == ParseStatus::Incomplete &&
				 received.size() > MaximumHeaderSize + PkiEnrollmentProtocol::MaximumResponseBodySize))
			{
				finish(Error::InvalidResponse, QStringLiteral("invalid response"));
				socket->abort();
			}
			else if (parsed.status == ParseStatus::Complete)
			{
				result.response = parsed.response;
				finish(Error::None, {});
				socket->abort();
			}
		});

		QObject::connect(socket, &QSslSocket::disconnected, socket, [&]() {
			const auto parsed = parseResponse(received);
			if (parsed.status == ParseStatus::Complete)
			{
				result.response = parsed.response;
				finish(Error::None, {});
			}
			else if (verified == false && tcpConnected)
			{
				// closed during the handshake without an error (a verification failure has finished already)
				connectFailed(Error::Unreachable, QStringLiteral("connection closed"));
			}
			else
			{
				finish(verified ? Error::InvalidResponse : Error::Unreachable, QStringLiteral("connection closed"));
			}
		});

		QObject::connect(socket, &QAbstractSocket::errorOccurred, socket,
						 [&, socket = socket](QAbstractSocket::SocketError error) {
			if (tcpConnected == false)
			{
				connectFailed(Error::Unreachable, socket->errorString());
				return;
			}
			if (error == QAbstractSocket::RemoteHostClosedError)
			{
				return; // disconnected() decides
			}
			finish(verified ? Error::InvalidResponse : Error::Unreachable, socket->errorString());
		});

		connectTimer.start(AddressConnectTimeoutMs);
		// SNI with the URL host; Qt's own name check is replaced by TlsPeerVerifier
		socket->connectToHostEncrypted(address.toString(), m_endpoint.port, m_endpoint.host);
	};

	QObject::connect(&connectTimer, &QTimer::timeout, &eventLoop, [&]() {
		if (verified || socket == nullptr)
		{
			return;
		}
		if (tcpConnected == false)
		{
			connectFailed(Error::Timeout, QStringLiteral("connection timed out"));
			return;
		}
		finish(Error::Timeout, QStringLiteral("TLS handshake timed out"));
		socket->abort();
	});

	QTimer exchangeTimer;
	exchangeTimer.setSingleShot(true);
	QObject::connect(&exchangeTimer, &QTimer::timeout, &eventLoop, [&]() {
		finish(Error::Timeout, tcpConnected ? QStringLiteral("request timed out") : lastConnectErrorString);
		if (socket)
		{
			socket->abort();
		}
	});
	exchangeTimer.start(ExchangeTimeoutMs);

	int lookupId = -1;
	if (m_endpoint.addresses.isEmpty() == false)
	{
		addresses = m_endpoint.addresses;
		connectNext();
	}
	else if (const QHostAddress address(m_endpoint.host); address.isNull() == false)
	{
		addresses = {address};
		connectNext();
	}
	else
	{
		lookupId = QHostInfo::lookupHost(m_endpoint.host, &eventLoop, [&](const QHostInfo& hostInfo) {
			lookupId = -1;
			addresses = hostInfo.addresses();
			if (hostInfo.error() != QHostInfo::NoError || addresses.isEmpty())
			{
				lastConnectErrorString = hostInfo.errorString();
			}
			connectNext();
		});
	}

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
	if (lookupId >= 0)
	{
		QHostInfo::abortHostLookup(lookupId);
	}

	// nothing may reach the handlers above after this function returned
	for (const auto& attempt : sockets)
	{
		attempt->disconnect();
		attempt->abort();
	}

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
