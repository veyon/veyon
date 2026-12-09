// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "TlsHostCredentials.h"
#include "TlsServerPolicy.h"
#include "VncClientTransport.h"

#include <optional>

// TLS of the demo (05-tls.md §8a): the demo server uses an ephemeral key generated on the demo host,
// whose SPKI pin travels to the master through the authenticated Veyon connection and from there to
// the demo clients. This class holds the key generation and the transport decisions of the demo
// server, the master and the demo client.
class DemoTls
{
public:
	static constexpr int CertificateValidityDays = 1;

	// why the demo server did not start, reported to the master (wire values)
	enum class ServerError {
		None,
		KeyGenerationFailed,
		TlsRequiredWithoutKey, // TLS/ServerMode=Required on the demo host but no key requested
		ListenFailed,
		RunningWithoutTls, // already started without a key for a request over a plain connection
	};

	// what the master does before starting the demo clients
	enum class StartAction {
		WaitForTransport, // no transport decision for the demo server host yet
		RequestPin,		  // TLS: start the demo clients once the demo server reported its pin
		StartPlain,		  // plain connection (TLS disabled on purpose): plain demo
		Refuse,			  // plain connection and TLS/ClientMode=Required
	};

	struct ServerCredentials
	{
		TlsHostCredentials credentials;
		// "sha256:<hex>" of the certificate's SPKI (Veyon::Crypto::Certificate::spkiFingerprint())
		QString pin;
	};

	// ephemeral EC P-256 key and a self-signed certificate (valid from currentTime - 5 min to
	// currentTime + 24 h), kept in memory only; currentTime invalid: now
	[[nodiscard]] static std::optional<ServerCredentials> generateServerCredentials(const QDateTime& currentTime = {});

	// the policy of the demo server's listener: with credentials Required if configuredPolicy requires
	// TLS or all demo clients get the pin (pinnedClientsOnly: started by a 4.12 master or the WebAPI),
	// otherwise Optional (demo clients without pin, e.g. started by veyon-cli, connect plain); without
	// credentials plain, unset if configuredPolicy requires TLS (the demo server must not start)
	[[nodiscard]] static std::optional<TlsServerPolicy> serverPolicy(const TlsServerPolicy& configuredPolicy,
																	 const ServerCredentials* credentials,
																	 bool pinnedClientsOnly = false);

	[[nodiscard]] static StartAction startAction(TransportState demoServerTransportState, VeyonCore::TlsClientMode clientMode);

	// the policy of a demo client's connection: with a pin TLS is required and only that key is
	// accepted (no name check); without a pin plain, unset if clientMode requires TLS or the pin is
	// malformed (the demo client must not connect)
	[[nodiscard]] static std::optional<TlsClientPolicy> clientPolicy(const QString& pin, VeyonCore::TlsClientMode clientMode);
};
