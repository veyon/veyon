// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHttpServer>
#include <QPointer>
#include <QSslConfiguration>
#include <QSslKey>
#include <QTcpServer>
#include <QThreadPool>

#include "ConnectionLimiter.h"
#include "PkiEnrollmentHandler.h"

#include <memory>

class QSslSocket;

// TLS listener of the enrollment server: TLS 1.3 handshake of its own (QSslSocket per connection)
// after the per-address admission of ConnectionLimiter, so that refused peers cost no handshake;
// handshake timeout, connection lifetime and request count per connection. Encrypted connections
// are handed to QHttpServer as pending connections.
class PkiEnrollmentListener : public QTcpServer
{
	Q_OBJECT
public:
	static constexpr int HandshakeTimeoutMs = 10 * 1000;
	static constexpr int FirstRequestTimeoutMs = 10 * 1000;
	static constexpr int ConnectionLifetimeMs = 60 * 1000;
	static constexpr int MaximumRequestsPerConnection = 4;
	static constexpr int MaximumConnectionsPerAddress = 8;

	explicit PkiEnrollmentListener(const ConnectionLimiter::Config& limiterConfig, QObject* parent = nullptr);
	~PkiEnrollmentListener() override;

	void setSslConfiguration(const QSslConfiguration& configuration)
	{
		m_sslConfiguration = configuration;
	}

	// counts a request of the connection; false if the connection is unknown or exceeds the limit
	bool beginRequest(const QHostAddress& peer, quint16 port);
	// outcome of an authenticating request of the connection: success (valid token or renewal proof)
	// resets the backoff of the address, failure (invalid token or proof) backs off exponentially
	void setAuthResult(const QHostAddress& peer, quint16 port, bool succeeded);

	int connectionCount() const
	{
		return int(m_connections.size());
	}

protected:
	void incomingConnection(qintptr socketDescriptor) override;

private:
	struct ConnectionState
	{
		bool handedOver = false; // to QHttpServer, after the handshake
		bool authenticated = false;
		bool authFailed = false;
	};

	struct Connection
	{
		QSslSocket* socket = nullptr;
		QHostAddress peer;
		int requests = 0;
		std::shared_ptr<ConnectionState> state;
	};

	Connection* findConnection(const QHostAddress& peer, quint16 port);

	const std::shared_ptr<ConnectionLimiter> m_limiter;
	QSslConfiguration m_sslConfiguration;
	// keyed by the remote port and address of the connection
	QHash<QPair<QByteArray, quint16>, Connection> m_connections;
};



// HTTPS server of the enrollment API (06-pki.md §6, design of WP11d §3–§5): routes, HTTP limits
// (QHttpServerConfiguration, Qt ≥ 6.11), JSON responses with Cache-Control: no-store. Requests are
// handled by PkiEnrollmentHandler in a single worker thread, which owns the PkiAuthority instance:
// the CA key is never touched by the HTTP code. Lives in the thread that created it.
class PkiEnrollmentServer : public QObject
{
	Q_OBJECT
public:
	using Clock = PkiEnrollmentHandler::Clock;

	// dedicated limiter of this listener (not Network/ConnectionLimit/*)
	static constexpr ConnectionLimiter::Config LimiterConfig{64, 10, 6, 300};
	static constexpr std::chrono::seconds KeepAliveTimeout{10};
	static constexpr int RetryAfterSeconds = 10;

	// resolver must outlive the server; it is used in the worker thread only
	PkiEnrollmentServer(PkiNameResolver& resolver, const PkiEnrollmentHandler::Settings& settings,
						const Clock& clock = {}, QObject* parent = nullptr);
	~PkiEnrollmentServer() override;

	// TLS 1.3 with the given chain (leaf first) and key
	[[nodiscard]] bool start(const QHostAddress& address, quint16 port, const QList<QSslCertificate>& certificateChain,
							 const QSslKey& privateKey);
	// waits for running requests (bounded by the resolver timeouts)
	void stop();
	bool isListening() const;
	quint16 serverPort() const;

	// for new connections
	void setCredentials(const QList<QSslCertificate>& certificateChain, const QSslKey& privateKey);
	void setSettings(const PkiEnrollmentHandler::Settings& settings);

	static QSslConfiguration sslConfiguration(const QList<QSslCertificate>& certificateChain, const QSslKey& privateKey);

private:
	using Response = PkiEnrollmentHandler::Response;

	template<typename Function>
	QFuture<QHttpServerResponse> dispatch(const QHttpServerRequest& request, bool isPost, Function&& function);
	static QHttpServerResponse toHttpResponse(const Response& response);
	static bool isJsonContentType(const QHttpServerRequest& request);

	PkiNameResolver& m_resolver;
	Clock m_clock;
	QThreadPool m_workerPool;
	// created, used and destroyed in the worker thread
	std::unique_ptr<PkiAuthority> m_authority;
	std::unique_ptr<PkiEnrollmentHandler> m_handler;
	PkiEnrollmentHandler::Settings m_settings;

	QHttpServer* m_httpServer = nullptr;
	// owned by m_httpServer once bound
	QPointer<PkiEnrollmentListener> m_listener;
};
