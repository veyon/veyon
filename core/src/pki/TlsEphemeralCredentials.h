// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "TlsHostCredentials.h"

#include <optional>

namespace Veyon::Crypto {
class Certificate;
}

// Ephemeral TLS credentials (05-tls.md §1.7, §8a): an EC P-256 key with a self-signed certificate,
// generated in the process that uses it and kept in memory only. The demo server uses one per demo,
// a Veyon Server without usable host credentials one per process (with the fixed common name
// HostKeyCommonName). Such a key proves no identity and is never pinned.
class VEYON_CORE_EXPORT TlsEphemeralCredentials
{
public:
	// marks the ephemeral key of a Veyon Server without host key; recognised by
	// isEphemeralHostCertificate(), which a 4.12 master accepts for unpinned targets only (05 §5.4)
	static constexpr auto HostKeyCommonName = QLatin1String("Veyon Ephemeral Host Key");
	// the clock of a host may be wrong when the key is created (e.g. before NTP synchronised), and
	// the validity of an ephemeral host key is never checked: backdate it and make it long-lived
	static constexpr int HostKeyBackdateSeconds = 7 * 24 * 60 * 60;

	struct Generated
	{
		TlsHostCredentials credentials;
		// "sha256:<hex>" of the certificate's SPKI (Veyon::Crypto::Certificate::spkiFingerprint())
		QString pin;
	};

	// valid from currentTime - backdateSeconds - 5 min for validityDays; currentTime invalid: now
	[[nodiscard]] static std::optional<Generated> generate(const QString& commonName, int validityDays,
														   const QDateTime& currentTime = {}, int backdateSeconds = 0);

	// the ephemeral key of a Veyon Server without usable host credentials
	[[nodiscard]] static std::optional<Generated> generateHostKey(const QDateTime& currentTime = {});

	// a self-signed end-entity certificate with the common name HostKeyCommonName, without names and
	// unsupported critical extensions; anyone can create one, so it only tells a 4.12 server without
	// host key from a plain or misconfigured peer and never raises trust
	[[nodiscard]] static bool isEphemeralHostCertificate(const Veyon::Crypto::Certificate& certificate);
};
