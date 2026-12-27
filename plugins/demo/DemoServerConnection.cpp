// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QSslSocket>

#include "DemoConfiguration.h"
#include "DemoServer.h"
#include "DemoServerConnection.h"
#include "FeatureMessage.h"
#include "rfb/rfbproto.h"


DemoServerConnection::DemoServerConnection(DemoServer* demoServer,
										   const Password& demoAccessToken,
										   QSslSocket* socket) :
	QThread(demoServer),
	m_demoAccessToken(demoAccessToken.clone()),
	m_demoServer(demoServer),
	m_socket(socket),
	m_vncServerClient(),
	m_rfbClientToServerMessageSizes({
		std::pair<int, int>(rfbSetPixelFormat, sz_rfbSetPixelFormatMsg),
		std::pair<int, int>(rfbFramebufferUpdateRequest, sz_rfbFramebufferUpdateRequestMsg),
		std::pair<int, int>(rfbKeyEvent, sz_rfbKeyEventMsg),
		std::pair<int, int>(rfbPointerEvent, sz_rfbPointerEventMsg),
	}),
	m_serverInitMessage(demoServer->serverInitMessage()),
	m_epochId(demoServer->epochId()),
	m_framebufferUpdateInterval(m_demoServer->configuration().framebufferUpdateInterval())
{
	// not from run(): the thread must have finished before its object is deleted
	connect(this, &QThread::finished, this, &QObject::deleteLater);

	// owned by run() from now on
	socket->setParent(nullptr);
	socket->moveToThread(this);

	start();
}



void DemoServerConnection::run()
{
	vDebug() << m_socket->peerAddress().toString();

	// one retry timer per connection: restarting it never adds a second chain of retries
	QTimer protocolRetryTimer;
	protocolRetryTimer.setSingleShot(true);
	protocolRetryTimer.setInterval(ProtocolRetryTime);
	connect(&protocolRetryTimer, &QTimer::timeout, this, &DemoServerConnection::processClient, Qt::DirectConnection);
	m_protocolRetryTimer = &protocolRetryTimer;

	connect(m_socket, &QTcpSocket::readyRead, this, &DemoServerConnection::processClient, Qt::DirectConnection);
	connect(m_socket, &QTcpSocket::disconnected, this, &DemoServerConnection::quit);

	m_serverProtocol = new DemoServerProtocol(m_demoAccessToken, m_socket, &m_vncServerClient),

	m_serverProtocol->setServerInitMessage(m_serverInitMessage);
	m_serverProtocol->start();

	// the client may have gone away while the socket was handed over
	if (m_socket->state() == QAbstractSocket::ConnectedState)
	{
		exec();
	}

	m_protocolRetryTimer = nullptr;

	delete m_serverProtocol;
	delete m_socket;

	m_socket = nullptr;
}



void DemoServerConnection::processClient()
{
	if (m_serverProtocol->state() != VncServerProtocol::State::Running)
	{
		while (m_serverProtocol->read())
		{
		}

		reportAuthenticationResult();

		// try again later in case we could not proceed because of
		// external protocol dependencies or in case we're finished
		// and already have RFB messages in receive queue
		m_protocolRetryTimer->start();
	}
	else
	{
		while (receiveClientMessage())
		{
		}
	}
}



bool DemoServerConnection::receiveClientMessage()
{
	char messageType = 0;
	if (m_socket->peek(&messageType, sizeof(messageType)) != sizeof(messageType))
	{
		return false;
	}

	switch (messageType)
	{
	case rfbSetEncodings:
		if (m_socket->bytesAvailable() >= sz_rfbSetEncodingsMsg)
		{
			rfbSetEncodingsMsg setEncodingsMessage;
			if (m_socket->peek(reinterpret_cast<char*>(&setEncodingsMessage), sz_rfbSetEncodingsMsg) == sz_rfbSetEncodingsMsg)
			{
				const qint64 totalSize = sz_rfbSetEncodingsMsg + qFromBigEndian(setEncodingsMessage.nEncodings) * sizeof(uint32_t);
				if (m_socket->bytesAvailable() >= totalSize)
				{
					return m_socket->read(totalSize).size() == totalSize;
				}
			}
		}
		break;

	case FeatureMessage::RfbMessageType:
	{
		FeatureMessage featureMessage;
		m_socket->getChar(nullptr);
		if (featureMessage.isReadyForReceive(m_socket) && featureMessage.receive(m_socket))
		{
			return true;
		}
		m_socket->ungetChar(messageType);
		break;
	}

	default:
		if (m_rfbClientToServerMessageSizes.contains(messageType) == false)
		{
			vCritical() << "received unknown message type:" << static_cast<int>(messageType);
			m_socket->close();
			return false;
		}

		// do not yet read any data if not enough is available for reading
		if (m_socket->bytesAvailable() < m_rfbClientToServerMessageSizes[messageType])
		{
			return false;
		}

		m_socket->read(m_rfbClientToServerMessageSizes[messageType]);

		if (messageType == rfbFramebufferUpdateRequest)
		{
			sendFramebufferUpdate();
		}

		return true;
	}

	return false;
}



void DemoServerConnection::reportAuthenticationResult()
{
	if (m_authenticationResultReported)
	{
		return;
	}

	const auto authState = m_vncServerClient.authState();
	if (authState == VncServerClient::AuthState::Successful || authState == VncServerClient::AuthState::Failed)
	{
		m_demoServer->reportAuthenticationResult(m_socket, authState == VncServerClient::AuthState::Successful);
		m_authenticationResultReported = true;

		if (authState == VncServerClient::AuthState::Successful)
		{
			m_socket->setReadBufferSize(DemoServer::ReadBufferSize);
		}
	}
}



void DemoServerConnection::sendFramebufferUpdate()
{
	m_demoServer->lockDataForRead();

	QList<QByteArray> messages;
	const auto& framebufferUpdateMessages = m_demoServer->framebufferUpdateMessages();
	const auto framebufferUpdateMessageCount = framebufferUpdateMessages.count();
	const auto offset = m_fbuSequenceNumber - m_demoServer->fbuSequenceNumber();

	if (offset >= 0 && m_demoServer->epochId() == m_epochId)
	{
		for (qsizetype i = offset; i < framebufferUpdateMessageCount; ++i)
		{
			messages.append(framebufferUpdateMessages[i].second);
			++m_fbuSequenceNumber;
		}
	}
	else
	{
		vWarning() << "synchronization lost for client" << m_socket->peerAddress();
		Q_EMIT synchronizationLost(m_epochId);
	}

	m_demoServer->unlockData();

	for (const auto& message : std::as_const(messages))
	{
		m_socket->write(message);
	}
}
