// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>
#include <QPointer>
#include <QSemaphore>
#include <QSet>
#include <QThread>

#include "DirectoryBrokerLimits.h"
#include "DirectoryObject.h"
#include "IpcServer.h"
#include "ServiceIpcCommandHandler.h"
#include "VeyonCore.h"

#include <functional>
#include <map>
#include <memory>

class DirectoryBrokerService;
class ObjectDirectory;
class UserGroupsBackendInterface;

// Service side of the local IPC with the session servers (docs/specs/02-ipc.md §1–§6): one
// endpoint per started server, created before the server starts, served in a dedicated thread.
// The directory broker commands (04-directory-broker.md) are passed on to DirectoryBrokerService,
// which answers them asynchronously from its directory worker thread.
// All public functions are thread-safe.
class VEYON_CORE_EXPORT ServiceDataManager : public QThread
{
	Q_OBJECT
public:
	struct ServerEndpoint
	{
		QString name;
		// "VEYONIPC1 <name> <hex64>\n", to be written to the server's stdin only
		Veyon::Crypto::SecureBuffer credentialsLine;
	};

	// see DirectoryBrokerService; called in the directory worker thread
	using DirectoryFactory = std::function<ObjectDirectory*()>;
	using UserGroupsBackendFactory = std::function<UserGroupsBackendInterface*()>;

	// the directory broker uses the configured directory and user groups backend
	explicit ServiceDataManager(QObject* parent = nullptr);
	ServiceDataManager(const DirectoryFactory& directoryFactory, const UserGroupsBackendFactory& userGroupsBackendFactory,
					   QObject* parent = nullptr);
	~ServiceDataManager() override;

	// see ServiceIpcCommandHandler::Client; hasLoggedOnUser is called in the IPC thread and must
	// return true if unsure; tlsHostKeyRefusal: why the server must not get the TLS host key, empty
	// if it may
	[[nodiscard]] std::optional<ServerEndpoint> createServerEndpoint(int sessionId, const QString& platformSessionId,
																	 const IpcServer::PeerPolicy& peerPolicy,
																	 const std::function<bool()>& hasLoggedOnUser,
																	 const QString& tlsHostKeyRefusal);
	void setServerProcessId(const QString& endpointName, IpcServer::ProcessId processId);
	void removeServerEndpoint(const QString& endpointName);

	bool hasServerEndpointFailed(const QString& endpointName) const;

	// sends the Shutdown notification (§6d) to the server of the endpoint, once it has connected if it
	// is still starting up
	void requestServerShutdown(const QString& endpointName);

	// sends the notification (§6d) to every connected server of the running instance; servers that
	// are still starting up get the current state with their own requests. Any thread.
	static void notifyServers(QLatin1String event);

	// see ServiceIpcCommandHandler::setAuthenticator(); the authenticator is called in the IPC thread
	void setAuthenticator(const ServiceIpcCommandHandler::Authenticator& authenticator,
						  const std::shared_ptr<AuthenticationLimiter>& limiter);

	// Directory.QueryObjects through the DirectoryBrokerService of the running service (04 §5: the
	// PKI name binding of the enrollment server, 06-pki.md §7, uses the service's broker, never a
	// second directory instance), as own requests of the broker client PkiEnrollmentBrokerClient
	// with its own rate and outstanding limits; all pages are fetched. Blocks the calling thread
	// (any thread but the IPC thread) for at most timeoutMs; std::nullopt on broker errors,
	// malformed replies, timeouts or if no ServiceDataManager is running.
	static constexpr auto PkiEnrollmentBrokerClient = DirectoryBrokerLimits::PkiEnrollmentClient;
	[[nodiscard]] static std::optional<DirectoryObjectList> queryDirectoryObjects(DirectoryObject::Type type,
																				  DirectoryObject::Attribute attribute,
																				  const QString& value, int timeoutMs);

Q_SIGNALS:
	// the endpoint was closed after too many failed connection attempts: the server is
	// considered failed and has to be restarted
	void serverEndpointFailed(const QString& endpointName);

protected:
	void run() override;

private:
	struct Endpoint
	{
		IpcServer* server = nullptr;
		ServiceIpcCommandHandler::Client client{};
		// requestServerShutdown() before the server connected
		bool shutdownRequested = false;
	};

	template<typename Function>
	void runInIpcThread(Function&& function);

	void handleRequest(const QString& endpointName, IpcConnection* connection, const QByteArray& message);
	static void sendShutdownRequest(const QString& endpointName, IpcConnection* connection);
	void handleDirectoryBrokerRequest(const QString& endpointName, IpcConnection* connection,
									  const IpcMessage::Request& request);

	// relays answers of plugins (any thread) into the IPC thread; disabled when the thread finishes
	struct PluginResponseRelay
	{
		QMutex mutex;
		QObject* context = nullptr;
	};

	struct PluginRequestHandler
	{
		QPointer<QObject> object;
		ServiceIpcHandlerInterface* handler = nullptr;
	};

	void initPluginRequestHandlers();
	bool dispatchPluginRequest(Plugin::Uid pluginUid, const ServiceIpcHandlerInterface::Client& client,
							   const QString& command, const QJsonObject& arguments,
							   const ServiceIpcHandlerInterface::ResponseHandler& responseHandler);

	static std::optional<Veyon::Crypto::SecureBuffer> externalVncServerPassword();
	static std::optional<ServiceIpcCommandHandler::TlsHostKey> tlsHostKey();

	const DirectoryFactory m_directoryFactory;
	const UserGroupsBackendFactory m_userGroupsBackendFactory;

	QObject* m_context = nullptr;
	QSemaphore m_contextReady;

	// accessed in the IPC thread only
	ServiceIpcCommandHandler m_commandHandler;
	std::map<QString, Endpoint> m_endpoints;
	DirectoryBrokerService* m_directoryBrokerService = nullptr;

	// not modified after construction
	std::map<Plugin::Uid, PluginRequestHandler> m_pluginRequestHandlers;
	const std::shared_ptr<PluginResponseRelay> m_pluginResponseRelay = std::make_shared<PluginResponseRelay>();

	struct Query;
	class DirectoryQueryPager;

	// the instance whose IPC thread is running (queryDirectoryObjects())
	static QMutex s_runningInstanceMutex;
	static ServiceDataManager* s_runningInstance;
	static QList<std::shared_ptr<Query>> s_pendingQueries;

	mutable QMutex m_failedEndpointsMutex;
	QSet<QString> m_failedEndpoints;
};
