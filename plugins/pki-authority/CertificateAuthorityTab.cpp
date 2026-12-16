// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMetaEnum>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include "CertificateAuthorityTab.h"
#include "Configuration/UiMapping.h"
#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "VeyonConfiguration.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPinCollector.h"
#include "pki/TrustBundle.h"



CertificateAuthorityTab::CertificateAuthorityTab(PkiAuthorityPlugin& plugin, bool privileged,
												 const ConnectionSecurityExtension::PageCallbacks& callbacks,
												 QWidget* parent) :
	QWidget(parent),
	m_plugin(plugin),
	m_privileged(privileged),
	m_callbacks(callbacks)
{
	setObjectName(QStringLiteral("certificateAuthorityTab"));

	const auto caHost = TlsConfiguration::isCaHost();
	m_caHost = privileged && caHost.value_or(false);

	if (m_caHost)
	{
		createCaHostWidgets();
		resetWidgets();
		updateState();

		auto timer = new QTimer(this);
		timer->start(StateUpdateInterval);
		connect(timer, &QTimer::timeout, this, [this]() {
			if (isVisible())
			{
				updateState();
			}
		});
	}
	else
	{
		createNoCaWidgets();
	}
}



void CertificateAuthorityTab::resetWidgets()
{
	if (m_caHost == false)
	{
		return;
	}

	const auto& configuration = VeyonCore::config();
	Configuration::UiMapping::initWidgetFromProperty(configuration.tlsEnrollmentCertValidityDaysProperty(), m_validityDays);
	Configuration::UiMapping::initWidgetFromProperty(configuration.tlsEnrollmentRenewBeforeDaysProperty(), m_renewBeforeDays);
	Configuration::UiMapping::initWidgetFromProperty(configuration.tlsEnrollmentAllowMulticastDnsProperty(), m_allowMulticastDns);
	Configuration::UiMapping::initWidgetFromProperty(configuration.tlsEnrollmentAllowReverseDnsProperty(), m_allowReverseDns);
	Configuration::UiMapping::initWidgetFromProperty(
		configuration.tlsEnrollmentSuggestSourceAddressForUnknownHostsProperty(), m_suggestSourceAddress);
	updateNameBindingWarning();
}



void CertificateAuthorityTab::updateState()
{
	if (m_caHost == false)
	{
		return;
	}

	auto& authority = m_plugin.operations().authority();
	const auto caCertificate = authority.caCertificate();
	const auto state = authority.state();
	if (caCertificate.has_value() == false || state.has_value() == false)
	{
		m_alarms->setText(tr("The certificate authority can't be read: %1").arg(authority.lastError()));
		PkiAuthorityUi::setWarningStyle(m_alarms, true);
		m_alarms->show();
		return;
	}

	m_caSubject->setText(caCertificate->subject());
	m_caFingerprint->setText(caCertificate->spkiFingerprint());
	m_caValidUntil->setText(PkiAuthorityPlugin::dateTime(caCertificate->notAfter().toSecsSinceEpoch()));
	m_backupVerified->setText(state->caBackupVerifiedAt > 0 ?
								  tr("yes, %1").arg(PkiAuthorityPlugin::dateTime(state->caBackupVerifiedAt)) :
								  tr("no"));
	if (state->caBackupVerifiedAt > 0)
	{
		m_backupVerified->setStyleSheet({});
	}
	else
	{
		PkiAuthorityUi::setWarningStyle(m_backupVerified);
	}

	const auto isOpen = authority.isEnrollmentWindowOpen();
	m_windowState->setText(isOpen ? tr("open until %1").arg(PkiAuthorityPlugin::dateTime(state->openUntil)) : tr("closed"));
	m_closeWindowButton->setEnabled(isOpen);

	{
		const QSignalBlocker blocker(m_policy);
		m_policy->setCurrentIndex(m_policy->findData(int(state->policy)));
	}
	m_policyDescription->setText(PkiAuthorityPlugin::policyText(state->policy));

	QStringList alarms;
	if (authority.isClockRolledBack())
	{
		alarms.append(tr("The clock of this computer is earlier than the newest issued certificate: no certificates "
						 "are issued until it is corrected."));
	}
	if (state->issueLogIncompleteSince > 0)
	{
		alarms.append(tr("The issue log is incomplete since %1 (restored without issue log).")
						  .arg(PkiAuthorityPlugin::dateTime(state->issueLogIncompleteSince)));
	}
	m_alarms->setText(alarms.join(QLatin1Char('\n')));
	PkiAuthorityUi::setWarningStyle(m_alarms, true);
	m_alarms->setVisible(alarms.isEmpty() == false);

	updateNameBindingWarning();
}



void CertificateAuthorityTab::showEvent(QShowEvent* event)
{
	updateState();

	QWidget::showEvent(event);
}



void CertificateAuthorityTab::createNoCaWidgets()
{
	auto layout = new QVBoxLayout(this);

	auto explanation = new QLabel(this);
	explanation->setObjectName(QStringLiteral("explanationLabel"));
	explanation->setWordWrap(true);
	explanation->setText(tr("One computer, usually the computer of the administrator or a teacher, issues "
							"certificates for all Veyon computers. With these certificates Veyon Master verifies "
							"that it is connected to the right computer, and logon passwords are only sent to "
							"verified computers.\n\nThe trust setup creates the certificate authority (CA) on this "
							"computer, a backup of its key and a trust bundle for the other computers."));
	layout->addWidget(explanation);

	const auto& configuration = VeyonCore::config();
	const auto caCertificates = TlsClientPolicy::parseCaCertificates(configuration.tlsCaCertificate().toUtf8());
	if (caCertificates.has_value() && caCertificates->isEmpty() == false)
	{
		auto existingCa = new QLabel(this);
		existingCa->setObjectName(QStringLiteral("existingCaLabel"));
		existingCa->setWordWrap(true);
		existingCa->setTextFormat(Qt::PlainText);
		existingCa->setText(tr("This computer trusts an existing certificate authority (%1); set up a new one only if "
							   "you want to replace it.")
								.arg(TlsPinCollector::printable(caCertificates->constFirst().subject())));
		PkiAuthorityUi::setWarningStyle(existingCa);
		layout->addWidget(existingCa);
	}

	auto reason = new QLabel(this);
	reason->setObjectName(QStringLiteral("reasonLabel"));
	reason->setWordWrap(true);
	reason->setTextFormat(Qt::PlainText);

	auto setUpButton = new QPushButton(tr("Set up classroom trust…"), this);
	setUpButton->setObjectName(QStringLiteral("setUpTrustButton"));
	setUpButton->setIcon(QIcon::fromTheme(QStringLiteral("security-high")));
	connect(setUpButton, &QPushButton::clicked, this, &CertificateAuthorityTab::setUpTrust);

	if (TlsConfiguration::hasEnrollmentServer() == false)
	{
		reason->setText(tr("This build cannot act as certificate authority (requires Qt 6.11 or newer). Use a Veyon "
						   "installation on Windows or a current Linux distribution as CA host."));
	}
	else if (m_privileged == false)
	{
		reason->setText(tr("Administrator privileges are required to set up a certificate authority."));
	}
	else
	{
		const auto check = m_plugin.operations().checkCaCreation();
		reason->setText(check.isOk() ? QString{} : check.error);
	}
	setUpButton->setEnabled(reason->text().isEmpty());
	reason->setVisible(reason->text().isEmpty() == false);

	auto buttonLayout = new QHBoxLayout;
	buttonLayout->addWidget(setUpButton);
	buttonLayout->addStretch();
	layout->addLayout(buttonLayout);
	layout->addWidget(reason);
	layout->addStretch();
}



void CertificateAuthorityTab::createCaHostWidgets()
{
	auto layout = new QVBoxLayout(this);

	m_alarms = new QLabel(this);
	m_alarms->setObjectName(QStringLiteral("alarmsLabel"));
	m_alarms->setWordWrap(true);
	m_alarms->setTextFormat(Qt::PlainText);
	m_alarms->hide();
	layout->addWidget(m_alarms);

	// CA
	auto caGroup = new QGroupBox(tr("Certificate authority on this computer"), this);
	auto caLayout = new QFormLayout(caGroup);
	m_caSubject = new QLabel(caGroup);
	m_caFingerprint = new QLabel(caGroup);
	m_caValidUntil = new QLabel(caGroup);
	m_backupVerified = new QLabel(caGroup);
	for (auto label : {m_caSubject, m_caFingerprint, m_caValidUntil, m_backupVerified})
	{
		label->setTextFormat(Qt::PlainText);
		label->setTextInteractionFlags(Qt::TextSelectableByMouse);
	}
	m_caSubject->setObjectName(QStringLiteral("caSubjectLabel"));
	m_caFingerprint->setObjectName(QStringLiteral("caFingerprintLabel"));
	m_backupVerified->setObjectName(QStringLiteral("backupVerifiedLabel"));
	m_caFingerprint->setWordWrap(true);
	caLayout->addRow(tr("Subject"), m_caSubject);
	caLayout->addRow(tr("Key fingerprint (SHA-256)"), m_caFingerprint);
	caLayout->addRow(tr("Valid until"), m_caValidUntil);
	caLayout->addRow(tr("Backup verified"), m_backupVerified);

	auto exportBackupButton = new QPushButton(tr("Export CA key backup…"), caGroup);
	exportBackupButton->setObjectName(QStringLiteral("exportBackupButton"));
	auto exportBundleButton = new QPushButton(tr("Export trust bundle…"), caGroup);
	exportBundleButton->setObjectName(QStringLiteral("exportBundleButton"));
	connect(exportBackupButton, &QPushButton::clicked, this, &CertificateAuthorityTab::exportBackup);
	connect(exportBundleButton, &QPushButton::clicked, this, &CertificateAuthorityTab::exportBundle);
	auto caButtons = new QHBoxLayout;
	caButtons->addWidget(exportBackupButton);
	caButtons->addWidget(exportBundleButton);
	caButtons->addStretch();
	caLayout->addRow(caButtons);
	layout->addWidget(caGroup);

	// enrollment
	auto enrollmentGroup = new QGroupBox(tr("Enrollment"), this);
	auto enrollmentLayout = new QFormLayout(enrollmentGroup);
	m_windowState = new QLabel(enrollmentGroup);
	m_windowState->setObjectName(QStringLiteral("windowStateLabel"));
	enrollmentLayout->addRow(tr("Enrollment window"), m_windowState);

	m_windowHours = new QSpinBox(enrollmentGroup);
	m_windowHours->setObjectName(QStringLiteral("windowHoursSpinBox"));
	m_windowHours->setRange(PkiAuthorityOperations::MinimumWindowHours, PkiAuthorityOperations::MaximumWindowHours);
	m_windowHours->setValue(PkiAuthorityOperations::DefaultWindowHours);
	m_windowHours->setSuffix(tr(" hours"));
	auto openButton = new QPushButton(tr("Open"), enrollmentGroup);
	openButton->setObjectName(QStringLiteral("openWindowButton"));
	m_closeWindowButton = new QPushButton(tr("Close"), enrollmentGroup);
	m_closeWindowButton->setObjectName(QStringLiteral("closeWindowButton"));
	connect(openButton, &QPushButton::clicked, this, &CertificateAuthorityTab::openWindow);
	connect(m_closeWindowButton, &QPushButton::clicked, this, &CertificateAuthorityTab::closeWindow);
	auto windowLayout = new QHBoxLayout;
	windowLayout->addWidget(m_windowHours);
	windowLayout->addWidget(openButton);
	windowLayout->addWidget(m_closeWindowButton);
	windowLayout->addStretch();
	enrollmentLayout->addRow(tr("Open for"), windowLayout);

	m_policy = new QComboBox(enrollmentGroup);
	m_policy->setObjectName(QStringLiteral("policyComboBox"));
	m_policy->addItem(tr("Auto"), int(PkiState::Policy::Auto));
	m_policy->addItem(tr("Approve"), int(PkiState::Policy::Approve));
	m_policy->addItem(tr("Closed"), int(PkiState::Policy::Closed));
	connect(m_policy, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CertificateAuthorityTab::setPolicy);
	m_policyDescription = new QLabel(enrollmentGroup);
	m_policyDescription->setWordWrap(true);
	enrollmentLayout->addRow(tr("Policy"), m_policy);
	enrollmentLayout->addRow(QString{}, m_policyDescription);

	auto revokeTokensButton = new QPushButton(tr("Revoke all enrollment tokens…"), enrollmentGroup);
	revokeTokensButton->setObjectName(QStringLiteral("revokeTokensButton"));
	connect(revokeTokensButton, &QPushButton::clicked, this, &CertificateAuthorityTab::revokeAllTokens);
	auto tokenLayout = new QHBoxLayout;
	tokenLayout->addWidget(revokeTokensButton);
	tokenLayout->addStretch();
	enrollmentLayout->addRow(tokenLayout);
	layout->addWidget(enrollmentGroup);

	// advanced (configuration, saved on Apply)
	auto advancedGroup = new QGroupBox(tr("Advanced enrollment settings"), this);
	advancedGroup->setObjectName(QStringLiteral("advancedGroupBox"));
	Configuration::UiMapping::setFlags(advancedGroup, Configuration::Property::Flag::Advanced);
	auto advancedLayout = new QFormLayout(advancedGroup);
	m_validityDays = new QSpinBox(advancedGroup);
	m_validityDays->setRange(PkiAuthority::MinimumValidityDays, PkiAuthority::MaximumValidityDays);
	m_validityDays->setSuffix(tr(" days"));
	m_renewBeforeDays = new QSpinBox(advancedGroup);
	m_renewBeforeDays->setRange(TrustBundle::MinimumRenewBeforeDays, TrustBundle::MaximumRenewBeforeDays);
	m_renewBeforeDays->setSuffix(tr(" days"));
	m_allowMulticastDns = new QCheckBox(tr("Accept mDNS (.local) names"), advancedGroup);
	m_allowMulticastDns->setObjectName(QStringLiteral("allowMulticastDnsCheckBox"));
	m_allowReverseDns = new QCheckBox(tr("Accept reverse DNS names"), advancedGroup);
	m_suggestSourceAddress = new QCheckBox(tr("Suggest the source address for unknown computers"), advancedGroup);
	m_nameBindingWarning = new QLabel(tr("Any device on the local network can answer these queries. Use policy Approve."),
									  advancedGroup);
	m_nameBindingWarning->setObjectName(QStringLiteral("nameBindingWarningLabel"));
	m_nameBindingWarning->setWordWrap(true);
	advancedLayout->addRow(tr("Certificate validity"), m_validityDays);
	advancedLayout->addRow(tr("Renewal before expiry"), m_renewBeforeDays);
	advancedLayout->addRow(m_allowMulticastDns);
	advancedLayout->addRow(m_allowReverseDns);
	advancedLayout->addRow(m_nameBindingWarning);
	advancedLayout->addRow(m_suggestSourceAddress);
	layout->addWidget(advancedGroup);
	layout->addStretch();

	const auto& configuration = VeyonCore::config();
	Configuration::UiMapping::connectWidgetToProperty(configuration.tlsEnrollmentCertValidityDaysProperty(), m_validityDays);
	Configuration::UiMapping::connectWidgetToProperty(configuration.tlsEnrollmentRenewBeforeDaysProperty(), m_renewBeforeDays);
	Configuration::UiMapping::connectWidgetToProperty(configuration.tlsEnrollmentAllowMulticastDnsProperty(), m_allowMulticastDns);
	Configuration::UiMapping::connectWidgetToProperty(configuration.tlsEnrollmentAllowReverseDnsProperty(), m_allowReverseDns);
	Configuration::UiMapping::connectWidgetToProperty(
		configuration.tlsEnrollmentSuggestSourceAddressForUnknownHostsProperty(), m_suggestSourceAddress);
	connect(m_allowMulticastDns, &QCheckBox::toggled, this, &CertificateAuthorityTab::updateNameBindingWarning);
	connect(m_allowReverseDns, &QCheckBox::toggled, this, &CertificateAuthorityTab::updateNameBindingWarning);
}



void CertificateAuthorityTab::setUpTrust()
{
	if (m_plugin.runTrustSetupWizard(this, m_callbacks) && m_callbacks.caStateChanged)
	{
		// deletes this tab: nothing may follow
		QMetaObject::invokeMethod(this, m_callbacks.caStateChanged, Qt::QueuedConnection);
	}
}



void CertificateAuthorityTab::exportBackup()
{
	QDialog dialog(this);
	dialog.setWindowTitle(tr("Export CA key backup"));
	auto layout = new QVBoxLayout(&dialog);
	auto explanation = new QLabel(tr("The backup contains the key of the certificate authority, encrypted with the "
									 "passphrase. Keep the file and the passphrase in a safe place, e.g. on a USB "
									 "stick in a locked drawer."),
								  &dialog);
	explanation->setWordWrap(true);
	layout->addWidget(explanation);
	auto passphrase = new PassphraseWidget(&dialog);
	layout->addWidget(passphrase);
	auto includeIssueLog = new QCheckBox(tr("Include the issue log (the list of issued certificates)"), &dialog);
	includeIssueLog->setChecked(true);
	layout->addWidget(includeIssueLog);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	const auto updateButtons = [=]() { buttons->button(QDialogButtonBox::Save)->setEnabled(passphrase->isAcceptable()); };
	connect(passphrase, &PassphraseWidget::changed, &dialog, updateButtons);
	updateButtons();

	if (dialog.exec() != QDialog::Accepted)
	{
		return;
	}

	const auto fileName = QFileDialog::getSaveFileName(this, tr("Export CA key backup"),
													   QStringLiteral("veyon-ca-backup.json"),
													   tr("CA key backups (*.json);;All files (*)"));
	if (fileName.isEmpty())
	{
		return;
	}

	QApplication::setOverrideCursor(Qt::WaitCursor);
	const auto result = m_plugin.operations().exportVerifiedBackup(fileName, passphrase->passphrase(),
																   includeIssueLog->isChecked(), m_plugin.kdf());
	QApplication::restoreOverrideCursor();
	passphrase->clear();

	if (result.isOk())
	{
		PkiAuthorityUi::message(this, QMessageBox::Information, tr("Export CA key backup"),
								tr("The backup %1 has been written and verified.").arg(fileName));
	}
	else
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Export CA key backup"), result.error);
	}
	updateState();
}



void CertificateAuthorityTab::exportBundle()
{
	auto& authority = m_plugin.operations().authority();
	if (authority.isEnrollmentWindowOpen() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Information, tr("Export trust bundle"),
								tr("The enrollment window is closed. Open it first: the trust bundle is valid for "
								   "enrollment while the window is open."));
		return;
	}

	const auto& configuration = VeyonCore::config();
	const auto withModes = PkiAuthorityUi::message(
		this, QMessageBox::Question, tr("Export trust bundle"),
		tr("Should the trust bundle also set the TLS modes of this computer on the other computers?\n\nIncoming "
		   "connections: %1\nOutgoing connections: %2")
			.arg(QString::fromLatin1(QMetaEnum::fromType<VeyonCore::TlsServerMode>().valueToKey(
					 int(TlsConfiguration::serverMode(configuration)))),
				 QString::fromLatin1(QMetaEnum::fromType<VeyonCore::TlsClientMode>().valueToKey(
					 int(TlsConfiguration::clientMode(configuration))))),
		QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);
	if (withModes == QMessageBox::Cancel)
	{
		return;
	}

	const auto fileName = QFileDialog::getSaveFileName(this, tr("Export trust bundle"),
													   QLatin1String(PkiAuthorityOperations::DefaultBundleFileName),
													   tr("Trust bundles (*.json);;All files (*)"));
	if (fileName.isEmpty())
	{
		return;
	}

	const auto result = m_plugin.operations().writeTrustBundle(fileName, withModes == QMessageBox::Yes);
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Export trust bundle"), result.error);
		return;
	}

	const auto state = authority.state();
	PkiAuthorityUi::message(this, QMessageBox::Information, tr("Export trust bundle"),
							tr("The trust bundle %1 has been written. It is valid for enrollment until %2.\n\nIt contains "
							   "the enrollment token: distribute it through a channel students can't read (configurator "
							   "import, \"veyon-cli tls bundle import\", software distribution).")
								.arg(fileName, PkiAuthorityPlugin::dateTime(state.has_value() ? state->openUntil : 0)));
}



void CertificateAuthorityTab::openWindow()
{
	const auto result = m_plugin.operations().setEnrollmentWindow(m_windowHours->value());
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Enrollment window"), result.error);
	}
	updateState();
}



void CertificateAuthorityTab::closeWindow()
{
	const auto result = m_plugin.operations().setEnrollmentWindow(0);
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Enrollment window"), result.error);
	}
	updateState();
}



void CertificateAuthorityTab::setPolicy(int index)
{
	if (index < 0)
	{
		return;
	}

	const auto result = m_plugin.operations().setPolicy(PkiState::Policy(m_policy->itemData(index).toInt()));
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Enrollment policy"), result.error);
	}
	updateState();
}



void CertificateAuthorityTab::revokeAllTokens()
{
	if (PkiAuthorityUi::message(this, QMessageBox::Warning, tr("Revoke all enrollment tokens"),
								tr("All trust bundles exported so far can no longer be used to request certificates. "
								   "Computers with certificates are not affected. Continue?"),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	const auto result = m_plugin.operations().revokeAllTokens();
	PkiAuthorityUi::message(this, result.isOk() ? QMessageBox::Information : QMessageBox::Critical,
							tr("Revoke all enrollment tokens"),
							result.isOk() ? tr("All enrollment tokens have been revoked. Export a new trust bundle "
											   "for computers that still need a certificate.") :
											result.error);
	updateState();
}



void CertificateAuthorityTab::updateNameBindingWarning()
{
	if (m_nameBindingWarning == nullptr)
	{
		return;
	}

	const auto checked = m_allowMulticastDns->isChecked() || m_allowReverseDns->isChecked();
	const auto autoPolicy = m_policy->currentData().toInt() == int(PkiState::Policy::Auto);
	m_nameBindingWarning->setVisible(checked);
	// 06-pki.md §7: with Auto any device gets a certificate for the name it claims
	PkiAuthorityUi::setWarningStyle(m_nameBindingWarning, autoPolicy);
}
