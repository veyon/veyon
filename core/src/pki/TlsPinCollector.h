// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "TlsClientPolicy.h"

// Collecting pins for TLS/PinnedFingerprints (05-tls.md §5.5, 06-pki.md §12, `veyon-cli tls pins
// collect`): connects to computers, records the key of the certificate each one presents and
// compares it with the configured pins. This is the administrator's deliberate trust-on-first-use;
// nothing here accepts or writes a pin, the caller does after explicit confirmation.
class VEYON_CORE_EXPORT TlsPinCollector
{
public:
	static constexpr int DefaultTimeout = 10000;

	enum class State {
		New,		 // no pin for the host yet
		Matches,	 // the configured pin matches
		Differs,	 // a pin exists, the key differs (reinstalled computer, or an attacker)
		Conflict,	 // the same name or key appears for several hosts (e.g. cloned images), never accepted
		NoTls,		 // reachable, but no TLS (Veyon 4.11 or TLS/ServerMode=Disabled)
		Unreachable, // no connection or TLS handshake failure
	};

	enum class CertificateKind {
		Unknown,
		SelfSigned,
		CaIssued,
	};

	struct VEYON_CORE_EXPORT Entry
	{
		// connect target as given (DNS name or IP address)
		QString host;
		// host of the pin entry: the normalised target, or for addresses that don't identify the
		// computer (05-tls.md §5.7) the certificate's first DNS name; empty if unusable
		QString pinHost = {};
		QByteArray spkiSha256 = {};
		CertificateKind kind = CertificateKind::Unknown;
		// normalised DNS names of the certificate
		QStringList certificateNames = {};
		State state = State::Unreachable;
		QString message = {};

		// "sha256:<hex>"
		QString fingerprint() const;
		// "<pinHost>=sha256:<hex>"
		QString pinEntry() const;
	};

	// connects to host:port with TLS (no verification) and returns the presented key
	[[nodiscard]] static Entry probe(const QString& host, int port, bool addressIsAuthoritative = true,
									 int timeout = DefaultTimeout);

	// sets state of every probed entry against the configured pins; entries of several hosts with the
	// same pin host or the same key become Conflict
	static void classify(QList<Entry>& entries, const QList<TlsPin>& configuredPins);

	// configuredEntries with the pins of the accepted entries added, replacing those for the same host
	[[nodiscard]] static QStringList updatedPinEntries(const QStringList& configuredEntries, const QList<Entry>& acceptedEntries);

	[[nodiscard]] static QString stateName(State state);
	[[nodiscard]] static QString kindName(CertificateKind kind);
};
