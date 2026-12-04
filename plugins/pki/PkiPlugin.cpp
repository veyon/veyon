// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ConfigurationManager.h"
#include "ObjectDirectory.h"
#include "ObjectDirectoryManager.h"
#include "PkiPlugin.h"
#include "VeyonConfiguration.h"
#include "pki/TlsPeerVerifier.h"

#include <algorithm>


PkiPlugin::PkiPlugin(QObject* parent) :
	QObject(parent),
	m_commands({
		{QStringLiteral("pins"), tr("Collect and list pinned server keys (TLS/PinnedFingerprints)")},
	})
{
}



QStringList PkiPlugin::commands() const
{
	return m_commands.keys();
}



QString PkiPlugin::commandHelp(const QString& command) const
{
	return m_commands.value(command);
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_help(const QStringList& arguments)
{
	if (arguments.value(0) != QLatin1String("pins"))
	{
		error(tr("Please specify the command to display help for."));
		return NoResult;
	}

	printUsage(commandLineModuleName(), QStringLiteral("pins"),
			   {{QStringLiteral("collect"), {}},
				{QStringLiteral("<%1|%2>...").arg(tr("HOST"), tr("LOCATION")), {}}},
			   {{QStringLiteral("--accept-new"), {}}, {QStringLiteral("--accept-changed"), {}}, {QStringLiteral("--dry-run"), {}}});
	printDescription(tr("\"pins collect\" connects to the given computers (host names, addresses or locations of the "
						"configured directory) with TLS and shows the key of each computer's certificate and how it "
						"relates to TLS/PinnedFingerprints. Pins are written only with --accept-new (computers without "
						"pin) and/or --accept-changed (computers whose key differs from their pin). Collect pins at a "
						"trusted moment, e.g. right after imaging: whoever answers now is trusted afterwards. Computers "
						"sharing a name or a key are reported as conflict and never pinned. \"pins list\" shows the "
						"configured pins. Note: as soon as a CA or pins are configured, computers found by network "
						"discovery that do not speak TLS (e.g. Veyon 4.11) no longer receive credentials (downgrade "
						"guard)."));
	printExamples(commandLineModuleName(), QStringLiteral("pins"),
				  {{tr("Show the keys of all computers of a location"), {QStringLiteral("collect"), QStringLiteral("\"Room 1\"")}},
				   {tr("Pin all new computers"), {QStringLiteral("collect"), QStringLiteral("--accept-new"), QStringLiteral("\"Room 1\"")}}});

	return NoResult;
}



CommandLinePluginInterface::RunResult PkiPlugin::handle_pins(const QStringList& arguments)
{
	const auto subCommand = arguments.value(0);
	if (subCommand == QLatin1String("collect"))
	{
		return collectPins(arguments.mid(1));
	}
	if (subCommand == QLatin1String("list"))
	{
		return listPins();
	}

	return InvalidCommand;
}



CommandLinePluginInterface::RunResult PkiPlugin::collectPins(const QStringList& arguments)
{
	bool acceptNew = false;
	bool acceptChanged = false;
	bool dryRun = false;
	QStringList names;
	for (const auto& argument : arguments)
	{
		if (argument == QLatin1String("--accept-new"))
		{
			acceptNew = true;
		}
		else if (argument == QLatin1String("--accept-changed"))
		{
			acceptChanged = true;
		}
		else if (argument == QLatin1String("--dry-run"))
		{
			dryRun = true;
		}
		else if (argument.startsWith(QLatin1String("--")))
		{
			error(tr("Unknown option %1").arg(argument));
			return InvalidArguments;
		}
		else
		{
			names.append(argument);
		}
	}

	if (names.isEmpty())
	{
		return NotEnoughArguments;
	}

	const auto targets = resolveTargets(names);
	if (targets.isEmpty())
	{
		error(tr("No computers found."));
		return Failed;
	}

	const auto port = VeyonCore::config().veyonServerPort();
	QList<TlsPinCollector::Entry> entries;
	entries.reserve(targets.size());
	for (const auto& target : targets)
	{
		auto entry = TlsPinCollector::probe(target.host, port);
		if (target.addressIsAuthoritative == false)
		{
			// pins of scanned hosts are bound to the name the administrator gave (05-tls.md §5.7)
			TlsPinCollector::bindToCertificateName(entry, target.expectedName, target.directoryName);
		}
		entries.append(entry);
	}

	const auto policy = TlsClientPolicy::fromConfiguration();
	TlsPinCollector::classify(entries, policy.pins);
	printEntries(entries);

	QList<TlsPinCollector::Entry> acceptedEntries;
	for (const auto& entry : std::as_const(entries))
	{
		if (entry.acceptable && ((acceptNew && entry.state == TlsPinCollector::State::New) || (acceptChanged && entry.state == TlsPinCollector::State::Differs)))
		{
			acceptedEntries.append(entry);
		}
	}

	if (acceptNew == false && acceptChanged == false)
	{
		info(tr("No pins written: confirm with --accept-new and/or --accept-changed."));
		return Successful;
	}

	if (acceptedEntries.isEmpty())
	{
		info(tr("No pins to write."));
		return Successful;
	}

	const auto updatedEntries = TlsPinCollector::updatedPinEntries(VeyonCore::config().tlsPinnedFingerprints(), acceptedEntries);
	for (const auto& entry : std::as_const(acceptedEntries))
	{
		print((dryRun ? tr("would pin %1") : tr("pinning %1")).arg(entry.pinEntry()));
	}
	if (dryRun)
	{
		return Successful;
	}

	VeyonCore::config().setTlsPinnedFingerprints(updatedEntries);
	ConfigurationManager configurationManager;
	if (configurationManager.saveConfiguration() == false)
	{
		error(configurationManager.errorString());
		return Failed;
	}

	return Successful;
}



CommandLinePluginInterface::RunResult PkiPlugin::listPins()
{
	for (const auto& entry : VeyonCore::config().tlsPinnedFingerprints())
	{
		print(entry);
	}

	return Successful;
}



QList<TlsPinCollector::Target> PkiPlugin::resolveTargets(const QStringList& names)
{
	QList<TlsPinCollector::Target> targets;

	const auto directory = VeyonCore::objectDirectoryManager().configuredDirectory();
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



void PkiPlugin::printEntries(const QList<TlsPinCollector::Entry>& entries)
{
	TableRows rows;
	rows.reserve(entries.size());
	for (const auto& entry : entries)
	{
		// host, directory name and messages come from the directory or the network (escape sequences
		// could rewrite the other columns); pin host and fingerprint are normalised
		rows.append({TlsPinCollector::printable(entry.host), TlsPinCollector::printable(entry.directoryName), entry.pinHost,
					 entry.spkiSha256.isEmpty() ? QString{} : entry.fingerprint(), TlsPinCollector::kindName(entry.kind),
					 TlsPinCollector::stateName(entry.state), TlsPinCollector::printable(entry.message)});
	}

	printTable({{tr("Computer"), tr("Directory name"), tr("Pin name"), tr("Key fingerprint"), tr("Certificate"),
				 tr("State"), tr("Details")},
				rows});
}
