// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostAddress>
#include <QRegularExpression>

#include "ObjectDirectory.h"
#include "PinCollectTargets.h"
#include "pki/TlsPeerVerifier.h"

#include <algorithm>


QList<TlsPinCollector::Target> PinCollectTargets::resolve(ObjectDirectory* directory, const QStringList& names)
{
	QList<TlsPinCollector::Target> targets;

	const auto isAuthoritative = [directory](const DirectoryObject& host) {
		return directory->addressesAreAuthoritative() && host.isAddressAuthoritative();
	};

	for (const auto& name : names)
	{
		const auto locations = directory ? directory->queryObjects(DirectoryObject::Type::Location,
																   DirectoryObject::Attribute::Name, name) :
										   DirectoryObjectList{};
		if (locations.isEmpty())
		{
			// a computer given explicitly; if it is a scanned host of the directory, the given name is
			// the one its certificate has to prove
			auto scannedHosts = directory ? directory->queryObjects(DirectoryObject::Type::Host,
																	DirectoryObject::Attribute::Name, name) :
											DirectoryObjectList{};
			scannedHosts.erase(std::remove_if(scannedHosts.begin(), scannedHosts.end(),
											  [&](const DirectoryObject& host) {
				return isAuthoritative(host) || host.hostAddress().isEmpty();
			}),
							   scannedHosts.end());
			if (scannedHosts.size() == 1)
			{
				targets.append({scannedHosts.first().hostAddress(), false, name, scannedHosts.first().name()});
			}
			else
			{
				targets.append({name});
			}
			continue;
		}

		for (const auto& location : locations)
		{
			const auto hosts = directory->queryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::ParentUid,
													   location.uid());
			for (const auto& host : hosts)
			{
				if (host.hostAddress().isEmpty() == false)
				{
					// scanned hosts of a whole location are shown, but never pinned
					targets.append({host.hostAddress(), isAuthoritative(host), {}, host.name(), false});
				}
			}
		}
	}

	return TlsPinCollector::uniqueTargets(targets);
}



void PinCollectTargets::bindNetworkRangeEntry(ObjectDirectory* directory, TlsPinCollector::Entry& entry,
											  const QString& reverseName)
{
	if (entry.spkiSha256.isEmpty() || entry.state == TlsPinCollector::State::Unusable)
	{
		return;
	}

	const auto hostsWithAddress = [directory](const QString& address) {
		auto hosts = directory ? directory->queryObjects(DirectoryObject::Type::Host,
														 DirectoryObject::Attribute::HostAddress, address) :
								 DirectoryObjectList{};
		// queries may match by pattern, compare exactly (names case-insensitive)
		hosts.erase(std::remove_if(hosts.begin(), hosts.end(), [&](const DirectoryObject& host) {
			return TlsPeerVerifier::normalizedHost(host.hostAddress()) != TlsPeerVerifier::normalizedHost(address);
		}),
					hosts.end());
		return hosts;
	};

	const auto isAuthoritative = [directory](const DirectoryObject& host) {
		return directory->addressesAreAuthoritative() && host.isAddressAuthoritative();
	};

	// the directory lists the computer by this address: the master connects to the address
	const auto byAddress = hostsWithAddress(entry.host);
	if (byAddress.isEmpty() == false)
	{
		if (isAuthoritative(byAddress.first()) == false)
		{
			TlsPinCollector::bindToCertificateName(entry, {}, byAddress.first().name());
			return;
		}
		entry.directoryName = byAddress.first().name();
		return;
	}

	const auto name = TlsPeerVerifier::normalizedHost(reverseName);
	if (name.isEmpty() || QHostAddress(name).isNull() == false)
	{
		entry.checkedByDefault = false;
		entry.message = QStringLiteral("no name for this address, the pin applies only if Veyon Master connects "
									   "to the address");
		return;
	}

	// the directory may list the computer by its short name instead of the reverse DNS name
	auto byName = hostsWithAddress(name);
	const auto shortName = name.section(QLatin1Char('.'), 0, 0);
	if (byName.isEmpty() && shortName != name)
	{
		byName = hostsWithAddress(shortName);
	}

	if (byName.isEmpty() == false && isAuthoritative(byName.first()) == false)
	{
		TlsPinCollector::bindToCertificateName(entry, {}, byName.first().name());
		return;
	}

	entry.pinHost = byName.isEmpty() ? name : TlsPeerVerifier::normalizedHost(byName.first().hostAddress());
	entry.directoryName = byName.isEmpty() ? QString{} : byName.first().name();
}



std::optional<QStringList> PinCollectTargets::networkRangeAddresses(const QString& range, QString* errorMessage)
{
	const auto fail = [&]() -> std::optional<QStringList> {
		if (errorMessage)
		{
			*errorMessage = tr("Invalid network range \"%1\"").arg(range);
		}
		return std::nullopt;
	};

	const auto parseAddress = [](const QString& text, quint32& address) {
		// canonical dotted quads only (no "10.1", no hex forms, no leading zeros, which older Qt versions
		// read as octal)
		static const QRegularExpression dottedQuad(
			QStringLiteral("^(0|[1-9]\\d{0,2})\\.(0|[1-9]\\d{0,2})\\.(0|[1-9]\\d{0,2})\\.(0|[1-9]\\d{0,2})$"));
		const auto match = dottedQuad.match(text.trimmed());
		if (match.hasMatch() == false)
		{
			return false;
		}
		const QHostAddress hostAddress(text.trimmed());
		if (hostAddress.protocol() != QAbstractSocket::IPv4Protocol)
		{
			return false;
		}
		address = hostAddress.toIPv4Address();
		return true;
	};

	quint32 first = 0;
	quint32 last = 0;

	if (range.contains(QLatin1Char('/')))
	{
		const auto parts = range.split(QLatin1Char('/'));
		bool isNumber = false;
		const auto prefixLength = parts.value(1).toInt(&isNumber);
		quint32 address = 0;
		if (parts.size() != 2 || isNumber == false || prefixLength < 0 || prefixLength > 32 ||
			parseAddress(parts.value(0), address) == false)
		{
			return fail();
		}
		const auto mask = prefixLength == 0 ? quint32(0) : ~quint32(0) << (32 - prefixLength);
		first = address & mask;
		last = first | ~mask;
		if (prefixLength <= 30)
		{
			// network and broadcast address
			++first;
			--last;
		}
	}
	else if (range.contains(QLatin1Char('-')))
	{
		const auto parts = range.split(QLatin1Char('-'));
		if (parts.size() != 2 || parseAddress(parts.value(0), first) == false || parseAddress(parts.value(1), last) == false ||
			first > last)
		{
			return fail();
		}
	}
	else if (parseAddress(range, first))
	{
		last = first;
	}
	else
	{
		return fail();
	}

	if (quint64(last) - quint64(first) + 1 > quint64(MaximumNetworkRangeSize))
	{
		if (errorMessage)
		{
			*errorMessage = tr("The network range \"%1\" contains more than %2 addresses.").arg(range, QString::number(MaximumNetworkRangeSize));
		}
		return std::nullopt;
	}

	QStringList addresses;
	addresses.reserve(int(last - first + 1));
	for (auto address = quint64(first); address <= quint64(last); ++address)
	{
		addresses.append(QHostAddress(quint32(address)).toString());
	}

	return addresses;
}



std::optional<QStringList> PinCollectTargets::networkRangesAddresses(const QString& ranges, QString* errorMessage)
{
	static const QRegularExpression separators(QStringLiteral("[,;\\s]+"));

	QStringList addresses;
	const auto parts = ranges.split(separators, Qt::SkipEmptyParts);
	for (const auto& part : parts)
	{
		const auto rangeAddresses = networkRangeAddresses(part, errorMessage);
		if (rangeAddresses.has_value() == false)
		{
			return std::nullopt;
		}
		addresses.append(*rangeAddresses);
		addresses.removeDuplicates();
		if (addresses.size() > MaximumNetworkRangeSize)
		{
			if (errorMessage)
			{
				*errorMessage = tr("The network ranges contain more than %1 addresses.").arg(MaximumNetworkRangeSize);
			}
			return std::nullopt;
		}
	}

	return addresses;
}
