// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QSortFilterProxyModel>

#include "ComputerControllerListModel.h"

class SpotlightModel : public QSortFilterProxyModel
{
	Q_OBJECT
public:
	static constexpr auto ControlInterfaceRole = ComputerControllerListModel::ControlInterfaceRole;

	SpotlightModel(QAbstractItemModel* sourceModel, QObject* parent = nullptr);

	void setIconSize(QSize size);
	void setUpdateInRealtime(bool enabled);

	void add(const ComputerController::Pointer& controlInterface);
	void remove(const ComputerController::Pointer& controlInterface);

	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;

protected:
	bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

private:
	void removeObsoleteControlInterfaces();

	ComputerControllerListModel* m_computerControllerListModel = nullptr;
	QSize m_iconSize;
	bool m_updateInRealtime{false};

	ComputerControllerList m_controlInterfaces;
};
