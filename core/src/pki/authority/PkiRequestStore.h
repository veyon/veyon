// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QList>
#include <QStringList>

#include "PkiIssueLog.h"
#include "SecureBuffer.h"

#include <optional>

// An enrollment request of a host (06-pki.md §6, §7.5, §8) as kept on the CA host. Times are Unix
// seconds (UTC).
struct PkiRequest
{
	enum class State {
		Pending,
		Issued,
		Denied,
		Expired,
	};

	enum class Kind {
		New,	 // no certificate for the names yet (06-pki.md §8)
		Replace, // the names have a certificate already, the key differs and there is no proof of the old one
		Renew,	 // renewal of a certificate missing from an incomplete issue log (maintainer decision Q5)
	};

	int number = 0; // short sequence number shown to admins (CLI/configurator), unique
	QString idHash; // SHA-256 (lower-case hex) of the request id known to the requester only
	State state = State::Pending;
	Kind kind = Kind::New;
	QString hostname;		 // claimed by the requester (normalised), unverified for unknown hosts; renewals:
							 // the first DNS name of the certificate (empty if it has none)
	bool known = false;		 // name binding succeeded (06-pki.md §7)
	QStringList dnsNames;	 // derived SANs (known hosts) or the claimed hostname (unknown hosts)
	QStringList ipAddresses; // derived IP SANs
	PkiIssueLogEntry::NameSource nameSource = PkiIssueLogEntry::NameSource::Directory;
	QString sourceAddress;
	QByteArray csr;				 // PEM
	QString spki;				 // SHA-256 (lower-case hex) of the SPKI of the requested key
	QString renewedSerial;		 // Kind::Renew
	QStringList affectedSerials; // Kind::Replace: serials that are revoked on approval (06-pki.md §8)
	qint64 createdAt = 0;
	qint64 stateChangedAt = 0;
	QString approver; // Issued/Denied
	QString serial;	  // Issued
	QByteArray chain; // Issued: PEM chain for the requester, dropped after ChainRetentionSeconds

	bool isFinal() const
	{
		return state != State::Pending;
	}

	static QString stateName(State state);
	static QString kindName(Kind kind);
};



// one-time "reset-host" pre-approval of an admin (06-pki.md §8): the next new/replace request for
// the name of a known host is issued without the pending step
struct PkiPreApproval
{
	QString name; // normalised DNS name or IP address
	QString approver;
	qint64 createdAt = 0;
	qint64 expiresAt = 0;
};



// a successful renewal, kept for the key theft alarm (06-pki.md §9)
struct PkiRenewalRecord
{
	QStringList names; // DNS names and IP addresses of the renewed certificate
	QString sourceAddress;
	qint64 renewedAt = 0;
};



// Enrollment requests of the CA host, stored as the secret pki/requests (scope "pki", 06-pki.md §3):
//   {"v":1,"nextNumber":<int>,"idKey":"<64 hex>",
//    "requests":[{"number":…,"idHash":"<64 hex>","state":"pending|issued|denied|expired",
//                 "kind":"new|replace|renew","hostname":"…","known":<bool>,"dnsNames":[…],
//                 "ipAddresses":[…],"nameSource":"…","sourceAddress":"…","csr":"<PEM>","spki":"<64 hex>",
//                 "renewedSerial":"…","affectedSerials":[…],"createdAt":…,"stateChangedAt":…,
//                 "approver":"…","serial":"…","chain":"<PEM>"}, …],
//    "preApprovals":[{"name":"…","approver":"…","createdAt":…,"expiresAt":…}, …],
//    "renewals":[{"names":[…],"sourceAddress":"…","renewedAt":…}, …]}
// The request id of a key is HMAC-SHA256(idKey, SPKI hash) (first 128 bits, hex), so that a requester
// repeating a request whose response got lost gets the same id again (WP11c F14); the store keeps
// only the hash of the id for the lookup. The store is readable by root/SYSTEM/elevated
// administrators only (scope "pki"), who could compute the ids. The parser is strict (exact members and types, ranges, unique numbers, id hashes
// and keys of pending requests) and fails closed: a damaged store makes enrollment fail instead of
// being replaced by an empty one.
class PkiRequestStore
{
public:
	static constexpr int Version = 1;
	static constexpr qsizetype MaximumEncodedSize = 8 * 1024 * 1024;
	static constexpr int MaximumRequests = 4096;
	static constexpr int MaximumPendingRequests = 256;		  // 06-pki.md §6
	static constexpr int MaximumPendingRequestsPerSource = 4; // 06-pki.md §6
	// per IPv6 /64 or link (prefixKey()): a classroom fits, one prefix can't fill the whole queue
	static constexpr int MaximumPendingRequestsPerPrefix = 64;
	static constexpr int MaximumPreApprovals = 256;
	static constexpr int MaximumRenewalRecords = 4096;
	static constexpr qint64 PendingLifetimeSeconds = 14LL * 24 * 60 * 60; // 06-pki.md §6
	static constexpr qint64 FinalRetentionSeconds = 30LL * 24 * 60 * 60;  // 06-pki.md §15
	static constexpr qint64 ChainRetentionSeconds = 7LL * 24 * 60 * 60;	  // lost responses (WP11c F14)
	static constexpr qint64 PreApprovalLifetimeSeconds = 24LL * 60 * 60;  // 06-pki.md §8
	static constexpr qint64 RenewalRecordSeconds = 24LL * 60 * 60;		  // 06-pki.md §9

	[[nodiscard]] static std::optional<PkiRequestStore> parse(Veyon::Crypto::ByteView json);
	QByteArray toJson() const;

	const QList<PkiRequest>& requests() const
	{
		return m_requests;
	}
	const QList<PkiPreApproval>& preApprovals() const
	{
		return m_preApprovals;
	}
	const QList<PkiRenewalRecord>& renewals() const
	{
		return m_renewals;
	}

	PkiRequest* requestByIdHash(const QString& idHash);
	PkiRequest* requestByNumber(int number);
	// the request of a key (at most one per key)
	PkiRequest* requestBySpki(const QString& spki);

	int pendingCount() const;
	// pending requests of the source address
	int pendingCountForSource(const QString& sourceAddress) const;
	// pending requests of the prefix (prefixKey())
	int pendingCountForPrefix(const QString& prefix) const;

	// the prefix that the per-prefix limits of the enrollment server count (06-pki.md §6), besides
	// the per-address ones (a host chooses its IPv6 interface identifiers freely): the /64 of an
	// IPv6 address ("2001:db8:1:2::/64"), the link of a link-local one ("fe80::/64%eth0"; the
	// scope isn't stored with requests: "fe80::/64" for them), empty for IPv4 (also mapped)
	static QString prefixKey(const QString& sourceAddress, const QString& scopeId = {});

	// adds the request with the next number (returned); removes the oldest final requests if the
	// store is full (count or encoded size); std::nullopt if it is full of pending requests, a
	// pending limit is reached or the request is invalid (idHash and spki unique, a pending request
	// counts against the pending limits)
	[[nodiscard]] std::optional<int> addRequest(PkiRequest request);

	// removes the oldest final requests until the encoded store fits MaximumEncodedSize; false if
	// it does not fit without removing pending requests
	bool shrinkToFit();

	// pending requests expire, final requests are removed after FinalRetentionSeconds, issued chains
	// are dropped after ChainRetentionSeconds, expired pre-approvals and renewal records are removed
	void applyExpiry(qint64 now);

	// replaces an existing pre-approval of the name
	bool addPreApproval(const PkiPreApproval& preApproval);
	// removes and returns the first valid pre-approval of one of the names
	std::optional<PkiPreApproval> takePreApproval(const QStringList& names, qint64 now);

	void addRenewal(const PkiRenewalRecord& record);
	// renewals of one of the names from another source address since `since`
	QList<PkiRenewalRecord> renewalsFromOtherSources(const QStringList& names, const QString& sourceAddress,
													 qint64 since) const;

	// SHA-256 (lower-case hex) of the request id
	static QString idHash(const QString& id);

	// the request id of a key (see above); creates idKey on first use; empty on errors
	QString requestId(const QString& spki);

private:
	int m_nextNumber = 1;
	QString m_idKey; // 64 hex, empty until the first requestId()
	QList<PkiRequest> m_requests;
	QList<PkiPreApproval> m_preApprovals;
	QList<PkiRenewalRecord> m_renewals;
};
