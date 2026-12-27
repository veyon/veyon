// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QSslSocket>

#include "DemoConfiguration.h"
#include "DemoServer.h"
#include "DemoServerConnection.h"
#include "TlsSniffingServer.h"
#include "VeyonConfiguration.h"
#include "VncClientProtocol.h"
#include "platform/NetworkFunctions.h"
#include "platform/Platform.h"
#include "rfb/rfbproto.h"


DemoServer::DemoServer(const VncServerEndpoint& vncServerEndpoint, const Password& vncServerPassword, const Password& demoAccessToken,
					   const DemoConfiguration& configuration, const TlsServerPolicy& tlsServerPolicy, int demoServerPort,
					   QObject* parent) :
	QObject(parent),
	m_configuration(configuration),
	m_memoryLimit(m_configuration.memoryLimit() * BytesPerMB),
	m_keyFrameInterval(m_configuration.keyFrameInterval() * 1000),
	m_demoAccessToken(demoAccessToken.clone()),
	m_server(new TlsSniffingServer(tlsServerPolicy, connectionLimits(),
								   qBound(1, VeyonCore::config().connectionLimitPreAuthTimeoutSeconds(), MaximumPreAuthTimeoutSeconds) * 1000,
								   this)),
	m_vncServerSocket(new VncServerSocket(vncServerEndpoint, this)),
	m_vncClientProtocol(new VncClientProtocol(m_vncServerSocket->device(), vncServerPassword)),
	m_framebufferUpdateTimer(this),
	m_lastFullFramebufferUpdate(),
	m_requestFullFramebufferUpdate(false)
{
	auto bandwidthLimit = m_configuration.bandwidthLimit();
	if (bandwidthLimit == DefaultBandwidthLimit)
	{
		const auto networkSpeed = VeyonCore::platform().networkFunctions().networkInterfaceSpeedInMBitPerSecond(
			VeyonCore::platform().networkFunctions().defaultRouteNetworkInterface());
		if (networkSpeed > 10)
		{
			// standard Ethernet speeds?
			if (networkSpeed == 100 || networkSpeed == 1000 || networkSpeed == 2500)
			{
				// use half of the available bandwidth
				bandwidthLimit = (networkSpeed / 2) / 8;
			}
			else
			{
				// likely Wi-fi, so only use a quarter of the available bandwidth
				bandwidthLimit = (networkSpeed / 4) / 8;
			}
		}
	}

	m_maxKBytesPerSecond = std::max(1, bandwidthLimit) * BytesPerMB / BytesPerKB;

	connect(m_vncServerSocket->device(), &QIODevice::readyRead, this, &DemoServer::readFromVncServer);

	// no unauthenticated fallback towards veyon-capture-helper (02-ipc.md §1a.5)
	m_vncClientProtocol->setVncAuthenticationRequired(vncServerEndpoint.isLocalSocket());

	connect(&m_framebufferUpdateTimer, &QTimer::timeout, this, &DemoServer::requestFramebufferUpdate);

	// Queued: the signal for a TLS client is emitted while its socket still completes the handshake
	// further up the call stack. The socket is moved to the thread of its connection, so it must not be
	// handed over before this thread is done with it.
	connect(m_server, &QTcpServer::newConnection, this, &DemoServer::acceptConnections, Qt::QueuedConnection);

	if (m_server->listen(QHostAddress::Any, static_cast<quint16>(demoServerPort)) == false)
	{
		vCritical() << "could not listen to demo server port" << demoServerPort << m_server->errorString();
		return;
	}

	m_framebufferUpdateTimer.start(m_configuration.framebufferUpdateInterval());

	reconnectToVncServer();
}



DemoServer::~DemoServer()
{
	delete m_vncClientProtocol;
	delete m_vncServerSocket;
}



bool DemoServer::isListening() const
{
	return m_server->isListening();
}



quint16 DemoServer::serverPort() const
{
	return m_server->serverPort();
}



void DemoServer::terminate()
{
	m_server->close();

	m_vncServerSocket->disconnect(this);
	m_vncServerSocket->device()->disconnect(this);

	const auto connections = findChildren<DemoServerConnection*>();
	if (connections.isEmpty())
	{
		deleteLater();
	}
	else
	{
		for (auto connection : connections)
		{
			connection->quit();
		}

		for (auto connection : connections)
		{
			connection->wait(ConnectionThreadWaitTime);
		}

		QTimer::singleShot(TerminateRetryInterval, this, &DemoServer::terminate);
	}
}



const QByteArray& DemoServer::serverInitMessage() const
{
	return m_vncClientProtocol->serverInitMessage();
}



void DemoServer::lockDataForRead()
{
	QElapsedTimer readLockTimer;
	readLockTimer.restart();

	m_dataLock.lockForRead();

	if (readLockTimer.elapsed() > 100)
	{
		vDebug() << "locking for read took" << readLockTimer.elapsed() << "ms in thread"
				 << QThread::currentThreadId();
	}
}



void DemoServer::reportAuthenticationResult(QTcpSocket* socket, bool authenticated)
{
	// only looks at the socket's own state, which belongs to the calling connection thread
	m_server->reportAuthenticationResult(socket, authenticated);
}



void DemoServer::acceptConnections()
{
	while (m_server->hasPendingConnections())
	{
		auto socket = qobject_cast<QSslSocket*>(m_server->nextPendingConnection());
		if (socket == nullptr)
		{
			vCritical() << "ignoring invalid client socket";
			continue;
		}

		vDebug() << socket->peerAddress().toString() << "secure transport:" << VeyonCore::isSecureTransport(socket);

		socket->setReadBufferSize(PreAuthReadBufferSize);

		// a client may go away before the connection to the VNC server is up
		connect(socket, &QAbstractSocket::disconnected, socket, &QObject::deleteLater);
		m_pendingConnections.append(socket);
	}

	if (m_vncClientProtocol->state() == VncClientProtocol::State::Running)
	{
		acceptPendingConnections();
	}
}



void DemoServer::acceptPendingConnections()
{
	while (m_pendingConnections.isEmpty() == false)
	{
		const auto socket = m_pendingConnections.takeFirst().data();
		if (socket == nullptr)
		{
			continue;
		}

		disconnect(socket, &QAbstractSocket::disconnected, socket, &QObject::deleteLater);
		if (socket->state() != QAbstractSocket::ConnectedState)
		{
			delete socket;
			continue;
		}

		auto connection = new DemoServerConnection(this, m_demoAccessToken, socket);
		connect(connection, &DemoServerConnection::synchronizationLost, this, [this](int epochId) {
			if (epochId == m_epochId)
			{
				reconnectToVncServer();
			}
		});
		connect(connection, &QObject::destroyed, this, [this, connection]() {
			m_connections.removeAll(connection);
		});
		m_connections.append(connection);
	}
}



void DemoServer::reconnectToVncServer()
{
	vDebug();

	++m_epochId;

	for (const auto& connection : std::as_const(m_connections))
	{
		if (connection)
		{
			connection->quit();
		}
	}
	m_connections.clear();

	m_dataLock.lockForWrite();
	m_framebufferUpdateMessages.clear();
	m_fbuSequenceNumber = 0;
	m_bytesSinceLastQualityAdjust = 0;
	m_dataLock.unlock();

	disconnect(m_vncServerSocket, &VncServerSocket::disconnected, this, &DemoServer::reconnectToVncServer);
	m_vncServerSocket->abort();

	m_vncClientProtocol->reset();

	m_vncClientProtocol->start();

	m_vncServerSocket->connectToServer();

	connect(m_vncServerSocket, &VncServerSocket::disconnected, this, &DemoServer::reconnectToVncServer);
}



void DemoServer::readFromVncServer()
{
	if (m_vncClientProtocol->state() != VncClientProtocol::Running)
	{
		while (m_vncClientProtocol->read())
		{
		}

		if (m_vncClientProtocol->state() == VncClientProtocol::Running)
		{
			start();
		}
	}
	else
	{
		while (receiveVncServerMessage())
		{
		}
	}
}



void DemoServer::requestFramebufferUpdate()
{
	if (m_vncClientProtocol->state() != VncClientProtocol::Running)
	{
		vDebug() << "VNC client protocol not yet running";
		return;
	}

	if (m_requestFullFramebufferUpdate ||
		m_lastFullFramebufferUpdate.elapsed() >= m_keyFrameInterval)
	{
		vDebug() << "Requesting full framebuffer update";
		m_vncClientProtocol->requestFramebufferUpdate(false);
		m_lastFullFramebufferUpdate.restart();
		m_requestFullFramebufferUpdate = false;
	}
	else
	{
		m_vncClientProtocol->requestFramebufferUpdate(true);
	}
}



bool DemoServer::receiveVncServerMessage()
{
	if (m_vncClientProtocol->receiveMessage())
	{
		if (m_vncClientProtocol->lastMessageType() == rfbFramebufferUpdate)
		{
			enqueueFramebufferUpdateMessage(m_vncClientProtocol->lastMessage());
		}
		else
		{
			vWarning() << "skipping server message of type" << static_cast<int>(m_vncClientProtocol->lastMessageType());
		}

		return true;
	}

	return false;
}



void DemoServer::enqueueFramebufferUpdateMessage(const QByteArray& message)
{
	QElapsedTimer writeLockTime;
	writeLockTime.start();

	m_dataLock.lockForWrite();

	if (writeLockTime.elapsed() > 10)
	{
		vDebug() << "locking for write took" << writeLockTime.elapsed() << "ms";
	}

	discardUnusedFramebufferUpdateMessages();

	if (m_qualityAdjustTimer.elapsed() >= QualityAdjustInterval)
	{
		const auto totalKBytes = m_bytesSinceLastQualityAdjust / BytesPerKB;
		const auto kbytesPerSecond = qMax<int>(1, (totalKBytes * 1000) / m_qualityAdjustTimer.elapsed());
		const auto clientCount = qMax(1, m_connections.count());
		const auto totalKBytesPerSecond = kbytesPerSecond * clientCount;

		auto newQuality = m_quality;
		if (totalKBytesPerSecond > m_maxKBytesPerSecond)
		{
			newQuality = qMax(int(MinimumQuality),
							  m_quality - qMax(1, int(totalKBytesPerSecond / m_maxKBytesPerSecond)));
		}
		else if (totalKBytesPerSecond < m_maxKBytesPerSecond * 4 / 5)
		{
			newQuality = qMin(int(MaximumQuality),
							  m_quality + qMax(1, int(m_maxKBytesPerSecond / totalKBytesPerSecond)));
		}

		if (newQuality != m_quality)
		{
			setVncServerEncodings(newQuality);
		}

		vDebug() << "currently queued messages:" << m_framebufferUpdateMessages.size()
				 << "current queue size (KB):" << framebufferUpdateMessageQueueSize() / BytesPerKB
				 << "transferred in total (KB):" << totalKBytes
				 << "total bandwidth (KB/s):" << totalKBytesPerSecond << "of" << m_maxKBytesPerSecond
				 << "bandwidth per client (KB/s):" << kbytesPerSecond
				 << "quality" << m_quality;

		m_qualityAdjustTimer.restart();
		m_bytesSinceLastQualityAdjust = 0;
	}

	// one or more clients lagging so much behind that the message queue cannot be shrinked enough?
	const auto timestamp = QDateTime::currentMSecsSinceEpoch();
	const auto needReconnect = m_framebufferUpdateMessages.isEmpty() == false &&
		timestamp - m_framebufferUpdateMessages.constFirst().first > FramebufferUpdateMessageMaxAge;
	if (!needReconnect)
	{
		m_framebufferUpdateMessages.append({timestamp, message});
		m_bytesSinceLastQualityAdjust += message.size();
	}

	m_dataLock.unlock();

	if (needReconnect)
	{
		vWarning() << "restarting due to lagging or reconnected client";
		reconnectToVncServer();
	}
}



void DemoServer::discardUnusedFramebufferUpdateMessages()
{
	auto lowestFbuSequenceNumber = m_fbuSequenceNumber + m_framebufferUpdateMessages.count();

	for (const auto& connection : std::as_const(m_connections))
	{
		if (connection)
		{
			lowestFbuSequenceNumber = std::min(connection->fbuSequenceNumber(), lowestFbuSequenceNumber);
		}
	}

	if (lowestFbuSequenceNumber > m_fbuSequenceNumber)
	{
		const auto timestamp = QDateTime::currentMSecsSinceEpoch();

		const auto unusedMessagesCount = lowestFbuSequenceNumber - m_fbuSequenceNumber;
		for (qsizetype i = 0; i < unusedMessagesCount; ++i)
		{
			const auto age = timestamp - m_framebufferUpdateMessages.constFirst().first;
			if (age >= FramebufferUpdateMessageMinAge)
			{
				m_framebufferUpdateMessages.removeFirst();
				m_fbuSequenceNumber++;
			}
			else
			{
				break;
			}
		}
	}
}



qint64 DemoServer::framebufferUpdateMessageQueueSize() const
{
	qint64 size = 0;

	for (const auto& message : std::as_const(m_framebufferUpdateMessages))
	{
		size += message.second.size();
	}

	return size;
}



void DemoServer::start()
{
	vDebug();

	setVncServerPixelFormat();
	setVncServerEncodings(DefaultQuality);

	m_requestFullFramebufferUpdate = true;
	m_qualityAdjustTimer.restart();

	requestFramebufferUpdate();

	while (receiveVncServerMessage())
	{
	}

	acceptPendingConnections();
}



bool DemoServer::setVncServerPixelFormat()
{
	rfbPixelFormat format;

	format.bitsPerPixel = 32;
	format.depth = 24;
	format.bigEndian = qFromBigEndian<uint16_t>(1) == 1 ? true : false;
	format.trueColour = 1;
	format.redShift = 16;
	format.greenShift = 8;
	format.blueShift = 0;
	format.redMax = 0xff;
	format.greenMax = 0xff;
	format.blueMax = 0xff;
	format.pad1 = 0;
	format.pad2 = 0;

	m_vncClientProtocol->setPixelFormat(format);

	return m_vncClientProtocol->sendPixelFormat();
}



bool DemoServer::setVncServerEncodings(int quality)
{
	m_quality = quality;

	m_vncClientProtocol->setEncodings({rfbEncodingTight,
									   rfbEncodingZYWRLE,
									   rfbEncodingZRLE,
									   rfbEncodingUltra,
									   rfbEncodingCopyRect,
									   rfbEncodingHextile,
									   rfbEncodingCoRRE,
									   rfbEncodingRRE,
									   rfbEncodingRaw,
									   rfbEncodingCompressLevel9,
									   rfbEncodingQualityLevel0 + quality,
									   rfbEncodingNewFBSize,
									   rfbEncodingLastRect});

	return m_vncClientProtocol->sendEncodings();
}
