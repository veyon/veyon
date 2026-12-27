// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTimer>

#include "ComputerController.h"

class ComputerMonitoringModel;
class VeyonMaster;

// clazy:excludeall=copyable-polymorphic

class ComputerMonitoringView
{
public:
	static constexpr int MinimumComputerScreenSize = 50;
	static constexpr int MaximumComputerScreenSize = 1000;
	static constexpr int DefaultComputerScreenSize = 150;

	static constexpr auto IncreaseIconSizeStepSize = 20;
	static constexpr auto DecreaseIconSizeMinimumStepSize = 5;
	static constexpr auto IconSizeAdjustDelay = 250;

	ComputerMonitoringView();
	virtual ~ComputerMonitoringView() = default;

	void initializeView(QObject* self);

	void saveConfiguration();

	ComputerMonitoringModel* dataModel() const;

	virtual ComputerControllerList selectedComputerControllers() const = 0;
	ComputerControllerList filteredComputerControllers() const;

	QString searchFilter() const;
	void setSearchFilter(const QString& searchFilter);

	void setFilterPoweredOnComputers(bool enabled);
	void setFilterComputersWithLoggedOnUsers(bool enabled);
	void setFilterUnverifiedComputers(bool enabled);

	void setComputerScreenSize(int size);
	int computerScreenSize() const;

	virtual void alignComputers() = 0;

	bool autoAdjustIconSize() const
	{
		return m_autoAdjustIconSize;
	}
	void setAutoAdjustIconSize(bool enabled);

protected:
	virtual void setColors(const QColor& backgroundColor, const QColor& textColor) = 0;
	virtual QJsonArray saveComputerPositions() = 0;
	virtual bool useCustomComputerPositions() = 0;
	virtual void loadComputerPositions(const QJsonArray& positions) = 0;
	virtual void setUseCustomComputerPositions(bool enabled) = 0;
	virtual void setIconSize(const QSize& size) = 0;

	virtual bool performIconSizeAutoAdjust();

	void initiateIconSizeAutoAdjust();
	void updateIconSize();

	VeyonMaster* master() const
	{
		return m_master;
	}

	// for the selected computers or, if none is selected, for all computers shown
	void runFeature(const Feature& feature);
	void runFeature(const Feature& feature, const ComputerControllerList& computerControllers);

	bool isFeatureOrRelatedFeatureActive(const ComputerControllerList& computerControllers,
										 Feature::Uid featureUid) const;

private:
	VeyonMaster* m_master{nullptr};
	int m_computerScreenSize{DefaultComputerScreenSize};

	bool m_autoAdjustIconSize{false};
	QTimer m_iconSizeAutoAdjustTimer{};
};
