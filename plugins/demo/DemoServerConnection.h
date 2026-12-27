// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QThread>

#include "DemoServerProtocol.h"

class DemoServer;
class QSslSocket;

// clazy:excludeall=ctor-missing-parent-argument

// the demo server creates an instance of this class for each client connection,
// i.e. each client is connected to a different server thread for best
// performance
class DemoServerConnection : public QThread
{
	Q_OBJECT
public:
	using Password = Veyon::Crypto::SecureBuffer;

	enum {
		ProtocolRetryTime = 250,
	};

	// takes over the socket (TLS or plain, as handed over by the TlsSniffingServer of demoServer),
	// which must have no parent, and moves it to the connection's thread
	DemoServerConnection(DemoServer* demoServer, const Password& demoAccessToken, QSslSocket* socket);
	~DemoServerConnection() = default;

	qsizetype fbuSequenceNumber() const
	{
		return m_fbuSequenceNumber;
	}

Q_SIGNALS:
	void synchronizationLost(int epochId);

private:
	void run() override;

	void processClient(); // clazy:exclude=thread-with-slots
	void sendFramebufferUpdate();

	bool receiveClientMessage();
	void reportAuthenticationResult();

	const Password m_demoAccessToken;
	DemoServer* m_demoServer;

	QTcpSocket* m_socket;
	QTimer* m_protocolRetryTimer{nullptr};
	bool m_authenticationResultReported{false};

	VncServerClient m_vncServerClient;
	DemoServerProtocol* m_serverProtocol{nullptr};

	const QMap<int, int> m_rfbClientToServerMessageSizes;

	// copied in the thread of the demo server, which replaces its message when it restarts the stream
	const QByteArray m_serverInitMessage;

	QAtomicInteger<qsizetype> m_fbuSequenceNumber = 0;
	int m_epochId;

	const int m_framebufferUpdateInterval;
};
