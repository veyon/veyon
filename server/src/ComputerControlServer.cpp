// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>

#include "AccessControlProvider.h"
#include "BuiltinFeatures.h"
#include "Certificate.h"
#include "ComputerControlClient.h"
#include "ComputerControlServer.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "HostAddress.h"
#include "IpcClient.h"
#include "SystemTrayIcon.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "platform/Platform.h"


ComputerControlServer::ComputerControlServer(QObject* parent) :
	VeyonServerInterface(parent),
	m_allowedIPs(),
	m_failedAuthHosts(),
	m_featureWorkerManager(*this),
	m_serverAuthenticationManager(this),
	m_serverAccessControlManager(m_featureWorkerManager, VeyonCore::builtinFeatures().desktopAccessDialog(),
								 VeyonCore::builtinFeatures().accessControlProvider(), this),
	m_vncServer(),
	m_vncProxyServer(VeyonCore::config().localConnectOnly() || VeyonCore::builtinFeatures().accessControlProvider().isAccessToLocalComputerDenied() ?
						 QHostAddress::LocalHost :
						 QHostAddress::Any,
					 VeyonCore::config().veyonServerPort() + VeyonCore::sessionId(),
					 this,
					 this)
{
	updateTrayIconToolTip();

	// make app terminate once the VNC server thread has finished
	connect(&m_vncServer, &VncServer::finished, QCoreApplication::instance(), &QCoreApplication::quit);

	// veyon-service stops the server (02-ipc.md §6d): VNC server plugins return from runServer() when
	// the thread is interrupted or its event loop quits
	if (const auto serviceIpcClient = VeyonCore::serviceIpcClient())
	{
		connect(serviceIpcClient, &IpcClient::notificationReceived, this, [this](const QString& event) {
			if (event == IpcProtocol::Event::Shutdown)
			{
				vInfo() << "shutdown requested by veyon-service";
				m_vncServer.requestInterruption();
				m_vncServer.quit();
			}
			else if (event == IpcProtocol::Event::TlsHostCredentialsChanged)
			{
				reloadTlsCredentials();
			}
		});
	}

	connect(&m_serverAuthenticationManager, &ServerAuthenticationManager::finished,
			this, &ComputerControlServer::showAuthenticationMessage);
	connect(&m_serverAuthenticationManager, &ServerAuthenticationManager::finished,
			this, &ComputerControlServer::reportAuthenticationResult);

	connect(&m_serverAccessControlManager, &ServerAccessControlManager::finished,
			this, &ComputerControlServer::showAccessControlMessage);

	connect(&m_vncProxyServer, &VncProxyServer::connectionSynchronized,
			this, &ComputerControlServer::sendAsyncFeatureMessages, Qt::DirectConnection);
	connect(&m_vncProxyServer, &VncProxyServer::connectionClosed, this, &ComputerControlServer::updateTrayIconToolTip);
}



ComputerControlServer::~ComputerControlServer()
{
	vDebug();

	m_vncProxyServer.stop();
}



bool ComputerControlServer::start()
{
	if (m_vncProxyServer.start(m_vncServer.endpoint(), m_vncServer.password(), tlsServerPolicy()) == false)
	{
		return false;
	}

	m_vncServer.prepare();
	m_vncServer.start();

	return true;
}



TlsServerPolicy ComputerControlServer::tlsServerPolicy()
{
	auto policy = TlsServerPolicy::fromConfiguration(VeyonCore::config());

	// the host key is shared by all session servers of this host and only kept in memory (02-ipc.md §6)
	if (policy.mode != VeyonCore::TlsServerMode::Disabled)
	{
		const auto serviceIpcClient = VeyonCore::serviceIpcClient();
		if (serviceIpcClient == nullptr)
		{
			policy.missingCredentialsReason = QStringLiteral("no service connection to get the host key from");
		}
		else
		{
			const auto response = serviceIpcClient->call(IpcProtocol::Command::GetTlsHostKey);
			if (response.error == IpcProtocol::Error::HostKeyWithheldError)
			{
				policy.missingCredentialsReason = QStringLiteral("host key withheld by veyon-service since other processes "
																 "may read the memory of this server - set "
																 "kernel.yama.ptrace_scope >= 1 or install veyon-server "
																 "with mode 0711");
			}
			else if (const auto credentials = TlsHostCredentials::fromServiceResponse(response); credentials.has_value())
			{
				policy.certificateChain = credentials->certificateChain();
				policy.privateKey = credentials->privateKey();
			}
		}

		// masters connect with TLS nevertheless, Required stays fail closed
		policy.useEphemeralHostKeyIfMissing();
	}

	return policy;
}



void ComputerControlServer::reloadTlsCredentials()
{
	const auto policy = m_vncProxyServer.tlsServerPolicy();
	const auto serviceIpcClient = VeyonCore::serviceIpcClient();
	if (policy == nullptr || policy->mode == VeyonCore::TlsServerMode::Disabled || serviceIpcClient == nullptr ||
		m_tlsCredentialsReloadPending)
	{
		return;
	}

	// switch to the installed CA-issued certificate whenever it's not the one in use: the first one
	// after an ephemeral key or the self-signed default certificate, but also a replacement after a
	// revocation or a change of the CA (02-ipc.md §6d, 06-pki.md §10); the certificate file is public
	const auto installed = TlsHostCredentials::status(VeyonCore::config(), QDateTime::currentDateTimeUtc(), false);
	if (installed.kind != TlsHostCredentials::CertificateKind::CaIssued)
	{
		vDebug() << "tls: the installed host certificate is not issued by a CA - keeping the current one";
		return;
	}

	if (policy->hasCredentials())
	{
		const auto current = Veyon::Crypto::Certificate::fromDer(policy->certificateChain.first().toDer());
		if (current.has_value() && current->spkiFingerprint() == installed.spkiFingerprint &&
			current->notBefore() == installed.notBefore && current->notAfter() == installed.notAfter)
		{
			return;
		}
	}

	// every replacement is picked up (a server may run longer than a certificate is valid);
	// veyon-service limits how often a server may ask (02-ipc.md §6)
	m_tlsCredentialsReloadPending = true;

	serviceIpcClient->callAsync(IpcProtocol::Command::GetTlsHostKey, {},
								[self = QPointer<ComputerControlServer>(this)](const IpcClient::Response& response) {
		if (self.isNull())
		{
			return;
		}

		self->m_tlsCredentialsReloadPending = false;

		const auto credentials = TlsHostCredentials::fromServiceResponse(response);
		if (credentials.has_value() == false)
		{
			vWarning() << "tls: could not get the new host certificate from veyon-service:" << response.error;
			return;
		}

		TlsServerPolicy newPolicy;
		newPolicy.certificateChain = credentials->certificateChain();
		newPolicy.privateKey = credentials->privateKey();
		if (isCaIssued(newPolicy) == false)
		{
			vDebug() << "tls: the host certificate of the service is not issued by a CA - keeping the current one";
			return;
		}

		const auto policy = self->m_vncProxyServer.tlsServerPolicy();
		if (policy && policy->hasCredentials() &&
			policy->certificateChain.first() == newPolicy.certificateChain.first())
		{
			return;
		}

		if (self->m_vncProxyServer.setTlsCredentials(newPolicy.certificateChain, newPolicy.privateKey))
		{
			vInfo() << "tls: using the host certificate"
					<< newPolicy.certificateChain.first().serialNumber().replace(':', QByteArray{})
					<< "issued by the CA for new connections";
		}
	});
}



bool ComputerControlServer::isCaIssued(const TlsServerPolicy& policy)
{
	return policy.hasCredentials() &&
		TlsHostCredentials::certificateKind(policy.certificateChain) == TlsHostCredentials::CertificateKind::CaIssued;
}



VncProxyConnection* ComputerControlServer::createVncProxyConnection(QTcpSocket* clientSocket,
																	const VncServerEndpoint& vncServerEndpoint,
																	const Password& vncServerPassword,
																	QObject* parent)
{
	auto client = new ComputerControlClient(this, clientSocket, vncServerEndpoint, vncServerPassword, parent);

	connect(client, &ComputerControlClient::serverConnectionClosed, this,
			[=, this]() { checkForIncompleteAuthentication(client->serverClient()); },
			Qt::DirectConnection);

	return client;
}



bool ComputerControlServer::handleFeatureMessage(ComputerControlClient* client)
{
	auto socket = client->proxyClientSocket();

	char messageType;
	if (socket->getChar(&messageType) == false)
	{
		vWarning() << "could not read feature message!";
		return false;
	}

	// receive message
	FeatureMessage featureMessage;
	if (featureMessage.isReadyForReceive(socket) == false)
	{
		socket->ungetChar(messageType);
		return false;
	}

	if (featureMessage.receive(socket) == false)
	{
		return false;
	}

	VeyonCore::featureManager().handleFeatureMessage(*this, MessageContext{socket, client}, featureMessage);

	return true;
}



bool ComputerControlServer::sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply)
{
	vDebug() << reply;

	if (context.ioDevice())
	{
		return reply.sendAsRfbMessage(context.ioDevice());
	}

	return false;
}



const VncServerClient* ComputerControlServer::vncServerClient(const MessageContext& context) const
{
	const auto client = qobject_cast<ComputerControlClient*>(context.connection());
	return client ? client->serverClient() : nullptr;
}



void ComputerControlServer::setMinimumFramebufferUpdateInterval(const MessageContext& context, int interval)
{
	auto client = qobject_cast<ComputerControlClient*>(context.connection());
	if (client)
	{
		client->setMinimumFramebufferUpdateInterval(interval);
	}
}



void ComputerControlServer::checkForIncompleteAuthentication(VncServerClient* client)
{
	// connection to client closed during authentication?
	if (client->protocolState() == VncServerProtocol::State::AuthenticationTypes ||
		client->protocolState() == VncServerProtocol::State::Authenticating)
	{
		// then mark as failed authentication and report it
		const auto authenticationStarted = client->protocolState() == VncServerProtocol::State::Authenticating;
		client->setAuthState(VncServerClient::AuthState::Failed);

		// no notification for a peer that left without choosing an authentication method and a user
		// name, e.g. a master that does not send its credentials over this connection and retries
		if (authenticationStarted)
		{
			showAuthenticationMessage(client);
		}
		reportAuthenticationResult(client);
	}
}



void ComputerControlServer::reportAuthenticationResult(VncServerClient* client)
{
	for (auto connection : m_vncProxyServer.clients())
	{
		const auto computerControlClient = qobject_cast<ComputerControlClient*>(connection);
		if (computerControlClient && computerControlClient->serverClient() == client)
		{
			m_vncProxyServer.reportAuthenticationResult(connection, client->authState() == VncServerClient::AuthState::Successful);
			return;
		}
	}
}



void ComputerControlServer::showAuthenticationMessage(VncServerClient* client)
{
	if (client->authState() == VncServerClient::AuthState::Failed)
	{
		vWarning() << "Authentication failed for" << client->hostAddress() << client->username();

		if (VeyonCore::config().failedAuthenticationNotificationsEnabled() &&
			VeyonCore::platform().sessionFunctions().currentSessionHasUser())
		{
			QMutexLocker l(&m_dataMutex);

			if (m_failedAuthHosts.contains(client->hostAddress()) == false)
			{
				if (m_failedAuthHosts.size() >= MaximumResolvedHostNames)
				{
					m_failedAuthHosts.removeFirst();
				}
				m_failedAuthHosts += client->hostAddress();
				l.unlock();

				showClientMessage(client, tr("Authentication error"),
								  tr("User \"%1\" at host \"%2\" attempted to access this computer "
									 "but could not authenticate successfully."));
			}
		}
	}
}



void ComputerControlServer::showAccessControlMessage(VncServerClient* client)
{
	if (client->accessControlState() == VncServerClient::AccessControlState::Successful &&
		client->protocolState() == VncServerProtocol::State::AccessControl)
	{
		vInfo() << "Access control successful for" << client->hostAddress() << client->username();

		if (VeyonCore::config().remoteConnectionNotificationsEnabled() &&
			VeyonCore::platform().sessionFunctions().currentSessionHasUser())
		{
			showClientMessage(client, tr("Remote access"),
							  tr("User \"%1\" at host \"%2\" is now accessing this computer."));
		}

		updateTrayIconToolTip();
	}
	else if (client->accessControlState() == VncServerClient::AccessControlState::Failed)
	{
		vWarning() << "Access control failed for" << client->hostAddress() << client->username();

		if (VeyonCore::config().failedAuthenticationNotificationsEnabled())
		{
			QMutexLocker l(&m_dataMutex);

			if (m_failedAccessControlHosts.contains(client->hostAddress()) == false)
			{
				if (m_failedAccessControlHosts.size() >= MaximumResolvedHostNames)
				{
					m_failedAccessControlHosts.removeFirst();
				}
				m_failedAccessControlHosts += client->hostAddress();
				l.unlock();

				showClientMessage(client, tr("Access control error"),
								  tr("User \"%1\" at host \"%2\" attempted to access this computer "
									 "but has been blocked due to access control settings."));
			}
		}
	}
}



void ComputerControlServer::showClientMessage(VncServerClient* client, const QString& title, const QString& message)
{
	const auto host = client->hostAddress();
	const auto showMessage = [this, title, message, username = client->username()](const QString& hostName) {
		VeyonCore::builtinFeatures().systemTrayIcon().showMessage(title, message.arg(username, hostName),
																  m_featureWorkerManager);
	};

	{
		QMutexLocker locker(&m_dataMutex);
		const auto resolvedHostName = m_resolvedHostNames.constFind(host);
		if (resolvedHostName != m_resolvedHostNames.constEnd())
		{
			const auto hostName = *resolvedHostName;
			locker.unlock();
			showMessage(hostName);
			return;
		}
	}

	// A reverse lookup can take long (more than half a minute on macOS as long as access to the local
	// network has not been granted, several seconds with an unreachable DNS server elsewhere), during
	// which no client would be served, and a failed authentication of a peer that is not authenticated
	// triggers it - so never resolve in the event loop. The user is told about a connection while it
	// starts, not when the lookup is through: without a name in time the message shows the address.
	const auto shown = std::make_shared<bool>(false);
	const auto showMessageOnce = [shown, showMessage](const QString& hostName) {
		if (*shown == false)
		{
			*shown = true;
			showMessage(hostName);
		}
	};

	auto watcher = resolveFQDNs({host});
	connect(watcher, &QFutureWatcher<QMap<QString, QString>>::finished, this, [watcher, host, showMessageOnce]() {
		showMessageOnce(watcher->result().value(host, host));
	});
	QTimer::singleShot(ClientMessageHostNameTimeout, this, [host, showMessageOnce]() { showMessageOnce(host); });
}



QFutureWatcher<QMap<QString, QString>>* ComputerControlServer::resolveFQDNs(const QStringList& hosts)
{
	auto watcher = new QFutureWatcher<QMap<QString, QString>>(this);

	watcher->setFuture(QtConcurrent::run([hosts]() {
		QMap<QString, QString> resolvedHostNames;
		for (const auto& host : hosts)
		{
			resolvedHostNames[host] = HostAddress(host).tryConvert(HostAddress::Type::FullyQualifiedDomainName);
		}
		return resolvedHostNames;
	}));

	connect(watcher, &QFutureWatcher<QMap<QString, QString>>::finished, this, [this, watcher, hosts]() {
		QMutexLocker locker(&m_dataMutex);
		for (const auto& host : hosts)
		{
			m_pendingHostResolutions.remove(host);
		}
		const auto resolvedHostNames = watcher->result();
		for (auto it = resolvedHostNames.constBegin(); it != resolvedHostNames.constEnd(); ++it)
		{
			while (m_resolvedHostNames.size() >= MaximumResolvedHostNames &&
				   m_resolvedHostNames.contains(it.key()) == false)
			{
				m_resolvedHostNames.erase(m_resolvedHostNames.begin());
			}
			m_resolvedHostNames[it.key()] = it.value();
		}
	});
	connect(watcher, &QFutureWatcher<QMap<QString, QString>>::finished, watcher, &QObject::deleteLater);

	return watcher;
}



void ComputerControlServer::sendAsyncFeatureMessages(VncProxyConnection* connection)
{
	VeyonCore::featureManager().sendAsyncFeatureMessages(*this, MessageContext{connection->proxyClientSocket()});
}



void ComputerControlServer::updateTrayIconToolTip()
{
	if (VeyonCore::platform().sessionFunctions().currentSessionHasUser() == false)
	{
		return;
	}

	auto toolTip = tr("Veyon Service %1 at %2:%3").arg(VeyonCore::versionString(), HostAddress::localFQDN()).arg(VeyonCore::config().veyonServerPort() + VeyonCore::sessionId());

	QMutexLocker locker(&m_dataMutex);

	QStringList clients;
	QStringList hostsToResolve;
	clients.reserve(m_vncProxyServer.clients().size());
	hostsToResolve.reserve(m_vncProxyServer.clients().size());

	for (const auto* client : m_vncProxyServer.clients())
	{
		const auto clientIpAddress = client->proxyClientSocket()->peerAddress().toString();
		if (m_resolvedHostNames.contains(clientIpAddress) == false)
		{
			if (m_pendingHostResolutions.contains(clientIpAddress) == false)
			{
				m_pendingHostResolutions.insert(clientIpAddress);
				hostsToResolve.append(clientIpAddress);
			}
			clients.append(clientIpAddress);
		}
		else
		{
			clients.append(m_resolvedHostNames[clientIpAddress]);
		}
	}

	if (hostsToResolve.isEmpty() == false)
	{
		auto watcher = resolveFQDNs(hostsToResolve);
		connect(watcher, &QFutureWatcher<QMap<QString, QString>>::finished,
				this, &ComputerControlServer::updateTrayIconToolTip);
	}

	if (clients.isEmpty() == false)
	{
		toolTip += QLatin1Char('\n') + tr("Active connections:") + QLatin1Char('\n') + clients.join(QLatin1Char('\n'));
	}

	VeyonCore::builtinFeatures().systemTrayIcon().setToolTip(toolTip, m_featureWorkerManager);
}
