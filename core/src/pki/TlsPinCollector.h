// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>
#include <QStringList>

#include "TlsClientPolicy.h"

#include <atomic>

// Collecting pins for TLS/PinnedFingerprints (05-tls.md §5.5, 06-pki.md §12, `veyon-cli tls pins
// collect`): connects to computers, records the key of the certificate each one presents and
// compares it with the configured pins. This is the administrator's deliberate trust-on-first-use;
// nothing here accepts or writes a pin, the caller does after explicit confirmation.
class VEYON_CORE_EXPORT TlsPinCollector
{
	Q_DECLARE_TR_FUNCTIONS(TlsPinCollector)
public:
	static constexpr int DefaultTimeout = 10000;
	static constexpr int CancelCheckInterval = 50;

	enum class State {
		New,		 // no pin for the host yet
		Matches,	 // the configured pin matches
		Differs,	 // a pin exists, the key differs (reinstalled computer, or an attacker)
		Conflict,	 // name or key ambiguous (e.g. cloned images, key pinned for another host), never accepted
		Unusable,	 // a key that is never pinned (ephemeral key, CA certificate, unsupported critical extension)
		NoTls,		 // reachable, but no TLS (Veyon 4.11 or TLS/ServerMode=Disabled)
		Unreachable, // no connection or TLS handshake failure
	};

	enum class CertificateKind {
		Unknown,
		SelfSigned,
		CaIssued,
		Ephemeral, // the ephemeral key of a server without host key (TlsEphemeralCredentials)
	};

	struct VEYON_CORE_EXPORT Entry
	{
		// connect target as given (DNS name or IP address)
		QString host;
		// the address the connection went to (normalised), to recognise one computer given by several names
		QString peerAddress = {};
		// the name the directory shows for a host with a non-authoritative address (e.g. a scan or PTR
		// name), for display only
		QString directoryName = {};
		// host of the pin entry: the normalised target, or for addresses that don't identify the
		// computer (05-tls.md §5.7) the expected name, which the certificate must contain; empty if unusable
		QString pinHost = {};
		QByteArray spkiSha256 = {};
		CertificateKind kind = CertificateKind::Unknown;
		// normalised DNS names of the certificate
		QStringList certificateNames = {};
		State state = State::Unreachable;
		// false: shown, but never written (e.g. non-authoritative hosts of a whole location)
		bool acceptable = true;
		// false: may be accepted, but the administrator has to check it (e.g. a pin for an address of
		// a network range without a name)
		bool checkedByDefault = true;
		QString message = {};

		// "sha256:<hex>"
		QString fingerprint() const;
		// "<pinHost>=sha256:<hex>"
		QString pinEntry() const;
	};

	// a computer to probe
	struct VEYON_CORE_EXPORT Target
	{
		QString host;
		bool addressIsAuthoritative = true;
		// non-authoritative addresses: the name given on the command line (empty for location members)
		QString expectedName = {};
		// display only (e.g. the scan or PTR name of a discovered host)
		QString directoryName = {};
		// given on the command line (not a member of a location)
		bool explicitlyListed = true;
	};

	// targets in argument order, each address once; a computer given explicitly replaces a location
	// member with the same address, whatever the order of the arguments; names that don't normalise
	// are kept as given (probe() reports them as invalid)
	[[nodiscard]] static QList<Target> uniqueTargets(const QList<Target>& targets);

	// connects to host:port with TLS (no verification) and returns the presented key, bound to the
	// normalised target; a set cancel flag ends the waits within CancelCheckInterval
	[[nodiscard]] static Entry probe(const QString& host, int port, int timeout = DefaultTimeout,
									 const std::atomic_bool* cancelled = nullptr);

	// for a non-authoritative address (05-tls.md §5.7): binds the pin to expectedName (the name the
	// administrator gave), which the certificate must contain (else Conflict); without an expected
	// name (e.g. hosts of a whole location) the entry is shown but not acceptable
	static void bindToCertificateName(Entry& entry, const QString& expectedName, const QString& directoryName);

	// sets the state of every probed entry against the configured pins; ambiguous names and keys
	// (several keys for one pin host, one key at several addresses, a key pinned for another host)
	// become Conflict
	static void classify(QList<Entry>& entries, const QList<TlsPin>& configuredPins);

	// configuredEntries with the pins of the accepted entries added, replacing all others for the same host
	[[nodiscard]] static QStringList updatedPinEntries(const QStringList& configuredEntries, const QList<Entry>& acceptedEntries);

	// for terminal output of strings from the directory or the network (host, directory name,
	// messages): control characters (e.g. escape sequences) replaced by '?'
	[[nodiscard]] static QString printable(const QString& text);

	[[nodiscard]] static QString stateName(State state);
	[[nodiscard]] static QString kindName(CertificateKind kind);
};
