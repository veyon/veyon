// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <winsock2.h>

#include "VncClientTransport.h"

#include <rfb/rfbclient.h>

// select() on Windows takes any number of sockets with any handle value (an fd_set is an array of
// handles there), so libvncclient's own functions are used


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
	return rfbDefaultSocketWrite(client, buffer, size);
}



int VncClientTransport::plainWait(rfbClient* client, unsigned int microseconds)
{
	return rfbDefaultSocketWait(client, microseconds);
}
