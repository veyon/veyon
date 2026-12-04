// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QByteArray>
#include <QDeadlineTimer>

#include "VncClientTransport.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <rfb/rfbclient.h>
#include <sys/socket.h>
#include <unistd.h>

// Plain connections with poll() instead of libvncclient's select(), which can't handle descriptors
// >= FD_SETSIZE (1024 on Linux; glibc aborts when fortified, memory is corrupted otherwise), e.g. in a
// master with many computers. The semantics follow libvncclient's functions otherwise.

namespace {

// milliseconds, libvncclient's DEFAULT_CONNECT_TIMEOUT for clients without one
constexpr int DefaultPlainConnectTimeout = 60000;

bool setPlainSocketNonBlocking(int socket)
{
	const auto flags = fcntl(socket, F_GETFL);
	return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}



// remaining time for poll(): -1 (no limit) for a forever deadline, never more than INT_MAX ms
int pollTimeout(const QDeadlineTimer& deadline)
{
	return deadline.isForever() ? -1 : int(std::min<qint64>(deadline.remainingTime(), INT_MAX));
}



// a non-blocking connect() is complete when the socket becomes writable (waiting for readability only
// works with servers that speak first, not e.g. with RFB repeaters); SO_ERROR tells whether it succeeded
bool waitForPlainConnect(int socket, const QDeadlineTimer& deadline)
{
	pollfd descriptor{socket, POLLOUT, 0};
	int result = 0;
	do
	{
		result = poll(&descriptor, 1, pollTimeout(deadline));
	} while (result < 0 && errno == EINTR);

	// a failed connect() is reported with POLLERR and by SO_ERROR; POLLHUP alone is no failure (the peer
	// may have closed the established connection already, with data left to read)
	if (result != 1 || (descriptor.revents & (POLLERR | POLLNVAL)))
	{
		return false;
	}

	int error = 0;
	socklen_t length = sizeof(error);
	return getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0;
}

} // namespace



qintptr VncClientTransport::plainConnect(rfbClient* client, const char* hostname, int port)
{
	// no UNIX socket paths (Veyon connects to local sockets through VncServerSocket, and a host from a
	// directory must not open one) and no implicit "localhost" for an empty host (not treated as loopback)
	if (hostname == nullptr || hostname[0] == '\0' || hostname[0] == '/')
	{
		vDebug() << "refusing host" << hostname;
		return InvalidSocket;
	}

	// "[::1]" as with connectTls()
	QByteArray host(hostname);
	if (host.startsWith('[') && host.endsWith(']'))
	{
		host = host.mid(1, host.size() - 2);
	}

	const auto timeout = client->connectTimeout > 0 ? std::min<qint64>(qint64(client->connectTimeout) * 1000, INT_MAX) :
													  DefaultPlainConnectTimeout;

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* addresses = nullptr;
	const auto portString = QByteArray::number(port);
	const auto error = getaddrinfo(host.constData(), portString.constData(), &hints, &addresses);
	if (error != 0)
	{
		vDebug() << "could not resolve" << hostname << gai_strerror(error);
		return InvalidSocket;
	}

	int socket = -1;
	for (auto address = addresses; address != nullptr; address = address->ai_next)
	{
		socket = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
		if (socket < 0)
		{
			continue;
		}

		// not inherited by child processes, like Qt's own sockets (SOCK_CLOEXEC is not available on macOS)
		fcntl(socket, F_SETFD, FD_CLOEXEC);

		// the timeout applies to each address, as with libvncclient
		if (setPlainSocketNonBlocking(socket) &&
			(::connect(socket, address->ai_addr, address->ai_addrlen) == 0 ||
			 ((errno == EINPROGRESS || errno == EWOULDBLOCK) && waitForPlainConnect(socket, QDeadlineTimer(timeout)))))
		{
			break;
		}

		::close(socket);
		socket = -1;
	}
	freeaddrinfo(addresses);

	if (socket < 0)
	{
		vDebug() << "could not connect to" << hostname << port;
		return InvalidSocket;
	}

	// not fatal where unsupported, as with libvncclient
	const int one = 1;
	if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0 && errno != ENOPROTOOPT)
	{
		vWarning() << "could not set TCP_NODELAY" << errno;
		::close(socket);
		return InvalidSocket;
	}

	// stays non-blocking like a socket of libvncclient's connect with timeout: plainReceive() reports
	// EAGAIN, on which ReadFromRFBServer() waits
	return socket;
}



int VncClientTransport::plainReceive(rfbClient* client, char* buffer, unsigned int size)
{
	ssize_t result = 0;
	do
	{
		result = ::read(client->sock, buffer, size);
	} while (result < 0 && errno == EINTR);

	return int(result);
}



bool VncClientTransport::plainSend(rfbClient* client, const char* buffer, unsigned int size)
{
	unsigned int written = 0;
	while (written < size)
	{
		const auto result = ::write(client->sock, buffer + written, size - written);
		if (result > 0)
		{
			written += unsigned(result);
			continue;
		}

		if (result < 0 && errno == EINTR)
		{
			continue;
		}

		if (result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		{
			// a peer that stops reading must not block the connection thread for ever: like the TLS path,
			// wait at most the read timeout
			const QDeadlineTimer deadline(client->readTimeout > 0 ? qint64(client->readTimeout) * 1000 : -1);
			pollfd descriptor{client->sock, POLLOUT, 0};
			int ready = 0;
			do
			{
				ready = poll(&descriptor, 1, pollTimeout(deadline));
			} while (ready < 0 && errno == EINTR);

			if (ready <= 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)))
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
	// no POLLPRI: like select() with a read set only, urgent data is not reported, which the next read
	// would not return
	pollfd descriptor{client->sock, POLLIN, 0};

	// rounded up, so that a timeout below one millisecond still waits; at most 4294968 ms, no overflow
	const auto timeout = int(microseconds / 1000 + (microseconds % 1000 ? 1 : 0));

	const QDeadlineTimer deadline(timeout);
	int result = 0;
	do
	{
		result = poll(&descriptor, 1, pollTimeout(deadline));
	} while (result < 0 && errno == EINTR);

	if (result > 0 && (descriptor.revents & POLLIN) == 0)
	{
		// POLLERR/POLLNVAL, or POLLHUP without data left to read (with data, the next read returns it
		// and then reports the end of the stream)
		errno = (descriptor.revents & POLLNVAL) ? EBADF : ECONNRESET;
		result = -1;
	}

	return result;
}
