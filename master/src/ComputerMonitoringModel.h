// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QSortFilterProxyModel>

#include "ComputerController.h"

class ComputerMonitoringModel : public QSortFilterProxyModel
{
	Q_OBJECT
public:
	explicit ComputerMonitoringModel(QObject* parent);

	int stateRole() const
	{
		return m_stateRole;
	}

	void setStateRole(int role);

	int userLoginNameRole() const
	{
		return m_userLoginNameRole;
	}

	void setUserLoginNameRole(int role);

	ComputerController::State stateFilter() const
	{
		return m_stateFilter;
	}

	void setStateFilter(ComputerController::State state);

	bool filterNonEmptyUserLoginNames() const
	{
		return m_filterNonEmptyUserLoginNames;
	}

	void setFilterNonEmptyUserLoginNames(bool enabled);

	bool filterUnverifiedComputers() const
	{
		return m_filterUnverifiedComputers;
	}

	// only computers whose connection does not prove their identity (status bar, 09-ui.md §7)
	void setFilterUnverifiedComputers(bool enabled);

protected:
	bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

private:
	int m_stateRole{-1};
	int m_userLoginNameRole{-1};
	ComputerController::State m_stateFilter{ComputerController::State::None};
	bool m_filterNonEmptyUserLoginNames{false};
	bool m_filterUnverifiedComputers{false};
};
