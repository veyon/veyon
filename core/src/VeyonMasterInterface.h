// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ComputerController.h"
#include "Configuration/Object.h"

class BuiltinFeatures;
class ComputerController;
class QWidget;

class VEYON_CORE_EXPORT VeyonMasterInterface : public QObject
{
	Q_OBJECT
public:
	explicit VeyonMasterInterface(QObject* parent) :
		QObject(parent)
	{
	}

	~VeyonMasterInterface() override = default;

	virtual QWidget* mainWindow() = 0;
	virtual Configuration::Object* userConfigurationObject() = 0;
	virtual void reloadSubFeatures() = 0;

	virtual ComputerController& localSessionControlInterface() = 0;

	virtual const ComputerControllerList& allComputerControllers() const = 0;
	virtual ComputerControllerList selectedComputerControllers() const = 0;
	virtual ComputerControllerList filteredComputerControllers() const = 0;

	// a mode feature ended on its own (e.g. its start failed): if it is the current mode, switch back
	// to the monitoring mode, so that the next click on the feature starts it again
	virtual void resetMode(Feature::Uid modeFeatureUid) = 0;

Q_SIGNALS:
	void computerControllerListModelAboutToReset();
};
