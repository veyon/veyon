// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QTimer>

#include "Configuration/UiMapping.h"
#include "PluginManager.h"
#include "ServiceConfigurationPage.h"
#include "TlsHostCredentials.h"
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

	// 09-ui.md §2.1: refreshed on page show and every 10 s while shown; the private key is read only
	// if the certificate file changed since the last check (and on show/reset)
	auto hostCertificateUpdateTimer = new QTimer(this);
	hostCertificateUpdateTimer->start(HostCertificateStatusUpdateInterval);
	connect(hostCertificateUpdateTimer, &QTimer::timeout, this, [this]() {
		if (isVisible())
		{
			updateHostCertificateStatus(false);
		}
	});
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

	if (isVisible())
	{
		updateHostCertificateStatus(true);
	}
}



void ServiceConfigurationPage::showEvent(QShowEvent* event)
{
	updateHostCertificateStatus(true);

	ConfigurationPage::showEvent(event);
}



void ServiceConfigurationPage::connectWidgetsToProperties()
{
	FOREACH_VEYON_SERVICE_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_NETWORK_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_VNC_SERVER_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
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



// this computer's host certificate (09-ui.md §2.1, 05-tls.md §2a); a minimal display until the
// "Connection security" page (WP11f) exists
void ServiceConfigurationPage::updateHostCertificateStatus(bool force)
{
	using Error = TlsHostCredentials::Error;
	using Kind = TlsHostCredentials::CertificateKind;

	const QFileInfo certificateFile(TlsHostCredentials::certificateFilePath(VeyonCore::config()));
	const auto fileStamp = QStringList{certificateFile.absoluteFilePath(), QString::number(certificateFile.size()),
									   certificateFile.lastModified().toString(Qt::ISODateWithMs)}
							   .join(QLatin1Char('|'));
	if (force == false && fileStamp == m_hostCertificateFileStamp)
	{
		return;
	}
	m_hostCertificateFileStamp = fileStamp;

	const auto status = TlsHostCredentials::status(VeyonCore::config());
	// TLS/HostCertificateFile set to something else than the default location
	const auto isCustomPath = VeyonCore::config().tlsHostCertificateFile().trimmed().isEmpty() == false &&
		QFileInfo(certificateFile.absoluteFilePath()) !=
			QFileInfo(TlsHostCredentials::defaultCertificateFilePath());

	QStringList lines;
	if (isCustomPath)
	{
		lines.append(tr("File: %1").arg(QDir::toNativeSeparators(certificateFile.absoluteFilePath())));
	}
	switch (status.kind)
	{
	case Kind::SelfSigned: lines.append(tr("self-signed (created automatically)")); break;
	case Kind::CaIssued:
		lines.append(status.isLeafSelfSigned ? tr("self-signed, followed by further or damaged content in the file") : tr("issued by %1").arg(status.issuer));
		break;
	case Kind::Unknown: break;
	}

	const auto daysLeft = QDateTime::currentDateTimeUtc().daysTo(status.notAfter);
	switch (status.error)
	{
	case Error::None:
		if (daysLeft < TlsHostCredentials::ExpiryWarningDays)
		{
			lines.append(tr("expires in %n day(s)", "", int(daysLeft)));
		}
		else
		{
			lines.append(tr("valid until %1").arg(QLocale().toString(status.notAfter.toLocalTime().date(), QLocale::ShortFormat)));
		}
		break;
	case Error::MissingCertificate:
		lines.append(isCustomPath ? tr("file not found") : tr("not created yet"));
		break;
	case Error::MissingKey:
	case Error::InvalidKey:
	case Error::UnsupportedKeyAlgorithm:
		lines.append(tr("host key missing or invalid"));
		break;
	case Error::InvalidCertificate: lines.append(tr("invalid")); break;
	case Error::KeyMismatch: lines.append(tr("does not match key")); break;
	case Error::NotYetValid: lines.append(tr("not yet valid")); break;
	case Error::Expired: lines.append(tr("expired")); break;
	}

	if (status.spkiFingerprint.isEmpty() == false)
	{
		lines.append(tr("Key fingerprint: %1").arg(status.spkiFingerprint));
	}
	if (status.keyChecked == false)
	{
		lines.append(tr("The host key can only be checked with administrator privileges."));
	}

	ui->hostCertificateStatus->setText(lines.join(QLatin1Char('\n')));

	const auto tlsDisabled = TlsConfiguration::serverMode(VeyonCore::config()) == VeyonCore::TlsServerMode::Disabled;
	const auto hasTrustAnchor = VeyonCore::config().tlsCaCertificate().trimmed().isEmpty() == false;
	if (status.kind == Kind::SelfSigned)
	{
		ui->hostCertificateHint->setText(tr("Connections are encrypted but other computers cannot verify this computer "
											"until its key is pinned or a certificate authority is set up."));
	}
	else if (status.error == Error::MissingCertificate && tlsDisabled == false && hasTrustAnchor == false &&
			 isCustomPath)
	{
		ui->hostCertificateHint->setText(
			tr("The configured certificate file does not exist. The Veyon Service creates a self-signed certificate "
			   "there only if the directory and all of its parent directories belong to the system administrator "
			   "and cannot be modified by other users. Clear the certificate file setting to use the default "
			   "location %1.")
				.arg(QDir::toNativeSeparators(TlsHostCredentials::defaultCertificateFilePath())));
	}
	else if (status.error == Error::MissingCertificate && tlsDisabled == false && hasTrustAnchor == false)
	{
		ui->hostCertificateHint->setText(tr("The Veyon Service creates a self-signed certificate when it starts."));
	}
	else if (status.kind == Kind::CaIssued && status.isLeafSelfSigned &&
			 TlsHostCredentials::isUsable(status.error) == false && status.keyChecked)
	{
		ui->hostCertificateHint->setText(tr("The Veyon Service does not replace a certificate file with unexpected "
											"content. Remove the file to let the service create a new certificate."));
	}
	else if (status.kind == Kind::CaIssued && TlsHostCredentials::isUsable(status.error) == false && status.keyChecked)
	{
		ui->hostCertificateHint->setText(tr("The Veyon Service never replaces a certificate issued by a certificate "
											"authority. Enroll this computer again or remove the certificate file to "
											"let the service create a self-signed certificate."));
	}
	else
	{
		ui->hostCertificateHint->clear();
	}
	ui->hostCertificateHint->setVisible(ui->hostCertificateHint->text().isEmpty() == false);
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
