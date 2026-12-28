// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMap>
#include <QMutex>
#include <QSet>
#include <QtConcurrent>

#include "FeatureWorkerManager.h"
#include "RfbVeyonAuth.h"
#include "ServerAccessControlManager.h"
#include "ServerAuthenticationManager.h"
#include "VeyonServerInterface.h"
#include "VncProxyConnectionFactory.h"
#include "VncProxyServer.h"
#include "VncServer.h"

class ComputerControlClient;

class ComputerControlServer : public VeyonServerInterface, VncProxyConnectionFactory
{
	Q_OBJECT
public:
	explicit ComputerControlServer(QObject* parent = nullptr);
	~ComputerControlServer() override;

	bool start();

	VncProxyConnection* createVncProxyConnection(QTcpSocket* clientSocket,
												 const VncServerEndpoint& vncServerEndpoint,
												 const Password& vncServerPassword,
												 QObject* parent) override;

	ServerAuthenticationManager& authenticationManager()
	{
		return m_serverAuthenticationManager;
	}

	ServerAccessControlManager& accessControlManager()
	{
		return m_serverAccessControlManager;
	}

	bool handleFeatureMessage(ComputerControlClient* client);

	bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override;

	const VncServerClient* vncServerClient(const MessageContext& context) const override;

	FeatureWorkerManager& featureWorkerManager() override
	{
		return m_featureWorkerManager;
	}

	int vncServerBasePort() const override
	{
		return m_vncServer.serverBasePort();
	}

	QString vncServerLocalSocketPath() const override
	{
		return m_vncServer.endpoint().localSocketPath;
	}

	void setMinimumFramebufferUpdateInterval(const MessageContext& context, int interval) override;

private:
	static TlsServerPolicy tlsServerPolicy();
	// IPC event TlsHostCredentialsChanged: a server whose masters can't verify it (temporary or
	// self-signed host key) uses the certificate issued by the CA for new connections
	void reloadTlsCredentials();
	static bool isCaIssued(const TlsServerPolicy& policy);

	void checkForIncompleteAuthentication(VncServerClient* client);
	void reportAuthenticationResult(VncServerClient* client);
	void showAuthenticationMessage(VncServerClient* client);
	void showAccessControlMessage(VncServerClient* client);
	void showClientMessage(VncServerClient* client, const QString& title, const QString& message);
	QFutureWatcher<QMap<QString, QString>>* resolveFQDNs(const QStringList& hosts);

	void sendAsyncFeatureMessages(VncProxyConnection* connection);
	void updateTrayIconToolTip();

	QMutex m_dataMutex;
	QStringList m_allowedIPs;

	QMap<QString, QString> m_resolvedHostNames;
	QSet<QString> m_pendingHostResolutions;
	static constexpr auto MaximumResolvedHostNames = 1024;
	// how long a notification waits for the name of the peer
	static constexpr auto ClientMessageHostNameTimeout = 1000;

	QStringList m_failedAuthHosts;
	QStringList m_failedAccessControlHosts;

	FeatureWorkerManager m_featureWorkerManager;

	ServerAuthenticationManager m_serverAuthenticationManager;
	ServerAccessControlManager m_serverAccessControlManager;

	VncServer m_vncServer;
	VncProxyServer m_vncProxyServer;

	// once per process: the service answers at most IpcProtocol::MaximumTlsHostKeyRequests
	bool m_tlsCredentialsReloadPending = false;
};
