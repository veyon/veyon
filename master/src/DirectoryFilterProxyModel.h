// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QSortFilterProxyModel>
#include <QUuid>

class DirectoryFilterProxyModel : public QSortFilterProxyModel
{
	Q_OBJECT
public:
	explicit DirectoryFilterProxyModel(QObject* parent);

	void setGroupFilter(const QStringList& groupList);
	void setComputerExcludeFilter(const QStringList& computerExcludeList);
	void setEmptyGroupsExcluded(bool enabled);
	void setComputersExcluded(bool enabled);

	void fetchMore(const QModelIndex& parent) override;

Q_SIGNALS:
	// the objects of a container have been asked for by a view or by another model (not by this filter)
	void fetchRequested(const QUuid& objectUid);

protected:
	bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

private:
	bool filterAcceptsRowRecursive(const QModelIndex& index) const;
	bool parentContainerAccepted(const QModelIndex& index) const;

	QStringList m_groupList;
	QStringList m_computerExcludeList;
	bool m_excludeEmptyGroups = false;
	bool m_excludeComputers = false;
};
