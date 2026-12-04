// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTcpSocket>

#include "ServerAuthenticationManager.h"
#include "TlsSniffingServer.h"
#include "VncServerClient.h"
#include "VncServerProtocol.h"

#include <memory>
#include <vector>

// A Veyon 4.12 session server for tests on loopback: TlsSniffingServer with the given policy, the
// real ServerAuthenticationManager (server/src/ServerAuthenticationManager.cpp must be compiled into
// the test), no access control and an empty 16x16 framebuffer. Everything a master sends after the
// RFB session setup is recorded per connection.

// VeyonServerProtocol without access control
class TestServerProtocol : public VncServerProtocol
{
public:
	TestServerProtocol(QTcpSocket* socket, VncServerClient* client, ServerAuthenticationManager& authenticationManager) :
		VncServerProtocol(socket, client),
		m_authenticationManager(authenticationManager)
	{
	}

	QVector<RfbVeyonAuth::Type> supportedAuthTypes() const override
	{
		// as VeyonServerProtocol, including the loopback exemption for Logon
		return m_authenticationManager.supportedAuthTypes(socket());
	}

	void processAuthenticationMessage(VariantArrayMessage& message) override
	{
		m_authenticationManager.processAuthenticationMessage(client(), message);
	}

	void performAccessControl() override
	{
		client()->setAccessControlState(VncServerClient::AccessControlState::Successful);
	}

private:
	ServerAuthenticationManager& m_authenticationManager;
};



class TestVeyonServer : public QObject
{
	Q_OBJECT
public:
	static constexpr int PreAuthTimeout = 30000;

	static ConnectionLimiter::Config connectionLimits()
	{
		return ConnectionLimiter::Config{64, 64, 1, 0};
	}

	// ServerInit for a 16x16 framebuffer, 32 bpp, depth 24, true colour, name "test"
	static QByteArray serverInitMessage()
	{
		return QByteArray::fromHex("00100010"
								   "20180001"
								   "00ff00ff00ff"
								   "100800"
								   "000000"
								   "00000004") +
			QByteArrayLiteral("test");
	}

	explicit TestVeyonServer(const TlsServerPolicy& policy) :
		m_server(policy, connectionLimits(), PreAuthTimeout),
		m_authenticationManager(this)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				auto socket = m_server.nextPendingConnection();
				m_server.reportAuthenticationResult(socket, true);
				socket->setParent(this);

				auto connection = std::make_unique<Connection>();
				connection->socket = socket;
				connection->secureTransport = VeyonCore::isSecureTransport(socket);
				connection->protocol = std::make_unique<TestServerProtocol>(socket, &connection->client, m_authenticationManager);
				connection->protocol->setServerInitMessage(serverInitMessage());
				auto rawConnection = connection.get();
				connect(socket, &QTcpSocket::readyRead, this, [rawConnection]() {
					while (rawConnection->protocol->read())
					{
					}
					if (rawConnection->protocol->state() == VncServerProtocol::State::Running)
					{
						rawConnection->received += rawConnection->socket->readAll();
					}
				});
				rawConnection->protocol->start();
				m_connections.push_back(std::move(connection));
			}
		});
	}

	bool listen(const QHostAddress& address = QHostAddress(QHostAddress::LocalHost))
	{
		return m_server.listen(address);
	}

	quint16 port() const
	{
		return m_server.serverPort();
	}

	int connectionCount() const
	{
		return int(m_connections.size());
	}

	bool secureTransport(int index) const
	{
		return m_connections.at(size_t(index))->secureTransport;
	}

	const VncServerClient& client(int index) const
	{
		return m_connections.at(size_t(index))->client;
	}

	// what the master sent after the RFB session setup (client messages, feature messages)
	QByteArray received(int index) const
	{
		return m_connections.at(size_t(index))->received;
	}

	QByteArray receivedOnAllConnections() const
	{
		QByteArray data;
		for (const auto& connection : m_connections)
		{
			data += connection->received;
		}
		return data;
	}

	QTcpSocket* socket(int index) const
	{
		return m_connections.at(size_t(index))->socket;
	}

private:
	struct Connection
	{
		QTcpSocket* socket = nullptr;
		VncServerClient client;
		std::unique_ptr<TestServerProtocol> protocol;
		bool secureTransport = false;
		QByteArray received;
	};

	TlsSniffingServer m_server;
	ServerAuthenticationManager m_authenticationManager;
	std::vector<std::unique_ptr<Connection>> m_connections;
};
