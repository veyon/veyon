// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonObject>

#include "BuiltinDirectory.h"
#include "BuiltinDirectoryConfiguration.h"


BuiltinDirectory::BuiltinDirectory(BuiltinDirectoryConfiguration& configuration, QObject* parent) :
	ObjectDirectory(parent),
	m_configuration(configuration)
{
}



void BuiltinDirectory::update()
{
	m_configuration.reloadFromStore();

	const auto directoryObjects = m_configuration.directoryObjects();

	DirectoryObjectUidList groupUids;

	for (const auto& directoryObjectValue : directoryObjects)
	{
		const DirectoryObject directoryObject(directoryObjectValue.toObject());

		if (directoryObject.type() == DirectoryObject::Type::Location)
		{
			groupUids.append(directoryObject.uid()); // clazy:exclude=reserve-candidates

			addOrUpdateObject(directoryObject, rootObject());

			updateLocation(directoryObject, directoryObjects);
		}
	}

	removeObjects(rootObject(), [groupUids](const DirectoryObject& object) {
		return object.type() == DirectoryObject::Type::Location && groupUids.contains(object.uid()) == false;
	});
}



void BuiltinDirectory::updateLocation(const DirectoryObject& locationObject, const QJsonArray& directoryObjects)
{
	DirectoryObjectUidList computerUids;

	for (const auto& directoryObjectValue : directoryObjects)
	{
		DirectoryObject directoryObject(directoryObjectValue.toObject());

		if (directoryObject.parentUid() == locationObject.uid())
		{
			computerUids.append(directoryObject.uid()); // clazy:exclude=reserve-candidates
			addOrUpdateObject(directoryObject, locationObject);
		}
	}

	removeObjects(locationObject, [computerUids](const DirectoryObject& object) { return object.type() == DirectoryObject::Type::Host && computerUids.contains(object.uid()) == false; });
}
