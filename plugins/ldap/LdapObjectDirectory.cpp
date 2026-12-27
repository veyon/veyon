// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: LGPL-2.0-or-later

#include "LdapConfiguration.h"
#include "LdapDirectory.h"
#include "LdapObjectDirectory.h"


LdapObjectDirectory::LdapObjectDirectory(const LdapConfiguration& ldapConfiguration,
										 QObject* parent) :
	ObjectDirectory(parent),
	m_ldapDirectory(ldapConfiguration)
{
}



DirectoryObjectList LdapObjectDirectory::queryObjects(DirectoryObject::Type type,
													  DirectoryObject::Attribute attribute, const QVariant& value)
{
	switch (type)
	{
	case DirectoryObject::Type::Location: return queryLocations(attribute, value);
	case DirectoryObject::Type::Host: return queryHosts(attribute, value);
	default: break;
	}

	return {};
}



DirectoryObjectList LdapObjectDirectory::queryParents(const DirectoryObject& object)
{
	DirectoryObjectList parents;

	if (object.type() == DirectoryObject::Type::Host || object.type() == DirectoryObject::Type::Location)
	{
		if (m_ldapDirectory.computerLocationsByContainer())
		{
			const auto parentDn = LdapClient::parentDn(object.directoryAddress());
			if (parentDn.isEmpty() == false)
			{
				const DirectoryObject parentObject(DirectoryObject::Type::Location, parentDn, QString(), QString(), parentDn);
				parents.append(parentObject);

				// computer tree root DN not yet reached?
				if (QString::compare(parentDn, m_ldapDirectory.computersDn(), Qt::CaseInsensitive) != 0)
				{
					parents.append(queryParents(parentObject));
				}
			}
		}
		else if (object.type() == DirectoryObject::Type::Host)
		{
			const auto locations = m_ldapDirectory.locationsOfComputer(object.directoryAddress());
			const DirectoryObject parentObject(DirectoryObject::Type::Location, locations.value(0));
			parents.append(parentObject);
		}
	}

	return parents;
}



std::optional<DirectoryObjectList> LdapObjectDirectory::tryQueryObjects(DirectoryObject::Type type,
																		DirectoryObject::Attribute attribute,
																		const QVariant& value)
{
	m_ldapDirectory.client().resetQueryStatus();

	const auto objects = queryObjects(type, attribute, value);
	if (m_ldapDirectory.client().hasQueryFailed())
	{
		vWarning() << "LDAP query for objects failed";
		return {};
	}

	return objects;
}



std::optional<DirectoryObjectList> LdapObjectDirectory::tryQueryParents(const DirectoryObject& child)
{
	m_ldapDirectory.client().resetQueryStatus();

	const auto parents = queryParents(child);
	if (m_ldapDirectory.client().hasQueryFailed())
	{
		vWarning() << "LDAP query for parents failed";
		return {};
	}

	return parents;
}



void LdapObjectDirectory::update()
{
	m_ldapDirectory.client().resetQueryStatus();

	updateObjects(rootObject());

	setUpdateFailed(m_ldapDirectory.client().hasQueryFailed());
	setObjectPopulated(rootObject());
}



void LdapObjectDirectory::fetchObjects(const DirectoryObject& parent)
{
	if (parent.type() == DirectoryObject::Type::Root)
	{
		update();
	}
	else if (parent.type() != DirectoryObject::Type::Location)
	{
		setObjectPopulated(parent);
	}
	else
	{
		m_ldapDirectory.client().resetQueryStatus();

		updateObjects(parent);

		setUpdateFailed(m_ldapDirectory.client().hasQueryFailed());
		setObjectPopulated(parent);
	}
}



void LdapObjectDirectory::updateObjects(const DirectoryObject& parent)
{
	if (m_ldapDirectory.computerLocationsByContainer() && m_ldapDirectory.mapContainerStructureToLocations())
	{
		updateLocations(parent);
		updateComputers(parent);
	}
	else if (parent.type() == DirectoryObject::Type::Root)
	{
		const auto locationNames = m_ldapDirectory.computerLocations();

		for (const auto& locationName : std::as_const(locationNames))
		{
			addOrUpdateObject(DirectoryObject{DirectoryObject::Type::Location, locationName}, parent);
		}

		removeObjects(parent, [&locationNames](const DirectoryObject& object) { return object.type() == DirectoryObject::Type::Location && locationNames.contains(object.name()) == false; });
	}
	else
	{
		const auto computerDns = m_ldapDirectory.computerLocationEntries(parent.name());

		for (const auto& computerDn : std::as_const(computerDns))
		{
			const auto hostObject = computerToObject(&m_ldapDirectory, computerDn);
			if (hostObject.type() == DirectoryObject::Type::Host)
			{
				addOrUpdateObject(hostObject, parent);
			}
		}

		removeObjects(parent, [&computerDns](const DirectoryObject& object) { return object.type() == DirectoryObject::Type::Host &&
																				  computerDns.contains(object.directoryAddress()) == false; });
	}
}



DirectoryObjectList LdapObjectDirectory::queryLocations(DirectoryObject::Attribute attribute, const QVariant& value)
{
	QString name;

	switch (attribute)
	{
	case DirectoryObject::Attribute::None:
		break;

	case DirectoryObject::Attribute::Name:
		name = value.toString();
		break;

	default:
		vCritical() << "Can't query locations by attribute" << attribute;
		return {};
	}

	const auto locations = m_ldapDirectory.computerLocations(name);

	DirectoryObjectList locationObjects;
	locationObjects.reserve(locations.size());

	for (const auto& location : locations)
	{
		locationObjects.append(DirectoryObject(DirectoryObject::Type::Location, location));
	}

	return locationObjects;
}



DirectoryObjectList LdapObjectDirectory::queryHosts(DirectoryObject::Attribute attribute, const QVariant& value)
{
	QString filterAttribute;
	QString filterValue;

	switch (attribute)
	{
	case DirectoryObject::Attribute::None:
		filterAttribute = m_ldapDirectory.computerHostNameAttribute();
		break;

	case DirectoryObject::Attribute::Name:
		filterAttribute = m_ldapDirectory.computerDisplayNameAttribute();
		filterValue = value.toString();
		break;

	case DirectoryObject::Attribute::HostAddress:
		filterAttribute = m_ldapDirectory.computerHostNameAttribute();
		filterValue = isHostNameResolutionEnabled() ? m_ldapDirectory.hostToLdapFormat(value.toString()) : m_ldapDirectory.hostNameToLdapFormat(value.toString());
		if (filterValue.isEmpty())
		{
			return {};
		}
		break;

	default:
		vCritical() << "Can't query hosts by attribute" << attribute;
		return {};
	}

	// one search with all attributes instead of one search per computer
	const auto computerAttributes = this->computerAttributes(&m_ldapDirectory);
	const auto computers = m_ldapDirectory.client().queryObjects(m_ldapDirectory.computersDn(), computerAttributes,
																 LdapClient::constructQueryFilter(filterAttribute, filterValue,
																								  m_ldapDirectory.computersFilter()),
																 m_ldapDirectory.computerSearchScope());

	DirectoryObjectList hostObjects;
	hostObjects.reserve(computers.size());

	for (auto it = computers.constBegin(), end = computers.constEnd(); it != end; ++it)
	{
		const auto hostObject = computerToObject(&m_ldapDirectory, it.key(), it.value());
		if (hostObject.isValid())
		{
			hostObjects.append(hostObject);
		}
	}

	return hostObjects;
}



void LdapObjectDirectory::updateLocations(const DirectoryObject& parent)
{
	auto baseDn = parent.directoryAddress();
	if (parent.type() == DirectoryObject::Type::Root)
	{
		baseDn = m_ldapDirectory.computersDn();
	}

	const auto locations = m_ldapDirectory.client().queryObjects(baseDn, {m_ldapDirectory.locationNameAttribute()},
																 m_ldapDirectory.computerContainersFilter(), LdapClient::Scope::One);
	for (auto it = locations.begin(), end = locations.end(); it != end; ++it)
	{
		for (const auto& locationName : std::as_const(it.value().first()))
		{
			addOrUpdateObject(DirectoryObject{
								  DirectoryObject::Type::Location, locationName, QString(), QString(), it.key()},
							  parent);
		}
	}

	const auto locationDNs = locations.keys();

	removeObjects(parent, [locationDNs](const DirectoryObject& object) { return object.type() == DirectoryObject::Type::Location &&
																			 locationDNs.contains(object.directoryAddress()) == false; });
}



void LdapObjectDirectory::updateComputers(const DirectoryObject& parent)
{
	auto baseDn = parent.directoryAddress();
	if (parent.type() == DirectoryObject::Type::Root)
	{
		baseDn = m_ldapDirectory.computersDn();
	}

	const auto displayNameAttribute = m_ldapDirectory.computerDisplayNameAttribute();
	auto hostNameAttribute = m_ldapDirectory.computerHostNameAttribute();
	if (hostNameAttribute.isEmpty())
	{
		hostNameAttribute = LdapClient::cn();
	}

	QStringList computerAttributes{displayNameAttribute, hostNameAttribute};

	const auto macAddressAttribute = m_ldapDirectory.computerMacAddressAttribute();
	if (macAddressAttribute.isEmpty() == false)
	{
		computerAttributes.append(macAddressAttribute);
	}

	const auto dnsNameAttribute = m_ldapDirectory.computerDnsNameAttribute();
	if (dnsNameAttribute.isEmpty() == false)
	{
		computerAttributes.append(dnsNameAttribute);
	}

	computerAttributes.removeDuplicates();

	const auto computers = m_ldapDirectory.client().queryObjects(baseDn, computerAttributes,
																 m_ldapDirectory.computersFilter(), LdapClient::Scope::One);

	QStringList computerDns;

	for (auto it = computers.begin(), end = computers.end(); it != end; ++it)
	{
		const auto displayName = it.value()[displayNameAttribute].value(0);
		const auto hostName = it.value()[hostNameAttribute].value(0);
		const auto macAddress = (macAddressAttribute.isEmpty() == false) ? it.value()[macAddressAttribute].value(0) : QString();

		DirectoryObject computer{DirectoryObject::Type::Host, displayName, hostName, macAddress, it.key()};
		if (dnsNameAttribute.isEmpty() == false)
		{
			computer.setDnsHostName(it.value()[dnsNameAttribute].value(0));
		}
		addOrUpdateObject(computer, parent);

		computerDns.append(it.key());
	}

	removeObjects(parent, [computerDns](const DirectoryObject& object) {
		return object.type() == DirectoryObject::Type::Host &&
			computerDns.contains(object.directoryAddress()) == false;
	});
}



DirectoryObject LdapObjectDirectory::computerToObject(LdapDirectory* directory, const QString& computerDn)
{
	const auto computers = directory->client().queryObjects(computerDn, computerAttributes(directory),
															directory->computersFilter(), LdapClient::Scope::Base);
	if (computers.isEmpty() == false)
	{
		return computerToObject(directory, computers.firstKey(), computers.first());
	}

	return DirectoryObject{DirectoryObject::Type::None};
}



DirectoryObject LdapObjectDirectory::computerToObject(LdapDirectory* directory, const QString& computerDn,
													  const QMap<QString, QStringList>& attributes)
{
	const auto macAddressAttribute = directory->computerMacAddressAttribute();
	const auto dnsNameAttribute = directory->computerDnsNameAttribute();

	DirectoryObject computer{DirectoryObject::Type::Host,
							 attributes.value(directory->computerDisplayNameAttribute()).value(0),
							 attributes.value(computerHostNameAttribute(directory)).value(0),
							 macAddressAttribute.isEmpty() ? QString() : attributes.value(macAddressAttribute).value(0),
							 computerDn};
	if (dnsNameAttribute.isEmpty() == false)
	{
		computer.setDnsHostName(attributes.value(dnsNameAttribute).value(0));
	}
	return computer;
}



QString LdapObjectDirectory::computerHostNameAttribute(LdapDirectory* directory)
{
	const auto hostNameAttribute = directory->computerHostNameAttribute();
	return hostNameAttribute.isEmpty() ? LdapClient::cn() : hostNameAttribute;
}



QStringList LdapObjectDirectory::computerAttributes(LdapDirectory* directory)
{
	QStringList attributes{directory->computerDisplayNameAttribute(), computerHostNameAttribute(directory)};

	const auto macAddressAttribute = directory->computerMacAddressAttribute();
	if (macAddressAttribute.isEmpty() == false)
	{
		attributes.append(macAddressAttribute);
	}

	const auto dnsNameAttribute = directory->computerDnsNameAttribute();
	if (dnsNameAttribute.isEmpty() == false)
	{
		attributes.append(dnsNameAttribute);
	}

	attributes.removeDuplicates();

	return attributes;
}
