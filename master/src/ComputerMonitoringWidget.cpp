// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QMenu>
#include <QScrollBar>
#include <QShowEvent>
#include <QTimer>

#include "ComputerControllerListModel.h"
#include "ComputerItemDelegate.h"
#include "ComputerMonitoringModel.h"
#include "ComputerMonitoringWidget.h"
#include "FeatureManager.h"
#include "VeyonConfiguration.h"
#include "VeyonMaster.h"


ComputerMonitoringWidget::ComputerMonitoringWidget(QWidget* parent) :
	FlexibleListView(parent),
	m_featureMenu(new QMenu(this)),
	m_itemsLayoutDebounceTimer(new QTimer(this))
{
	m_featureMenu->setToolTipsVisible(true);

	const auto computerMonitoringThumbnailSpacing = VeyonCore::config().computerMonitoringThumbnailSpacing();

	setContextMenuPolicy(Qt::CustomContextMenu);
	setAcceptDrops(true);
	setDragEnabled(true);
	setDragDropMode(QAbstractItemView::DropOnly);
	setDefaultDropAction(Qt::MoveAction);
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	setFlow(QListView::LeftToRight);
	setWrapping(true);
	setResizeMode(QListView::Adjust);
	setSpacing(computerMonitoringThumbnailSpacing);
	setViewMode(QListView::IconMode);
	setUniformItemSizes(true);
	setSelectionRectVisible(true);

	const auto fullLengthLabels = VeyonCore::config().computerMonitoringGridSizingMode() ==
		ComputerListModel::GridSizingMode::FullLengthLabels;
	setTextElideMode(fullLengthLabels ? Qt::ElideNone : Qt::ElideRight);
	setItemDelegate(new ComputerItemDelegate(fullLengthLabels, this));

	setUidRole(ComputerControllerListModel::UidRole);

	connect(this, &QListView::doubleClicked, this, &ComputerMonitoringWidget::runDoubleClickFeature);
	connect(this, &QListView::customContextMenuRequested,
			this, [this](QPoint pos) { showContextMenu(mapToGlobal(pos)); });

	connect(dataModel(), &ComputerMonitoringModel::dataChanged,
			this, &ComputerMonitoringWidget::handleSizeHintChanges);

	m_itemsLayoutDebounceTimer->setInterval(ItemsLayoutDebounceTimeout);
	m_itemsLayoutDebounceTimer->setSingleShot(true);
	connect(m_itemsLayoutDebounceTimer, &QTimer::timeout, this, &ComputerMonitoringWidget::doItemsLayout);

	initializeView(this);

	setModel(dataModel());
}



ComputerControllerList ComputerMonitoringWidget::selectedComputerControllers() const
{
	ComputerControllerList computerControllers;

	const auto selectedIndices = selectionModel()->selectedIndexes(); // clazy:exclude=inefficient-qlist
	computerControllers.reserve(selectedIndices.size());

	for (const auto& index : selectedIndices)
	{
		computerControllers.append(model()->data(index, ComputerControllerListModel::ControlInterfaceRole).value<ComputerController::Pointer>());
	}

	return computerControllers;
}



bool ComputerMonitoringWidget::performIconSizeAutoAdjust()
{
	if (isVisible() == false)
	{
		initiateIconSizeAutoAdjust();
		return false;
	}

	if (ComputerMonitoringView::performIconSizeAutoAdjust() == false)
	{
		return false;
	}

	m_ignoreResizeEvent = true;

	auto size = iconSize().width();

	setComputerScreenSize(size);
	QApplication::processEvents();

	while (verticalScrollBar()->isVisible() == false &&
		   horizontalScrollBar()->isVisible() == false &&
		   size < MaximumComputerScreenSize)
	{
		size += IncreaseIconSizeStepSize;
		setComputerScreenSize(size);
		QApplication::processEvents();
	}

	while ((verticalScrollBar()->isVisible() ||
			horizontalScrollBar()->isVisible()) &&
		   size > MinimumComputerScreenSize)
	{
		const auto scrollMax = std::max(verticalScrollBar()->maximum(), horizontalScrollBar()->maximum());
		size -= std::max(DecreaseIconSizeMinimumStepSize, std::min(size / 10, scrollMax / 5));
		setComputerScreenSize(size);
		QApplication::processEvents();
	}

	Q_EMIT computerScreenSizeAdjusted(size);

	m_ignoreResizeEvent = false;

	return true;
}



void ComputerMonitoringWidget::handleSizeHintChanges(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QVector<int>& roles)
{
	Q_UNUSED(topLeft);
	Q_UNUSED(bottomRight);

	if (roles.contains(Qt::SizeHintRole))
	{
		m_itemsLayoutDebounceTimer->start();
	}
}



void ComputerMonitoringWidget::setUseCustomComputerPositions(bool enabled)
{
	setFlexible(enabled);
	initiateIconSizeAutoAdjust();
}



void ComputerMonitoringWidget::alignComputers()
{
	alignToGrid();
}



void ComputerMonitoringWidget::showContextMenu(QPoint globalPos)
{
	// the selection can get lost while the menu is open (e.g. a computer leaving a filtered view):
	// the chosen feature is run for the computers the menu has been opened for
	m_featureMenuComputerControllers = selectedComputerControllers();
	m_featureMenuOpen = true;

	populateFeatureMenu(m_featureMenuComputerControllers);

	m_featureMenu->exec(globalPos);

	m_featureMenuOpen = false;
	m_featureMenuComputerControllers.clear();
}



void ComputerMonitoringWidget::runFeatureFromMenu(const Feature& feature)
{
	// opened without a selection (or triggered otherwise): all computers shown
	if (m_featureMenuOpen == false || m_featureMenuComputerControllers.isEmpty())
	{
		runFeature(feature);
		return;
	}

	// never fall back to all computers, and leave out those removed from the list meanwhile; after the
	// list has been reloaded the same computers are represented by other objects
	const auto& allComputerControllers = master()->computerControllerListModel().computerControllers();
	ComputerControllerList computerControllers;
	computerControllers.reserve(m_featureMenuComputerControllers.size());
	for (const auto& controlInterface : std::as_const(m_featureMenuComputerControllers))
	{
		if (allComputerControllers.contains(controlInterface))
		{
			computerControllers.append(controlInterface);
			continue;
		}

		for (const auto& currentControlInterface : allComputerControllers)
		{
			if (currentControlInterface->computer() == controlInterface->computer())
			{
				computerControllers.append(currentControlInterface);
				break;
			}
		}
	}

	if (computerControllers.isEmpty())
	{
		vWarning() << "the computers the menu was opened for are no longer available";
		return;
	}

	runFeature(feature, computerControllers);
}



void ComputerMonitoringWidget::setIconSize(const QSize& size)
{
	QAbstractItemView::setIconSize(size);
}



void ComputerMonitoringWidget::setColors(const QColor& backgroundColor, const QColor& textColor)
{
	auto pal = palette();
	if (VeyonCore::useDarkMode())
	{
		pal.setColor(QPalette::Base, textColor);
		pal.setColor(QPalette::Text, backgroundColor);
	}
	else
	{
		pal.setColor(QPalette::Base, backgroundColor);
		pal.setColor(QPalette::Text, textColor);
	}
	setPalette(pal);
}



QJsonArray ComputerMonitoringWidget::saveComputerPositions()
{
	return savePositions();
}



bool ComputerMonitoringWidget::useCustomComputerPositions()
{
	return flexible();
}



void ComputerMonitoringWidget::loadComputerPositions(const QJsonArray& positions)
{
	loadPositions(positions);
}



void ComputerMonitoringWidget::populateFeatureMenu(const ComputerControllerList& computerControllers)
{
	Plugin::Uid previousPluginUid;

	m_featureMenu->clear();

	for (const auto& feature : master()->features())
	{
		if (feature.testFlag(Feature::Flag::Meta))
		{
			continue;
		}

		Plugin::Uid pluginUid = VeyonCore::featureManager().pluginUid(feature.uid());

		if (previousPluginUid.isNull() == false &&
			pluginUid != previousPluginUid &&
			feature.testFlag(Feature::Flag::Mode) == false)
		{
			m_featureMenu->addSeparator();
		}

		previousPluginUid = pluginUid;

		if (feature.displayNameActive().isEmpty() == false &&
			isFeatureOrRelatedFeatureActive(computerControllers, feature.uid()))
		{
			addFeatureToMenu(feature, feature.displayNameActive(), {});
		}
		else
		{
			const auto subFeatures = master()->subFeatures(feature.uid());
			if (subFeatures.isEmpty())
			{
				addFeatureToMenu(feature, feature.displayName(),
								 VeyonCore::featureManager().unavailableReason(feature.uid(), computerControllers));
			}
			else
			{
				addSubFeaturesToMenu(feature, subFeatures, feature.displayName());
			}
		}
	}
}



void ComputerMonitoringWidget::addFeatureToMenu(const Feature& feature, const QString& label, const QString& unavailableReason)
{
	auto action = m_featureMenu->addAction(QIcon(feature.iconUrl()),
										   label,
										   this, [=, this]() { runFeatureFromMenu(feature); });
	if (unavailableReason.isEmpty() == false)
	{
		action->setEnabled(false);
		action->setToolTip(unavailableReason);
	}
}



void ComputerMonitoringWidget::addSubFeaturesToMenu(const Feature& parentFeature, const FeatureList& subFeatures, const QString& label)
{
	auto menu = m_featureMenu->addMenu(QIcon(parentFeature.iconUrl()), label);

	for (const auto& subFeature : subFeatures)
	{
		menu->addAction(QIcon(subFeature.iconUrl()), subFeature.displayName(),
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
						subFeature.shortcut(),
#endif
						this, [=, this]() { runFeatureFromMenu(subFeature); }
#if QT_VERSION < QT_VERSION_CHECK(6, 3, 0)
						,
						subFeature.shortcut()
#endif
		);
	}
}



void ComputerMonitoringWidget::runDoubleClickFeature(const QModelIndex& index)
{
	const Feature& feature = VeyonCore::featureManager().feature(VeyonCore::config().computerDoubleClickFeature());

	if (index.isValid() && feature.isValid())
	{
		selectionModel()->select(index, QItemSelectionModel::SelectCurrent);
		runFeature(feature);
	}
}



void ComputerMonitoringWidget::resetIgnoreNumberOfMouseEvents()
{
	m_ignoreNumberOfMouseEvents = IgnoredNumberOfMouseEventsWhileHold;
}



void ComputerMonitoringWidget::runMousePressAndHoldFeature()
{
	m_mousePressAndHold.stop();
	const auto selectedInterfaces = selectedComputerControllers();
	if (!m_ignoreMousePressAndHoldEvent &&
		selectedInterfaces.count() > 0 &&
		selectedInterfaces.count() < 2 &&
		selectedInterfaces.first()->state() == ComputerController::State::Connected &&
		selectedInterfaces.first()->hasValidFramebuffer())
	{
		m_ignoreMousePressAndHoldEvent = true;
		resetIgnoreNumberOfMouseEvents();
		delete m_computerZoomWidget;
		m_computerZoomWidget = new ComputerZoomWidget(selectedInterfaces.first());
		connect(m_computerZoomWidget, &ComputerZoomWidget::keypressInComputerZoomWidget, this, &ComputerMonitoringWidget::resetIgnoreNumberOfMouseEvents);
	}
}



void ComputerMonitoringWidget::stopMousePressAndHoldFeature()
{
	m_ignoreMousePressAndHoldEvent = false;
	m_ignoreNumberOfMouseEvents = 0;
	if (m_computerZoomWidget)
	{
		disconnect(m_computerZoomWidget, &ComputerZoomWidget::keypressInComputerZoomWidget, this, &ComputerMonitoringWidget::resetIgnoreNumberOfMouseEvents);
		m_computerZoomWidget->close();
		delete m_computerZoomWidget;
		m_computerZoomWidget = nullptr;
	}
}



void ComputerMonitoringWidget::mousePressEvent(QMouseEvent* event)
{
	if (event->buttons() == Qt::LeftButton && indexAt(event->pos()).isValid())
	{
		if (!m_ignoreMousePressAndHoldEvent)
		{
			m_mousePressAndHold.setInterval(500);
			m_mousePressAndHold.start();
			connect(&m_mousePressAndHold, &QTimer::timeout, this, &ComputerMonitoringWidget::runMousePressAndHoldFeature, Qt::UniqueConnection);
		}
	}
	QListView::mousePressEvent(event);
}



void ComputerMonitoringWidget::mouseReleaseEvent(QMouseEvent* event)
{
	m_mousePressAndHold.stop();
	if (m_ignoreMousePressAndHoldEvent)
	{
		stopMousePressAndHoldFeature();
	}
	QListView::mouseReleaseEvent(event);
}



void ComputerMonitoringWidget::mouseMoveEvent(QMouseEvent* event)
{
	m_mousePressAndHold.stop();
	if (m_ignoreNumberOfMouseEvents <= 0)
	{
		if (m_ignoreMousePressAndHoldEvent)
		{
			stopMousePressAndHoldFeature();
		}

		QListView::mouseMoveEvent(event);
	}
	else
	{
		m_ignoreNumberOfMouseEvents--;
		event->accept();
	}
}



void ComputerMonitoringWidget::resizeEvent(QResizeEvent* event)
{
	FlexibleListView::resizeEvent(event);

	if (m_ignoreResizeEvent == false)
	{
		initiateIconSizeAutoAdjust();
	}
}



void ComputerMonitoringWidget::showEvent(QShowEvent* event)
{
	if (event->spontaneous() == false)
	{
		initiateIconSizeAutoAdjust();
	}

	FlexibleListView::showEvent(event);
}



void ComputerMonitoringWidget::wheelEvent(QWheelEvent* event)
{
	if (m_ignoreWheelEvent == false &&
		event->modifiers().testFlag(Qt::ControlModifier))
	{
		setComputerScreenSize(iconSize().width() + event->angleDelta().y() / 8);

		Q_EMIT computerScreenSizeAdjusted(computerScreenSize());

		event->accept();
	}
	else
	{
		QListView::wheelEvent(event);
	}
}
