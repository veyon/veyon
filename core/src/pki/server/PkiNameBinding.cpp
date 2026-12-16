// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QUrl>

#include "PkiNameBinding.h"

// named instead of anonymous: unique within unity builds
namespace PkiNameBindingPrivate {

bool matchesClaimedName(const QString& directoryName, const QString& hostname)
{
	if (directoryName.isEmpty())
	{
		return false;
	}
	// the claimed hostname may be the first label of the FQDN in the directory (06-pki.md §7 3b)
	return directoryName == hostname ||
		(hostname.contains(QLatin1Char('.')) == false && directoryName.contains(QLatin1Char('.')) &&
		 directoryName.section(QLatin1Char('.'), 0, 0) == hostname);
}



QHostAddress addressOf(const DirectoryObject& object)
{
	QHostAddress address;
	if (address.setAddress(object.hostAddress()) == false)
	{
		return {};
	}
	return PkiNameBinding::normalizedSourceAddress(address);
}



// the names a directory object declares as DNS names: its host address if that is a DNS name and its
// DNS host name attribute (06-pki.md §7 step 3b/4, maintainer decision Q6 of WP11d)
QStringList declaredDnsNames(const DirectoryObject& object, bool allowMulticastDns)
{
	QStringList names;
	const auto append = [&names, allowMulticastDns](const QString& name) {
		const auto normalized = PkiNameBinding::normalizedHostname(name, allowMulticastDns);
		if (normalized.isEmpty() == false && names.contains(normalized) == false)
		{
			names.append(normalized);
		}
	};

	if (addressOf(object).isNull())
	{
		append(object.hostAddress());
	}
	append(object.dnsHostName());

	return names;
}



// the name of the object as DNS name, if valid and used by no other host object (as name or DNS
// name): display names like "pc01" or "teacher" repeat per room
QString uniqueName(const DirectoryObject& object, const DirectoryObjectList& hosts, bool allowMulticastDns)
{
	const auto name = PkiNameBinding::normalizedHostname(object.name(), allowMulticastDns);
	if (name.isEmpty())
	{
		return {};
	}

	for (const auto& other : hosts)
	{
		if (other.uid() == object.uid())
		{
			continue;
		}
		// also no single label that is the first label of another host's FQDN ("pc01" vs.
		// "pc01.school.example": the search domain would resolve it to the other host)
		auto otherNames = declaredDnsNames(other, allowMulticastDns);
		otherNames.append(PkiNameBinding::normalizedHostname(other.name(), allowMulticastDns));
		if (std::any_of(otherNames.cbegin(), otherNames.cend(),
						[&name](const QString& otherName) { return matchesClaimedName(otherName, name); }))
		{
			return {};
		}
	}

	return name;
}



// DNS SANs of a matched object (06-pki.md §7 step 4)
QStringList derivedDnsNames(const DirectoryObject& object, const DirectoryObjectList& hosts, bool allowMulticastDns)
{
	auto names = declaredDnsNames(object, allowMulticastDns);
	const auto name = uniqueName(object, hosts, allowMulticastDns);
	if (name.isEmpty() == false && names.contains(name) == false)
	{
		names.append(name);
	}
	return names;
}



bool isHost(const DirectoryObject& object)
{
	return object.type() == DirectoryObject::Type::Host && object.uid().isNull() == false;
}



bool resolvesTo(PkiNameResolver& resolver, const QString& name, const QHostAddress& address)
{
	const auto addresses = resolver.lookupHost(name);
	if (addresses.has_value() == false)
	{
		return false;
	}
	for (const auto& resolved : *addresses)
	{
		if (PkiNameBinding::normalizedSourceAddress(resolved) == address)
		{
			return true;
		}
	}
	return false;
}

} // namespace PkiNameBindingPrivate



QString PkiNameBinding::normalizedHostname(const QString& hostname, bool allowMulticastDns)
{
	if (hostname.isEmpty() || hostname.size() > 253)
	{
		return {};
	}

	// IDNA to ASCII (fails for invalid internationalised names)
	const auto ace = QString::fromLatin1(QUrl::toAce(hostname));
	const auto normalized = PkiIssueLog::normalizedDnsName(ace.isEmpty() ? hostname : ace);
	if (normalized.isEmpty() || (ace.isEmpty() && hostname.toLatin1() != hostname.toUtf8()))
	{
		return {};
	}

	if (normalized == QLatin1String("localhost") || normalized.endsWith(QLatin1String(".localhost")))
	{
		return {};
	}

	if (allowMulticastDns == false && (normalized == QLatin1String("local") || normalized.endsWith(QLatin1String(".local"))))
	{
		return {};
	}

	return normalized;
}



QHostAddress PkiNameBinding::normalizedSourceAddress(const QHostAddress& address)
{
	bool isIpv4 = false;
	const auto ipv4 = address.toIPv4Address(&isIpv4);
	if (isIpv4)
	{
		return QHostAddress(ipv4);
	}

	auto normalized = address;
	normalized.setScopeId({});
	return normalized;
}



PkiNameBinding::Result PkiNameBinding::bind(PkiNameResolver& resolver, const QString& hostname, const QHostAddress& source,
											const Options& options)
{
	using namespace PkiNameBindingPrivate;

	const auto address = normalizedSourceAddress(source);

	Result result;
	result.dnsNames = QStringList{hostname};

	const auto unknown = [&result](const QString& reason) {
		result.reason = reason;
		return result;
	};

	if (hostname.isEmpty() || address.isNull())
	{
		return unknown(QStringLiteral("invalid hostname or source address"));
	}

	// step 2: Host objects whose name or declared DNS name is the claimed hostname (or the hostname
	// its first label) or whose address is the source address, matched here on the full host list
	const auto hosts = resolver.hosts();
	if (hosts.has_value() == false)
	{
		result.directoryUnavailable = true;
		return unknown(QStringLiteral("directory unavailable"));
	}

	struct Candidate
	{
		DirectoryObject object;
		bool matchedByHostname = false;
		bool matchedByAddress = false;
	};
	QList<Candidate> candidates;
	for (const auto& object : *hosts)
	{
		if (isHost(object) == false)
		{
			continue;
		}

		auto matchedByHostname = matchesClaimedName(normalizedHostname(object.name(), options.allowMulticastDns), hostname);
		for (const auto& name : declaredDnsNames(object, options.allowMulticastDns))
		{
			matchedByHostname |= matchesClaimedName(name, hostname);
		}
		const auto matchedByAddress = addressOf(object) == address;
		if (matchedByHostname || matchedByAddress)
		{
			candidates.append({object, matchedByHostname, matchedByAddress});
		}
	}

	// step 3: objects satisfying 3a (static address) or 3b (directory DNS name resolving to the address)
	const Candidate* match = nullptr;
	NameSource nameSource = NameSource::Directory;
	int satisfying = 0;
	for (const auto& candidate : std::as_const(candidates))
	{
		const auto& object = candidate.object;
		const auto entryAddress = addressOf(object);

		auto satisfied = false;
		auto source = NameSource::Directory;
		if (entryAddress.isNull() == false)
		{
			// 3a; addresses of objects found by a network scan don't identify a host
			satisfied = entryAddress == address && object.isAddressAuthoritative();
		}

		if (satisfied == false)
		{
			// 3b: only names the directory declares as DNS names, never the display name
			for (const auto& name : declaredDnsNames(object, options.allowMulticastDns))
			{
				if (matchesClaimedName(name, hostname) && resolvesTo(resolver, name, address))
				{
					satisfied = true;
					source = name.endsWith(QLatin1String(".local")) ? NameSource::MulticastDns : NameSource::Dns;
					break;
				}
			}
		}

		if (satisfied)
		{
			++satisfying;
			match = &candidate;
			nameSource = source;
		}
	}

	if (satisfying == 0)
	{
		return unknown(QStringLiteral("no directory entry matches"));
	}
	if (satisfying > 1)
	{
		return unknown(QStringLiteral("several directory entries match"));
	}

	// step 4: the object matched by the hostname must be the one matched by the address
	for (const auto& candidate : std::as_const(candidates))
	{
		if (&candidate != match && (candidate.matchedByHostname || candidate.matchedByAddress))
		{
			return unknown(QStringLiteral("hostname and source address belong to different directory entries"));
		}
	}

	const auto& object = match->object;
	// static addressing only if the entry was matched by its authoritative address (3a)
	const auto isStatic = addressOf(object) == address && object.isAddressAuthoritative();

	QStringList dnsNames = derivedDnsNames(object, *hosts, options.allowMulticastDns);
	QList<QHostAddress> ipAddresses;
	if (isStatic)
	{
		// IP SAN only for static addressing (3a); DNS-named entries get none (DHCP reassignment)
		ipAddresses.append(address);

		if (options.allowReverseDns)
		{
			// 06-pki.md §7.1: forward-confirmed PTR name
			const auto ptrName = normalizedHostname(resolver.lookupAddress(address), options.allowMulticastDns);
			if (ptrName.isEmpty() == false && dnsNames.contains(ptrName) == false && resolvesTo(resolver, ptrName, address))
			{
				dnsNames.append(ptrName);
				nameSource = NameSource::ReverseDns;
			}
		}
	}

	while (dnsNames.size() + ipAddresses.size() > PkiIssueLog::MaximumNamesPerEntry)
	{
		dnsNames.removeLast();
	}

	result.known = true;
	result.dnsNames = dnsNames;
	result.ipAddresses = ipAddresses;
	result.nameSource = nameSource;
	result.reason = isStatic ? QStringLiteral("directory address") : QStringLiteral("directory DNS name");
	return result;
}



std::optional<bool> PkiNameBinding::isStaticAddress(PkiNameResolver& resolver, const QStringList& dnsNames,
													const QHostAddress& source, const Options& options)
{
	using namespace PkiNameBindingPrivate;

	const auto address = normalizedSourceAddress(source);
	const auto hosts = resolver.hosts();
	if (hosts.has_value() == false)
	{
		return std::nullopt;
	}

	QList<DirectoryObject> matching;
	for (const auto& object : *hosts)
	{
		if (isHost(object) && object.isAddressAuthoritative() && addressOf(object) == address)
		{
			matching.append(object);
		}
	}

	if (matching.size() != 1)
	{
		return false;
	}

	if (dnsNames.isEmpty())
	{
		return true;
	}

	// the entry of the address must be the host of the certificate
	const auto declared = derivedDnsNames(matching.constFirst(), *hosts, options.allowMulticastDns);
	return std::any_of(dnsNames.begin(), dnsNames.end(), [&declared](const QString& name) { return declared.contains(name); });
}
