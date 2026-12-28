// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QReadWriteLock>
#include <QTimer>

#include "ConnectionLimiter.h"
#include "CryptoCore.h"
#include "DemoServerConnection.h"
#include "VncServerSocket.h"

class DemoConfiguration;
class QSslSocket;
class QTcpSocket;
class TlsSniffingServer;
class VncClientProtocol;
struct TlsServerPolicy;

// Listens for demo clients through a TlsSniffingServer (05-tls.md §8a.3): TLS with the ephemeral
// key of this demo and plain for demo clients without pin (demos of 4.11 masters, WebAPI), as the given
// policy allows.
class DemoServer : public QObject
{
	Q_OBJECT
public:
	using Password = Veyon::Crypto::SecureBuffer;
	using MessageList = QList<QPair<qint64, QByteArray>>;
	static constexpr auto DefaultBandwidthLimit = 100;

	// own limits of the demo listener (05-tls.md §8): a whole class (or many viewers on one terminal
	// server) starts at the same moment, no per-address backoff since the demo access token is the gate.
	// All viewers reconnect whenever the stream is restarted (reconnectToVncServer()) and must be back
	// before the first messages of the new stream are discarded. An address with an authenticated
	// viewer therefore gets a bucket that lets all its viewers in at once and again a few seconds
	// later, even if it was empty. No address may hold all slots for unauthenticated connections.
	static constexpr int ConnectionLimitPreAuthMax = 256;
	static constexpr int ConnectionLimitPerIpBurst = 64;
	static constexpr int ConnectionLimitPerIpRefillSeconds = 1;
	static constexpr int ConnectionLimitBackoffMaxSeconds = 0;
	// Sized for up to 500 viewers behind one address: they come back in rounds (the viewers retry
	// every second) of at most ConnectionLimitPerIpPreAuthMax, which is all slots but a reserve for other
	// addresses, and are complete within 5 s even from an empty bucket.
	static constexpr int ConnectionLimitTrustedPerIpBurst = 512;
	static constexpr int ConnectionLimitTrustedPerIpRefillPerSecond = 100;
	static constexpr int ConnectionLimitOtherAddressesReserve = 32;
	static constexpr int ConnectionLimitPerIpPreAuthMax = ConnectionLimitPreAuthMax - ConnectionLimitOtherAddressesReserve;
	static constexpr int SupportedViewersPerAddress = 500;
	static constexpr int MaximumPreAuthTimeoutSeconds = 300;
	// what Qt buffers per demo client: before authentication the RFB handshake and the
	// token message (at most VariantArrayMessage::MaxAuthenticationMessageSize), afterwards the
	// largest client message, SetEncodings with 65535 encodings (256 KiB)
	static constexpr qint64 PreAuthReadBufferSize = 128 * 1024;
	static constexpr qint64 ReadBufferSize = 1024 * 1024;

	DemoServer(const VncServerEndpoint& vncServerEndpoint, const Password& vncServerPassword, const Password& demoAccessToken,
			   const DemoConfiguration& configuration, const TlsServerPolicy& tlsServerPolicy, int demoServerPort,
			   QObject* parent);
	~DemoServer() override;

	static ConnectionLimiter::Config connectionLimits()
	{
		ConnectionLimiter::Config limits{ConnectionLimitPreAuthMax, ConnectionLimitPerIpBurst,
										 ConnectionLimitPerIpRefillSeconds, ConnectionLimitBackoffMaxSeconds};
		limits.trustedPerIpBurst = ConnectionLimitTrustedPerIpBurst;
		limits.trustedPerIpRefillPerSecond = ConnectionLimitTrustedPerIpRefillPerSecond;
		limits.perIpPreAuthMax = ConnectionLimitPerIpPreAuthMax;
		return limits;
	}

	bool isListening() const;

	quint16 serverPort() const;

	void terminate();

	// called by the connections (from their threads) once the demo access token was checked
	void reportAuthenticationResult(QTcpSocket* socket, bool authenticated);

	const DemoConfiguration& configuration() const
	{
		return m_configuration;
	}

	const QByteArray& serverInitMessage() const;

	void lockDataForRead();

	void unlockData()
	{
		m_dataLock.unlock();
	}

	const MessageList& framebufferUpdateMessages() const
	{
		return m_framebufferUpdateMessages;
	}

	qsizetype fbuSequenceNumber() const
	{
		return m_fbuSequenceNumber;
	}

	int epochId() const
	{
		return m_epochId;
	}

private:
	void acceptConnections();
	void acceptPendingConnections();
	void reconnectToVncServer();
	void readFromVncServer();
	void requestFramebufferUpdate();

	bool receiveVncServerMessage();
	void enqueueFramebufferUpdateMessage(const QByteArray& message);

	void discardUnusedFramebufferUpdateMessages();
	qint64 framebufferUpdateMessageQueueSize() const;

	void start();
	bool setVncServerPixelFormat();
	bool setVncServerEncodings(int quality);

	static constexpr auto ConnectionThreadWaitTime = 5000;
	static constexpr auto TerminateRetryInterval = 1000;
	static constexpr auto QualityAdjustInterval = 15000;
	static constexpr auto FramebufferUpdateMessageMinAge = 10000;
	static constexpr auto FramebufferUpdateMessageMaxAge = 20000;
	static constexpr auto MinimumQuality = 0;
	static constexpr auto DefaultQuality = 6;
	static constexpr auto MaximumQuality = 9;
	static constexpr auto BytesPerKB = 1024;
	static constexpr auto BytesPerMB = BytesPerKB * BytesPerKB;

	const DemoConfiguration& m_configuration;
	const int m_keyFrameInterval;
	const Password m_demoAccessToken;

	TlsSniffingServer* m_server;
	QList<QPointer<QSslSocket>> m_pendingConnections;
	QList<QPointer<DemoServerConnection>> m_connections;

	VncServerSocket* m_vncServerSocket;
	VncClientProtocol* m_vncClientProtocol;

	QReadWriteLock m_dataLock;
	QTimer m_framebufferUpdateTimer;
	QElapsedTimer m_lastFullFramebufferUpdate;
	QElapsedTimer m_qualityAdjustTimer;
	bool m_requestFullFramebufferUpdate;

	MessageList m_framebufferUpdateMessages;
	QAtomicInteger<qsizetype> m_fbuSequenceNumber = 0;
	QAtomicInt m_epochId = 0;

	int m_quality = DefaultQuality;
	qint64 m_bytesSinceLastQualityAdjust = 0;
	int m_maxKBytesPerSecond = 0;
};
