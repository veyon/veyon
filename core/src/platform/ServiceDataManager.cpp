// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPointer>

#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerService.h"
#include "IpcConnection.h"
#include "ObjectDirectoryManager.h"
#include "PluginManager.h"
#include "SecretStore.h"
#include "ServiceDataManager.h"
#include "TlsHostCredentials.h"
#include "UserGroupsBackendManager.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"


// called in the directory worker thread; the managers' plugin lists are not modified after start
static bool isCentralDirectoryBrokerConfigured()
{
	if (DirectoryBrokerClient::isLocalHost(VeyonCore::config().directoryBrokerHost()))
	{
		return false;
	}

	// 04-directory-broker.md §3a: requires a verified TLS connection and KeyFileBound
	// authentication to the central host, which are not available yet - fail closed
	vCritical() << "central directory broker mode (DirectoryBroker/Host) is not supported by this version - "
				   "directory and user groups are unavailable";
	return true;
}



static ObjectDirectory* createBrokerDirectory()
{
	if (isCentralDirectoryBrokerConfigured())
	{
		return nullptr;
	}

	return VeyonCore::objectDirectoryManager().createDirectory(VeyonCore::config().objectDirectoryPlugin(), nullptr);
}



static UserGroupsBackendInterface* brokerUserGroupsBackend()
{
	if (isCentralDirectoryBrokerConfigured())
	{
		return nullptr;
	}

	return VeyonCore::userGroupsBackendManager().configuredLocalBackend();
}


ServiceDataManager::ServiceDataManager(QObject* parent) :
	QThread(parent)
{
	vDebug();

	m_commandHandler.setExternalVncServerPasswordProvider(&ServiceDataManager::externalVncServerPassword);
	m_commandHandler.setTlsHostKeyProvider(&ServiceDataManager::tlsHostKey);

	initPluginRequestHandlers();
	if (m_pluginRequestHandlers.empty() == false)
	{
		m_commandHandler.setPluginRequestDispatcher([this](Plugin::Uid pluginUid, const ServiceIpcHandlerInterface::Client& client,
														   const QString& command, const QJsonObject& arguments,
														   const ServiceIpcHandlerInterface::ResponseHandler& responseHandler) {
			return dispatchPluginRequest(pluginUid, client, command, arguments, responseHandler);
		});
	}

	start();

	// endpoints can be created as soon as the constructor returns
	m_contextReady.acquire();
}



ServiceDataManager::~ServiceDataManager()
{
	vDebug();

	quit();
	wait();
}



std::optional<ServiceDataManager::ServerEndpoint> ServiceDataManager::createServerEndpoint(
	int sessionId, const QString& platformSessionId, const IpcServer::PeerPolicy& peerPolicy,
	const std::function<bool()>& hasLoggedOnUser, const QString& tlsHostKeyRefusal)
{
	std::optional<ServerEndpoint> serverEndpoint;

	runInIpcThread([&]() {
		const auto directory = IpcServer::serviceEndpointDirectory();
		if (directory.isEmpty() == false &&
			IpcServer::prepareDirectory(directory, IpcServer::DirectoryType::Shared) == false)
		{
			vCritical() << "refusing to start servers without a trusted endpoint directory";
			return;
		}

		auto server = new IpcServer(IpcProtocol::Role::SessionServer, quint32(sessionId), m_context);
		if (sessionId < 0 || server->listen(directory, peerPolicy) == false)
		{
			vCritical() << "failed to create IPC endpoint for session" << sessionId;
			delete server;
			return;
		}

		const auto endpointName = server->endpointName();

		connect(server, &IpcServer::failed, m_context, [this, endpointName]() {
			m_failedEndpointsMutex.lock();
			m_failedEndpoints.insert(endpointName);
			m_failedEndpointsMutex.unlock();

			Q_EMIT serverEndpointFailed(endpointName);
		});

		connect(server, &IpcServer::connectionEstablished, m_context, [this, endpointName](IpcConnection* connection) {
			connect(connection, &IpcConnection::messageReceived, m_context,
					[this, endpointName, connection](const QByteArray& message) {
				handleRequest(endpointName, connection, message);
			});
			connect(connection, &IpcConnection::closed, m_context, [endpointName]() {
				vDebug() << "server disconnected from" << endpointName;
			});

			// a shutdown requested while the server was still starting up
			const auto it = m_endpoints.find(endpointName);
			if (it != m_endpoints.end() && it->second.shutdownRequested)
			{
				sendShutdownRequest(endpointName, connection);
			}
		});

		auto& endpoint = m_endpoints[endpointName];
		endpoint.server = server;
		endpoint.client.sessionId = sessionId;
		endpoint.client.platformSessionId = platformSessionId;
		endpoint.client.hasLoggedOnUser = hasLoggedOnUser;
		endpoint.client.tlsHostKeyAllowed = tlsHostKeyRefusal.isEmpty();
		endpoint.client.tlsHostKeyRefusal = tlsHostKeyRefusal;

		serverEndpoint = ServerEndpoint{endpointName, server->credentialsLine()};
	});

	return serverEndpoint;
}



void ServiceDataManager::setServerProcessId(const QString& endpointName, IpcServer::ProcessId processId)
{
	runInIpcThread([&]() {
		const auto it = m_endpoints.find(endpointName);
		if (it != m_endpoints.end())
		{
			it->second.server->setExpectedProcessId(processId);
		}
	});
}



void ServiceDataManager::requestServerShutdown(const QString& endpointName)
{
	if (endpointName.isEmpty())
	{
		return;
	}

	runInIpcThread([&]() {
		const auto it = m_endpoints.find(endpointName);
		if (it == m_endpoints.end())
		{
			return;
		}

		const auto connection = it->second.server ? it->second.server->connection() : nullptr;
		if (connection && connection->isClosed())
		{
			// the server has already disconnected, e.g. exited after an earlier request
			return;
		}

		if (connection && connection->isEstablished())
		{
			sendShutdownRequest(endpointName, connection);
		}
		else
		{
			// the server is still starting up: send the request once it has connected
			it->second.shutdownRequested = true;
		}
	});
}



void ServiceDataManager::sendShutdownRequest(const QString& endpointName, IpcConnection* connection)
{
	if (connection->sendMessage(IpcMessage::encodeNotification(IpcProtocol::Event::Shutdown)) == false)
	{
		vWarning() << "failed to send shutdown request to server of endpoint" << endpointName;
	}
}



void ServiceDataManager::removeServerEndpoint(const QString& endpointName)
{
	if (endpointName.isEmpty())
	{
		return;
	}

	runInIpcThread([&]() {
		const auto it = m_endpoints.find(endpointName);
		if (it != m_endpoints.end())
		{
			delete it->second.server;
			m_endpoints.erase(it);
		}

		if (m_directoryBrokerService)
		{
			m_directoryBrokerService->removeClient(endpointName);
		}
	});

	QMutexLocker locker(&m_failedEndpointsMutex);
	m_failedEndpoints.remove(endpointName);
}



bool ServiceDataManager::hasServerEndpointFailed(const QString& endpointName) const
{
	QMutexLocker locker(&m_failedEndpointsMutex);
	return m_failedEndpoints.contains(endpointName);
}



void ServiceDataManager::setAuthenticator(const ServiceIpcCommandHandler::Authenticator& authenticator,
										  const std::shared_ptr<AuthenticationLimiter>& limiter)
{
	runInIpcThread([&]() { m_commandHandler.setAuthenticator(authenticator, limiter); });
}



void ServiceDataManager::run()
{
	QObject context;
	m_context = &context;

	DirectoryBrokerService directoryBrokerService(&createBrokerDirectory, &brokerUserGroupsBackend);
	m_directoryBrokerService = &directoryBrokerService;

	m_contextReady.release();

	{
		QMutexLocker locker(&m_pluginResponseRelay->mutex);
		m_pluginResponseRelay->context = &context;
	}

	exec();

	{
		// answers of plugins arriving later are dropped
		QMutexLocker locker(&m_pluginResponseRelay->mutex);
		m_pluginResponseRelay->context = nullptr;
	}

	for (auto& endpoint : m_endpoints)
	{
		delete endpoint.second.server;
	}
	m_endpoints.clear();

	m_directoryBrokerService = nullptr;
	m_context = nullptr;
}



void ServiceDataManager::initPluginRequestHandlers()
{
	if (VeyonCore::instance() == nullptr)
	{
		return;
	}

	const auto pluginObjects = VeyonCore::pluginManager().pluginObjects();
	for (auto pluginObject : pluginObjects)
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto handler = qobject_cast<ServiceIpcHandlerInterface*>(pluginObject);
		if (pluginInterface && handler)
		{
			vDebug() << "plugin" << pluginInterface->name() << "handles service IPC requests";
			m_pluginRequestHandlers[pluginInterface->uid()] = {pluginObject, handler};
		}
	}
}



// called in the IPC thread
bool ServiceDataManager::dispatchPluginRequest(Plugin::Uid pluginUid, const ServiceIpcHandlerInterface::Client& client,
											   const QString& command, const QJsonObject& arguments,
											   const ServiceIpcHandlerInterface::ResponseHandler& responseHandler)
{
	const auto it = m_pluginRequestHandlers.find(pluginUid);
	if (it == m_pluginRequestHandlers.end() || it->second.object.isNull())
	{
		return false;
	}

	// the plugin may answer from any thread, the response handler has to run in the IPC thread
	const auto relay = m_pluginResponseRelay;
	const auto relayedResponseHandler = [relay, responseHandler](const IpcMessage::Response& response) {
		QMutexLocker locker(&relay->mutex);
		if (relay->context)
		{
			QMetaObject::invokeMethod(relay->context, [responseHandler, response]() { responseHandler(response); },
									  Qt::QueuedConnection);
		}
	};

	// plugin objects live in the main thread
	auto handler = it->second.handler;
	QMetaObject::invokeMethod(it->second.object, [handler, client, command, arguments, relayedResponseHandler]() {
		handler->handleServiceIpcRequest(client, command, arguments, relayedResponseHandler);
	}, Qt::QueuedConnection);

	return true;
}



template<typename Function>
void ServiceDataManager::runInIpcThread(Function&& function)
{
	if (QThread::currentThread() == this)
	{
		function();
	}
	else if (m_context)
	{
		QMetaObject::invokeMethod(m_context, std::forward<Function>(function), Qt::BlockingQueuedConnection);
	}
}



void ServiceDataManager::handleRequest(const QString& endpointName, IpcConnection* connection, const QByteArray& message)
{
	const auto it = m_endpoints.find(endpointName);
	if (it == m_endpoints.end())
	{
		connection->close();
		return;
	}

	const auto request = IpcMessage::decodeRequest(message);
	if (request.has_value() == false)
	{
		vWarning() << "closing connection at" << endpointName << "after malformed request";
		connection->close();
		return;
	}

	if (DirectoryBrokerMessage::isBrokerCommand(request->command))
	{
		handleDirectoryBrokerRequest(endpointName, connection, *request);
		return;
	}

	// Authenticate is answered later: the connection may be gone by then
	m_commandHandler.handleRequest(it->second.client, *request, m_context,
								   [connection = QPointer<IpcConnection>(connection)](const IpcMessage::Response& response) {
		if (connection && connection->sendMessage(IpcMessage::encodeResponse(response)) == false)
		{
			connection->close();
		}
	});
}



void ServiceDataManager::handleDirectoryBrokerRequest(const QString& endpointName, IpcConnection* connection,
													  const IpcMessage::Request& request)
{
	const QPointer<IpcConnection> replyConnection(connection);
	const auto ipcRequestId = request.id;

	// one broker client per session server endpoint (limits, cursors, round-robin queue)
	m_directoryBrokerService->handleRequest(endpointName, DirectoryBrokerMessage::fromIpcRequest(request),
											[replyConnection, ipcRequestId](const DirectoryBrokerMessage::Reply& reply) {
		if (replyConnection.isNull() || replyConnection->isClosed())
		{
			return;
		}

		auto message = IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(ipcRequestId, reply));
		if (message.size() > IpcProtocol::MaximumRecordPlaintextSize)
		{
			vCritical() << "directory broker reply too large for IPC";
			message = IpcMessage::encodeResponse(
				DirectoryBrokerMessage::toIpcResponse(ipcRequestId, DirectoryBrokerMessage::error(0, DirectoryBrokerProtocol::Error::TooLarge)));
		}

		if (replyConnection->sendMessage(message) == false)
		{
			replyConnection->close();
		}
	});
}



std::optional<Veyon::Crypto::SecureBuffer> ServiceDataManager::externalVncServerPassword()
{
	// plugin UID of ExternalVncServer (plugins/vncserver/external)
	static const QUuid externalVncServerPluginUid(QStringLiteral("67dfc1c1-8f37-4539-a298-16e74e34fd8b"));

	if (VeyonCore::config().vncServerPlugin() != externalVncServerPluginUid)
	{
		return {};
	}

	// fixed key of the ExternalVncServer/Password property (SecretReference, 03-secretstore-config.md
	// §4.2); the configuration value never selects the key
	auto password = SecretStore::read(QStringLiteral("vncserver-external/password"));
	if (password.has_value() == false || password->isEmpty())
	{
		return {};
	}

	return password;
}



std::optional<ServiceIpcCommandHandler::TlsHostKey> ServiceDataManager::tlsHostKey()
{
	// 02-ipc.md §6: refused with TLS disabled or without a valid host certificate
	if (TlsConfiguration::serverMode(VeyonCore::config()) == VeyonCore::TlsServerMode::Disabled)
	{
		return {};
	}

	auto credentials = TlsHostCredentials::load(VeyonCore::config());
	if (credentials.has_value() == false)
	{
		return {};
	}

	return ServiceIpcCommandHandler::TlsHostKey{std::move(credentials->privateKeyDer),
												credentials->certificateChainPem};
}
