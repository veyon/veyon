// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QEventLoop>
#include <QImageWriter>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QTimer>

#include "ComputerController.h"
#include "FeatureManager.h"
#include "WebApiAuthenticationProxy.h"
#include "WebApiConfiguration.h"
#include "WebApiController.h"
#include "pki/TlsError.h"
#include "platform/NetworkFunctions.h"
#include "platform/Platform.h"


WebApiController::WebApiController(const WebApiConfiguration& configuration, QObject* parent) :
	QObject(parent),
	m_configuration(configuration),
	m_connectionsLock(QReadWriteLock::Recursive)
{
	connect(&m_updateStatisticsTimer, &QTimer::timeout, this, &WebApiController::updateStatistics);
	m_updateStatisticsTimer.start(StatisticsUpdateIntervalSeconds * MillisecondsPerSecond);

	m_workerThread = new QThread(this);
	m_workerThread->setObjectName(QStringLiteral("WebApiController Worker"));
	m_workerThread->start();

	m_workerObject = new QObject;
	m_workerObject->moveToThread(m_workerThread);
}



WebApiController::~WebApiController()
{
	QWriteLocker connectionsWriteLocker{&m_connectionsLock};

	m_connections.clear();
}



WebApiController::Response WebApiController::getHostState(const Request& request, const QString& host)
{
	Q_UNUSED(request);

	m_apiTotalRequestsCounter++;

	QTcpSocket socket;
	// the computer itself, like the Veyon connections, never through a system proxy
	socket.setProxy(QNetworkProxy::NoProxy);
	socket.connectToHost(host, VeyonCore::config().veyonServerPort());
	if (socket.waitForConnected(3000))
	{
		return QVariantMap{{k2s(Key::State), QByteArrayLiteral("online")}};
	}

	if (VeyonCore::platform().networkFunctions().ping(host) == Veyon::Platform::NetworkFunctions::PingResult::ReplyReceived)
	{
		return QByteArrayLiteral("up");
	}

	return QVariantMap{{k2s(Key::State), QByteArrayLiteral("down")}};
}



WebApiController::Response WebApiController::getAuthenticationMethods(const Request& request, const QString& host)
{
	m_apiTotalRequestsCounter++;

	Q_UNUSED(request)

	const auto proxy = new WebApiAuthenticationProxy(m_configuration);
	proxy->populateCredentials(proxy->dummyAuthenticationMethod(), {});

	// in the worker thread like all connections: the threads serving the requests have no event loop
	// that would delete the objects of the connection
	const auto connection = createConnection(host, proxy);

	if (proxy->waitForAuthenticationMethods(
			m_configuration.connectionAuthenticationTimeout() * MillisecondsPerSecond) == false)
	{
		if (proxy->protocolErrorOccurred())
		{
			return Error::ProtocolMismatch;
		}
		if (const auto error = proxy->transportFailure(); error != TlsError::None)
		{
			vWarning() << "connection failed:" << tlsErrorMessage(error) << tlsErrorCode(error);
			return Error::AuthenticationFailed;
		}

		vWarning() << "waiting for authentication methods timed out";
		return Error::ConnectionTimedOut;
	}

	const auto authMethodUuids = proxy->authenticationMethods();

	QVariantList methods; // clazy:exclude=inefficient-qlist
	methods.reserve(authMethodUuids.size());

	for (const auto& authMethodUuid : authMethodUuids)
	{
		methods.append(authMethodUuid.toString(QUuid::WithoutBraces));
	}

	return QVariantMap{{k2s(Key::Methods), methods}};
}



WebApiController::WebApiConnectionPointer WebApiController::createConnection(const QString& host, AuthenticationProxy* proxy)
{
	// create connection (including timer resources) in the worker thread
	return runInWorkerThread<WebApiConnectionPointer>([this, host, proxy]() {
		auto connection = new WebApiConnection{host.isEmpty() ? QStringLiteral("localhost") : host};
		connection->controlInterface()->start({}, ComputerController::UpdateMode::Basic, proxy);
		// API clients receive the framebuffer as one image, which must not be an update half decoded
		if (const auto vncConnection = connection->controlInterface()->vncConnection())
		{
			vncConnection->setPresentCompleteUpdates(true);
		}

		// make shared pointer destroy the connection in the worker thread again
		return WebApiConnectionPointer{connection,
									   [this](WebApiConnection* c) { runInWorkerThreadNonBlocking([c] { delete c; }); }};
	});
}



WebApiController::Response WebApiController::performAuthentication(const Request& request, const QString& host)
{
	m_apiTotalRequestsCounter++;

	QReadLocker connectionsReadLocker{&m_connectionsLock};

	if (m_connections.size() >= m_configuration.connectionLimit())
	{
		return Error::ConnectionLimitReached;
	}

	const auto methodUuid = QUuid(request.data[k2s(Key::Method)].toString());
	if (methodUuid.isNull())
	{
		return Error::InvalidData;
	}

	auto uuid = QUuid::createUuid();
	while (m_connections.contains(uuid))
	{
		uuid = QUuid::createUuid();
	}

	connectionsReadLocker.unlock();

	auto proxy = new WebApiAuthenticationProxy(m_configuration);

	auto connection = createConnection(host, proxy);

	const auto authTimeout = m_configuration.connectionAuthenticationTimeout() * MillisecondsPerSecond;
	if (proxy->waitForAuthenticationMethods(authTimeout) == false)
	{
		if (proxy->protocolErrorOccurred())
		{
			return Error::ProtocolMismatch;
		}
		// e.g. a computer without encrypted connections: no need to wait for the timeout
		if (const auto error = proxy->transportFailure(); error != TlsError::None)
		{
			vWarning() << "connection failed:" << tlsErrorMessage(error) << tlsErrorCode(error);
			return Error::AuthenticationFailed;
		}
		vWarning() << "waiting for authentication methods timed out";
		return Error::ConnectionTimedOut;
	}

	if (proxy->authenticationMethods().contains(methodUuid) == false)
	{
		return Error::AuthenticationMethodNotAvailable;
	}

	if (proxy->populateCredentials(methodUuid, request.data[k2s(Key::Credentials)].toMap()) == false)
	{
		return Error::InvalidCredentials;
	}

	QEventLoop eventLoop;
	QTimer authenticationTimeoutTimer;

	static constexpr auto ResultAuthSucceeded = 0;
	static constexpr auto ResultAuthFailed = 1;
	static constexpr auto ResultAuthTimedOut = 2;

	connect(&authenticationTimeoutTimer, &QTimer::timeout, &eventLoop,
			[&eventLoop]() { eventLoop.exit(ResultAuthTimedOut); });
	const auto checkState = [&connection, &eventLoop]() {
		switch (connection->controlInterface()->state())
		{
		case ComputerController::State::AuthenticationFailed:
			eventLoop.exit(ResultAuthFailed);
			break;
		case ComputerController::State::TransportSecurityFailed:
			// e.g. a computer without encrypted connections: the retries of the connection don't change
			// that, unlike a failed handshake (e.g. a network problem)
			// (a successful retry clears the error before the state changes)
			if (connection->controlInterface()->transportError() != TlsError::HandshakeFailed &&
				connection->controlInterface()->transportError() != TlsError::None)
			{
				eventLoop.exit(ResultAuthFailed);
			}
			break;
		case ComputerController::State::Connected:
			eventLoop.exit(ResultAuthSucceeded);
		default:
			break;
		}
	};
	// a lasting error after handshake-failed only changes the transport state
	connect(connection->controlInterface().data(), &ComputerController::stateChanged, &eventLoop,
			checkState); // clazy:exclude=lambda-in-connect
	connect(connection->controlInterface().data(), &ComputerController::transportStateChanged, &eventLoop,
			checkState); // clazy:exclude=lambda-in-connect

	authenticationTimeoutTimer.start(authTimeout);
	// also a state reached before the signals were connected
	QTimer::singleShot(0, &eventLoop, checkState);

	const auto result = eventLoop.exec() == ResultAuthSucceeded;

	if (result)
	{
		connection->lock();

		// checked again together with the insertion: other authentications may have finished meanwhile
		m_connectionsLock.lockForWrite();
		if (m_connections.size() >= m_configuration.connectionLimit())
		{
			m_connectionsLock.unlock();
			connection->unlock();
			return Error::ConnectionLimitReached;
		}
		m_connections[uuid] = connection;
		m_connectionsLock.unlock();

		connect(connection->controlInterface().get(), &ComputerController::framebufferUpdated,
				this, &WebApiController::incrementVncFramebufferUpdatesCounter);

		const auto idleTimer = connection->idleTimer();
		const auto lifetimeTimer = connection->lifetimeTimer();

		connect(idleTimer, &QTimer::timeout, this, [this, uuid]() {
			vInfo() << "idle time exceeded for connection" << uuid;
			removeConnection(uuid);
		});
		connect(lifetimeTimer, &QTimer::timeout, this, [this, uuid]() {
			vInfo() << "lifetime exceeded for connection" << uuid;
			removeConnection(uuid);
		});

		// a QTimer interval is an int
		const auto connectionIdleTimeout = qBound(0, m_configuration.connectionIdleTimeout(), MaximumConnectionIdleTimeoutSeconds) * MillisecondsPerSecond;
		const auto connectionLifetime = qBound(0, m_configuration.connectionLifetime(), MaximumConnectionLifetimeHours) * MillisecondsPerHour;

		connection->unlock();

		runInWorkerThread([=] {
			idleTimer->start(connectionIdleTimeout);
			lifetimeTimer->start(connectionLifetime);
		});

		return QVariantMap{
			{QString::fromUtf8(connectionUidHeaderFieldName().toLower()), uuid.toString(QUuid::WithoutBraces)},
			{k2s(Key::ValidUntil), QDateTime::currentSecsSinceEpoch() + connectionLifetime / MillisecondsPerSecond}};
	}

	return Error::AuthenticationFailed;
}



WebApiController::Response WebApiController::closeConnection(const Request& request, const QString& host)
{
	m_apiTotalRequestsCounter++;

	Q_UNUSED(host)

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	removeConnection(QUuid{lookupHeaderField(request, connectionUidHeaderFieldName())});

	return {};
}



WebApiController::Response WebApiController::getFramebuffer(const Request& request)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	const auto connection = lookupConnection(request);

	if (!connection)
	{
		return Error::InvalidConnection;
	}

	if (connection->controlInterface()->hasValidFramebuffer() == false)
	{
		return Error::FramebufferNotAvailable;
	}

	m_framebufferRequestsCounter++;

	const auto width = request.data[k2s(Key::Width)].toInt();
	const auto height = request.data[k2s(Key::Height)].toInt();
	const auto size = connection->scaledFramebufferSize(width, height);
	if (WebApiConnection::isFramebufferSizeAllowed(size, connection->controlInterface()->framebuffer().size()) == false)
	{
		return Error::InvalidData;
	}

	const auto compression = request.data[k2s(Key::Compression)].toString().toInt();
	const auto quality = request.data[k2s(Key::Quality)].toString().toInt();

	auto format = request.data[k2s(Key::Format)].toString().toUtf8();
	if (format.isEmpty())
	{
		format = QByteArrayLiteral("png");
	}

	if (QImageWriter::supportedImageFormats().contains(format) == false)
	{
		return Error::UnsupportedImageFormat;
	}

	const auto imageData = connection->encodedFramebufferData(size, format, compression, quality);

	if (imageData.isNull())
	{
		return {Error::FramebufferEncodingError, connection->framebufferEncodingError()};
	}

	return imageData;
}



WebApiController::Response WebApiController::listFeatures(const Request& request)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	const auto& features = VeyonCore::featureManager().features(); // clazy:exclude=inefficient-qlist
	const auto connection = lookupConnection(request);

	if (!connection)
	{
		return Error::InvalidConnection;
	}

	const auto activeFeatures = connection->controlInterface()->activeFeatures();

	QVariantList featureList; // clazy:exclude=inefficient-qlist
	featureList.reserve(features.size());

	for (const auto& feature : features)
	{
		QVariantMap featureObject{{k2s(Key::Name), feature.name()},
								  {k2s(Key::Uid), feature.uid().toString(QUuid::WithoutBraces)},
								  {k2s(Key::ParentUid), feature.parentUid().toString(QUuid::WithoutBraces)},
								  {k2s(Key::Active), activeFeatures.contains(feature.uid())}};
		featureList.append(featureObject);
	}

	return featureList;
}



WebApiController::Response WebApiController::setFeatureStatus(const Request& request, const QString& feature)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError ||
		(checkResponse = checkFeature(feature)).error != Error::NoError)
	{
		return checkResponse;
	}

	// features whose master side reads or writes local files (distributing and collecting files,
	// screenshots) would do so with the privileges of the WebAPI process (root/SYSTEM in
	// veyon-service) for any client (security review S3)
	static const QStringList featuresWithLocalFileAccess{
		QStringLiteral("DistributeFiles"),
		QStringLiteral("FileCollect"),
		QStringLiteral("Screenshot"),
	};
	if (featuresWithLocalFileAccess.contains(VeyonCore::featureManager().feature(Feature::Uid{feature}).name()))
	{
		return {Error::FeatureNotApplied, QStringLiteral("feature not available through the WebAPI")};
	}

	if (request.data.contains(k2s(Key::Active)) == false)
	{
		return Error::InvalidData;
	}

	// The worker thread locks connections itself (checkConnection() of other requests, messages and state
	// changes of the computer), so the connection must not stay locked while waiting for that thread.
	// The connection itself is kept until the end: its last reference deletes it in the worker thread,
	// while a reference to its controller alone would delete the controller in this thread.
	const WebApiConnectionPointer connection = lookupConnection(request).operator->();

	if (!connection)
	{
		return Error::InvalidConnection;
	}

	const auto operation = request.data[k2s(Key::Active)].toBool() ? FeatureProviderInterface::Operation::Start : FeatureProviderInterface::Operation::Stop;
	const auto arguments = request.data[k2s(Key::Arguments)].toMap();

	const auto featureUid = Feature::Uid{feature};
	const auto applied = runInWorkerThread<bool>([&] {
		return VeyonCore::featureManager().controlFeature(featureUid, operation, arguments, {connection->controlInterface()});
	});

	if (applied == false)
	{
		// a UserLogin refused by the credential rule (05-tls.md §7); a message dropped right before
		// sending can't be reported here (asynchronous)
		const LockingConnectionPointer lockedConnection{connection};
		return {Error::FeatureNotApplied, lockedConnection->controlInterface()->credentialRefusalReason()};
	}

	return {};
}



WebApiController::Response WebApiController::getFeatureStatus(const Request& request, const QString& feature)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	const auto connection = lookupConnection(request);

	if (!connection)
	{
		return Error::InvalidConnection;
	}
	const auto controlInterface = connection->controlInterface();

	const auto result = controlInterface->activeFeatures().contains(Feature::Uid{feature});

	return QVariantMap{{k2s(Key::Active), result}};
}



WebApiController::Response WebApiController::getUserInformation(const Request& request)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	const auto connection = lookupConnection(request);

	if (!connection)
	{
		return Error::InvalidConnection;
	}
	const auto controlInterface = connection->controlInterface();

	const auto& userLoginName = controlInterface->userLoginName();
	auto userFullName = controlInterface->userFullName();
	if (userLoginName.isEmpty())
	{
		userFullName.clear();
	}

	return QVariantMap{
		{{k2s(Key::Login), userLoginName},
		 {k2s(Key::FullName), userFullName}}};
}



WebApiController::Response WebApiController::getSessionInformation(const Request& request)
{
	m_apiTotalRequestsCounter++;

	Response checkResponse{};
	if ((checkResponse = checkConnection(request)).error != Error::NoError)
	{
		return checkResponse;
	}

	const auto connection = lookupConnection(request);

	if (!connection)
	{
		return Error::InvalidConnection;
	}

	const auto controlInterface = connection->controlInterface();

	return QVariantMap{
		{
			{k2s(Key::SessionId), controlInterface->sessionInfo().id},
			{k2s(Key::SessionUptime), controlInterface->sessionInfo().uptime},
			{k2s(Key::SessionClientAddress), controlInterface->sessionInfo().clientAddress},
			{k2s(Key::SessionClientName), controlInterface->sessionInfo().clientName},
			{k2s(Key::SessionHostName), controlInterface->sessionInfo().hostName},
		}};
}



QString WebApiController::getStatistics()
{
	QReadLocker connectionsLocker{&m_connectionsLock};

	return QStringLiteral("Total API requests: %1 (%2/s in the past %3 s)\n<br/>").arg(int(m_apiTotalRequestsCounter)).arg(int(m_apiTotalRequestsPerSecond)).arg(int(StatisticsUpdateIntervalSeconds)) +
		QStringLiteral("Framebuffer requests: %1 (%2/s in the past %3 s)\n<br/>").arg(int(m_framebufferRequestsCounter)).arg(int(m_framebufferRequestsPerSecond)).arg(int(StatisticsUpdateIntervalSeconds)) +
		QStringLiteral("VNC framebuffer updates: %1 (%2/s in the past %3 s)\n<br/>").arg(int(m_vncFramebufferUpdatesCounter)).arg(int(m_vncFramebufferUpdatesPerSecond)).arg(int(StatisticsUpdateIntervalSeconds)) +
		QStringLiteral("Number of client connections: %1<br/>\n").arg(m_connections.count());
}



QString WebApiController::getConnectionDetails()
{
	QReadLocker connectionsLocker{&m_connectionsLock};

	QStringList columns{QStringLiteral("Connection UUID"),
						QStringLiteral("State"),
						QStringLiteral("Host"),
						QStringLiteral("User"),
						QStringLiteral("Server version")};
	QList<QStringList> rows;
	rows.reserve(m_connections.count());
	for (auto it = m_connections.constBegin(), end = m_connections.constEnd(); it != end; ++it)
	{
		const auto connection = it.value();

		rows.append({
			it.key().toString(QUuid::WithoutBraces),
			EnumHelper::toString(connection->controlInterface()->state()),
			connection->controlInterface()->computer().hostName(),
			connection->controlInterface()->userLoginName(),
			EnumHelper::toString(connection->controlInterface()->serverVersion()),
		});
	}

	const auto rowToString = [](const QStringList& row, const QString& tag) {
		return std::accumulate(row.constBegin(), row.constEnd(), QString{}, [&tag](const QString& acc, const QString& cell) -> QString {
			return acc + QStringLiteral("<%1>%2</%1>").arg(tag, cell);
		});
	};

	const auto tableHeader = QStringLiteral("<tr>%1</tr>\n").arg(rowToString(columns, QStringLiteral("th")));
	const auto tableBody = std::accumulate(rows.constBegin(), rows.constEnd(), QString{},
										   [&](const QString& acc, const QStringList& row) -> QString {
		return acc + QStringLiteral("<tr>%1</tr>\n").arg(rowToString(row, QStringLiteral("td")));
	});

	return QStringLiteral("<table border=\"1\">\n%1%2</table>\n").arg(tableHeader, tableBody);
}



WebApiController::Response WebApiController::sleep(const Request& request, const int& seconds) // clazy:exclude=function-args-by-value
{
	Q_UNUSED(request)

	m_apiTotalRequestsCounter++;
	QThread::sleep(seconds);

	return {""};
}


QString WebApiController::errorString(WebApiController::Error error)
{
	switch (error)
	{
	case Error::NoError: return {};
	case Error::InvalidData: return QStringLiteral("Invalid data");
	case Error::InvalidConnection: return QStringLiteral("Invalid connection");
	case Error::InvalidFeature: return QStringLiteral("Invalid feature");
	case Error::AuthenticationMethodNotAvailable: return QStringLiteral("Authentication method not offered by server");
	case Error::InvalidCredentials: return QStringLiteral("Invalid or incomplete credentials");
	case Error::AuthenticationFailed: return QStringLiteral("Authentication failed");
	case Error::ConnectionLimitReached: return QStringLiteral("Limit for maximum number of connections reached");
	case Error::ConnectionTimedOut: return QStringLiteral("Connection timed out");
	case Error::UnsupportedImageFormat: return QStringLiteral("Unsupported image format");
	case Error::FramebufferNotAvailable: return QStringLiteral("Framebuffer not yet available");
	case Error::FramebufferEncodingError: return QStringLiteral("Framebuffer encoding error");
	case Error::ProtocolMismatch: return QStringLiteral("Protocol mismatch error");
	case Error::FeatureNotApplied: return QStringLiteral("Feature could not be applied");
	}

	return {};
}



void WebApiController::runInWorkerThread(const std::function<void()>& functor) const
{
	QMetaObject::invokeMethod(m_workerObject, functor, Qt::BlockingQueuedConnection);
}



void WebApiController::runInWorkerThreadNonBlocking(const std::function<void()>& functor) const
{
	QMetaObject::invokeMethod(m_workerObject, functor, Qt::QueuedConnection);
}



template<class T>
T WebApiController::runInWorkerThread(const std::function<T()>& functor) const
{
	T retval{};
	QMetaObject::invokeMethod(m_workerObject, functor, Qt::BlockingQueuedConnection, &retval);
	return retval;
}



void WebApiController::removeConnection(QUuid connectionUuid)
{
	QWriteLocker connectionsWriteLocker{&m_connectionsLock};

	// deleter functor automatically performs actual deletion in worker thread
	m_connections.remove(connectionUuid);
}



void WebApiController::incrementVncFramebufferUpdatesCounter()
{
	++m_vncFramebufferUpdatesCounter;
}



void WebApiController::updateStatistics()
{
	m_apiTotalRequestsPerSecond = (m_apiTotalRequestsCounter - m_apiTotalRequestsLast) / StatisticsUpdateIntervalSeconds;
	m_framebufferRequestsPerSecond = (m_framebufferRequestsCounter - m_framebufferRequestsLast) / StatisticsUpdateIntervalSeconds;
	m_vncFramebufferUpdatesPerSecond = (m_vncFramebufferUpdatesCounter - m_vncFramebufferUpdatesLast) / StatisticsUpdateIntervalSeconds;

	m_apiTotalRequestsLast = m_apiTotalRequestsCounter;
	m_framebufferRequestsLast = m_framebufferRequestsCounter;
	m_vncFramebufferUpdatesLast = m_vncFramebufferUpdatesCounter;
}



QByteArray WebApiController::lookupHeaderField(const Request& request, const QByteArray& fieldName)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	for (const auto& h : request.headers)
	{
		if (h.first.compare(fieldName, Qt::CaseInsensitive) == 0)
		{
			return h.second;
		}
	}
#else
	const auto fieldNameString = QString::fromUtf8(fieldName);
	if (request.headers.contains(fieldNameString))
	{
		return request.headers[fieldNameString].toByteArray();
	}

	for (auto it = request.headers.constBegin(), end = request.headers.constEnd(); it != end; ++it)
	{
		if (it.key().compare(fieldNameString, Qt::CaseInsensitive) == 0)
		{
			return it.value().toByteArray();
		}
	}
#endif

	return {};
}



WebApiController::LockingConnectionPointer WebApiController::lookupConnection(const Request& request)
{
	QReadLocker connectionsReadLocker{&m_connectionsLock};

	return m_connections.value(QUuid{lookupHeaderField(request, connectionUidHeaderFieldName())});
}



WebApiController::Response WebApiController::checkConnection(const Request& request)
{
	const QUuid connectionUuid{lookupHeaderField(request, connectionUidHeaderFieldName())};

	return runInWorkerThread<WebApiController::Response>([=, this]() -> WebApiController::Response {
		m_connectionsLock.lockForRead();
		if (connectionUuid.isNull() || m_connections.contains(connectionUuid) == false)
		{
			m_connectionsLock.unlock();
			return Error::InvalidConnection;
		}

		const auto connection = std::as_const(m_connections)[connectionUuid];
		m_connectionsLock.unlock();

		connection->lock();

		const auto idleTimer = connection->idleTimer();
		idleTimer->stop();
		idleTimer->start();

		connection->unlock();

		return {};
	});
}



WebApiController::Response WebApiController::checkFeature(const QString& featureUid)
{
	if (VeyonCore::featureManager().feature(Feature::Uid{featureUid}).isValid() == false)
	{
		return Error::InvalidFeature;
	}

	return {};
}
