// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include "ComputerMonitoringView.h"
#include "Configuration/Object.h"
#include "Configuration/Property.h"
#include "SlideshowPanel.h"
#include "VeyonMaster.h"

// clazy:excludeall=ctor-missing-parent-argument,copyable-polymorphic

class UserConfiguration : public Configuration::Object
{
	Q_OBJECT
public:
	UserConfiguration(const QString& storeName);
	explicit UserConfiguration(Configuration::Store* store);

#define FOREACH_PERSONAL_CONFIG_PROPERTY(OP) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), QJsonArray, checkedDirectoryObjects, setCheckedDirectoryObjects, "CheckedNetworkObjects", "UI", QJsonArray(), Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), QJsonArray, computerPositions, setComputerPositions, "ComputerPositions", "UI", QJsonArray(), Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, useCustomComputerPositions, setUseCustomComputerPositions, "UseCustomComputerPositions", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, filterPoweredOnComputers, setFilterPoweredOnComputers, "FilterPoweredOnComputers", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, filterComputersWithLoggedOnUsers, setFilterComputersWithLoggedOnUsers, "FilterComputersWithLoggedOnUsers", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), int, monitoringScreenSize, setMonitoringScreenSize, "MonitoringScreenSize", "UI", ComputerMonitoringView::DefaultComputerScreenSize, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, autoAdjustMonitoringIconSize, setAutoAdjustMonitoringIconSize, "AutoAdjustMonitoringIconSize", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), int, slideshowDuration, setSlideshowDuration, "SlideshowDuration", "UI", SlideshowPanel::DefaultDuration, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, spotlightRealtime, setSpotlightRealtime, "SpotlightRealtime", "UI", true, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), int, defaultRole, setDefaultRole, "DefaultRole", "Authentication", 0, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, toolButtonIconOnlyMode, setToolButtonIconOnlyMode, "ToolButtonIconOnlyMode", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), bool, noToolTips, setNoToolTips, "NoToolTips", "UI", false, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), QJsonObject, splitterStates, setSplitterStates, "SplitterStates", "UI", {}, Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), QString, windowState, setWindowState, "WindowState", "UI", QString(), Configuration::Property::Flag::Standard) \
	OP(UserConfiguration, VeyonMaster::userConfiguration(), QString, windowGeometry, setWindowGeometry, "WindowGeometry", "UI", QString(), Configuration::Property::Flag::Standard)

	FOREACH_PERSONAL_CONFIG_PROPERTY(DECLARE_CONFIG_PROPERTY)
};
