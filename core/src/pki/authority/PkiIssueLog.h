// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHostAddress>
#include <QList>
#include <QStringList>

#include "SecureBuffer.h"

#include <optional>

// One certificate issued by the CA of this host (06-pki.md §11.2). Times are Unix seconds (UTC).
struct PkiIssueLogEntry
{
	enum class State {
		Issued,		// the current certificate of its names
		Superseded, // replaced by a renewal; stays valid until it expires, can't renew any more
		Revoked,	// listed in TLS/RevokedSerials (06-pki.md §11.3)
	};

	// where the names (SANs) came from (06-pki.md §7, §7.1)
	enum class NameSource {
		Directory,
		Dns,
		MulticastDns,
		ReverseDns,
		Admin, // edited by the admin on approval
		Local, // the CA host's own certificate (06-pki.md §11.1)
	};

	qint64 sequence = 0; // strictly increasing order of issuance, unique
	QString serial;		 // normalised: lower-case hex without leading zeros
	QString issuer;		 // SHA-256 (lower-case hex) of the SPKI of the issuing CA
	QString commonName;
	QStringList dnsNames;	 // lower case, LDH, without trailing dot
	QStringList ipAddresses; // QHostAddress::toString() of the IP SANs
	QString spki;			 // SHA-256 (lower-case hex) of the certificate's SPKI
	qint64 notBefore = 0;
	qint64 notAfter = 0;
	qint64 issuedAt = 0;
	State state = State::Issued;
	qint64 stateChangedAt = 0;
	QString approver; // "auto", "renew", "local" or the admin's user name
	NameSource nameSource = NameSource::Directory;
	QString sourceAddress; // IP address of the requester, empty for local issuance

	// at least one DNS name or IP address in common
	bool sharesNameWith(const QStringList& otherDnsNames, const QStringList& otherIpAddresses) const;
	bool sharesNameWith(const PkiIssueLogEntry& other) const
	{
		return sharesNameWith(other.dnsNames, other.ipAddresses);
	}

	static QString stateName(State state);
	static QString nameSourceName(NameSource nameSource);
};



// The issue log of the CA host (06-pki.md §3, §11.2), stored as the secret pki/issueLog:
//   {"v":1,"entries":[{"sequence":1,"serial":"…","issuer":"<64 hex>","commonName":"…",
//     "dnsNames":[…],"ipAddresses":[…],"spki":"<64 hex>","notBefore":…,"notAfter":…,"issuedAt":…,
//     "state":"issued|superseded|revoked","stateChangedAt":…,"approver":"…",
//     "nameSource":"directory|dns|mdns|ptr|admin|local","sourceAddress":"…"}, …]}
// The parser is strict (exact members, types, ranges, unique serials and sequence numbers, sorted
// by sequence): a damaged log is refused, never replaced by an empty one, because an empty log
// would let superseded keys renew (06-pki.md §9, T-PKI-05).
class PkiIssueLog
{
public:
	static constexpr int Version = 1;
	static constexpr qsizetype MaximumEncodedSize = 8 * 1024 * 1024;
	static constexpr int MaximumEntries = 16384;
	static constexpr int MaximumNamesPerEntry = 32;
	static constexpr int MaximumApproverLength = 256;
	static constexpr qint64 RetentionSeconds = 180LL * 24 * 60 * 60;
	// usagePercent() from which the enrollment server and the CLI warn
	static constexpr int WarningUsagePercent = 75;

	[[nodiscard]] static std::optional<PkiIssueLog> parse(Veyon::Crypto::ByteView json);
	QByteArray toJson() const;

	const QList<PkiIssueLogEntry>& entries() const
	{
		return m_entries;
	}

	bool isEmpty() const
	{
		return m_entries.isEmpty();
	}

	const PkiIssueLogEntry* entry(const QString& serial) const;
	PkiIssueLogEntry* entry(const QString& serial);

	// the most recently issued entry sharing a name with the given names (any state)
	const PkiIssueLogEntry* latestEntryForNames(const QStringList& dnsNames, const QStringList& ipAddresses) const;
	// all entries sharing a name with the given names
	QList<PkiIssueLogEntry*> entriesForNames(const QStringList& dnsNames, const QStringList& ipAddresses);

	// newest issuedAt of all entries, 0 for an empty log
	qint64 newestIssueTime() const;

	// how full the log is (0..100): the larger of its entries and its encoded size relative to
	// MaximumEntries and MaximumEncodedSize; nothing is issued any more at 100
	int usagePercent() const;

	// appends the entry with the next sequence number; false if the log is full or the serial exists
	bool append(PkiIssueLogEntry newEntry);

	// removes entries RetentionSeconds after their notAfter (06-pki.md §3: superseded and revoked
	// ones, and expired issued ones, which no longer block a name); returns the number of removed
	// entries
	int applyRetention(qint64 now);

	// removes the superseded entries sharing a name with the given names; returns them
	QList<PkiIssueLogEntry> removeSupersededEntries(const QStringList& dnsNames, const QStringList& ipAddresses);

	// lower-case hex without leading zeros (TlsClientPolicy::normalizedSerialNumber() without
	// separators); empty for anything else
	static QString normalizedSerial(const QString& serial);
	// lower case without one trailing dot; empty if not a valid LDH name (06-pki.md §7 step 1)
	static QString normalizedDnsName(const QString& name);
	// canonical text form (QHostAddress::toString()); empty if not an IPv4/IPv6 address without
	// scope id
	static QString normalizedIpAddress(const QString& address);

private:
	QList<PkiIssueLogEntry> m_entries;
};
