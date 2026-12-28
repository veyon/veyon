// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QTimer>

#include "HostAddress.h"
#include "ObjectDirectory.h"


ObjectDirectory::ObjectDirectory(QObject* parent) :
	QObject(parent),
	m_updateTimer(new QTimer(this)),
	m_propagateChangedObjectsTimer(new QTimer(this)),
	m_objects(),
	m_invalidObject(DirectoryObject::Type::None),
	m_rootObject(DirectoryObject::Type::Root),
	m_defaultObjectList()
{
	connect(m_updateTimer, &QTimer::timeout, this, &ObjectDirectory::update);

	connect(m_propagateChangedObjectsTimer, &QTimer::timeout,
			this, &ObjectDirectory::propagateChildObjectChanges);
	m_propagateChangedObjectsTimer->setInterval(ObjectChangePropagationTimeout);
	m_propagateChangedObjectsTimer->setSingleShot(true);

	// insert root item
	m_objects[rootId()] = {};
}



void ObjectDirectory::setUpdateInterval(int interval)
{
	if (interval >= MinimumUpdateInterval)
	{
		m_updateTimer->start(interval * 1000);
	}
	else
	{
		m_updateTimer->stop();
	}
}



const DirectoryObjectList& ObjectDirectory::objects(const DirectoryObject& parent) const
{
	if (parent.type() == DirectoryObject::Type::Root || parent.isContainer())
	{
		const auto it = m_objects.constFind(parent.modelId());
		if (it != m_objects.end())
		{
			return it.value();
		}
	}

	return m_defaultObjectList;
}



const DirectoryObject& ObjectDirectory::object(DirectoryObject::ModelId parent, DirectoryObject::ModelId object) const
{
	if (object == rootId())
	{
		return m_rootObject;
	}

	const auto it = m_objects.constFind(parent);
	if (it != m_objects.end())
	{
		for (const auto& entry : *it)
		{
			if (entry.modelId() == object)
			{
				return entry;
			}
		}
	}

	return m_invalidObject;
}



int ObjectDirectory::index(DirectoryObject::ModelId parent, DirectoryObject::ModelId child) const
{
	const auto it = m_objects.constFind(parent);
	if (it != m_objects.end())
	{
		int index = 0;
		for (const auto& entry : *it)
		{
			if (entry.modelId() == child)
			{
				return index;
			}
			++index;
		}
	}

	return -1;
}



int ObjectDirectory::childCount(DirectoryObject::ModelId parent) const
{
	const auto it = m_objects.constFind(parent);
	if (it != m_objects.end())
	{
		return it->count();
	}

	return 0;
}



DirectoryObject::ModelId ObjectDirectory::childId(DirectoryObject::ModelId parent, int index) const
{
	const auto it = m_objects.constFind(parent);
	if (it != m_objects.end())
	{
		if (index < it->count())
		{
			return it->at(index).modelId();
		}
	}

	return 0;
}



DirectoryObject::ModelId ObjectDirectory::parentId(DirectoryObject::ModelId child) const
{
	if (child == rootId())
	{
		return 0;
	}

	const auto parentIt = m_parentIds.constFind(child);
	if (parentIt != m_parentIds.constEnd())
	{
		return parentIt.value();
	}

	// an object which is in several containers is only registered for one of them
	for (auto it = m_objects.constBegin(); it != m_objects.constEnd(); ++it)
	{
		const auto& objectList = it.value();

		for (const auto& object : objectList)
		{
			if (object.modelId() == child)
			{
				return it.key();
			}
		}
	}

	return 0;
}



DirectoryObject::ModelId ObjectDirectory::rootId() const
{
	return m_rootObject.modelId();
}



QVariant ObjectDirectory::queryObjectAttribute(DirectoryObject::Uid objectUid, DirectoryObject::Attribute attribute)
{
	for (auto it = m_objects.constBegin(); it != m_objects.constEnd(); ++it)
	{
		const auto& objectList = it.value();

		for (const auto& object : objectList)
		{
			if (object.uid() == objectUid)
			{
				return object.attributeValue(attribute);
			}
		}
	}

	return {};
}



DirectoryObjectList ObjectDirectory::queryObjects(DirectoryObject::Type type,
												  DirectoryObject::Attribute attribute,
												  const QVariant& value)
{
	if (hasObjects() == false)
	{
		update();
	}

	DirectoryObjectList objects;

	// comparing host addresses of different kinds resolves the given name or address, except for
	// a fully qualified name which only has to be shortened to compare it with a host name
	const auto compareHostAddressesLiterally = attribute == DirectoryObject::Attribute::HostAddress &&
		m_hostNameResolutionEnabled == false;
	const auto hostAddress = compareHostAddressesLiterally ? value.toString() : QString();
	const auto hostName = compareHostAddressesLiterally && HostAddress(hostAddress).type() == HostAddress::Type::FullyQualifiedDomainName ? HostAddress(hostAddress).convert(HostAddress::Type::HostName) : QString();
	const auto hasAttributeValue = [&](const DirectoryObject& object) {
		if (compareHostAddressesLiterally)
		{
			return object.hostAddress().compare(hostAddress, Qt::CaseInsensitive) == 0 ||
				(hostName.isEmpty() == false && object.hostAddress().compare(hostName, Qt::CaseInsensitive) == 0);
		}
		return object.isAttributeValueEqual(attribute, value, Qt::CaseInsensitive);
	};

	for (auto it = m_objects.constBegin(); it != m_objects.constEnd(); ++it)
	{
		const auto& objectList = it.value();

		for (const auto& object : objectList)
		{
			if ((type == DirectoryObject::Type::None || object.type() == type) &&
				(attribute == DirectoryObject::Attribute::None || hasAttributeValue(object)))
			{
				objects.append(object);
			}
		}
	}

	return objects;
}



DirectoryObjectList ObjectDirectory::queryParents(const DirectoryObject& child)
{
	if (hasObjects() == false)
	{
		update();
	}

	DirectoryObjectList parents;
	auto current = child;
	for (int depth = 0; current.type() != DirectoryObject::Type::Root && depth < 64; ++depth)
	{
		bool found = false;
		for (auto it = m_objects.constBegin(); it != m_objects.constEnd() && found == false; ++it)
		{
			for (const auto& object : it.value())
			{
				if (object.uid() == current.parentUid())
				{
					parents.prepend(object);
					current = object;
					found = true;
					break;
				}
			}
		}

		if (found == false)
		{
			break;
		}
	}

	return parents;
}



std::optional<DirectoryObjectList> ObjectDirectory::tryQueryObjects(DirectoryObject::Type type,
																	DirectoryObject::Attribute attribute,
																	const QVariant& value)
{
	return queryObjects(type, attribute, value);
}



std::optional<DirectoryObjectList> ObjectDirectory::tryQueryParents(const DirectoryObject& child)
{
	return queryParents(child);
}



void ObjectDirectory::fetchObjects(const DirectoryObject& object)
{
	if (object.type() == DirectoryObject::Type::Root)
	{
		update();
	}

	setObjectPopulated(object);
}



bool ObjectDirectory::hasObjects() const
{
	return m_objects.size() > 1;
}



void ObjectDirectory::addOrUpdateObject(const DirectoryObject& directoryObject, const DirectoryObject& parent)
{
	if (m_objects.contains(parent.modelId()) == false)
	{
		vCritical() << "parent" << parent.toJson() << "does not exist for object" << directoryObject.toJson();
		return;
	}

	auto completeDirectoryObject = directoryObject;
	if (completeDirectoryObject.parentUid().isNull())
	{
		completeDirectoryObject.setParentUid(parent.uid());
	}
	// objects can only lose authority here (e.g. those a directory broker passes on keep theirs)
	if (addressesAreAuthoritative() == false)
	{
		completeDirectoryObject.setAddressAuthoritative(false);
	}
	if (completeDirectoryObject.isAddressAuthoritative() == false)
	{
		completeDirectoryObject.setDnsHostName({});
	}

	auto& objectList = m_objects[parent.modelId()]; // clazy:exclude=detaching-member
	const auto index = objectList.indexOf(completeDirectoryObject);

	if (index < 0)
	{
		Q_EMIT objectsAboutToBeInserted(parent.modelId(), objectList.count(), 1);

		objectList.append(completeDirectoryObject);
		m_parentIds[completeDirectoryObject.modelId()] = parent.modelId();
		if (completeDirectoryObject.isContainer())
		{
			m_objects[completeDirectoryObject.modelId()] = {};
		}

		Q_EMIT objectsInserted();

		propagateChildObjectChange(parent.modelId());
	}
	else if (objectList[index].exactMatch(completeDirectoryObject) == false)
	{
		objectList.replace(index, completeDirectoryObject);
		propagateChildObjectChange(parent.modelId());
	}
}



void ObjectDirectory::removeObjects(const DirectoryObject& parent, const DirectoryObjectFilter& removeObjectFilter)
{
	if (m_objects.contains(parent.modelId()) == false)
	{
		return;
	}

	auto& objectList = m_objects[parent.modelId()]; // clazy:exclude=detaching-member
	int index = 0;
	QList<DirectoryObject::ModelId> groupsToRemove;

	for (auto it = objectList.begin(); it != objectList.end();)
	{
		if (removeObjectFilter(*it))
		{
			if (it->isContainer())
			{
				groupsToRemove.append(it->modelId());
			}

			Q_EMIT objectsAboutToBeRemoved(parent.modelId(), index, 1);
			if (m_parentIds.value(it->modelId()) == parent.modelId())
			{
				m_parentIds.remove(it->modelId());
			}
			it = objectList.erase(it);
			Q_EMIT objectsRemoved();
			propagateChildObjectChange(parent.modelId());
		}
		else
		{
			++it;
			++index;
		}
	}

	for (const auto& groupId : groupsToRemove)
	{
		removeChildObjects(groupId);
	}
}



void ObjectDirectory::removeChildObjects(DirectoryObject::ModelId parentId)
{
	const auto children = m_objects.take(parentId);
	for (const auto& child : children)
	{
		if (m_parentIds.value(child.modelId()) == parentId)
		{
			m_parentIds.remove(child.modelId());
		}
		if (child.isContainer())
		{
			removeChildObjects(child.modelId());
		}
	}
}



void ObjectDirectory::replaceObjects(const DirectoryObjectList& objects, const DirectoryObject& parent)
{
	for (const auto& object : objects)
	{
		addOrUpdateObject(object, parent);
	}

	removeObjects(parent, [&objects](const DirectoryObject& object) { return objects.contains(object) == false; });
}



void ObjectDirectory::setObjectPopulated(const DirectoryObject& directoryObject)
{
	const auto objectModelId = directoryObject.modelId();

	auto it = m_objects.find(parentId(objectModelId)); // clazy:exclude=detaching-member
	if (it != m_objects.end())
	{
		for (auto& entry : *it)
		{
			if (entry.modelId() == objectModelId)
			{
				entry.setPopulated();
				break;
			}
		}
	}
}



void ObjectDirectory::propagateChildObjectChange(DirectoryObject::ModelId objectId, int depth)
{
	if (objectId != 0)
	{
		if (m_changedObjectIds.contains(objectId))
		{
			m_changedObjectIds.removeAll(objectId);
		}

		m_changedObjectIds.append(objectId);

		propagateChildObjectChange(parentId(objectId), depth + 1);

		if (depth == 0)
		{
			m_propagateChangedObjectsTimer->stop();
			m_propagateChangedObjectsTimer->start();
		}
	}
}



void ObjectDirectory::propagateChildObjectChanges()
{
	for (auto it = m_changedObjectIds.constBegin(), end = m_changedObjectIds.constEnd();
		 it != end; ++it)
	{
		const auto parentObjectId = parentId(*it);
		const auto childIndex = index(parentObjectId, *it);

		Q_EMIT objectChanged(parentObjectId, childIndex);
	}

	m_changedObjectIds.clear();
}
