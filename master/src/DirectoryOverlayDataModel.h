// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "DirectoryObject.h"
#include "KExtraColumnsProxyModel.h"

class DirectoryOverlayDataModel : public KExtraColumnsProxyModel
{
	Q_OBJECT
public:
	explicit DirectoryOverlayDataModel(const QStringList& overlayDataHeaders,
									   QObject* parent = nullptr);

	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;

	bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::DisplayRole) override;

	QVariant extraColumnData(const QModelIndex& parent, int row, int extraColumn, int role = Qt::DisplayRole) const override;

	bool setExtraColumnData(const QModelIndex& parent, int row, int extraColumn, const QVariant& data, int role = Qt::DisplayRole) override;


private:
	DirectoryObject::Uid lookupDirectoryObjectId(const QModelIndex& index) const;
	DirectoryObject::Uid lookupDirectoryObjectId(const QModelIndex& parent, int row) const;

	int m_overlayDataRole;
	QHash<DirectoryObject::Uid, QMap<int, QVariant>> m_overlayData;
	QHash<DirectoryObject::Uid, QList<QVariant>> m_extraColumnsData;
};
