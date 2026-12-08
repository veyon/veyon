// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>
#include <QHash>

#include "DirectoryObject.h"
#include "pki/TlsPinCollector.h"

#include <optional>

class ObjectDirectory;

// The computers to collect pins from (05-tls.md §5.5): names of locations of the configured
// directory, computer names and addresses, and IPv4 network ranges. Used by `veyon-cli tls pins
// collect` and the collect dialog of the configurator.
class PinCollectTargets
{
	Q_DECLARE_TR_FUNCTIONS(PinCollectTargets)
public:
	// more addresses are refused (a /20 network)
	static constexpr int MaximumNetworkRangeSize = 4096;

	// each name is a location of the directory (all of its computers) or a computer; a computer
	// name that belongs to a scanned host of the directory (non-authoritative address, 05-tls.md
	// §5.7) is probed at that host's address and its pin bound to the given name; scanned hosts of a
	// whole location are shown, but never pinned
	[[nodiscard]] static QList<TlsPinCollector::Target> resolve(ObjectDirectory* directory, const QStringList& names);

	// the hosts of the directory by normalised address, queried once per scan in the GUI thread, so that
	// binding a range address needs no directory query (and no DNS lookup) per entry
	struct NetworkRangeHosts
	{
		// false: the directory could not be queried
		bool available = true;
		bool addressesAreAuthoritative = true;
		QHash<QString, DirectoryObject> byAddress = {};
	};
	[[nodiscard]] static NetworkRangeHosts networkRangeHosts(ObjectDirectory* directory);

	// binds the key found at an address of a network range to the host Veyon Master connects to
	// (05-tls.md §5.5): a host of the directory with that address keeps the address; otherwise the
	// reverse DNS name of the address (forward-confirmed by the caller), as the directory lists it,
	// including its short form; scanned hosts and directories with non-authoritative addresses are
	// never pinned (§5.7); without a name, with a name the directory does not list or that the
	// certificate does not contain, the row is offered but not checked by default
	static void bindNetworkRangeEntry(const NetworkRangeHosts& hosts, TlsPinCollector::Entry& entry,
									  const QString& reverseName);

	// "a.b.c.d/nn" (without network and broadcast address for prefixes up to /30) or
	// "a.b.c.d-e.f.g.h"; IPv4 only, at most MaximumNetworkRangeSize addresses; std::nullopt and an
	// error message for anything else
	[[nodiscard]] static std::optional<QStringList> networkRangeAddresses(const QString& range, QString* errorMessage = nullptr);

	// several ranges separated by commas, semicolons or whitespace, at most MaximumNetworkRangeSize
	// addresses in total
	[[nodiscard]] static std::optional<QStringList> networkRangesAddresses(const QString& ranges, QString* errorMessage = nullptr);
};
