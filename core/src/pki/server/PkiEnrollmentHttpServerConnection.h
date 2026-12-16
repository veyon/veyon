// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHostAddress>
#include <QTimer>

#include "PkiEnrollmentHandler.h"
#include "PkiEnrollmentHttpServerProtocol.h"

#include <functional>

class QSslSocket;

// One encrypted connection of the minimal HTTP/1.1 transport of the enrollment server (WP11h): reads
// requests with PkiEnrollmentHttpServerProtocol::parseRequest(), one at a time (later requests wait in
// the buffer until the response has been written), hands each complete request to the request
// handler and writes its response. A child of the socket, which the listener owns: the connection
// never deletes it, it only closes it. Malformed or oversized requests get a bare error response,
// then the connection is closed (after LingerTimeoutMs); so is an idle connection after the keep-alive timeout, and the
// connection after maximumRequests responses or a "Connection: close" request.
class PkiEnrollmentHttpServerConnection : public QObject
{
	Q_OBJECT
public:
	using HttpProtocol = PkiEnrollmentHttpServerProtocol;
	using Response = PkiEnrollmentHandler::Response;
	// called for every complete request; the handler answers with respond(), also later
	using RequestHandler = std::function<void(PkiEnrollmentHttpServerConnection* connection, const HttpProtocol::Request& request)>;

	static constexpr int LingerTimeoutMs = 1000;

	PkiEnrollmentHttpServerConnection(QSslSocket* socket, int keepAliveTimeoutMs, int maximumRequests,
									  const RequestHandler& requestHandler);

	QSslSocket* socket() const
	{
		return m_socket;
	}

	// the peer as at connection time: QAbstractSocket clears it on disconnect, while buffered
	// requests may still be handled
	const QHostAddress& peerAddress() const
	{
		return m_peerAddress;
	}

	quint16 peerPort() const
	{
		return m_peerPort;
	}

	// the response of the current request (JSON body)
	void respond(const Response& response);

private:
	void processData();
	void sendErrorAndClose(int status);

	QSslSocket* const m_socket;
	const QHostAddress m_peerAddress;
	const quint16 m_peerPort;
	const int m_maximumRequests;
	const RequestHandler m_requestHandler;
	QTimer m_keepAliveTimer;

	QByteArray m_buffer;
	// parseRequest() runs only once a header line ended (searched from m_scannedSize on) or the
	// announced size of the request is complete, not for every received byte
	qsizetype m_scannedSize = 0;
	qsizetype m_requestSize = 0;
	int m_requests = 0;
	bool m_busy = false;
	bool m_closeAfterResponse = false;
	bool m_closing = false;
};
