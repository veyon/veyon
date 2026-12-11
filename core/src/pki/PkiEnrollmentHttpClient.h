// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QString>

#include "TlsClientPolicy.h"
#include "TlsPeerVerifier.h"

#include <optional>

class VeyonConfiguration;

// HTTPS client of the enrollment client (06-pki.md §6, §10, WP11e) for exactly one request per
// connection, instead of QNetworkAccessManager (system proxies, HTTP/2, redirects, cookies and
// decompression are not wanted, and TlsPeerVerifier needs the QSslSocket): no proxy, TLS 1.3 only
// (like the server), the server is verified by TlsPeerVerifier before the request is written,
// "Connection: close", no redirects, a response must have a Content-Length (no chunked transfer
// coding) and must not be followed by anything.
//
// Everything received is hostile input; parseResponse() is a pure function (fuzz target
// pkienrollmentresponse).
class VEYON_CORE_EXPORT PkiEnrollmentHttpClient
{
public:
	static constexpr int DefaultPort = 11010;
	static constexpr int AddressConnectTimeoutMs = 5 * 1000; // TCP, per address of the host
	static constexpr int ConnectTimeoutMs = 10 * 1000;		 // TLS handshake
	static constexpr int ExchangeTimeoutMs = 30 * 1000;		 // whole exchange, including all addresses
	static constexpr qsizetype MaximumHeaderSize = 8 * 1024;
	static constexpr int MaximumHeaderFields = 32;
	static constexpr int MaximumRetryAfterDigits = 9;

	// where to connect and how to verify the server
	struct Endpoint
	{
		QString host; // as in the URL (normalised), IP literals without brackets
		quint16 port = DefaultPort;
		// tried in this order instead of the addresses host resolves to (tests)
		QList<QHostAddress> addresses = {};
		TlsClientPolicy policy;
		TlsPeerVerifier::Target target;
	};

	struct Request
	{
		QByteArray method; // "GET" or "POST"
		QByteArray path;
		QByteArray body = {}; // POST: JSON
	};

	struct Response
	{
		int statusCode = 0;
		QByteArray contentType = {}; // value of the Content-Type field
		QByteArray body = {};
		std::optional<int> retryAfterSeconds = {}; // delta-seconds form only
	};

	enum class Error {
		None,
		Unreachable,  // connection or TLS handshake failed
		Verification, // the server was rejected by TlsPeerVerifier
		Timeout,
		InvalidResponse, // malformed, too large or followed by more data
	};

	struct Result
	{
		Error error = Error::None;
		Response response = {};
		QString errorString = {}; // for the log; no secrets
		TlsError tlsError = TlsError::None;
	};

	enum class ParseStatus {
		Incomplete,
		Complete,
		Invalid,
	};

	struct ParseResult
	{
		ParseStatus status = ParseStatus::Invalid;
		Response response = {};
	};

	explicit PkiEnrollmentHttpClient(const Endpoint& endpoint);

	const Endpoint& endpoint() const
	{
		return m_endpoint;
	}

	// blocking (local event loop): call from a thread of its own, not from a GUI thread
	[[nodiscard]] Result exchange(const Request& request) const;

	// HTTP/1.x response with at most MaximumHeaderSize bytes of status line and header fields,
	// MaximumHeaderFields fields, exactly one Content-Length of at most
	// PkiEnrollmentProtocol::MaximumResponseBodySize, no Transfer-Encoding, no obsolete line folding,
	// no data after the body; Incomplete if more data may make it complete
	[[nodiscard]] static ParseResult parseResponse(const QByteArray& data);

	static QByteArray encodeRequest(const Endpoint& endpoint, const Request& request);

	// "https://<host>[:<port>]" as normalised by TrustBundle::normalizedEnrollmentUrl(); std::nullopt
	// for anything else
	struct Url
	{
		QString host;
		quint16 port = DefaultPort;
	};
	[[nodiscard]] static std::optional<Url> parseUrl(const QString& url);

	// verification of the enrollment server (06-pki.md §6, §10): TLS/CaCertificate and
	// TLS/RevokedSerials only (never the system store, pins or an ephemeral key); the name is checked
	// against the URL host (TLS/Enrollment/ServerNameCheck Strict) or, for an IP-literal URL with
	// IpTargetPolicy, as TLS/IpTargetPolicy says (target.directoryHostName and
	// target.confirmedReverseDnsHostName are filled in by the caller)
	[[nodiscard]] static TlsClientPolicy serverPolicy(const VeyonConfiguration& configuration);

private:
	Endpoint m_endpoint;
};
