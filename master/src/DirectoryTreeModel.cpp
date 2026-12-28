// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DirectoryTreeModel.h"
#include "ObjectDirectory.h"

#if defined(QT_TESTLIB_LIB)
#include <QAbstractItemModelTester>
#endif


DirectoryTreeModel::DirectoryTreeModel(ObjectDirectory* directory, QObject* parent) :
	DirectoryObjectModel(parent),
	m_directory(directory)
{
#if defined(QT_TESTLIB_LIB)
	new QAbstractItemModelTester(this, QAbstractItemModelTester::FailureReportingMode::Warning, this);
#endif

	connect(m_directory, &ObjectDirectory::objectsAboutToBeInserted,
			this, &DirectoryTreeModel::beginInsertObjects);
	connect(m_directory, &ObjectDirectory::objectsInserted,
			this, &DirectoryTreeModel::endInsertObjects);

	connect(m_directory, &ObjectDirectory::objectsAboutToBeRemoved,
			this, &DirectoryTreeModel::beginRemoveObjects);
	connect(m_directory, &ObjectDirectory::objectsRemoved,
			this, &DirectoryTreeModel::endRemoveObjects);

	connect(m_directory, &ObjectDirectory::objectChanged,
			this, &DirectoryTreeModel::updateObject);
}



QModelIndex DirectoryTreeModel::index(int row, int column, const QModelIndex& parent) const
{
	// (a missing row would get the id of the root)
	if (row < 0 || column < 0 || row >= m_directory->childCount(parent.internalId()))
	{
		return {};
	}

	return createIndex(row, column, m_directory->childId(parent.internalId(), row));
}



QModelIndex DirectoryTreeModel::parent(const QModelIndex& index) const
{
	if (index.isValid() == false || index.internalId() == m_directory->rootId())
	{
		return {};
	}

	auto parentId = m_directory->parentId(index.internalId());
	if (parentId)
	{
		return objectIndex(parentId, index.column());
	}

	return {};
}



int DirectoryTreeModel::rowCount(const QModelIndex& parent) const
{
	if (parent.isValid() == false)
	{
		return m_directory->childCount(m_directory->rootId());
	}

	return m_directory->childCount(parent.internalId());
}



int DirectoryTreeModel::columnCount(const QModelIndex& parent) const
{
	Q_UNUSED(parent)

	return 1;
}



QVariant DirectoryTreeModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	if (section == 0 && orientation == Qt::Horizontal && role == Qt::DisplayRole)
	{
		return tr("Locations/Computers");
	}

	return {};
}



QVariant DirectoryTreeModel::data(const QModelIndex& index, int role) const
{
	if (index.isValid() == false || index.internalId() == m_directory->rootId())
	{
		return {};
	}

	const auto& directoryObject = object(index);

	if (directoryObject.isValid() == false)
	{
		return {};
	}

	switch (role)
	{
	case UidRole: return directoryObject.uid();
	case NameRole: return directoryObject.name();
	case TypeRole: return QVariant::fromValue(directoryObject.type());
	case HostAddressRole: return directoryObject.hostAddress();
	case MacAddressRole: return directoryObject.macAddress();
	case DirectoryAddressRole: return directoryObject.directoryAddress();
	case DnsHostNameRole: return directoryObject.dnsHostName();
	case AddressIsAuthoritativeRole: return directoryObject.isAddressAuthoritative();
	default: break;
	}

	return {};
}



bool DirectoryTreeModel::hasChildren(const QModelIndex& parent) const
{
	if (parent.isValid() == false)
	{
		return DirectoryObjectModel::hasChildren(parent);
	}

	const auto& directoryObject = object(parent);

	switch (directoryObject.type())
	{
	case DirectoryObject::Type::None:
	case DirectoryObject::Type::Host:
	case DirectoryObject::Type::Label:
		return false;
	default:
		break;
	}

	if (m_directory->childCount(directoryObject.modelId()) > 0)
	{
		return true;
	}

	if (directoryObject.isPopulated())
	{
		return false;
	}

	return true;
}



bool DirectoryTreeModel::canFetchMore(const QModelIndex& parent) const
{
	if (parent.isValid())
	{
		return object(parent).isPopulated() == false;
	}

	return false;
}



void DirectoryTreeModel::fetchMore(const QModelIndex& parent)
{
	m_directory->fetchObjects(object(parent));
}



void DirectoryTreeModel::beginInsertObjects(DirectoryObject::ModelId parentId, int index, int count)
{
	beginInsertRows(objectIndex(parentId), index, index + count - 1);
}



void DirectoryTreeModel::endInsertObjects()
{
	endInsertRows();
}



void DirectoryTreeModel::beginRemoveObjects(DirectoryObject::ModelId parentId, int index, int count)
{
	beginRemoveRows(objectIndex(parentId), index, index + count - 1);
}



void DirectoryTreeModel::endRemoveObjects()
{
	endRemoveRows();
}



void DirectoryTreeModel::updateObject(DirectoryObject::ModelId parentId, int row)
{
	const auto index = createIndex(row, 0, parentId);

	Q_EMIT dataChanged(index, index);
}



QModelIndex DirectoryTreeModel::objectIndex(DirectoryObject::ModelId object, int column) const
{
	if (object == m_directory->rootId())
	{
		return {};
	}

	const auto parentId = m_directory->parentId(object);
	const auto parentRow = m_directory->index(parentId, object);

	if (parentRow >= 0)
	{
		return createIndex(parentRow, column, object);
	}

	return {};
}



const DirectoryObject& DirectoryTreeModel::object(const QModelIndex& index) const
{
	return m_directory->object(index.parent().internalId(), index.internalId());
}
