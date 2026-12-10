// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHostAddress>
#include <QStringList>

#include "DirectoryObject.h"
#include "PkiIssueLog.h"

#include <optional>

// Sources of the name binding: the Veyon directory (through the service's directory broker) and
// the system resolver. Called in the enrollment worker thread; implementations bound their run
// time (timeouts).
class PkiNameResolver
{
public:
	virtual ~PkiNameResolver() = default;

	// all Host objects of the directory (matched locally: the attribute queries of the directories
	// resolve host addresses via DNS, and LDAP can't query DnsHostName); std::nullopt if the
	// directory is unavailable. May be cached for a short time.
	virtual std::optional<DirectoryObjectList> hosts() = 0;
	// A/AAAA records; std::nullopt if the lookup failed or timed out
	virtual std::optional<QList<QHostAddress>> lookupHost(const QString& name) = 0;
	// PTR name of the address, empty if there is none (06-pki.md §7.1, only with AllowReverseDns)
	virtual QString lookupAddress(const QHostAddress& address) = 0;
};



// Name binding of enrollment requests (06-pki.md §7, maintainer decision Q6 of WP11d: the
// directory's DNS host name attribute takes part). The Veyon directory is the source of names; DNS
// only confirms that a directory name resolves to the requester's address. SANs are derived from the
// single matching directory object, never taken from the request. A directory object's Name (a
// display name) becomes a DNS name only if it is a valid DNS name no other host object uses.
class PkiNameBinding
{
public:
	using NameSource = PkiIssueLogEntry::NameSource;

	struct Options
	{
		bool allowMulticastDns = false; // TLS/Enrollment/AllowMulticastDns
		bool allowReverseDns = false;	// TLS/Enrollment/AllowReverseDns
	};

	struct Result
	{
		bool known = false;
		QStringList dnsNames;			 // known: derived; unknown: the claimed hostname
		QList<QHostAddress> ipAddresses; // known: the source address for IP-literal entries (3a)
		NameSource nameSource = NameSource::Directory;
		bool directoryUnavailable = false;
		QString reason; // for the log
	};

	// 06-pki.md §7 step 1: lower case, IDNA to ASCII, one trailing dot stripped, LDH labels,
	// ≤ 253 characters; no IP literals, no "localhost"/"*.localhost", "*.local" only with
	// allowMulticastDns; empty if not acceptable
	static QString normalizedHostname(const QString& hostname, bool allowMulticastDns);

	// the source address as used for names and logs: IPv4-mapped IPv6 as IPv4, no scope id
	static QHostAddress normalizedSourceAddress(const QHostAddress& address);

	// steps 2–4 for the normalised claimed hostname and the source address
	static Result bind(PkiNameResolver& resolver, const QString& hostname, const QHostAddress& source,
					   const Options& options);

	// renewal step 5 (06-pki.md §9): whether check 3a succeeds now, i.e. the directory has exactly
	// one host whose address is the IP literal source and the certificate's DNS names don't point
	// to another host; std::nullopt if the directory is unavailable
	static std::optional<bool> isStaticAddress(PkiNameResolver& resolver, const QStringList& dnsNames,
											   const QHostAddress& source, const Options& options);
};
