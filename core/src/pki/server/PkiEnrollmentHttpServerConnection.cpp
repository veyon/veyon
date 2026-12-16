// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QSslSocket>

#include "PkiEnrollmentHttpServerConnection.h"

PkiEnrollmentHttpServerConnection::PkiEnrollmentHttpServerConnection(QSslSocket* socket, int keepAliveTimeoutMs, int maximumRequests,
																	 const RequestHandler& requestHandler) :
	QObject(socket),
	m_socket(socket),
	m_peerAddress(socket->peerAddress()),
	m_peerPort(socket->peerPort()),
	m_maximumRequests(maximumRequests),
	m_requestHandler(requestHandler)
{
	// while a request is handled, the socket buffers the next one and then stops reading from the
	// network: never more than one request in memory
	m_socket->setReadBufferSize(HttpProtocol::MaximumRequestSize);

	m_keepAliveTimer.setSingleShot(true);
	m_keepAliveTimer.setInterval(keepAliveTimeoutMs);
	connect(&m_keepAliveTimer, &QTimer::timeout, this, [this]() {
		m_closing = true;
		m_socket->abort();
	});

	connect(m_socket, &QIODevice::readyRead, this, &PkiEnrollmentHttpServerConnection::processData);
	// data that arrived together with the end of the handshake
	QMetaObject::invokeMethod(this, &PkiEnrollmentHttpServerConnection::processData, Qt::QueuedConnection);
}



void PkiEnrollmentHttpServerConnection::respond(const Response& response)
{
	if (m_busy == false || m_closing || m_socket->isOpen() == false)
	{
		return;
	}

	m_busy = false;
	m_socket->write(HttpProtocol::encodeResponse(response.status, PkiEnrollmentProtocol::JsonContentType, response.body,
												 response.retryAfter, m_closeAfterResponse));

	if (m_closeAfterResponse)
	{
		m_closing = true;
		// after the response has been written
		m_socket->disconnectFromHost();
		return;
	}

	m_keepAliveTimer.start();
	// a request that arrived meanwhile (no further readyRead() for data already buffered)
	QMetaObject::invokeMethod(this, &PkiEnrollmentHttpServerConnection::processData, Qt::QueuedConnection);
}



void PkiEnrollmentHttpServerConnection::processData()
{
	if (m_closing)
	{
		if (m_socket->isOpen())
		{
			(void)m_socket->readAll();
		}
		return;
	}

	// one request at a time
	if (m_busy || m_socket->isOpen() == false)
	{
		return;
	}

	const auto room = HttpProtocol::MaximumRequestSize - m_buffer.size();
	if (room > 0)
	{
		m_buffer += m_socket->read(room);
	}
	if (m_buffer.isEmpty())
	{
		return;
	}

	// parse only when it can complete the request or must refuse it
	if (m_requestSize > 0)
	{
		if (m_buffer.size() < m_requestSize)
		{
			return;
		}
	}
	else
	{
		// parse again only once a line has ended (bounded by the field limit) or a byte that is
		// never valid in the header section arrived - not on every byte of a slow sender
		const auto parseNow = HttpProtocol::hasLineEndOrInvalidByte(m_buffer, m_scannedSize);
		m_scannedSize = m_buffer.size();
		if (parseNow == false && m_buffer.size() <= HttpProtocol::MaximumHeaderSectionSize)
		{
			return;
		}
	}

	const auto result = HttpProtocol::parseRequest(m_buffer);
	switch (result.status)
	{
	case HttpProtocol::ParseStatus::Incomplete:
		if (result.size == 0 && m_buffer.size() <= HttpProtocol::MaximumHeaderSectionSize)
		{
			// header section not complete yet
			return;
		}
		if (result.size > m_buffer.size() && result.size <= HttpProtocol::MaximumRequestSize)
		{
			m_requestSize = result.size;
		}
		else
		{
			// parseRequest() refuses everything that exceeds the limits
			sendErrorAndClose(400);
		}
		return;
	case HttpProtocol::ParseStatus::Invalid:
		vDebug() << "pki: malformed HTTP request from" << m_socket->peerAddress() << "- status" << result.errorStatus;
		sendErrorAndClose(result.errorStatus);
		return;
	case HttpProtocol::ParseStatus::Complete:
		break;
	}

	m_buffer.remove(0, result.size);
	m_scannedSize = 0;
	m_requestSize = 0;
	m_keepAliveTimer.stop();
	m_busy = true;
	++m_requests;
	// unknown methods (HEAD included) get a response with a body: the peer can't frame what follows
	m_closeAfterResponse = result.request.closeConnection || m_requests >= m_maximumRequests ||
		result.request.method == HttpProtocol::Method::Other;

	m_requestHandler(this, result.request);
}



void PkiEnrollmentHttpServerConnection::sendErrorAndClose(int status)
{
	m_closing = true;
	m_keepAliveTimer.stop();
	m_buffer.clear();
	m_socket->write(HttpProtocol::encodeResponse(status, {}, {}, 0, true));
	// lingering close: the rest of the request is read and discarded for a while, so that it
	// doesn't make the kernel reset the connection before the client has read the response
	QTimer::singleShot(LingerTimeoutMs, this, [this]() { m_socket->disconnectFromHost(); });
}
