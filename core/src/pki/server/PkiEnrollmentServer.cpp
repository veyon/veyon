// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QSslSocket>
#include <QTimer>

#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
#include <QHttpServer>
#include <QHttpServerConfiguration>
#include <QHttpServerResponder>
#include <QtConcurrent>
#endif

#include "PkiEnrollmentHttpServerConnection.h"
#include "PkiEnrollmentServer.h"

using Protocol = PkiEnrollmentProtocol;

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentServerPrivate {

QPair<QByteArray, quint16> connectionKey(const QHostAddress& peer, quint16 port)
{
	return {PkiNameBinding::normalizedSourceAddress(peer).toString().toLatin1(), port};
}

} // namespace PkiEnrollmentServerPrivate



PkiEnrollmentListener::PkiEnrollmentListener(const ConnectionLimiter::Config& limiterConfig, QObject* parent) :
	QTcpServer(parent),
	m_limiter(std::make_shared<ConnectionLimiter>(limiterConfig))
{
}



PkiEnrollmentListener::~PkiEnrollmentListener()
{
	// the sockets release their limiter slots when they are destroyed (see incomingConnection());
	// handed-over sockets belong to QHttpServer's protocol handlers, all others (with the connections
	// of the minimal transport as children) to the listener
	const auto connections = m_connections;
	m_connections.clear();
	for (const auto& connection : connections)
	{
		connection.socket->disconnect(this);
		if (connection.state->handedOver == false)
		{
			delete connection.socket;
		}
	}
}



bool PkiEnrollmentListener::beginRequest(const QHostAddress& peer, quint16 port)
{
	auto* connection = findConnection(peer, port);
	if (connection == nullptr)
	{
		return false;
	}

	if (++connection->requests > MaximumRequestsPerConnection)
	{
		vDebug() << "pki: too many requests on one connection from" << connection->peer;
		connection->socket->abort();
		return false;
	}

	return true;
}



void PkiEnrollmentListener::setAuthResult(const QHostAddress& peer, quint16 port, bool succeeded)
{
	auto* connection = findConnection(peer, port);
	if (connection == nullptr || connection->state->authenticated)
	{
		return;
	}

	if (succeeded)
	{
		// valid token or renewal proof: resets the backoff of the address and frees the pre-auth slot
		connection->state->authenticated = true;
		m_limiter->authenticated(connection->peer);
	}
	else
	{
		connection->state->authFailed = true;
	}
}



void PkiEnrollmentListener::incomingConnection(qintptr socketDescriptor)
{
	auto* socket = new QSslSocket(this);
	if (socket->setSocketDescriptor(socketDescriptor) == false)
	{
		delete socket;
		return;
	}

	const auto peer = PkiNameBinding::normalizedSourceAddress(socket->peerAddress());
	const auto connectionsOfPeer = std::count_if(m_connections.cbegin(), m_connections.cend(),
												 [&peer](const Connection& connection) { return connection.peer == peer; });
	if (connectionsOfPeer >= MaximumConnectionsPerAddress || m_limiter->admit(peer) == false)
	{
		vDebug() << "pki: connection from" << peer << "refused by the connection limits";
		socket->abort();
		socket->deleteLater();
		return;
	}

	// the admitted slot is released exactly once: when the peer authenticates or when the socket is
	// destroyed (also by QHttpServer)
	const auto state = std::make_shared<ConnectionState>();
	connect(socket, &QObject::destroyed, [limiter = m_limiter, peer, state]() {
		if (state->authenticated == false)
		{
			limiter->closed(peer, state->authFailed);
		}
	});

	const auto key = PkiEnrollmentServerPrivate::connectionKey(peer, socket->peerPort());
	m_connections.insert(key, {socket, peer, 0, state});
	// a reconnect from the same source port may already have replaced the entry
	connect(socket, &QObject::destroyed, this, [this, key, socket]() {
		const auto it = m_connections.find(key);
		if (it != m_connections.end() && it->socket == socket)
		{
			m_connections.erase(it);
		}
	});

	// until the hand-over the socket is ours; afterwards QHttpServer's protocol handler owns it and
	// deletes it after its own disconnect handling (it keeps a raw pointer): only abort() it then
	const auto disconnectedConnection = connect(socket, &QAbstractSocket::disconnected, socket, &QObject::deleteLater);
	const auto errorConnection = connect(socket, &QAbstractSocket::errorOccurred, socket, [socket]() {
		socket->abort();
		socket->deleteLater();
	});
	connect(socket, &QSslSocket::encrypted, this, [this, socket, state, disconnectedConnection, errorConnection]() {
		state->encrypted = true;
		if (m_encryptedConnectionHandler)
		{
			// minimal transport: the socket stays ours
			m_encryptedConnectionHandler(socket);
			return;
		}
		disconnect(disconnectedConnection);
		disconnect(errorConnection);
		state->handedOver = true;
		addPendingConnection(socket);
	});

	const auto close = [socket, state]() {
		socket->abort();
		if (state->handedOver == false)
		{
			socket->deleteLater();
		}
	};

	// handshake and first request within FirstRequestTimeoutMs (slow peers), bounded lifetime
	QTimer::singleShot(qMax(HandshakeTimeoutMs, FirstRequestTimeoutMs), socket, [this, key, close]() {
		const auto it = m_connections.constFind(key);
		if (it == m_connections.cend() || it->state->encrypted == false || it->requests == 0)
		{
			close();
		}
	});
	QTimer::singleShot(ConnectionLifetimeMs, socket, close);

	socket->setSslConfiguration(m_sslConfiguration);
	socket->startServerEncryption();
}



PkiEnrollmentListener::Connection* PkiEnrollmentListener::findConnection(const QHostAddress& peer, quint16 port)
{
	const auto it = m_connections.find(PkiEnrollmentServerPrivate::connectionKey(peer, port));
	return it != m_connections.end() ? &it.value() : nullptr;
}



PkiEnrollmentServer::PkiEnrollmentServer(PkiNameResolver& resolver, const PkiEnrollmentHandler::Settings& settings,
										 const Clock& clock, QObject* parent) :
	QObject(parent),
	m_resolver(resolver),
	m_clock(clock),
	m_settings(settings)
{
	// one worker: one CA operation at a time, and SecretStore scope locks stay in one thread
	m_workerPool.setMaxThreadCount(1);
	m_workerPool.setExpiryTimeout(-1);

	// waitForDone(), not QFuture::waitForFinished(): the latter may run the job in this thread
	m_workerPool.start([this]() {
		m_authority = std::make_unique<PkiAuthority>(m_clock);
		m_handler = std::make_unique<PkiEnrollmentHandler>(*m_authority, m_resolver, m_settings, m_clock);
	});
	m_workerPool.waitForDone();
}



PkiEnrollmentServer::~PkiEnrollmentServer()
{
	stop();

	m_workerPool.start([this]() {
		m_handler.reset();
		m_authority.reset();
	});
	m_workerPool.waitForDone();
}



PkiEnrollmentServer::Transport PkiEnrollmentServer::defaultTransport()
{
#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
	return Transport::HttpServer;
#else
	return Transport::Minimal;
#endif
}



bool PkiEnrollmentServer::isTransportAvailable(Transport transport)
{
	switch (transport)
	{
	case Transport::Minimal: return true;
	case Transport::HttpServer:
#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
		return true;
#else
		return false;
#endif
	}
	return false;
}



bool PkiEnrollmentServer::start(const QHostAddress& address, quint16 port, const QList<QSslCertificate>& certificateChain,
								const QSslKey& privateKey, Transport transport)
{
	stop();

	if (isTransportAvailable(transport) == false)
	{
		vCritical() << "pki: HTTP transport not available in this build";
		return false;
	}

	m_listener = new PkiEnrollmentListener(LimiterConfig, this);
	m_listener->setSslConfiguration(sslConfiguration(certificateChain, privateKey));

	auto success = true;
	if (transport == Transport::HttpServer)
	{
		success = setupHttpServer();
	}
	else
	{
		m_listener->setEncryptedConnectionHandler([this](QSslSocket* socket) {
			new PkiEnrollmentHttpServerConnection(socket, int(std::chrono::milliseconds(KeepAliveTimeout).count()),
												  PkiEnrollmentListener::MaximumRequestsPerConnection,
												  [this](PkiEnrollmentHttpServerConnection* connection,
														 const PkiEnrollmentHttpServerProtocol::Request& request) {
				handleRequest(connection, request);
			});
		});
	}

#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
	const auto bound = [this]() { return m_httpServer == nullptr || m_httpServer->bind(m_listener); };
#else
	const auto bound = []() { return true; };
#endif

	if (success == false || m_listener->listen(address, port) == false || bound() == false)
	{
		vCritical() << "pki: can't listen for enrollment requests on port" << port
					<< (m_listener->errorString().isEmpty() ? QString{} : m_listener->errorString());
		stop();
		return false;
	}

	vInfo() << "pki: listening for enrollment requests on port" << m_listener->serverPort()
			<< (transport == Transport::HttpServer ? "(QHttpServer)" : "(minimal HTTP transport)");

	return true;
}



bool PkiEnrollmentServer::setupHttpServer()
{
#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
	m_httpServer = new QHttpServer(this);

	QHttpServerConfiguration configuration;
	configuration.setMaximumBodySize(Protocol::MaximumRequestBodySize);
	configuration.setMaximumUrlSize(Protocol::MaximumUrlSize);
	configuration.setMaximumTotalHeaderSize(Protocol::MaximumHeadersSize);
	configuration.setMaximumHeaderFieldSize(Protocol::MaximumHeaderFieldSize);
	configuration.setMaximumHeaderFieldCount(Protocol::MaximumHeaderFields);
	configuration.setKeepAliveTimeout(KeepAliveTimeout);
	m_httpServer->setConfiguration(configuration);

	using Method = QHttpServerRequest::Method;
	using Handler = PkiEnrollmentHandler;

	auto success = true;
	success &= bool(m_httpServer->route(QLatin1String(Protocol::StatusPath), Method::Get, this,
										[this](const QHttpServerRequest& request) {
		return dispatch(request, false, [](Handler& handler, const QHttpServerRequest&) { return handler.status(); });
	}));
	success &= bool(m_httpServer->route(QLatin1String(Protocol::EnrollPath), Method::Post, this,
										[this](const QHttpServerRequest& request) {
		return dispatch(request, true, [](Handler& handler, const QHttpServerRequest& request) {
			return handler.enroll(request.body(), request.remoteAddress());
		});
	}));
	success &= bool(m_httpServer->route(QLatin1String(Protocol::RequestsPathPrefix) + QLatin1String("<arg>"), Method::Get, this,
										[this](const QString& id, const QHttpServerRequest& request) {
		return dispatch(request, false, [id](Handler& handler, const QHttpServerRequest& request) {
			return handler.request(id, request.remoteAddress());
		});
	}));
	success &= bool(m_httpServer->route(QLatin1String(Protocol::ChallengePath), Method::Get, this,
										[this](const QHttpServerRequest& request) {
		return dispatch(request, false, [](Handler& handler, const QHttpServerRequest& request) {
			return handler.challenge(request.remoteAddress());
		});
	}));
	success &= bool(m_httpServer->route(QLatin1String(Protocol::RenewPath), Method::Post, this,
										[this](const QHttpServerRequest& request) {
		return dispatch(request, true, [](Handler& handler, const QHttpServerRequest& request) {
			return handler.renew(request.body(), request.remoteAddress());
		});
	}));
	m_httpServer->setMissingHandler(this, [this](const QHttpServerRequest& request, QHttpServerResponder& responder) {
		if (m_listener)
		{
			(void)m_listener->beginRequest(request.remoteAddress(), request.remotePort());
		}
		responder.sendResponse(toHttpResponse(Handler::error(Protocol::ErrorCode::NotFound, QStringLiteral("not found"))));
	});

	return success;
#else
	return false;
#endif
}



void PkiEnrollmentServer::stop()
{
	if (m_listener)
	{
		m_listener->close();
	}

	// running and queued requests finish first: QHttpServer must outlive the futures of its
	// responders; responses of the minimal transport are delivered by queued calls to this object
	// and dropped for connections that are gone
	m_workerPool.waitForDone();

	// QHttpServer::bind() reparents the listener to the HTTP server (deleted with it)
#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
	delete m_httpServer;
#endif
	m_httpServer = nullptr;

	delete m_listener;
	m_listener = nullptr;
}



bool PkiEnrollmentServer::isListening() const
{
	return m_listener && m_listener->isListening();
}



quint16 PkiEnrollmentServer::serverPort() const
{
	return m_listener ? m_listener->serverPort() : 0;
}



void PkiEnrollmentServer::setCredentials(const QList<QSslCertificate>& certificateChain, const QSslKey& privateKey)
{
	if (m_listener)
	{
		m_listener->setSslConfiguration(sslConfiguration(certificateChain, privateKey));
	}
}



void PkiEnrollmentServer::setSettings(const PkiEnrollmentHandler::Settings& settings)
{
	m_workerPool.start([this, settings]() {
		m_settings = settings;
		m_handler->setSettings(settings);
	});
}



QSslConfiguration PkiEnrollmentServer::sslConfiguration(const QList<QSslCertificate>& certificateChain, const QSslKey& privateKey)
{
	auto configuration = QSslConfiguration::defaultConfiguration();
	configuration.setProtocol(QSsl::TlsV1_3OrLater);
	configuration.setLocalCertificateChain(certificateChain);
	configuration.setPrivateKey(privateKey);
	// no client certificates (06-pki.md §9), HTTP/1.1 only
	configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
	// nobody is verified: neither the CA certificates of the system nor the directories Qt would
	// search for them on demand (on Windows locations which users can create) are needed
	configuration.setCaCertificates({});
	configuration.setAllowedNextProtocols({});
	return configuration;
}



std::optional<PkiEnrollmentServer::Response> PkiEnrollmentServer::admitRequest(const QHostAddress& peer, quint16 port,
																			   bool isPost, const QList<QByteArray>& contentTypes,
																			   bool hasBody)
{
	if (m_listener == nullptr || m_listener->beginRequest(peer, port) == false)
	{
		return PkiEnrollmentHandler::error(Protocol::ErrorCode::RateLimited, QStringLiteral("too many requests"),
										   RetryAfterSeconds);
	}

	if ((isPost && (isJsonContentType(contentTypes) == false || hasBody == false)) || (isPost == false && hasBody))
	{
		return PkiEnrollmentHandler::error(Protocol::ErrorCode::BadRequest, QStringLiteral("malformed request"));
	}

	return std::nullopt;
}



bool PkiEnrollmentServer::isJsonContentType(const QList<QByteArray>& values)
{
	if (values.size() != 1)
	{
		return false;
	}

	// media type with optional parameters (e.g. "; charset=utf-8")
	const auto mediaType = values.constFirst().split(';').constFirst().trimmed().toLower();
	return mediaType == QByteArray(Protocol::JsonContentType);
}



void PkiEnrollmentServer::handleRequest(PkiEnrollmentHttpServerConnection* connection,
										const PkiEnrollmentHttpServerProtocol::Request& request)
{
	using Method = PkiEnrollmentHttpServerProtocol::Method;
	using Handler = PkiEnrollmentHandler;

	const auto peer = connection->peerAddress();
	const auto port = connection->peerPort();
	const auto& target = request.target;
	const auto isGet = request.method == Method::Get;
	const auto isPost = request.method == Method::Post;
	const auto requestsPrefix = QByteArray(Protocol::RequestsPathPrefix);

	// the routes of setupHttpServer(); an id is a single path segment, validated by the handler;
	// paths are compared as copies: binding a reference to a constant of the dllimported
	// PkiEnrollmentProtocol needs its address, which veyon-core doesn't export on Windows
	HandlerFunction function;
	if (isGet && target == QByteArray(Protocol::StatusPath))
	{
		function = [](Handler& handler) { return handler.status(); };
	}
	else if (isPost && target == QByteArray(Protocol::EnrollPath))
	{
		function = [body = request.body, peer](Handler& handler) { return handler.enroll(body, peer); };
	}
	else if (isGet && target.startsWith(requestsPrefix) && target.size() > requestsPrefix.size() &&
			 target.indexOf('/', requestsPrefix.size()) < 0)
	{
		function = [id = QString::fromLatin1(target.mid(requestsPrefix.size())), peer](Handler& handler) {
			return handler.request(id, peer);
		};
	}
	else if (isGet && target == QByteArray(Protocol::ChallengePath))
	{
		function = [peer](Handler& handler) { return handler.challenge(peer); };
	}
	else if (isPost && target == QByteArray(Protocol::RenewPath))
	{
		function = [body = request.body, peer](Handler& handler) { return handler.renew(body, peer); };
	}

	if (function == nullptr)
	{
		if (m_listener)
		{
			(void)m_listener->beginRequest(peer, port);
		}
		connection->respond(Handler::error(Protocol::ErrorCode::NotFound, QStringLiteral("not found")));
		return;
	}

	const auto refused = admitRequest(peer, port, isPost, request.contentTypes, request.body.isEmpty() == false);
	if (refused.has_value())
	{
		connection->respond(*refused);
		return;
	}

	runInWorker(peer, port, function, [connection = QPointer<PkiEnrollmentHttpServerConnection>(connection)](const Response& response) {
		// the connection may be gone meanwhile
		if (connection)
		{
			connection->respond(response);
		}
	});
}



void PkiEnrollmentServer::runInWorker(const QHostAddress& peer, quint16 port, const HandlerFunction& function,
									  const std::function<void(const Response&)>& done)
{
	QPointer<PkiEnrollmentListener> listener = m_listener;
	m_workerPool.start([this, peer, port, function, done, listener]() {
		const auto response = function(*m_handler);
		// queued to this object: dropped if the server is destroyed meanwhile (stop() waits for the
		// worker, but not for these calls)
		QMetaObject::invokeMethod(this, [response, peer, port, done, listener]() {
			if ((response.authFailed || response.authSucceeded) && listener)
			{
				listener->setAuthResult(peer, port, response.authSucceeded);
			}
			done(response);
		}, Qt::QueuedConnection);
	});
}



#ifdef VEYON_PKI_SERVER_HAS_QHTTPSERVER
QFuture<QHttpServerResponse> PkiEnrollmentServer::dispatch(
	const QHttpServerRequest& request, bool isPost,
	const std::function<Response(PkiEnrollmentHandler&, const QHttpServerRequest&)>& function)
{
	const auto peer = request.remoteAddress();
	const auto port = request.remotePort();

	const auto refused = admitRequest(peer, port, isPost, request.headers().values(QHttpHeaders::WellKnownHeader::ContentType),
									  request.body().isEmpty() == false);
	if (refused.has_value())
	{
		return QtFuture::makeReadyValueFuture(toHttpResponse(*refused));
	}

	QPointer<PkiEnrollmentListener> listener = m_listener;
	return QtConcurrent::run(&m_workerPool, [this, request, function]() { return function(*m_handler, request); })
		.then(this, [listener, peer, port](const Response& response) {
		if ((response.authFailed || response.authSucceeded) && listener)
		{
			listener->setAuthResult(peer, port, response.authSucceeded);
		}
		return toHttpResponse(response);
	});
}



QHttpServerResponse PkiEnrollmentServer::toHttpResponse(const Response& response)
{
	QHttpServerResponse httpResponse(QByteArray(Protocol::JsonContentType), response.body,
									 QHttpServerResponse::StatusCode(response.status));
	auto headers = httpResponse.headers();
	headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-store");
	if (response.retryAfter > 0)
	{
		headers.append(QHttpHeaders::WellKnownHeader::RetryAfter, QByteArray::number(response.retryAfter));
	}
	httpResponse.setHeaders(std::move(headers));
	return httpResponse;
}
#endif
