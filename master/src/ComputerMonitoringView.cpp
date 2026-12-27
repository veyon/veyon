// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ComputerControllerListModel.h"
#include "ComputerManager.h"
#include "ComputerMonitoringModel.h"
#include "ComputerMonitoringView.h"
#include "FeatureManager.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"
#include "VeyonMaster.h"


ComputerMonitoringView::ComputerMonitoringView() :
	m_master(VeyonCore::instance()->findChild<VeyonMaster*>())
{
	m_autoAdjustIconSize = VeyonCore::config().autoAdjustMonitoringIconSize() ||
		master()->userConfiguration().autoAdjustMonitoringIconSize();

	m_iconSizeAutoAdjustTimer.setInterval(IconSizeAdjustDelay);
	m_iconSizeAutoAdjustTimer.setSingleShot(true);
}



void ComputerMonitoringView::initializeView(QObject* self)
{
	const auto autoAdjust = [this]() { initiateIconSizeAutoAdjust(); };

	QObject::connect(&m_iconSizeAutoAdjustTimer, &QTimer::timeout, self, [this]() { performIconSizeAutoAdjust(); });
	QObject::connect(dataModel(), &ComputerMonitoringModel::rowsInserted, self, autoAdjust);
	QObject::connect(dataModel(), &ComputerMonitoringModel::rowsRemoved, self, autoAdjust);
	QObject::connect(&m_master->computerControllerListModel(), &ComputerControllerListModel::computerScreenSizeChanged, self,
					 [this]() { updateIconSize(); });

	setColors(VeyonCore::config().computerMonitoringBackgroundColor(),
			  VeyonCore::config().computerMonitoringTextColor());

	setComputerScreenSize(m_master->userConfiguration().monitoringScreenSize());
	updateIconSize();

	loadComputerPositions(m_master->userConfiguration().computerPositions());
	setUseCustomComputerPositions(m_master->userConfiguration().useCustomComputerPositions());
}



void ComputerMonitoringView::saveConfiguration()
{
	m_master->userConfiguration().setFilterPoweredOnComputers(dataModel()->stateFilter() != ComputerController::State::None);
	m_master->userConfiguration().setFilterComputersWithLoggedOnUsers(dataModel()->filterNonEmptyUserLoginNames());
	m_master->userConfiguration().setComputerPositions(saveComputerPositions());
	m_master->userConfiguration().setUseCustomComputerPositions(useCustomComputerPositions());
}



ComputerMonitoringModel* ComputerMonitoringView::dataModel() const
{
	return m_master->computerMonitoringModel();
}



QString ComputerMonitoringView::searchFilter() const
{
	return dataModel()->filterRegularExpression().pattern();
}



void ComputerMonitoringView::setSearchFilter(const QString& searchFilter)
{
	dataModel()->setFilterRegularExpression(searchFilter);
}



void ComputerMonitoringView::setFilterPoweredOnComputers(bool enabled)
{
	dataModel()->setStateFilter(enabled ? ComputerController::State::Connected :
										  ComputerController::State::None);
}



void ComputerMonitoringView::setFilterComputersWithLoggedOnUsers(bool enabled)
{
	dataModel()->setFilterNonEmptyUserLoginNames(enabled);
}



void ComputerMonitoringView::setFilterUnverifiedComputers(bool enabled)
{
	dataModel()->setFilterUnverifiedComputers(enabled);
}



void ComputerMonitoringView::setComputerScreenSize(int size)
{
	if (m_computerScreenSize != size)
	{
		const auto minSize = MinimumComputerScreenSize;
		const auto maxSize = MaximumComputerScreenSize;
		size = qBound<int>(minSize, size, maxSize);

		m_computerScreenSize = size;

		m_master->userConfiguration().setMonitoringScreenSize(size);

		m_master->computerControllerListModel().updateComputerScreenSize();
	}
}



int ComputerMonitoringView::computerScreenSize() const
{
	return m_computerScreenSize;
}



void ComputerMonitoringView::setAutoAdjustIconSize(bool enabled)
{
	m_autoAdjustIconSize = enabled;

	if (m_autoAdjustIconSize)
	{
		performIconSizeAutoAdjust();
	}
}



bool ComputerMonitoringView::performIconSizeAutoAdjust()
{
	m_iconSizeAutoAdjustTimer.stop();

	return m_autoAdjustIconSize && dataModel()->rowCount() > 0;
}



void ComputerMonitoringView::initiateIconSizeAutoAdjust()
{
	m_iconSizeAutoAdjustTimer.start();
}



void ComputerMonitoringView::updateIconSize()
{
	setIconSize(m_master->computerControllerListModel().computerScreenSize());
}



void ComputerMonitoringView::runFeature(const Feature& feature)
{
	auto computerControllers = selectedComputerControllers();
	if (computerControllers.isEmpty())
	{
		computerControllers = m_master->filteredComputerControllers();
	}

	runFeature(feature, computerControllers);
}



void ComputerMonitoringView::runFeature(const Feature& feature, const ComputerControllerList& computerControllers)
{
	const auto alreadyActive = feature.testFlag(Feature::Flag::Mode) &&
		isFeatureOrRelatedFeatureActive(computerControllers, feature.uid());

	if (feature.testFlag(Feature::Flag::Mode))
	{
		for (const auto& currentFeature : m_master->features())
		{
			// stop already active or all other active mode features
			if (currentFeature.testFlag(Feature::Flag::Mode) && (alreadyActive || currentFeature != feature))
			{
				VeyonCore::featureManager().stopFeature(*m_master, currentFeature, computerControllers);

				const auto subFeatures = m_master->subFeatures(currentFeature.uid());
				for (const auto& subFeature : subFeatures)
				{
					VeyonCore::featureManager().stopFeature(*m_master, subFeature, computerControllers);
				}
			}
		}
	}

	if (alreadyActive == false)
	{
		VeyonCore::featureManager().startFeature(*m_master, feature, computerControllers);
	}
}



bool ComputerMonitoringView::isFeatureOrRelatedFeatureActive(const ComputerControllerList& computerControllers,
															 Feature::Uid featureUid) const
{
	const auto& relatedFeatures = VeyonCore::featureManager().relatedFeatures(featureUid);

	for (const auto& controlInterface : computerControllers)
	{
		if (controlInterface->activeFeatures().contains(featureUid) ||
			std::find_if(relatedFeatures.begin(), relatedFeatures.end(),
						 [&controlInterface](const auto& relatedFeature) {
			return controlInterface->activeFeatures().contains(relatedFeature.uid());
		}) != relatedFeatures.end())
		{
			return true;
		}
	}

	return false;
}
