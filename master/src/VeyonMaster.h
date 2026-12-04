// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QPointer>

#include "Computer.h"
#include "ComputerController.h"
#include "Feature.h"
#include "VeyonMasterInterface.h"

class QModelIndex;

class BuiltinFeatures;
class ComputerControllerListModel;
class ComputerManager;
class ComputerMonitoringModel;
class MainWindow;
class UserConfiguration;

class QMessageBox;
class QTimer;

class VeyonMaster : public VeyonMasterInterface
{
	Q_OBJECT
public:
	explicit VeyonMaster(QObject* parent = nullptr);
	~VeyonMaster() override;

	UserConfiguration& userConfiguration()
	{
		return *m_userConfiguration;
	}

	ComputerManager& computerManager()
	{
		return *m_computerManager;
	}

	ComputerControllerListModel& computerControllerListModel()
	{
		return *m_computerControllerListModel;
	}

	ComputerMonitoringModel* computerMonitoringModel() const
	{
		return m_computerMonitoringModel;
	}

	const FeatureList& features() const
	{
		return m_features;
	}

	FeatureList subFeatures(Feature::Uid parentFeatureUid) const;

	FeatureList allFeatures() const;

	const Feature::Uid& currentMode() const
	{
		return m_currentMode;
	}

	QWidget* mainWindow() override;
	Configuration::Object* userConfigurationObject() override;
	void reloadSubFeatures() override;

	ComputerController& localSessionControlInterface() override
	{
		return m_localSessionControlInterface;
	}

	const ComputerControllerList& allComputerControllers() const override;

	ComputerControllerList selectedComputerControllers() const override;

	ComputerControllerList filteredComputerControllers() const override;

	void resetMode(Feature::Uid modeFeatureUid) override;

public Q_SLOTS:
	void runFeature(const Feature& feature);
	void enforceDesignatedMode(const QModelIndex& index);
	void stopAllFeatures(const ComputerControllerList& computerControllers);

private:
	static constexpr int LocalServerGracePeriod = 8000;

	void shutdown();

	// non-modal warning if the Veyon Server of this computer still can't be used after a grace period
	void checkLocalServer();
	void showLocalServerWarning();

	FeatureList featureList() const;

	UserConfiguration* m_userConfiguration;
	const FeatureList m_features;
	ComputerManager* m_computerManager;
	ComputerControllerListModel* m_computerControllerListModel;
	ComputerMonitoringModel* m_computerMonitoringModel;

	ComputerController m_localSessionControlInterface;

	MainWindow* m_mainWindow;
	QTimer* m_localServerGraceTimer{nullptr};
	QPointer<QMessageBox> m_localServerWarning;

	Feature::Uid m_currentMode;
};
