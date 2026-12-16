// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>

#include "TlsClientPolicy.h"
#include "TlsError.h"
#include "TlsPeerVerifier.h"

#include <atomic>

// Connection test of the harden dialog (09-ui.md §4): a TLS handshake with the Veyon Server of a
// computer, verified like Veyon Master with TLS/ClientMode=Required would verify it (05-tls.md
// §5), without authentication and without application data. The connection steps are the ones of
// TlsPinCollector::probe(); the peer is verified by TlsPeerVerifier::attach().
class VEYON_CORE_EXPORT TlsVerificationProbe
{
	Q_DECLARE_TR_FUNCTIONS(TlsVerificationProbe)
public:
	static constexpr int DefaultTimeout = 3000;
	static constexpr int MaximumParallelProbes = 16;
	static constexpr int CancelCheckInterval = 50;

	enum class State {
		Verified,
		Rejected, // TLS, but the identity is not verified (error, e.g. untrusted-ca, name-mismatch) or the
		// handshake failed after the connection was established
		NoTls,		 // plain only (Veyon 4.11 or TLS/ServerMode=Disabled)
		Unreachable, // no connection
		TimedOut,	 // connected, but the TLS handshake didn't complete in time (not verified)
	};

	struct Result
	{
		QString host;
		State state = State::Unreachable;
		TlsError error = TlsError::None;
		// translated: the TLS error message (05-tls.md §5.4) or the socket error
		QString message = {};
	};

	// the policy of the configuration with TLS/ClientMode=Required (what the harden dialog sets)
	[[nodiscard]] static TlsClientPolicy requiredPolicy(const VeyonConfiguration& configuration);

	// connects to target.host:port; a set cancel flag ends the waits within CancelCheckInterval
	[[nodiscard]] static Result probe(const TlsPeerVerifier::Target& target, int port, const TlsClientPolicy& policy,
									  int timeout = DefaultTimeout, const std::atomic_bool* cancelled = nullptr);

	[[nodiscard]] static QString stateName(State state);
};
