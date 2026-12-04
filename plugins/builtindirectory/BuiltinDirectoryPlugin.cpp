// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QRegularExpression>

#include "BuiltinDirectory.h"
#include "BuiltinDirectoryConfigurationPage.h"
#include "BuiltinDirectoryPlugin.h"
#include "CommandLineIO.h"
#include "ConfigurationManager.h"
#include "ObjectManager.h"
#include "VeyonConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"


BuiltinDirectoryPlugin::BuiltinDirectoryPlugin(QObject* parent) :
	QObject(parent),
	m_configuration(&VeyonCore::config()),
	m_commands({
		{QStringLiteral("help"), tr("Show help for specific command")},
		{addCommand(), tr("Add a location or computer")},
		{QStringLiteral("clear"), tr("Clear all locations and computers")},
		{QStringLiteral("dump"), tr("Dump all or individual locations and computers")},
		{QStringLiteral("list"), tr("List all locations and computers")},
		{removeCommand(), tr("Remove a location or computer")},
		{importCommand(), tr("Import objects from given file")},
		{exportCommand(), tr("Export objects to given file")},
	})
{
}



void BuiltinDirectoryPlugin::upgrade(const QVersionNumber& oldVersion)
{
	if (oldVersion < QVersionNumber(1, 1) &&
		m_configuration.legacyLocalDataDirectoryObjects().isEmpty() == false)
	{
		m_configuration.setDirectoryObjects(m_configuration.legacyLocalDataDirectoryObjects());
	}
}



ObjectDirectory* BuiltinDirectoryPlugin::createObjectDirectory(QObject* parent)
{
	return new BuiltinDirectory(m_configuration, parent);
}



ConfigurationPage* BuiltinDirectoryPlugin::createConfigurationPage()
{
	return new BuiltinDirectoryConfigurationPage(m_configuration);
}



QStringList BuiltinDirectoryPlugin::commands() const
{
	return m_commands.keys();
}



QString BuiltinDirectoryPlugin::commandHelp(const QString& command) const
{
	return m_commands.value(command);
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_help(const QStringList& arguments)
{
	const auto command = arguments.value(0);

	if (command == importCommand())
	{
		printUsage(commandLineModuleName(), importCommand(), {{tr("FILE"), {}}}, {{tr("LOCATION"), locationArgument()}, {tr("FORMAT-STRING-WITH-PLACEHOLDERS"), formatArgument()}, {tr("REGULAR-EXPRESSION-WITH-PLACEHOLDER"), regexArgument()}});

		printDescription(tr("Imports objects from the specified text file using the given format string or "
							"regular expression containing one or multiple placeholders. "
							"Valid placeholders are: %1")
							 .arg(importExportPlaceholders().join(QLatin1Char(' '))));

		printExamples(commandLineModuleName(), importCommand(), {{tr("Import simple CSV file to a single room"), {QStringLiteral("computers.csv"), locationArgument(), exampleRoom(), formatArgument(), QStringLiteral("\"%name%;%host%;%mac%\"")}}, {tr("Import CSV file with location name in first column"), {QStringLiteral("computers-with-rooms.csv"), formatArgument(), QStringLiteral("\"%location%;%name%;%mac%\"")}}, {tr("Import text file with with key/value pairs using regular expressions"), {QStringLiteral("hostlist.txt"), locationArgument(), exampleRoom(), regexArgument(), QStringLiteral("\"^NAME:(%name%:.*)\\s+HOST:(%host%:.*)$\"")}}, {tr("Import arbitrarily formatted data"), {QStringLiteral("data.txt"), regexArgument(), QStringLiteral("'^\"(%location%:[^\"]+)\";\"(%host%:[a-z\\d\\.]+)\".*$'")}}});

		return NoResult;
	}
	else if (command == exportCommand())
	{
		printUsage(commandLineModuleName(), exportCommand(), {{tr("FILE"), {}}}, {{tr("LOCATION"), locationArgument()}, {tr("FORMAT-STRING-WITH-PLACEHOLDERS"), formatArgument()}});

		printDescription(tr("Exports objects to the specified text file using the given format string containing "
							"one or multiple placeholders. "
							"Valid placeholders are: %1")
							 .arg(importExportPlaceholders().join(QLatin1Char(' '))));

		printExamples(commandLineModuleName(), exportCommand(), {{tr("Export all objects to a CSV file"), {QStringLiteral("objects.csv"), formatArgument(), QStringLiteral("\"%type%;%name%;%host%;%mac%\"")}}, {tr("Export all computers in a specific location to a CSV file"), {QStringLiteral("computers.csv"), locationArgument(), exampleRoom(), formatArgument(), QStringLiteral("\"%name%;%host%;%mac%\"")}}});

		return NoResult;
	}
	else if (command == addCommand())
	{
		printUsage(commandLineModuleName(), addCommand(), {{tr("TYPE"), {}}, {tr("NAME"), {}}}, {{tr("HOST ADDRESS"), {}}, {tr("MAC ADDRESS"), {}}, {tr("PARENT"), {}}, {tr("DNS NAME"), {}}});

		printDescription(tr("Adds an object where %1 can be one of \"%2\" or \"%3\". %4 can be specified by name or UUID.").arg(tr("TYPE"), typeLocation(), typeComputer(), tr("PARENT")) +
						 QLatin1Char(' ') +
						 tr("%1 is the computer's DNS name, which verifies its identity when %2 is an IP address (connection security).").arg(tr("DNS NAME"), tr("HOST ADDRESS")));

		printExamples(commandLineModuleName(), addCommand(), {{tr("Add a room"), {typeLocation(), exampleRoom()}}, {tr("Add a computer to room %1").arg(exampleRoom()), {typeComputer(), exampleComputer(), QStringLiteral("comp01.example.com"), QStringLiteral("11:22:33:44:55:66"), exampleRoom()}}});

		return NoResult;
	}
	else if (command == removeCommand())
	{
		printUsage(commandLineModuleName(), removeCommand(), {{tr("OBJECT"), {}}});

		printDescription(tr("Removes the specified object from the directory. %1 can be specified by name or UUID. "
							"Removing a location will also remove all related computers.")
							 .arg(tr("OBJECT")));

		printExamples(commandLineModuleName(), removeCommand(), {{tr("Remove a computer by name"), {exampleComputer()}}, {tr("Remove an object by UUID"), {QStringLiteral("068914fc-0f87-45df-a5b9-099a2a6d9141")}}});

		return NoResult;
	}

	error(tr("The specified command does not exist or no help is available for it."));

	return NoResult;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_add(const QStringList& arguments)
{
	if (arguments.count() < 2)
	{
		return NotEnoughArguments;
	}

	DirectoryObject object;

	const auto type = arguments[0];
	const auto name = arguments[1];

	if (type == typeLocation())
	{
		object = DirectoryObject(DirectoryObject::Type::Location, name);
	}
	else if (type == typeComputer())
	{
		auto hostAddress = arguments.value(2);
		if (hostAddress.isEmpty())
		{
			hostAddress = name;
		}
		const auto macAddress = arguments.value(3);
		const auto parent = findDirectoryObject(arguments.value(4));
		object = DirectoryObject(DirectoryObject::Type::Host, name, hostAddress, macAddress,
								 {}, DirectoryObject::Uid(), parent.isValid() ? parent.uid() : DirectoryObject::Uid());
		const auto dnsName = arguments.value(5);
		if (dnsName.isEmpty() == false && TlsPeerVerifier::normalizedDirectoryHostName(dnsName).isEmpty())
		{
			error(tr("\"%1\" is not a DNS name (IP addresses and wildcards are not allowed).").arg(dnsName));
			return InvalidArguments;
		}
		object.setDnsHostName(dnsName);
	}
	else
	{
		error(tr("Invalid type specified. Valid values are \"%1\" or \"%2\".").arg(typeComputer(), typeLocation()));
		return Failed;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.add(object);
	m_configuration.setDirectoryObjects(objectManager.objects());

	return saveConfiguration();
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_clear(const QStringList& arguments)
{
	Q_UNUSED(arguments);

	m_configuration.setDirectoryObjects({});

	return saveConfiguration();
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_dump(const QStringList& arguments)
{
	TableHeader tableHeader({tr("Object UUID"), tr("Parent UUID"), tr("Type"), tr("Name"), tr("Host address"), tr("MAC address"), tr("DNS name")});
	TableRows tableRows;

	const auto objects = m_configuration.directoryObjects();

	tableRows.reserve(objects.size());

	if (arguments.isEmpty())
	{
		for (const auto& directoryObjectValue : objects)
		{
			tableRows.append(dumpDirectoryObject(DirectoryObject(directoryObjectValue.toObject())));
		}
	}
	else
	{
		tableRows.append(dumpDirectoryObject(findDirectoryObject(arguments.first())));
	}

	printTable(Table(tableHeader, tableRows));

	return NoResult;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_list(const QStringList& arguments)
{
	if (arguments.isEmpty())
	{
		listObjects(m_configuration.directoryObjects(), DirectoryObject(DirectoryObject::Type::None));
	}
	else
	{
		const auto parents = BuiltinDirectory(m_configuration, this).queryObjects(DirectoryObject::Type::Location, DirectoryObject::Attribute::Name, arguments.first());

		for (const auto& parent : parents)
		{
			listObjects(m_configuration.directoryObjects(), parent);
		}
	}

	return NoResult;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_remove(const QStringList& arguments)
{
	if (arguments.isEmpty())
	{
		return NotEnoughArguments;
	}

	const auto object = findDirectoryObject(arguments.first());

	if (object.isValid())
	{
		ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
		objectManager.remove(object.uid(), true);
		m_configuration.setDirectoryObjects(objectManager.objects());

		return saveConfiguration();
	}

	error(tr("Specified object not found."));

	return Failed;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_import(const QStringList& arguments)
{
	if (arguments.count() < 3)
	{
		return NotEnoughArguments;
	}

	const auto& inputFileName = arguments.first();
	QFile inputFile(inputFileName);

	if (inputFile.exists() == false)
	{
		error(tr("File \"%1\" does not exist!").arg(inputFileName));
		return Failed;
	}
	else if (inputFile.open(QFile::ReadOnly | QFile::Text) == false)
	{
		error(tr("Can't open file \"%1\" for reading!").arg(inputFileName));
		return Failed;
	}

	QString location;
	QString formatString;
	QString regularExpression;

	for (int i = 1; i < arguments.count(); i += 2)
	{
		if (i + 1 >= arguments.count())
		{
			return NotEnoughArguments;
		}

		const auto key = arguments[i];
		const auto value = arguments[i + 1];
		if (key == locationArgument())
		{
			location = value;
		}
		else if (key == formatArgument())
		{
			formatString = value;
		}
		else if (key == regexArgument())
		{
			regularExpression = value;
		}
		else
		{
			error(tr("Unknown argument \"%1\".").arg(key));
			return InvalidArguments;
		}
	}

	if (formatString.isEmpty() == false)
	{
		regularExpression = formatString;

		const auto placeholders = importExportPlaceholders();

		for (const auto& placeholder : placeholders)
		{
			regularExpression.replace(placeholder, QStringLiteral("(%1:[^\\n\\r]*)").arg(placeholder));
		}
	}

	if (regularExpression.isEmpty() == false)
	{
		if (importFile(inputFile, regularExpression, location))
		{
			return saveConfiguration();
		}

		return Failed;
	}

	error(tr("No format string or regular expression specified!"));

	return InvalidArguments;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::handle_export(const QStringList& arguments)
{
	if (arguments.count() < 3)
	{
		return NotEnoughArguments;
	}

	const auto& outputFileName = arguments.first();
	QFile outputFile(outputFileName);

	if (VeyonCore::platform().filesystemFunctions().openFileSafely(
			&outputFile,
			QFile::WriteOnly | QFile::Truncate | QFile::Text,
			QFile::ReadOwner | QFile::WriteOwner) == false)
	{
		error(tr("Can't open file \"%1\" for writing!").arg(outputFileName));
		return Failed;
	}

	QString location;
	QString formatString;

	for (int i = 1; i < arguments.count(); i += 2)
	{
		if (i + 1 >= arguments.count())
		{
			return NotEnoughArguments;
		}

		const auto key = arguments[i];
		const auto value = arguments[i + 1];
		if (key == locationArgument())
		{
			location = value;
		}
		else if (key == formatArgument())
		{
			formatString = value;
		}
		else
		{
			error(tr("Unknown argument \"%1\".").arg(key));
			return InvalidArguments;
		}
	}

	if (formatString.isEmpty() == false)
	{
		if (exportFile(outputFile, formatString, location))
		{
			return Successful;
		}

		return Failed;
	}

	error(tr("No format string specified!"));

	return InvalidArguments;
}



void BuiltinDirectoryPlugin::listObjects(const QJsonArray& objects, const DirectoryObject& parent)
{
	for (const auto& directoryObjectValue : objects)
	{
		const DirectoryObject directoryObject(directoryObjectValue.toObject());

		if ((parent.type() == DirectoryObject::Type::None && directoryObject.parentUid().isNull()) ||
			directoryObject.parentUid() == parent.uid())
		{
			printf("%s\n", qUtf8Printable(listDirectoryObject(directoryObject)));
			listObjects(objects, directoryObject);
		}
	}
}



QStringList BuiltinDirectoryPlugin::dumpDirectoryObject(const DirectoryObject& object)
{
	return {object.uid().toString(QUuid::WithoutBraces),
			object.parentUid().toString(QUuid::WithoutBraces),
			directoryObjectTypeName(object),
			object.name(),
			object.hostAddress(),
			object.macAddress(),
			object.dnsHostName()};
}



QString BuiltinDirectoryPlugin::listDirectoryObject(const DirectoryObject& object)
{
	switch (object.type())
	{
	case DirectoryObject::Type::Location:
		return tr("Location \"%1\"").arg(object.name());
	case DirectoryObject::Type::Host:
		return QLatin1Char('\t') +
			tr("Computer \"%1\" (host address: \"%2\" MAC address: \"%3\")").arg(object.name(), object.hostAddress(), object.macAddress());
	default:
		break;
	}

	return tr("Unclassified object \"%1\" with ID \"%2\"").arg(object.name(), object.uid().toString());
}



QString BuiltinDirectoryPlugin::directoryObjectTypeName(const DirectoryObject& object)
{
	switch (object.type())
	{
	case DirectoryObject::Type::None: return tr("None");
	case DirectoryObject::Type::Location: return typeNameLocation();
	case DirectoryObject::Type::Host: return typeNameComputer();
	case DirectoryObject::Type::Root: return typeNameRoot();
	default:
		break;
	}

	return tr("Invalid");
}



DirectoryObject::Type BuiltinDirectoryPlugin::parseDirectoryObjectType(const QString& typeName)
{
	if (typeName == typeNameLocation())
	{
		return DirectoryObject::Type::Location;
	}
	else if (typeName == typeNameComputer())
	{
		return DirectoryObject::Type::Host;
	}
	else if (typeName == typeNameRoot())
	{
		return DirectoryObject::Type::Root;
	}

	return DirectoryObject::Type::None;
}



CommandLinePluginInterface::RunResult BuiltinDirectoryPlugin::saveConfiguration()
{
	ConfigurationManager configurationManager;
	if (configurationManager.saveConfiguration() == false)
	{
		error(configurationManager.errorString());
		return Failed;
	}

	return Successful;
}



bool BuiltinDirectoryPlugin::importFile(QFile& inputFile,
										const QString& regExWithPlaceholders,
										const QString& location)
{
	int lineCount = 0;
	QMap<QString, DirectoryObjectList> directoryObjects;
	while (inputFile.atEnd() == false)
	{
		++lineCount;

		auto targetLocation = location;

		const auto line = inputFile.readLine();
		const auto directoryObject = toDirectoryObject(QString::fromUtf8(line), regExWithPlaceholders, targetLocation);

		if (directoryObject.isValid())
		{
			directoryObjects[targetLocation].append(directoryObject);
		}
		else
		{
			error(tr("Error while parsing line %1.").arg(lineCount));
			return false;
		}
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());

	for (auto it = directoryObjects.constBegin(), end = directoryObjects.constEnd(); it != end; ++it)
	{
		auto parentLocation = objectManager.findByName(it.key());
		auto parentLocationUid = parentLocation.uid();
		if (it.key().isEmpty())
		{
			parentLocationUid = QUuid();
		}
		else if (parentLocation.isValid() == false)
		{
			parentLocation = DirectoryObject(DirectoryObject::Type::Location, it.key());
			objectManager.update(parentLocation, true);
			parentLocationUid = parentLocation.uid();
		}

		for (const DirectoryObject& directoryObject : std::as_const(it.value()))
		{
			DirectoryObject object(directoryObject.type(),
								   directoryObject.name(),
								   directoryObject.hostAddress(),
								   directoryObject.macAddress(),
								   {}, DirectoryObject::Uid(),
								   parentLocationUid);
			object.setDnsHostName(directoryObject.dnsHostName());
			objectManager.update(object, true);
		}
	}

	m_configuration.setDirectoryObjects(objectManager.objects());

	return true;
}



bool BuiltinDirectoryPlugin::exportFile(QFile& outputFile, const QString& formatString, const QString& location)
{
	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());

	const auto& directoryObjects = objectManager.objects();

	DirectoryObject locationObject;
	if (location.isEmpty() == false)
	{
		locationObject = objectManager.findByName(location);
		if (locationObject.isValid() == false)
		{
			error(tr("Location \"%1\" not found.").arg(location));
			return false;
		}
	}

	QStringList lines;
	lines.reserve(directoryObjects.count());

	for (auto it = directoryObjects.constBegin(), end = directoryObjects.constEnd(); it != end; ++it)
	{
		const DirectoryObject directoryObject{it->toObject()};
		if (directoryObject.type() != DirectoryObject::Type::Host)
		{
			continue;
		}

		auto currentLocation = location;

		if (locationObject.isValid())
		{
			if (directoryObject.parentUid() != locationObject.uid())
			{
				continue;
			}
		}
		else
		{
			currentLocation = objectManager.findByUid(directoryObject.parentUid()).name();
		}

		lines.append(toFormattedString(directoryObject, formatString, currentLocation));
	}

	// append empty string to generate final newline at end of file
	lines += QString();

	outputFile.write(lines.join(QLatin1Char('\n')).toUtf8());

	return true;
}



DirectoryObject BuiltinDirectoryPlugin::findDirectoryObject(const QString& uidOrName) const
{
	const ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	const QUuid uid{uidOrName};

	if (uid.isNull())
	{
		return objectManager.findByName(uidOrName);
	}

	return objectManager.findByUid(uid);
}



DirectoryObject BuiltinDirectoryPlugin::toDirectoryObject(const QString& line, const QString& regExWithPlaceholders,
														  QString& location)
{
	QStringList placeholders;
	static const QRegularExpression varDetectionRX{QStringLiteral("\\((%\\w+%):[^)]+\\)")};
	auto varDetectionMatchIterator = varDetectionRX.globalMatch(regExWithPlaceholders);

	while (varDetectionMatchIterator.hasNext())
	{
		placeholders.append(varDetectionMatchIterator.next().captured(1));
	}

	QString rxString = regExWithPlaceholders;
	for (const auto& var : std::as_const(placeholders))
	{
		rxString.replace(QStringLiteral("%1:").arg(var), QString());
	}

	auto match = QRegularExpression(rxString).match(line);
	if (match.hasMatch())
	{
		auto objectType = DirectoryObject::Type::Host;
		const auto typeIndex = placeholders.indexOf(QStringLiteral("%type%"));
		if (typeIndex != -1)
		{
			objectType = parseDirectoryObjectType(match.captured(1 + typeIndex));
		}

		const auto locationIndex = placeholders.indexOf(QStringLiteral("%location%"));
		const auto nameIndex = placeholders.indexOf(QStringLiteral("%name%"));
		const auto hostIndex = placeholders.indexOf(QStringLiteral("%host%"));
		const auto macIndex = placeholders.indexOf(QStringLiteral("%mac%"));
		const auto dnsIndex = placeholders.indexOf(QStringLiteral("%dns%"));

		auto name = (nameIndex != -1) ? match.captured(1 + nameIndex).trimmed() : QString();
		auto host = (hostIndex != -1) ? match.captured(1 + hostIndex).trimmed() : QString();
		auto mac = (macIndex != -1) ? match.captured(1 + macIndex).trimmed() : QString();
		const auto dnsName = (dnsIndex != -1) ? match.captured(1 + dnsIndex).trimmed() : QString();

		if (objectType == DirectoryObject::Type::Location)
		{
			return DirectoryObject(DirectoryObject::Type::Location, name);
		}

		if (location.isEmpty() && locationIndex != -1)
		{
			location = match.captured(1 + locationIndex).trimmed();
		}

		if (host.isEmpty())
		{
			host = name;
		}
		else if (name.isEmpty())
		{
			name = host;
		}
		DirectoryObject computer(DirectoryObject::Type::Host, name, host, mac);
		if (dnsName.isEmpty() == false && TlsPeerVerifier::normalizedDirectoryHostName(dnsName).isEmpty())
		{
			// e.g. shifted columns: never take an address for the computer's name
			CommandLineIO::warning(tr("Ignoring invalid DNS name \"%1\" of computer \"%2\".").arg(dnsName, name));
		}
		else
		{
			computer.setDnsHostName(dnsName);
		}
		return computer;
	}

	return DirectoryObject(DirectoryObject::Type::None);
}



QString BuiltinDirectoryPlugin::toFormattedString(const DirectoryObject& directoryObject,
												  const QString& formatString,
												  const QString& location)
{
	return QString(formatString).replace(QStringLiteral("%location%"), location).replace(QStringLiteral("%name%"), directoryObject.name()).replace(QStringLiteral("%host%"), directoryObject.hostAddress()).replace(QStringLiteral("%mac%"), directoryObject.macAddress()).replace(QStringLiteral("%dns%"), directoryObject.dnsHostName()).replace(QStringLiteral("%type%"), directoryObjectTypeName(directoryObject));
}



QStringList BuiltinDirectoryPlugin::importExportPlaceholders()
{
	return {QStringLiteral("%location%"),
			QStringLiteral("%name%"),
			QStringLiteral("%host%"),
			QStringLiteral("%mac%"),
			QStringLiteral("%dns%"),
			QStringLiteral("%type%")};
}



IMPLEMENT_CONFIG_PROXY(BuiltinDirectoryConfiguration)
