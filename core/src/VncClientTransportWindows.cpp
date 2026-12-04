// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <winsock2.h>

#include <QDeadlineTimer>

#include "VncClientTransport.h"

#include <algorithm>
#include <climits>
#include <rfb/rfbclient.h>

// select() on Windows takes any number of sockets with any handle value (an fd_set is an array of
// handles there), so libvncclient's own functions are used, except for sending (bounded wait)


qintptr VncClientTransport::plainConnect(rfbClient* client, const char* hostname, int port)
{
	const auto socket = rfbDefaultSocketConnect(client, hostname, port);
	return socket == RFB_INVALID_SOCKET ? InvalidSocket : qintptr(socket);
}



int VncClientTransport::plainReceive(rfbClient* client, char* buffer, unsigned int size)
{
	return rfbDefaultSocketRead(client, buffer, size);
}



bool VncClientTransport::plainSend(rfbClient* client, const char* buffer, unsigned int size)
{
	// like rfbDefaultSocketWrite(), but a peer that stops reading must not block the connection thread
	// for ever (libvncclient's select() has no timeout): like the TLS path and the Unix variant, wait at
	// most the read timeout for the socket (non-blocking after libvncclient's connect) to take more data
	const auto socket = SOCKET(client->sock);
	const QDeadlineTimer deadline(client->readTimeout > 0 ? qint64(client->readTimeout) * 1000 : -1);

	unsigned int written = 0;
	while (written < size)
	{
		const auto chunk = int(std::min<unsigned int>(size - written, INT_MAX));
		const auto result = ::send(socket, buffer + written, chunk, 0);
		if (result > 0)
		{
			written += unsigned(result);
			continue;
		}

		if (result == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
		{
			fd_set writable;
			fd_set failed;
			FD_ZERO(&writable);
			FD_ZERO(&failed);
			FD_SET(socket, &writable);
			FD_SET(socket, &failed);

			timeval timeout{};
			timeval* timeoutPointer = nullptr;
			if (deadline.isForever() == false)
			{
				const auto remaining = std::max<qint64>(deadline.remainingTime(), 0);
				timeout.tv_sec = long(remaining / 1000);
				timeout.tv_usec = long((remaining % 1000) * 1000);
				timeoutPointer = &timeout;
			}

			// the first argument is ignored on Windows
			const auto ready = ::select(0, nullptr, &writable, &failed, timeoutPointer);
			if (ready <= 0 || FD_ISSET(socket, &failed))
			{
				return false;
			}
			continue;
		}

		return false;
	}

	return true;
}



int VncClientTransport::plainWait(rfbClient* client, unsigned int microseconds)
{
	return rfbDefaultSocketWait(client, microseconds);
}
