// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>
#include <QObject>

#include "pki/TlsClientPolicy.h"
#include "pki/TlsError.h"
#include "pki/TlsPeerVerifier.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class QSslSocket;

using rfbClient = struct _rfbClient;

// Transport of a libvncclient connection (05-tls.md §4, master side): installed as the socket
// transport of an rfbClient (rfbClientSetSocketOps()), it connects to the target with TLS,
// verifies the peer with TlsPeerVerifier and only then hands the connection to libvncclient. It
// decides between TLS and plain RFB per TlsClientPolicy::mode (§4.6):
// - Disabled: plain, libvncclient's default socket functions.
// - Prefer: TLS; a plain-only peer (4.11 server or ServerMode=Disabled) is detected before or by
//   the handshake and gets one new plain TCP connection (PlainFallback). Any other handshake or
//   verification failure fails the connection, there is never a fallback after it.
// - Required: TLS with an accepted verification result only; nothing reaches libvncclient otherwise.
// Loopback targets are verified by the pin of this computer's own host certificate (§4.6a).
//
// One instance per VncConnection, used in its thread only, except for state() and error(), which
// may be read from any thread. The QSslSocket is used with its blocking API (libvncclient I/O is
// blocking anyway), so it needs no event loop.
class VEYON_CORE_EXPORT VncClientTransport
{
	Q_GADGET
public:
	enum class State {
		Unknown, // no transport decision yet, e.g. before the first connect or when the host is unreachable
		Plain,
		TlsUnverified,
		TlsVerified,
		PlainFallback,
		// TLS with the ephemeral key of a server without host key (TlsEphemeralCredentials): encrypted,
		// but the identity can never be verified
		TlsEphemeral,
		Failed,
	};
	Q_ENUM(State)

	static constexpr int ClientDataTag = 0x7c5a1105;
	static constexpr int DefaultHandshakeTimeout = 10000;
	// decrypted data buffered by the TLS socket at most: a peer that floods data while the master
	// waits for a write (send() reads meanwhile) can't make it buffer more; libvncclient drains it
	static constexpr qint64 ReadBufferSize = 4 * 1024 * 1024;
	static constexpr qintptr InvalidSocket = -1;

	struct Parameters
	{
		TlsClientPolicy policy = {};
		// verify loopback targets by ownCertificateSpkiSha256 instead of the policy's trust anchors
		// (for the policy from the configuration; a per-connection policy, e.g. the demo pin, applies
		// to loopback targets as well)
		bool verifyLoopbackByOwnCertificate = true;
		// SPKI SHA-256 of this computer's host certificate; unset if there is none
		std::optional<QByteArray> ownCertificateSpkiSha256 = {};
		// this computer's Veyon Server speaks TLS with that certificate
		// (TlsHostCredentials::isLocalServerTlsEnabled()), so a loopback target answering in plain RFB
		// is not that server (downgrade guard); otherwise plain loopback is legitimate
		bool localServerTlsEnabled = false;
		// this computer's Veyon Server has TLS/ServerMode=Disabled, so a loopback target without own
		// certificate is connected in plain right away
		bool localServerTlsDisabled = false;
		// a server without host key may answer with its ephemeral key (TlsEphemeral) where no pin
		// applies, with ClientMode=Prefer only; false for per-connection policies (e.g. the demo pin)
		bool acceptEphemeralHostKey = true;
		// IP targets: the host name the directory associates with the address (05-tls.md §5.1/§5.2)
		QString directoryHostName = {};
		// false for addresses of a directory that found the host by scanning (05-tls.md §5.7): the
		// peer is identified by its certificate, see verifiedName()
		bool addressIsAuthoritative = true;
		int handshakeTimeout = DefaultHandshakeTimeout;
	};

	VncClientTransport() = default;
	~VncClientTransport();

	VncClientTransport(const VncClientTransport&) = delete;
	VncClientTransport& operator=(const VncClientTransport&) = delete;

	// used by the next connect
	void setParameters(const Parameters& parameters);

	// after rfbGetClient(): registers this transport in the client's data and as its socket transport
	void install(rfbClient* client);

	// releases the connection, idempotent; rfbClientCleanup() of the bundled libvncclient calls it via
	// the close hook, but LibVNC 0.9.15 with the socket ops backport frees the client data first (the
	// transport can't be found there), so owners call it after rfbClientCleanup() as well
	void close();

	State state() const
	{
		return stateAndError().first;
	}

	TlsError error() const
	{
		return stateAndError().second;
	}

	// both from one write, so that a reader never pairs a new state with the previous error
	std::pair<State, TlsError> stateAndError() const
	{
		const auto value = m_stateAndError.load();
		return {State(value >> 32), TlsError(value & 0xffffffff)};
	}

	// downgrade guard (05-tls.md §6b): the connection is plain although an administrator pinned the
	// target (TLS/PinnedFingerprints entry for its address or directory DNS name; for a
	// non-authoritative address: any host pin or a CA), which therefore is expected to speak TLS, or
	// although the target is this computer's server with TLS (Parameters::localServerTlsEnabled), or
	// although this transport was TlsVerified before (sticky for its lifetime: a host does not stop
	// speaking TLS within a session, 05-tls.md §6b); no credentials (KeyFile, Logon) must be sent then
	bool isDowngradeSuspected() const
	{
		const auto state = this->state();
		return m_targetIsPinned && (state == State::Plain || state == State::PlainFallback);
	}

	// the error for isDowngradeSuspected(): LocalServerWithoutTls for this computer's own server,
	// DowngradeSuspected otherwise
	TlsError downgradeError() const
	{
		return m_ownServerExpectsTls ? TlsError::LocalServerWithoutTls : TlsError::DowngradeSuspected;
	}

	// a failure found above the transport, e.g. by the authentication (DowngradeSuspected, CredentialsRefused)
	void reportFailure(TlsError error);

	// TLS, verified or not
	[[nodiscard]] static bool isEncrypted(State state)
	{
		return state == State::TlsVerified || state == State::TlsUnverified || state == State::TlsEphemeral;
	}

	// credential rule (05-tls.md §6) for the logon password of the Logon authentication: always on
	// TlsVerified, otherwise only if the policy allows credentials over a channel without verified
	// server identity (Always, or Auto as long as neither a CA nor pins are configured)
	[[nodiscard]] static bool allowsLogonCredentials(State state, const TlsClientPolicy& policy);

	// credentials sent as arguments inside an established connection (UserLogin, 05-tls.md §7): the
	// same rule, but never without TLS, since they are not encrypted otherwise, and never to a server
	// with an ephemeral key, whose identity can't ever be verified
	[[nodiscard]] static bool allowsCredentialArguments(State state, const TlsClientPolicy& policy)
	{
		return isEncrypted(state) && state != State::TlsEphemeral && allowsLogonCredentials(state, policy);
	}

	// the credential rule for the current connection with the configured policy; a plain connection
	// to this computer's server is exempt where plain is legitimate there (no own certificate, or the
	// server without TLS), as on the server side (connection thread only)
	bool allowsLogonCredentials() const;

	// credential arguments on the current connection with the configured policy (connection thread only)
	bool allowsCredentialArguments() const
	{
		return allowsCredentialArguments(state(), m_parameters.policy);
	}

	// SHA-256 of the SPKI of the certificate the peer presented in the TLS handshake of the current
	// connection (key file authentication bound to the server identity, 05-tls.md §6b); empty
	// without TLS (connection thread only)
	QByteArray peerSpkiSha256() const;

	// TlsVerified with a non-authoritative address: the computer name the certificate proved (to be
	// shown instead of the address); empty otherwise
	QString verifiedName() const;

	// called in the connection thread whenever state() or error() changed
	void setStateChangedHandler(const std::function<void()>& handler)
	{
		m_stateChangedHandler = handler;
	}

	// 127.0.0.0/8, ::1, ::ffff:127.x.x.x (IPv6 also in brackets) and isLocalHostName()
	[[nodiscard]] static bool isLoopbackTarget(const QString& host);
	// localhost, case-insensitive, optional trailing dot; connected as 127.0.0.1 without name resolution
	[[nodiscard]] static bool isLocalHostName(const QString& host);

	// the peer answered the ClientHello with something that is not TLS: OpenSSL rejected the first
	// record before any TLS record was received ("wrong version number", 05-tls.md §4.6 b)
	[[nodiscard]] static bool isNonTlsPeerError(const QString& handshakeErrorString);

private:
	enum class PeerKind {
		Tls,
		Plain,
		Failed,
	};

	struct EffectivePolicy
	{
		TlsClientPolicy policy;
		// plain without trying TLS (Disabled, or Prefer for a loopback target without own certificate
		// whose server has TLS disabled)
		bool plainOnly = false;
		State plainState = State::Plain;
		TlsError error = TlsError::None;
	};

	EffectivePolicy effectivePolicy(const QString& host) const;
	bool isTargetPinned(const QString& host) const;
	// this computer's server speaks TLS with the own certificate (05-tls.md §4, WP7 details)
	bool isOwnServerExpectedToSpeakTls(const QString& host) const;
	// plain is legitimate for this computer's server: no own certificate, or the server without TLS
	bool isOwnServerPlainLegitimate() const;

	qintptr connectToHost(rfbClient* client, const char* hostname, int port);
	qintptr connectPlain(rfbClient* client, const char* hostname, int port, State state);
	PeerKind connectTls(rfbClient* client, const QString& host, int port, const TlsClientPolicy& policy);
	TlsPeerVerifier::Target verificationTarget(const QString& host, const TlsClientPolicy& policy) const;
	qintptr fail(TlsError error, const QString& reason);
	// the verified name belongs to the state: empty for everything but TlsVerified with a
	// non-authoritative address
	void setState(State state, TlsError error, const QString& verifiedName = {});

	void resumeDecryption();
	int receive(char* buffer, unsigned int size);
	bool send(rfbClient* client, const char* buffer, unsigned int size);
	int wait(unsigned int microseconds);

	// plain connections (VncClientTransportUnix.cpp, VncClientTransportWindows.cpp): poll() on Unix, so
	// that descriptors beyond FD_SETSIZE work (libvncclient's own functions use select()); libvncclient's
	// functions on Windows, whose select() has no such limit. The connected socket is non-blocking like
	// one of libvncclient's connect with timeout.
	static qintptr plainConnect(rfbClient* client, const char* hostname, int port);
	static int plainReceive(rfbClient* client, char* buffer, unsigned int size);
	static bool plainSend(rfbClient* client, const char* buffer, unsigned int size);
	// > 0: readable (also the end of the connection), 0: timeout, < 0: error
	static int plainWait(rfbClient* client, unsigned int microseconds);

	// rfbSocketOps, in VncClientTransport.cpp
	friend struct VncClientTransportHooks;

	Parameters m_parameters;

	// TLS connection, or none for a plain connection with libvncclient's socket functions on m_plainSocket
	std::unique_ptr<QSslSocket> m_socket;
	qintptr m_plainSocket = InvalidSocket;

	static quint64 packedStateAndError(State state, TlsError error)
	{
		return (quint64(quint32(state)) << 32) | quint32(error);
	}

	std::atomic<quint64> m_stateAndError{packedStateAndError(State::Unknown, TlsError::None)};
	std::atomic_bool m_targetIsPinned{false};
	// a connection of this transport was TlsVerified (in memory only)
	std::atomic_bool m_wasTlsVerified{false};
	// loopback target verified by the own certificate (configured policy)
	std::atomic_bool m_isOwnComputerTarget{false};
	std::atomic_bool m_ownServerExpectsTls{false};
	mutable QMutex m_verifiedNameMutex;
	QString m_verifiedName;
	std::function<void()> m_stateChangedHandler;
};

using TransportState = VncClientTransport::State;
