// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QPointer>
#include <QSslConfiguration>
#include <QSslKey>
#include <QTcpServer>
#include <QThreadPool>

#include "ConnectionLimiter.h"
#include "PkiEnrollmentHandler.h"
#include "PkiEnrollmentHttpServerProtocol.h"

#include <functional>
#include <memory>

class QHttpServer;
class QHttpServerRequest;
class QHttpServerResponse;
class QSslSocket;
class PkiEnrollmentHttpServerConnection;

template<typename T>
class QFuture;

// TLS listener of the enrollment server: TLS 1.3 handshake of its own (QSslSocket per connection)
// after the per-address admission of ConnectionLimiter, so that refused peers cost no handshake;
// handshake timeout, connection lifetime and request count per connection. Encrypted connections
// go to the encrypted-connection handler (minimal transport), which leaves the socket to the
// listener, or without one to QHttpServer as pending connections.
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

	// minimal transport: called for every encrypted connection; the socket remains the listener's
	using EncryptedConnectionHandler = std::function<void(QSslSocket* socket)>;
	void setEncryptedConnectionHandler(const EncryptedConnectionHandler& handler)
	{
		m_encryptedConnectionHandler = handler;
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

	const ConnectionLimiter& limiter() const
	{
		return *m_limiter;
	}

protected:
	void incomingConnection(qintptr socketDescriptor) override;

private:
	struct ConnectionState
	{
		bool encrypted = false;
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
	EncryptedConnectionHandler m_encryptedConnectionHandler;
	// keyed by the remote port and address of the connection
	QHash<QPair<QByteArray, quint16>, Connection> m_connections;
};



// HTTPS server of the enrollment API (06-pki.md §6, design of WP11d §3–§5): routes, HTTP limits,
// JSON responses with Cache-Control: no-store. Two transports (WP11h): QHttpServer where it has
// the size limits of QHttpServerConfiguration (Qt HttpServer ≥ 6.11), otherwise the minimal
// HTTP/1.1 transport of PkiEnrollmentHttpServerProtocol/PkiEnrollmentHttpServerConnection with the same limits
// (Qt 5.15, Qt 6 < 6.11; dropped in 5.0, which requires Qt ≥ 6.11). Requests are handled by
// PkiEnrollmentHandler in a single worker thread, which owns the PkiAuthority instance: the CA key
// is never touched by the HTTP code. Lives in the thread that created it.
class PkiEnrollmentServer : public QObject
{
	Q_OBJECT
public:
	using Clock = PkiEnrollmentHandler::Clock;

	// dedicated limiter of this listener (not Network/ConnectionLimit/*); the backoff after failed
	// authentications decays after 15 minutes without a failure
	static constexpr ConnectionLimiter::Config LimiterConfig{64, 10, 6, 300, 900};
	static constexpr std::chrono::seconds KeepAliveTimeout{10};
	static constexpr int RetryAfterSeconds = 10;

	enum class Transport {
		Minimal,
		HttpServer, // only with VEYON_PKI_SERVER_HAS_QHTTPSERVER
	};

	// QHttpServer if available
	static Transport defaultTransport();
	static bool isTransportAvailable(Transport transport);

	// resolver must outlive the server; it is used in the worker thread only
	PkiEnrollmentServer(PkiNameResolver& resolver, const PkiEnrollmentHandler::Settings& settings,
						const Clock& clock = {}, QObject* parent = nullptr);
	~PkiEnrollmentServer() override;

	// TLS 1.3 with the given chain (leaf first) and key
	[[nodiscard]] bool start(const QHostAddress& address, quint16 port, const QList<QSslCertificate>& certificateChain,
							 const QSslKey& privateKey, Transport transport = defaultTransport());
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
	using HandlerFunction = std::function<Response(PkiEnrollmentHandler& handler)>;

	// counts the request of the connection and checks the transport-independent request rules: an
	// error response, std::nullopt if the request goes to the handler
	std::optional<Response> admitRequest(const QHostAddress& peer, quint16 port, bool isPost,
										 const QList<QByteArray>& contentTypes, bool hasBody);
	static bool isJsonContentType(const QList<QByteArray>& values);

	bool setupHttpServer();
	void handleRequest(PkiEnrollmentHttpServerConnection* connection, const PkiEnrollmentHttpServerProtocol::Request& request);
	// runs function in the worker thread and calls done with its response in the thread of the server
	void runInWorker(const QHostAddress& peer, quint16 port, const HandlerFunction& function,
					 const std::function<void(const Response&)>& done);

#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
	QFuture<QHttpServerResponse> dispatch(const QHttpServerRequest& request, bool isPost,
										  const std::function<Response(PkiEnrollmentHandler&, const QHttpServerRequest&)>& function);
	static QHttpServerResponse toHttpResponse(const Response& response);
#endif

	PkiNameResolver& m_resolver;
	Clock m_clock;
	QThreadPool m_workerPool;
	// created, used and destroyed in the worker thread
	std::unique_ptr<PkiAuthority> m_authority;
	std::unique_ptr<PkiEnrollmentHandler> m_handler;
	PkiEnrollmentHandler::Settings m_settings;

	QHttpServer* m_httpServer = nullptr;
	// owned by m_httpServer once bound (QHttpServer transport)
	QPointer<PkiEnrollmentListener> m_listener;
};

Q_DECLARE_METATYPE(PkiEnrollmentServer::Transport)
