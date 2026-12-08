// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32
#include <winsock2.h>
#endif

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkProxy>
#include <QSslSocket>

#include "TlsServerPolicy.h"
#include "VncClientTransport.h"

#include <algorithm>
#include <cerrno>
#include <rfb/rfbclient.h>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#ifndef VEYON_HAVE_LIBVNC_SOCKET_OPS
#error "master TLS requires libvncclient with rfbClientSetSocketOps() (see CMakeLists.txt)"
#endif


namespace {

// first bytes of the banner of an RFB server, which speaks first (05-tls.md §4.6 a)
constexpr auto RfbBannerPrefix = "RFB ";
constexpr int RfbBannerPrefixLength = 4;

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
// milliseconds a Qt 5 master waits for the banner of a plain-only server before the ClientHello; a
// 4.12 server must not take the master for a plain client meanwhile (its sniff timeout is longer)
constexpr int Qt5BannerTimeout = TlsServerPolicy::MaximumClientHelloDelay;
#endif

// libvncclient's connectTimeout default (DEFAULT_CONNECT_TIMEOUT), for clients without one
constexpr int DefaultConnectTimeout = 60000;

void setWouldBlock()
{
#ifdef Q_OS_WIN
	// libvncclient compares against WSAEWOULDBLOCK on Windows and partly reads WSAGetLastError()
	WSASetLastError(WSAEWOULDBLOCK);
	errno = WSAEWOULDBLOCK;
#else
	errno = EAGAIN;
#endif
}



void closeNativeSocket(qintptr socket)
{
#ifdef Q_OS_WIN
	closesocket(static_cast<SOCKET>(socket));
#else
	::close(static_cast<int>(socket));
#endif
}

}



// the C callbacks of the rfbSocketOps table, mapped to the transport via the client data
struct VncClientTransportHooks
{
	static VncClientTransport* transport(rfbClient* client)
	{
		return static_cast<VncClientTransport*>(
			rfbClientGetClientData(client, reinterpret_cast<void*>(qintptr(VncClientTransport::ClientDataTag))));
	}

	static rfbSocket connect(rfbClient* client, const char* hostname, int port)
	{
		const auto instance = transport(client);
		if (instance == nullptr || hostname == nullptr)
		{
			return RFB_INVALID_SOCKET;
		}
		const auto socket = instance->connectToHost(client, hostname, port);
		return socket == VncClientTransport::InvalidSocket ? RFB_INVALID_SOCKET : static_cast<rfbSocket>(socket);
	}

	static int receive(rfbClient* client, char* buffer, unsigned int size)
	{
		const auto instance = transport(client);
		if (instance == nullptr)
		{
			errno = EBADF;
			return -1;
		}
		if (instance->m_socket == nullptr)
		{
			return VncClientTransport::plainReceive(client, buffer, size);
		}
		return instance->receive(buffer, size);
	}

	static rfbBool send(rfbClient* client, const char* buffer, unsigned int size)
	{
		const auto instance = transport(client);
		if (instance == nullptr)
		{
			return FALSE;
		}
		if (instance->m_socket == nullptr)
		{
			return VncClientTransport::plainSend(client, buffer, size) ? TRUE : FALSE;
		}
		return instance->send(client, buffer, size) ? TRUE : FALSE;
	}

	static void close(rfbClient* client)
	{
		// not found with LibVNC 0.9.15 + backport, whose rfbClientCleanup() frees the client data
		// first; the owner calls VncClientTransport::close() then
		const auto instance = transport(client);
		if (instance)
		{
			instance->close();
		}
	}

	static int wait(rfbClient* client, unsigned int microseconds)
	{
		const auto instance = transport(client);
		if (instance == nullptr)
		{
			errno = EBADF;
			return -1;
		}
		if (instance->m_socket == nullptr)
		{
			return VncClientTransport::plainWait(client, microseconds);
		}
		return instance->wait(microseconds);
	}

	static const rfbSocketOps socketOps;
};

const rfbSocketOps VncClientTransportHooks::socketOps = {
	VncClientTransportHooks::connect,
	VncClientTransportHooks::receive,
	VncClientTransportHooks::send,
	VncClientTransportHooks::close,
	VncClientTransportHooks::wait,
};



VncClientTransport::~VncClientTransport()
{
	close();
}



void VncClientTransport::setParameters(const Parameters& parameters)
{
	m_parameters = parameters;
}



void VncClientTransport::install(rfbClient* client)
{
	rfbClientSetClientData(client, reinterpret_cast<void*>(qintptr(ClientDataTag)), this);
	rfbClientSetSocketOps(client, &VncClientTransportHooks::socketOps);
}



void VncClientTransport::close()
{
	if (m_socket)
	{
		m_socket->abort();
		m_socket.reset();
	}

	if (m_plainSocket != InvalidSocket)
	{
		closeNativeSocket(m_plainSocket);
		m_plainSocket = InvalidSocket;
	}
}



bool VncClientTransport::isLocalHostName(const QString& host)
{
	const auto name = host.trimmed();
	return name.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ||
		name.compare(QLatin1String("localhost."), Qt::CaseInsensitive) == 0;
}



bool VncClientTransport::isLoopbackTarget(const QString& host)
{
	if (isLocalHostName(host))
	{
		return true;
	}

	auto name = host.trimmed();
	if (name.startsWith(QLatin1Char('[')) && name.endsWith(QLatin1Char(']')))
	{
		name = name.mid(1, name.size() - 2);
	}

	// 127.0.0.0/8, ::1 and ::ffff:127.x.x.x
	const QHostAddress address(name);
	bool isIpv4 = false;
	const auto ipv4Address = address.toIPv4Address(&isIpv4);
	return address.isLoopback() || (isIpv4 && QHostAddress(ipv4Address).isLoopback());
}



bool VncClientTransport::isNonTlsPeerError(const QString& handshakeErrorString)
{
	// SSL_R_WRONG_VERSION_NUMBER: the first record's version field is not 0x03xx, which a TLS server
	// never sends (OpenSSL 1.1.1 to 4.x); alerts, certificate errors, resets and timeouts differ
	return handshakeErrorString.contains(QLatin1String("wrong version number"), Qt::CaseInsensitive);
}



VncClientTransport::EffectivePolicy VncClientTransport::effectivePolicy(const QString& host) const
{
	EffectivePolicy effectivePolicy{m_parameters.policy};
	const auto mode = m_parameters.policy.mode;

	if (mode == VeyonCore::TlsClientMode::Disabled)
	{
		effectivePolicy.plainOnly = true;
		return effectivePolicy;
	}

	if (m_parameters.verifyLoopbackByOwnCertificate && isLoopbackTarget(host))
	{
		if (m_parameters.ownCertificateSpkiSha256.has_value())
		{
			// the own certificate's key is the only identity a loopback peer can prove (05-tls.md §4.6a)
			TlsClientPolicy loopbackPolicy;
			loopbackPolicy.mode = mode;
			loopbackPolicy.pins = {TlsPin{{}, *m_parameters.ownCertificateSpkiSha256}};
			effectivePolicy.policy = loopbackPolicy;
		}
		else if (mode == VeyonCore::TlsClientMode::Prefer)
		{
			if (m_parameters.localServerTlsDisabled)
			{
				effectivePolicy.plainOnly = true;
			}
			else
			{
				// without own certificate the own server has no host key: it answers with its ephemeral key
				// or without TLS, any other key is not this computer's server (a bare pin that matches no
				// key, so that only the ephemeral key is accepted)
				TlsClientPolicy loopbackPolicy;
				loopbackPolicy.mode = mode;
				loopbackPolicy.pins = {TlsPin{{}, QByteArray{}}};
				effectivePolicy.policy = loopbackPolicy;
			}
		}
		else
		{
			effectivePolicy.error = TlsError::PinMismatch;
		}
	}

	return effectivePolicy;
}



bool VncClientTransport::isOwnServerPlainLegitimate() const
{
	return m_parameters.ownCertificateSpkiSha256.has_value() == false || m_parameters.localServerTlsEnabled == false;
}



bool VncClientTransport::isOwnServerExpectedToSpeakTls(const QString& host) const
{
	// not for a master with TLS disabled, which could never reach its own server then (unlike the
	// guard for pinned hosts, this guard does not apply with ClientMode=Disabled)
	return m_parameters.verifyLoopbackByOwnCertificate && isLoopbackTarget(host) &&
		m_parameters.policy.mode != VeyonCore::TlsClientMode::Disabled && isOwnServerPlainLegitimate() == false;
}



bool VncClientTransport::isTargetPinned(const QString& host) const
{
	// a scanned address names no computer: with host pins (bound to certificate names, 05-tls.md §5.7)
	// or a CA, every such host is expected to speak TLS
	if (m_parameters.addressIsAuthoritative == false)
	{
		return m_parameters.policy.hasCaCertificates() ||
			std::any_of(m_parameters.policy.pins.cbegin(), m_parameters.policy.pins.cend(),
						[](const TlsPin& pin) { return pin.host.isEmpty() == false; });
	}

	const auto target = TlsPeerVerifier::normalizedHost(host);
	const auto isIpTarget = target.isEmpty() == false && QHostAddress(target).isNull() == false;
	const auto directoryHostName = isIpTarget ? TlsPeerVerifier::normalizedDirectoryHostName(m_parameters.directoryHostName) : QString{};

	// bare pins (demo, loopback) are per connection and say nothing about the host
	return std::any_of(m_parameters.policy.pins.cbegin(), m_parameters.policy.pins.cend(), [&](const TlsPin& pin) {
		return pin.host.isEmpty() == false &&
			((target.isEmpty() == false && pin.host == target) ||
			 (directoryHostName.isEmpty() == false && pin.host == directoryHostName));
	});
}



qintptr VncClientTransport::connectToHost(rfbClient* client, const char* hostname, int port)
{
	close();

	// "localhost" is never resolved: whatever it resolves to is not necessarily this computer
	const auto host = isLocalHostName(QString::fromUtf8(hostname)) ? QHostAddress(QHostAddress::LocalHost).toString() : QString::fromUtf8(hostname);
	if (host.isEmpty())
	{
		// no implicit "localhost" (e.g. getaddrinfo() of libvncclient on Windows)
		vDebug() << "no host to connect to";
		setState(State::Unknown, TlsError::None);
		return InvalidSocket;
	}
	const auto hostData = host.toUtf8();
	hostname = hostData.constData();
	m_ownServerExpectsTls = isOwnServerExpectedToSpeakTls(host);
	m_targetIsPinned = m_wasTlsVerified || m_ownServerExpectsTls || isTargetPinned(host);
	m_isOwnComputerTarget = m_parameters.verifyLoopbackByOwnCertificate && isLoopbackTarget(host);
	const auto effective = effectivePolicy(host);
	const auto required = effective.policy.mode == VeyonCore::TlsClientMode::Required;

	if (effective.error != TlsError::None)
	{
		return fail(effective.error, QStringLiteral("no own host certificate for loopback target"));
	}

	if (effective.plainOnly)
	{
		return connectPlain(client, hostname, port, effective.plainState);
	}

	// Required accepts verified peers only (05-tls.md §4.6), which needs a CA or pins
	if (required && effective.policy.hasTrustAnchor() == false)
	{
		return fail(TlsError::UntrustedCa, QStringLiteral("TLS/ClientMode=Required without CA or pins"));
	}

	if (VeyonCore::isTlsAvailable() == false)
	{
		if (required)
		{
			return fail(TlsError::HandshakeFailed, QStringLiteral("TLS backend not available"));
		}
		vWarning() << "tls: backend not available, connecting to" << host << "without TLS";
		return connectPlain(client, hostname, port, State::PlainFallback);
	}

	// an ephemeral key proves nothing, so it is accepted only where nothing else is expected: not for a
	// pinned target, a scanned address with host pins or a CA, a host that was verified before or this
	// computer's server with its host key (all in m_targetIsPinned)
	auto policy = effective.policy;
	policy.acceptEphemeralHostKey = m_parameters.acceptEphemeralHostKey &&
		policy.mode == VeyonCore::TlsClientMode::Prefer && m_targetIsPinned == false;

	switch (connectTls(client, host, port, policy))
	{
	case PeerKind::Tls:
		return m_socket->socketDescriptor();
	case PeerKind::Plain:
		if (required)
		{
			return fail(TlsError::TlsRequiredPeerPlain, QStringLiteral("peer speaks plain RFB only"));
		}
		vDebug() << "tls:" << host << "speaks plain RFB only, reconnecting without TLS";
		return connectPlain(client, hostname, port, State::PlainFallback);
	case PeerKind::Failed:
		break;
	}

	return InvalidSocket;
}



qintptr VncClientTransport::connectPlain(rfbClient* client, const char* hostname, int port, State state)
{
	const auto socket = plainConnect(client, hostname, port);
	if (socket == InvalidSocket)
	{
		setState(State::Unknown, TlsError::None);
		return InvalidSocket;
	}

	m_plainSocket = socket;
	setState(state, TlsError::None);

	return m_plainSocket;
}



VncClientTransport::PeerKind VncClientTransport::connectTls(rfbClient* client, const QString& host, int port,
															const TlsClientPolicy& policy)
{
	m_socket = std::make_unique<QSslSocket>();
	// directly like libvncclient's own sockets: a system or application proxy (e.g. a school's web
	// proxy, WPAD) would decide where the connection goes or refuse the port
	m_socket->setProxy(QNetworkProxy::NoProxy);
	m_socket->setReadBufferSize(ReadBufferSize);

	auto configuration = m_socket->sslConfiguration();
	configuration.setProtocol(QSsl::TlsV1_3OrLater);
	m_socket->setSslConfiguration(configuration);

	auto targetHost = host;
	if (targetHost.startsWith(QLatin1Char('[')) && targetHost.endsWith(QLatin1Char(']')))
	{
		targetHost = targetHost.mid(1, targetHost.size() - 2);
	}

	m_socket->connectToHost(targetHost, quint16(port));
	if (m_socket->waitForConnected(client->connectTimeout > 0 ? client->connectTimeout * 1000 : DefaultConnectTimeout) == false)
	{
		vDebug() << "tls: could not connect to" << host << m_socket->errorString();
		m_socket.reset();
		setState(State::Unknown, TlsError::None);
		return PeerKind::Failed;
	}

	// (a) a plain-only server sends its banner right after the TCP connect; a TLS server waits for the
	// ClientHello
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	// only what has already arrived is looked at, (b) covers a later banner
	(void)m_socket->waitForReadyRead(0);
#else
	// (b) needs the alert signals of Qt 6, so wait for the banner of a 4.11 server for a moment (costs
	// this delay per TLS connect)
	QDeadlineTimer bannerDeadline(Qt5BannerTimeout);
	while (m_socket->bytesAvailable() < RfbBannerPrefixLength && bannerDeadline.hasExpired() == false &&
		   m_socket->waitForReadyRead(int(bannerDeadline.remainingTime())))
	{
	}
#endif
	const auto firstBytes = m_socket->peek(RfbBannerPrefixLength);
	const auto firstBytesArePlainRfb = QByteArray(RfbBannerPrefix).startsWith(firstBytes);
	if (firstBytes.size() == RfbBannerPrefixLength && firstBytesArePlainRfb)
	{
		m_socket->abort();
		m_socket.reset();
		return PeerKind::Plain;
	}

	// the verifier decides inside the handshake; nothing is read or written before its result
	auto result = std::make_shared<std::optional<TlsPeerVerifier::Result>>();
	TlsPeerVerifier(policy).attach(m_socket.get(), verificationTarget(targetHost, policy),
								   [result](const TlsPeerVerifier::Result& verificationResult) {
		*result = verificationResult;
	});

	// (b) below needs to know whether TLS records were exchanged: OpenSSL reports "wrong version number"
	// also for a non-TLS record after a TLS one, but sends a protocol_version alert then (none for the
	// first record)
	auto alertExchanged = std::make_shared<bool>(false);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	QObject::connect(m_socket.get(), &QSslSocket::alertSent, m_socket.get(), [alertExchanged]() { *alertExchanged = true; });
	QObject::connect(m_socket.get(), &QSslSocket::alertReceived, m_socket.get(), [alertExchanged]() { *alertExchanged = true; });
	const auto canDetectTlsRecords = true;
#else
	// no alert signals: only fall back if the peer's first bytes were seen before the handshake
	const auto canDetectTlsRecords = firstBytes.isEmpty() == false;
#endif

	m_socket->startClientEncryption();
	const auto encrypted = m_socket->waitForEncrypted(m_parameters.handshakeTimeout);

	const auto required = policy.mode == VeyonCore::TlsClientMode::Required;
	if (encrypted && result->has_value() && (*result)->status != TlsPeerVerifier::Status::Rejected &&
		((*result)->isVerified() || required == false))
	{
		const auto status = (*result)->status;
		const auto state = status == TlsPeerVerifier::Status::Verified ? State::TlsVerified :
			status == TlsPeerVerifier::Status::Ephemeral			   ? State::TlsEphemeral :
																		 State::TlsUnverified;
		vDebug() << "tls: connected to" << host << state << (*result)->reason;
		setState(state, TlsError::None, (*result)->verifiedName);
		return PeerKind::Tls;
	}

	const auto handshakeError = m_socket->errorString();
	// a socket rejected on encrypted() has its signals blocked until a queued abort, which is dropped
	// together with the socket
	m_socket->abort();
	m_socket.reset();

	// a peer accepted in sslErrors() whose handshake fails afterwards is a handshake failure as well
	const auto rejected = result->has_value() && (*result)->status == TlsPeerVerifier::Status::Rejected;
	auto error = rejected ? (*result)->error : TlsError::HandshakeFailed;
	if (rejected && (*result)->peerKeyIsEphemeral && m_ownServerExpectsTls)
	{
		// this computer's server without its host key
		error = TlsError::LocalServerWithoutTls;
	}
	if (encrypted && result->has_value() && (*result)->status == TlsPeerVerifier::Status::Unverified)
	{
		// Required with an unverified peer (not reached with the check in connectToHost())
		error = TlsError::UntrustedCa;
	}
	// no verification of a received certificate took place
	const auto noCertificateVerified = result->has_value() == false || (rejected && error == TlsError::HandshakeFailed);

	// (b) the handshake failed on the peer's first record, which was not TLS: a plain-only server whose
	// banner arrived after the check above (never after a TLS record, alert or certificate)
	if (encrypted == false && error == TlsError::HandshakeFailed && noCertificateVerified && firstBytesArePlainRfb &&
		canDetectTlsRecords && *alertExchanged == false && isNonTlsPeerError(handshakeError))
	{
		return PeerKind::Plain;
	}

	fail(error, rejected || error == TlsError::UntrustedCa ? (*result)->reason : handshakeError);

	return PeerKind::Failed;
}



TlsPeerVerifier::Target VncClientTransport::verificationTarget(const QString& host, const TlsClientPolicy& policy) const
{
	TlsPeerVerifier::Target target{host};
	target.addressIsAuthoritative = m_parameters.addressIsAuthoritative;

	const QHostAddress address(host);
	if (address.isNull() || m_parameters.addressIsAuthoritative == false)
	{
		return target;
	}

	target.directoryHostName = m_parameters.directoryHostName;

	if (policy.hasCaCertificates() &&
		policy.ipTargetPolicy == VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithReverseDnsHostname)
	{
		// forward-confirmed reverse DNS name (05-tls.md §5.2), only for this opt-in policy
		const auto reverseName = QHostInfo::fromName(host).hostName();
		if (reverseName.isEmpty() == false && QHostAddress(reverseName).isNull() &&
			QHostInfo::fromName(reverseName).addresses().contains(address))
		{
			target.confirmedReverseDnsHostName = reverseName;
		}
	}

	return target;
}



void VncClientTransport::reportFailure(TlsError error)
{
	vWarning() << "tls:" << tlsErrorCode(error);
	setState(State::Failed, error);
}



bool VncClientTransport::allowsLogonCredentials(State state, const TlsClientPolicy& policy)
{
	switch (policy.credentialPolicy)
	{
	case VeyonCore::TlsCredentialPolicy::Always:
		return true;
	case VeyonCore::TlsCredentialPolicy::Auto:
		return state == State::TlsVerified || policy.hasTrustAnchor() == false;
	case VeyonCore::TlsCredentialPolicy::Never:
		break;
	}

	return state == State::TlsVerified;
}



bool VncClientTransport::allowsLogonCredentials() const
{
	const auto state = this->state();
	// only where plain is legitimate: with ClientMode=Disabled the guard is off, but an own server with
	// TLS is not a reason to send the password over plain
	if (m_isOwnComputerTarget && (state == State::Plain || state == State::PlainFallback || state == State::TlsEphemeral) &&
		isDowngradeSuspected() == false && isOwnServerPlainLegitimate())
	{
		return true;
	}

	return allowsLogonCredentials(state, m_parameters.policy);
}



QByteArray VncClientTransport::peerSpkiSha256() const
{
	if (m_socket == nullptr || m_socket->isEncrypted() == false)
	{
		return {};
	}

	return TlsPeerVerifier::spkiSha256(m_socket->peerCertificate());
}



QString VncClientTransport::verifiedName() const
{
	QMutexLocker locker(&m_verifiedNameMutex);
	return m_verifiedName;
}



qintptr VncClientTransport::fail(TlsError error, const QString& reason)
{
	vWarning() << "tls: connection failed:" << tlsErrorCode(error) << reason;
	setState(State::Failed, error);
	return InvalidSocket;
}



void VncClientTransport::setState(State state, TlsError error, const QString& verifiedName)
{
	bool verifiedNameChanged = false;
	{
		QMutexLocker locker(&m_verifiedNameMutex);
		verifiedNameChanged = m_verifiedName != verifiedName;
		m_verifiedName = verifiedName;
	}
	if (state == State::TlsVerified)
	{
		m_wasTlsVerified = true;
	}
	const auto previous = m_stateAndError.exchange(packedStateAndError(state, error));
	// also for a reconnect from one verified peer to another (e.g. a reassigned address)
	if ((previous != packedStateAndError(state, error) || verifiedNameChanged) && m_stateChangedHandler)
	{
		m_stateChangedHandler();
	}
}



void VncClientTransport::resumeDecryption()
{
	// with a full read buffer QSslSocket stops decrypting and resumes through a queued call after a
	// read; this thread has no event loop, and waitForReadyRead() only waits for new network data
	if (m_socket->bytesAvailable() <= 0 && m_socket->encryptedBytesAvailable() > 0)
	{
		// the queued call is posted only by a read that the buffer could not satisfy completely, which the
		// last read need not have been; peeking at the empty buffer makes sure it is posted
		char byte = 0;
		m_socket->peek(&byte, 1);
		QCoreApplication::sendPostedEvents(m_socket.get(), QEvent::MetaCall);
	}
}



int VncClientTransport::receive(char* buffer, unsigned int size)
{
	resumeDecryption();

	if (m_socket->bytesAvailable() <= 0 && m_socket->state() == QAbstractSocket::ConnectedState)
	{
		// process what arrived meanwhile without blocking; libvncclient waits via wait() otherwise
		(void)m_socket->waitForReadyRead(0);
	}

	if (m_socket->bytesAvailable() > 0)
	{
		return int(m_socket->read(buffer, qint64(size)));
	}

	if (m_socket->state() != QAbstractSocket::ConnectedState)
	{
		// closed by the peer, or aborted after a TLS error
		return 0;
	}

	setWouldBlock();
	return -1;
}



bool VncClientTransport::send(rfbClient* client, const char* buffer, unsigned int size)
{
	qint64 written = 0;
	while (written < qint64(size))
	{
		const auto result = m_socket->write(buffer + written, qint64(size) - written);
		if (result < 0)
		{
			return false;
		}
		written += result;
	}

	// blocking like libvncclient's default write
	const auto timeout = client->readTimeout > 0 ? client->readTimeout * 1000 : -1;
	while (m_socket->bytesToWrite() > 0 || m_socket->encryptedBytesToWrite() > 0)
	{
		if (m_socket->waitForBytesWritten(timeout) == false)
		{
			return false;
		}
	}

	return true;
}



int VncClientTransport::wait(unsigned int microseconds)
{
	resumeDecryption();

	// decrypted data that is already buffered does not make the socket readable; libvncclient's own
	// buffer is not reported (as with the default transport, libvncserver commit 30860286)
	if (m_socket->bytesAvailable() > 0 || m_socket->state() != QAbstractSocket::ConnectedState)
	{
		// a closed socket is readable: the next receive() reports the end of the stream
		return 1;
	}

	if (m_socket->waitForReadyRead(int(microseconds / 1000)))
	{
		return 1;
	}

	return (m_socket->bytesAvailable() > 0 || m_socket->state() != QAbstractSocket::ConnectedState) ? 1 : 0;
}
