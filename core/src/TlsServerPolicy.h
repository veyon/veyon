// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QList>
#include <QSslCertificate>
#include <QSslKey>

#include "VeyonCore.h"

class VeyonConfiguration;

// Configuration of a TlsSniffingServer (05-tls.md §1): the TLS/ServerMode and the server's
// certificate chain (leaf first) and private key. Without credentials (or without a usable TLS
// backend) Optional serves plain connections only and Required refuses every connection.
struct VEYON_CORE_EXPORT TlsServerPolicy
{
	static constexpr int DefaultSniffTimeout = 200;
	// longest time a 4.12 master stays silent after the TCP connect before its ClientHello (a Qt 5
	// master waits that long for the banner of a 4.11 server, VncClientTransport)
	static constexpr int MaximumClientHelloDelay = 100;
	// a server treats a silent client as plain (4.11) only clearly after that delay, or it would
	// serve such a master plain RFB (or close the connection with Required); the margin covers
	// scheduling and network delays
	static constexpr int MinimumSniffTimeout = MaximumClientHelloDelay + 50;
	static constexpr int MaximumSniffTimeout = 2000;
	static constexpr int DefaultHandshakeTimeout = 10000;

	// fail closed: a default-constructed policy refuses every connection
	VeyonCore::TlsServerMode mode = VeyonCore::TlsServerMode::Required;
	QList<QSslCertificate> certificateChain{};
	QSslKey privateKey{};
	int sniffTimeoutMs = DefaultSniffTimeout;
	int handshakeTimeoutMs = DefaultHandshakeTimeout;
	// why there are no credentials, logged instead of a generic reason
	QString missingCredentialsReason{};

	bool hasCredentials() const
	{
		return certificateChain.isEmpty() == false && certificateChain.first().isNull() == false &&
			privateKey.isNull() == false;
	}

	// TLS/ServerMode (fail closed for invalid values) and TLS/SniffTimeoutMs (clamped), no credentials
	[[nodiscard]] static TlsServerPolicy fromConfiguration(const VeyonConfiguration& configuration);

	// Optional without credentials (withheld host key, no service connection, none provisioned, load
	// error) and with a TLS backend: an ephemeral host key (TlsEphemeralCredentials), kept for the
	// lifetime of the process, so that masters still connect with TLS, without being able to verify
	// this computer (05-tls.md §2); Required (fail closed) and Disabled are left unchanged. Returns
	// whether the key was set.
	bool useEphemeralHostKeyIfMissing();

	[[nodiscard]] static int clampedSniffTimeout(int sniffTimeout);

	// the sniff timeout in effect, also for policies set up in code: never below MinimumSniffTimeout
	int effectiveSniffTimeout() const
	{
		return qMax(sniffTimeoutMs, MinimumSniffTimeout);
	}
};
