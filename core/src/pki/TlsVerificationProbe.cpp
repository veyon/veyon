// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDeadlineTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QTimer>

#include "TlsVerificationProbe.h"
#include "VncClientTransport.h"

#include <optional>



TlsClientPolicy TlsVerificationProbe::requiredPolicy(const VeyonConfiguration& configuration)
{
	auto policy = TlsClientPolicy::fromConfiguration(configuration);
	policy.mode = VeyonCore::TlsClientMode::Required;
	policy.acceptEphemeralHostKey = false;
	return policy;
}



TlsVerificationProbe::Result TlsVerificationProbe::probe(const TlsPeerVerifier::Target& target, int port,
														 const TlsClientPolicy& policy, int timeout,
														 const std::atomic_bool* cancelled)
{
	Result result{target.host};

	if (TlsPeerVerifier::normalizedHost(target.host).isEmpty())
	{
		result.message = tr("invalid host name");
		return result;
	}

	QSslSocket socket;
	// the computer itself, never a proxy
	socket.setProxy(QNetworkProxy::NoProxy);

	std::optional<TlsPeerVerifier::Result> verification;
	const TlsPeerVerifier verifier(policy);
	verifier.attach(&socket, target, [&verification](const TlsPeerVerifier::Result& verifierResult) {
		verification = verifierResult;
	});

	// waits until the condition holds, the socket fails, the timeout expires or the probe is cancelled
	const auto waitUntil = [&](const auto& condition) {
		if (condition() == false)
		{
			QEventLoop loop;
			const QDeadlineTimer deadline(timeout);
			QTimer step;
			step.setInterval(CancelCheckInterval);
			QObject::connect(&step, &QTimer::timeout, &loop, [&]() {
				if (condition() || deadline.hasExpired() || (cancelled && *cancelled))
				{
					loop.quit();
				}
			});
			QObject::connect(&socket, &QAbstractSocket::connected, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QSslSocket::encrypted, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QAbstractSocket::disconnected, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QAbstractSocket::errorOccurred, &loop, &QEventLoop::quit);
			step.start();
			loop.exec();
		}
		return condition();
	};
	const auto failureMessage = [&]() {
		if (cancelled && *cancelled)
		{
			return tr("cancelled");
		}
		return socket.error() == QAbstractSocket::UnknownSocketError ? tr("Socket operation timed out") : socket.errorString();
	};

	// like VncClientTransport: "localhost" is not resolved
	socket.connectToHost(VncClientTransport::isLocalHostName(target.host) ? QHostAddress(QHostAddress::LocalHost).toString() : target.host,
						 quint16(port));
	if (waitUntil([&]() { return socket.state() == QAbstractSocket::ConnectedState; }) == false)
	{
		result.message = failureMessage();
		return result;
	}

	// a plain-only server sends its banner first (05-tls.md §4.6)
	// (no waitForReadyRead(0): its timeout would replace the error string of a later handshake failure)
	QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
	if (socket.peek(4) == "RFB ")
	{
		result.state = State::NoTls;
		result.error = TlsError::TlsRequiredPeerPlain;
		result.message = tlsErrorMessage(result.error);
		socket.abort();
		return result;
	}

	socket.startClientEncryption();
	waitUntil([&]() { return verification.has_value(); });
	const auto handshakeError = failureMessage();
	const auto handshakeTimedOut = verification.has_value() == false && socket.error() == QAbstractSocket::UnknownSocketError &&
		(cancelled == nullptr || *cancelled == false);
	// the verifier aborts a rejected peer itself; an accepted one is closed here before any data
	socket.abort();

	// as VncClientTransport: a handshake that failed on a record that was not TLS (no certificate
	// verified) is a plain-only server whose banner arrived after the check above
	const auto noCertificateVerified = verification.has_value() == false ||
		(verification->isVerified() == false && verification->error == TlsError::HandshakeFailed);
	if (noCertificateVerified && VncClientTransport::isNonTlsPeerError(handshakeError))
	{
		result.state = State::NoTls;
		result.error = TlsError::TlsRequiredPeerPlain;
		result.message = tlsErrorMessage(result.error);
		return result;
	}

	if (handshakeTimedOut)
	{
		result.state = State::TimedOut;
		result.message = tr("The TLS handshake did not complete in time.");
		return result;
	}

	if (verification.has_value() == false)
	{
		result.message = handshakeError;
		if (cancelled == nullptr || *cancelled == false)
		{
			// connected, but the handshake failed (e.g. connection reset): reached, not verified
			result.state = State::Rejected;
			result.error = TlsError::HandshakeFailed;
		}
		return result;
	}

	if (verification->isVerified())
	{
		result.state = State::Verified;
		return result;
	}

	result.state = State::Rejected;
	// Unverified/Ephemeral can't happen with Required; reported like the master would
	result.error = verification->error == TlsError::None ? TlsError::UntrustedCa : verification->error;
	result.message = tlsErrorMessage(result.error, verification->clockSkewMinutes);
	return result;
}



QString TlsVerificationProbe::stateName(State state)
{
	switch (state)
	{
	case State::Verified: return tr("verified");
	case State::Rejected: return tr("not verified");
	case State::NoTls: return tr("no TLS");
	case State::Unreachable: return tr("unreachable");
	case State::TimedOut: return tr("timed out");
	}

	return {};
}
