// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "DirectoryObjectModel.h"

class ObjectDirectory;

class DirectoryTreeModel : public DirectoryObjectModel
{
	Q_OBJECT
public:
	explicit DirectoryTreeModel(ObjectDirectory* directory, QObject* parent = nullptr);

	QModelIndex index(int row, int column,
					  const QModelIndex& parent = QModelIndex()) const override;
	QModelIndex parent(const QModelIndex& index) const override;

	int rowCount(const QModelIndex& parent = QModelIndex()) const override;
	int columnCount(const QModelIndex& parent = QModelIndex()) const override;

	QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;

	bool hasChildren(const QModelIndex& parent) const override;
	bool canFetchMore(const QModelIndex& parent) const override;
	void fetchMore(const QModelIndex& parent) override;


private:
	void beginInsertObjects(DirectoryObject::ModelId parentId, int index, int count);
	void endInsertObjects();

	void beginRemoveObjects(DirectoryObject::ModelId parentId, int index, int count);
	void endRemoveObjects();

	void updateObject(DirectoryObject::ModelId parent, int index);

	QModelIndex objectIndex(DirectoryObject::ModelId object, int column = 0) const;
	const DirectoryObject& object(const QModelIndex& index) const;

	ObjectDirectory* m_directory;
};
