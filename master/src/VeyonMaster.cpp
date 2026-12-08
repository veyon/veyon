// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostAddress>
#include <QMessageBox>

#include "BuiltinFeatures.h"
#include "ComputerControllerListModel.h"
#include "ComputerManager.h"
#include "ComputerMonitoringModel.h"
#include "FeatureManager.h"
#include "LocalServerWatch.h"
#include "MainWindow.h"
#include "MonitoringMode.h"
#include "PluginManager.h"
#include "TransportStateInfo.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"
#include "VeyonMaster.h"
#include "pki/TlsConfiguration.h"


VeyonMaster::VeyonMaster(QObject* parent) :
	VeyonMasterInterface(parent),
	m_userConfiguration(new UserConfiguration(QStringLiteral("VeyonMaster"))),
	m_features(featureList()),
	m_computerManager(new ComputerManager(*m_userConfiguration, this)),
	m_computerControllerListModel(new ComputerControllerListModel(this, this)),
	m_computerMonitoringModel(new ComputerMonitoringModel(this)),
	m_localSessionControlInterface(Computer(DirectoryObject::Uid::createUuid(),
											QStringLiteral("localhost"),
											QStringLiteral("%1").arg(QHostAddress(QHostAddress::LocalHost).toString())),
								   VeyonCore::config().veyonServerPort() + VeyonCore::sessionId(),
								   this),
	m_mainWindow(nullptr),
	m_currentMode(VeyonCore::builtinFeatures().monitoringMode().feature().uid())
{
	if (m_userConfiguration->isStoreWritable() == false)
	{
		QMessageBox::information(nullptr,
								 tr("No write access"),
								 tr("Could not save your personal settings! Please check the user configuration "
									"file path using Veyon Configurator."));
	}

	connect(m_computerControllerListModel, &ComputerControllerListModel::modelAboutToBeReset,
			this, &VeyonMaster::computerControllerListModelAboutToReset);

	if (VeyonCore::config().enforceSelectedModeForClients())
	{
		connect(m_computerControllerListModel, &ComputerControllerListModel::activeFeaturesChanged,
				this, &VeyonMaster::enforceDesignatedMode);
		connect(m_computerControllerListModel, &ComputerControllerListModel::stateChanged,
				this, &VeyonMaster::enforceDesignatedMode);
	}

	m_localSessionControlInterface.start({}, ComputerController::UpdateMode::Disabled);

	// attach computer list model to proxy model
	m_computerMonitoringModel->setSourceModel(m_computerControllerListModel);
	m_computerMonitoringModel->setSortRole(Qt::InitialSortOrderRole);
	m_computerMonitoringModel->setStateRole(ComputerControllerListModel::StateRole);
	m_computerMonitoringModel->sort(0);

	m_mainWindow = new MainWindow(*this);

	// fail closed without TLS backend: every connection fails, say why once (review F6)
	if (TlsConfiguration::clientMode(VeyonCore::config()) != VeyonCore::TlsClientMode::Disabled &&
		VeyonCore::isTlsAvailable() == false)
	{
		const auto problem = TransportStateInfo::tlsBackendProblem();
		vCritical() << "tls: backend not available, no computer can be connected";
		auto messageBox = new QMessageBox(QMessageBox::Critical, tr("Connection security"), problem, QMessageBox::Ok,
										  m_mainWindow);
		messageBox->setAttribute(Qt::WA_DeleteOnClose);
		messageBox->setWindowModality(Qt::NonModal);
		messageBox->show();
	}

	// the Veyon Server of the session may start a few seconds after the master (e.g. at logon)
	m_localServerWatch = new LocalServerWatch([this]() {
		return LocalServerWatch::Status{m_localSessionControlInterface.state(), m_localSessionControlInterface.transportError()};
	}, LocalServerWatch::DefaultGracePeriod, this);
	connect(m_localServerWatch, &LocalServerWatch::warningRequested, this, &VeyonMaster::showLocalServerWarning);
	connect(m_localServerWatch, &LocalServerWatch::warningObsolete, this, [this]() {
		if (m_localServerWarning)
		{
			m_localServerWarning->close();
		}
	});

	connect(&m_localSessionControlInterface, &ComputerController::stateChanged, m_localServerWatch, &LocalServerWatch::check);
}



VeyonMaster::~VeyonMaster()
{
	shutdown();

	delete m_mainWindow;

	delete m_computerManager;

	m_userConfiguration->flushStore();
	delete m_userConfiguration;
}



void VeyonMaster::showLocalServerWarning(const QString& problem)
{
	if (m_localServerWarning)
	{
		return;
	}

	vWarning() << "local Veyon Server not usable:" << problem;

	m_localServerWarning = new QMessageBox(QMessageBox::Warning, tr("Veyon Server on this computer"), problem,
										   QMessageBox::Ok, m_mainWindow);
	m_localServerWarning->setTextFormat(Qt::PlainText);
	m_localServerWarning->setAttribute(Qt::WA_DeleteOnClose);
	m_localServerWarning->setWindowModality(Qt::NonModal);
	// closed by the user or because the server became usable: warn again after the next grace period
	connect(m_localServerWarning, &QObject::destroyed, m_localServerWatch, [this]() { m_localServerWatch->setWarningShown(false); });
	m_localServerWatch->setWarningShown(true);
	m_localServerWarning->show();
}



FeatureList VeyonMaster::subFeatures(Feature::Uid parentFeatureUid) const
{
	const auto disabledFeatures = VeyonCore::config().disabledFeatures();
	if (disabledFeatures.contains(parentFeatureUid.toString()))
	{
		return {};
	}

	const auto& relatedFeatures = VeyonCore::featureManager().relatedFeatures(parentFeatureUid);

	FeatureList subFeatures;
	subFeatures.reserve(relatedFeatures.size());

	for (const auto& relatedFeature : relatedFeatures)
	{
		if (relatedFeature.testFlag(Feature::Flag::Master) &&
			relatedFeature.parentUid() == parentFeatureUid &&
			disabledFeatures.contains(relatedFeature.uid().toString()) == false)
		{
			subFeatures += relatedFeature;
		}
	}

	return subFeatures;
}



FeatureList VeyonMaster::allFeatures() const
{
	FeatureList featureList;

	for (const auto& feature : std::as_const(features()))
	{
		featureList.append(feature); // clazy:exclude=reserve-candidates
		const auto modeSubFeatures = subFeatures(feature.uid());
		for (const auto& subFeature : modeSubFeatures)
		{
			featureList.append(subFeature);
		}
	}

	return featureList;
}



QWidget* VeyonMaster::mainWindow()
{
	return m_mainWindow;
}



Configuration::Object* VeyonMaster::userConfigurationObject()
{
	return m_userConfiguration;
}



void VeyonMaster::reloadSubFeatures()
{
	m_mainWindow->reloadSubFeatures();
}



const ComputerControllerList& VeyonMaster::allComputerControllers() const
{
	return m_computerControllerListModel->computerControllers();
}



ComputerControllerList VeyonMaster::selectedComputerControllers() const
{
	return m_mainWindow->selectedComputerControllers();
}



ComputerControllerList VeyonMaster::filteredComputerControllers() const
{
	const auto rowCount = m_computerMonitoringModel->rowCount();

	ComputerControllerList computerControllers;
	computerControllers.reserve(rowCount);

	for (int i = 0; i < rowCount; ++i)
	{
		const auto index = m_computerMonitoringModel->index(i, 0);
		const auto sourceIndex = m_computerMonitoringModel->mapToSource(index);
		computerControllers.append(m_computerControllerListModel->computerController(sourceIndex));
	}

	return computerControllers;
}



void VeyonMaster::runFeature(const Feature& feature)
{
	const auto computerControllers = filteredComputerControllers();

	if (feature.testFlag(Feature::Flag::Mode))
	{
		stopAllFeatures(computerControllers);

		if (m_currentMode == feature.uid() ||
			subFeatures(feature.uid()).contains(VeyonCore::featureManager().feature(m_currentMode)))
		{
			const Feature& monitoringModeFeature = VeyonCore::builtinFeatures().monitoringMode().feature();

			VeyonCore::featureManager().startFeature(*this, monitoringModeFeature, computerControllers);
			m_currentMode = monitoringModeFeature.uid();
		}
		else
		{
			VeyonCore::featureManager().startFeature(*this, feature, computerControllers);
			m_currentMode = feature.uid();
		}
	}
	else
	{
		VeyonCore::featureManager().startFeature(*this, feature, computerControllers);
	}
}



void VeyonMaster::resetMode(Feature::Uid modeFeatureUid)
{
	if (m_currentMode != modeFeatureUid)
	{
		return;
	}

	const auto& monitoringModeFeature = VeyonCore::builtinFeatures().monitoringMode().feature();

	VeyonCore::featureManager().startFeature(*this, monitoringModeFeature, filteredComputerControllers());
	m_currentMode = monitoringModeFeature.uid();

	m_mainWindow->updateModeButtonGroup();
}



void VeyonMaster::enforceDesignatedMode(const QModelIndex& index)
{
	auto controlInterface = m_computerControllerListModel->computerController(index);
	if (controlInterface && controlInterface->state() == ComputerController::State::Connected)
	{
		const auto designatedModeFeature = controlInterface->designatedModeFeature();

		if (designatedModeFeature.isNull() == false &&
			designatedModeFeature != VeyonCore::builtinFeatures().monitoringMode().feature().uid() &&
			controlInterface->activeFeatures().contains(designatedModeFeature) == false &&
			controlInterface->activeFeatures().contains(VeyonCore::featureManager().metaFeatureUid(designatedModeFeature)) == false)
		{
			VeyonCore::featureManager().startFeature(*this, VeyonCore::featureManager().feature(designatedModeFeature),
													 {controlInterface});
		}
	}
}



void VeyonMaster::stopAllFeatures(const ComputerControllerList& computerControllers)
{
	const auto features = allFeatures();

	for (const auto& feature : features)
	{
		VeyonCore::featureManager().stopFeature(*this, feature, computerControllers);
	}
}



void VeyonMaster::shutdown()
{
	stopAllFeatures(m_computerControllerListModel->computerControllers());

	const auto allMessageQueuesEmpty = [&]() {
		for (const auto& computerController : m_computerControllerListModel->computerControllers())
		{
			if (computerController->isMessageQueueEmpty() == false)
			{
				return false;
			}
		}

		return true;
	};

	static constexpr auto MessageQueueWaitTimeout = 60 * 1000;
	static constexpr auto MessageQueuePollInterval = 10;

	QElapsedTimer messageQueueWaitTimer;
	messageQueueWaitTimer.start();

	while (allMessageQueuesEmpty() == false &&
		   messageQueueWaitTimer.elapsed() < MessageQueueWaitTimeout)
	{
		QThread::msleep(MessageQueuePollInterval);
	}

	vDebug() << "finished in" << messageQueueWaitTimer.elapsed() << "ms";
}



FeatureList VeyonMaster::featureList() const
{
	FeatureList features;

	const auto disabledFeatures = VeyonCore::config().disabledFeatures();
	auto pluginUids = VeyonCore::pluginManager().pluginUids();

	std::sort(pluginUids.begin(), pluginUids.end(), [](const Plugin::Uid a, const Plugin::Uid b) {
		return a.toString() < b.toString();
	});

	const auto addFeatures = [&](const std::function<bool(const Feature&)>& extraFilter) {
		for (const auto& pluginUid : std::as_const(pluginUids))
		{
			for (const auto& feature : VeyonCore::featureManager().features(pluginUid))
			{
				if (feature.testFlag(Feature::Flag::Master) &&
					feature.testFlag(Feature::Flag::Meta) == false &&
					feature.parentUid().isNull() &&
					disabledFeatures.contains(feature.uid().toString()) == false &&
					extraFilter(feature))
				{
					features += feature;
				}
			}
		}
	};

	addFeatures([](const Feature& feature) { return feature.testFlag(Feature::Flag::Mode); });
	addFeatures([](const Feature& feature) { return feature.testFlag(Feature::Flag::Mode) == false; });

	return features;
}
