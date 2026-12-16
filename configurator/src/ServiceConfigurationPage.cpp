// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QMessageBox>
#include <QTimer>

#include "Configuration/UiMapping.h"
#include "PluginManager.h"
#include "ServiceConfigurationPage.h"
#include "VeyonConfiguration.h"
#include "VeyonServiceController.h"
#include "VncServerPluginInterface.h"
#include "pki/TlsConfiguration.h"

#include "ui_ServiceConfigurationPage.h"


ServiceConfigurationPage::ServiceConfigurationPage() :
	ConfigurationPage(),
	ui(new Ui::ServiceConfigurationPage),
	m_vncServerPluginConfigurationWidget(nullptr)
{
	ui->setupUi(this);

	Configuration::UiMapping::setFlags(ui->networkPortNumbersGroupBox, Configuration::Property::Flag::Advanced);
	Configuration::UiMapping::setFlags(ui->miscSettingsGroupBox, Configuration::Property::Flag::Advanced);
	Configuration::UiMapping::setFlags(ui->sessionMetaDataGroupBox, Configuration::Property::Flag::Advanced);
	Configuration::UiMapping::setFlags(ui->serverConnectionLimitLabel, Configuration::Property::Flag::Advanced);

	updateServiceControl();
	populateVncServerPluginComboBox();

	auto serviceUpdateTimer = new QTimer(this);
	serviceUpdateTimer->start(2000);

	connect(serviceUpdateTimer, &QTimer::timeout, this, &ServiceConfigurationPage::updateServiceControl);
}



ServiceConfigurationPage::~ServiceConfigurationPage()
{
	delete ui;
}



void ServiceConfigurationPage::resetWidgets()
{
	FOREACH_VEYON_SERVICE_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_NETWORK_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_VNC_SERVER_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	Configuration::UiMapping::initWidgetFromProperty(VeyonCore::config().tlsEnrollmentPortProperty(),
													 ui->tlsEnrollmentPort);

	// the enrollment server runs on the CA host only (09-ui.md §6); unknown without privileges
	const auto caHost = TlsConfiguration::isCaHost();
	const auto enrollmentPortEnabled = TlsConfiguration::hasEnrollmentServer() && caHost.value_or(false);
	ui->tlsEnrollmentPort->setEnabled(enrollmentPortEnabled);
	ui->tlsEnrollmentPortLabel->setEnabled(enrollmentPortEnabled);
}



void ServiceConfigurationPage::connectWidgetsToProperties()
{
	FOREACH_VEYON_SERVICE_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_NETWORK_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_VNC_SERVER_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	Configuration::UiMapping::connectWidgetToProperty(VeyonCore::config().tlsEnrollmentPortProperty(),
													  ui->tlsEnrollmentPort);
}


void ServiceConfigurationPage::applyConfiguration()
{
	VeyonServiceController serviceControl(this);

	if (serviceControl.isServiceRunning() &&
		QMessageBox::question(this, tr("Restart Veyon Service"),
							  tr("All settings were saved successfully. In order to take "
								 "effect the Veyon service needs to be restarted. "
								 "Restart it now?"),
							  QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes)
	{
		serviceControl.restartService();
	}
}



void ServiceConfigurationPage::startService()
{
	VeyonServiceController(this).startService();

	updateServiceControl();
}



void ServiceConfigurationPage::stopService()
{
	VeyonServiceController(this).stopService();

	updateServiceControl();
}



void ServiceConfigurationPage::updateServiceControl()
{
	bool running = VeyonServiceController(this).isServiceRunning();

	ui->startService->setEnabled(!running);
	ui->stopService->setEnabled(running);
	ui->serviceState->setText(running ? tr("Running") : tr("Stopped"));
}



void ServiceConfigurationPage::updateVncServerPluginConfigurationWidget()
{
	delete m_vncServerPluginConfigurationWidget;
	m_vncServerPluginConfigurationWidget = nullptr;

	auto pluginUid = ui->vncServerPlugin->currentData().toUuid();

	auto vncServerPluginInterface = m_vncServerPluginInterfaces.value(pluginUid);

	if (vncServerPluginInterface)
	{
		m_vncServerPluginConfigurationWidget = vncServerPluginInterface->configurationWidget();

		if (m_vncServerPluginConfigurationWidget)
		{
			ui->vncServerGroupBoxLayout->addWidget(m_vncServerPluginConfigurationWidget);
		}
	}

	Q_EMIT widgetsChanged();
}



void ServiceConfigurationPage::populateVncServerPluginComboBox()
{
	for (auto pluginObject : std::as_const(VeyonCore::pluginManager().pluginObjects()))
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto vncServerPluginInterface = qobject_cast<VncServerPluginInterface*>(pluginObject);

		if (pluginInterface && vncServerPluginInterface)
		{
			m_vncServerPluginInterfaces[pluginInterface->uid()] = vncServerPluginInterface;
			ui->vncServerPlugin->addItem(pluginInterface->description(), pluginInterface->uid());
		}
	}
}
