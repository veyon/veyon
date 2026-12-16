// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QThread>
#include <QTimer>

#include "Configuration/SecretField.h"
#include "Configuration/UiMapping.h"
#include "ConnectionSecurityPage.h"
#include "ObjectDirectoryManager.h"
#include "PinCollectDialog.h"
#include "PinEntryDialog.h"
#include "PkiPlugin.h"
#include "PluginManager.h"
#include "SecretStore.h"
#include "VeyonConfiguration.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TrustBundle.h"

#include <memory>

#include "ui_ConnectionSecurityPage.h"

namespace {

// message boxes of this page name files, computers and certificate subjects: never as rich text
QMessageBox::StandardButton showPlainTextMessage(QWidget* parent, QMessageBox::Icon icon, const QString& title,
												 const QString& text,
												 QMessageBox::StandardButtons buttons = QMessageBox::Ok)
{
	QMessageBox messageBox(icon, title, text, buttons, parent);
	messageBox.setTextFormat(Qt::PlainText);
	return QMessageBox::StandardButton(messageBox.exec());
}


enum class PinnedKeysColumn {
	Computer,
	Fingerprint,
	State,
};

// the raw TLS/PinnedFingerprints entry of a row of the pinned keys table
constexpr int PinEntryRole = Qt::UserRole;

template<typename T>
void setCurrentEnumValue(QComboBox* comboBox, T value)
{
	comboBox->setCurrentIndex(comboBox->findData(int(value)));
}

template<typename T>
void connectEnumComboBox(QComboBox* comboBox, const Configuration::TypedProperty<T>& property)
{
	QObject::connect(comboBox, QOverload<int>::of(&QComboBox::currentIndexChanged), property.lambdaContext(),
					 [comboBox, &property](int index) {
		if (index >= 0)
		{
			property.setValue(T(comboBox->itemData(index).toInt()));
		}
	});
}

QByteArray readFile(const QString& fileName, qsizetype maximumSize, QString* errorMessage)
{
	QFile file(fileName);
	if (file.open(QFile::ReadOnly) == false)
	{
		*errorMessage = file.errorString();
		return {};
	}

	auto data = file.read(maximumSize + 1);
	if (data.size() > maximumSize)
	{
		*errorMessage = ConnectionSecurityPage::tr("The file is too large.");
		data.fill(0);
		return {};
	}

	return data;
}

}



ConnectionSecurityPage::ConnectionSecurityPage() :
	ConfigurationPage(),
	ui(new Ui::ConnectionSecurityPage)
{
	ui->setupUi(this);

	Configuration::UiMapping::setFlags(ui->revokedCertificatesGroupBox, Configuration::Property::Flag::Advanced);
	Configuration::UiMapping::setFlags(ui->advancedGroupBox, Configuration::Property::Flag::Advanced);

	ui->privilegeInfoLabel->setStyleSheet(palette().color(QPalette::Window).lightness() < 128 ?
											  QStringLiteral("QLabel { background-color: #4a3f10; color: #fff3c4; "
															 "border: 1px solid #8a7420; border-radius: 3px; }") :
											  QStringLiteral("QLabel { background-color: #fff3c4; color: #3d3000; "
															 "border: 1px solid #e3c55b; border-radius: 3px; }"));

	auto header = ui->pinnedKeysTable->horizontalHeader();
	header->setSectionResizeMode(int(PinnedKeysColumn::Computer), QHeaderView::ResizeToContents);
	header->setSectionResizeMode(int(PinnedKeysColumn::Fingerprint), QHeaderView::Stretch);
	header->setSectionResizeMode(int(PinnedKeysColumn::State), QHeaderView::ResizeToContents);
	header->setStretchLastSection(false);

	populateComboBoxes();

	m_enrollmentTokenField = new Configuration::SecretField(this);
	m_enrollmentTokenField->hide();

	connect(ui->checkButton, &QPushButton::clicked, this, &ConnectionSecurityPage::runCheck);
	connect(ui->importTrustBundleButton, &QPushButton::clicked, this, &ConnectionSecurityPage::importTrustBundle);
	connect(ui->collectPinsButton, &QPushButton::clicked, this, &ConnectionSecurityPage::collectPins);
	connect(ui->addPinFromCertificateButton, &QPushButton::clicked, this, &ConnectionSecurityPage::addPinFromCertificateFile);
	connect(ui->addPinButton, &QPushButton::clicked, this, &ConnectionSecurityPage::addPin);
	connect(ui->removePinButton, &QPushButton::clicked, this, &ConnectionSecurityPage::removePins);
	connect(ui->importRevokedSerialsButton, &QPushButton::clicked, this, &ConnectionSecurityPage::importRevokedSerials);
	connect(ui->enrollNowButton, &QPushButton::clicked, this, &ConnectionSecurityPage::enrollNow);
	connect(ui->hardenButton, &QPushButton::clicked, this, &ConnectionSecurityPage::harden);
	connect(ui->pinnedKeysTable, &QTableWidget::itemSelectionChanged, this, [this]() {
		ui->removePinButton->setEnabled(m_privileged && ui->pinnedKeysTable->selectedItems().isEmpty() == false);
	});

	connect(ui->tabWidget, &QTabWidget::currentChanged, this, [this]() { updateRevokedSerialsList(); });

	// the status rows follow the (not yet applied) settings
	connect(&VeyonCore::config(), &VeyonConfiguration::configurationChanged, this, [this]() {
		updateSettingsState();
		if (isVisible())
		{
			updateStatus(false);
		}
	});

	// 09-ui.md §2.1: refreshed on page show and every 10 s while shown; the private key is read only
	// if the certificate file changed since the last check (and on show/reset)
	m_statusUpdateTimer = new QTimer(this);
	m_statusUpdateTimer->start(StatusUpdateInterval);
	connect(m_statusUpdateTimer, &QTimer::timeout, this, [this]() {
		if (isVisible())
		{
			// TLS/RevokedSerials is saved by the CA tabs without a configuration change signal
			updateRevokedSerialsList();
			updateStatus(false);
		}
	});

	ui->caStatusGroupBox->hide();

	// the CA tabs of the authority plugin (loaded in the configurator, 06-pki.md §1)
	for (auto* object : VeyonCore::pluginManager().pluginObjects())
	{
		if (auto* extension = qobject_cast<ConnectionSecurityExtension*>(object); extension && m_extension == nullptr)
		{
			m_extension = extension;
		}
	}

	m_enrollmentStep = []() {
		// the saved configuration in a configuration object of the worker thread
		VeyonConfiguration configuration;
		return PkiPlugin::runEnrollmentStep(configuration, EnrollNowLockTimeoutMs);
	};

	setPrivileged(SecretStore::isAvailable());
}



ConnectionSecurityPage::~ConnectionSecurityPage()
{
	if (m_enrollmentThread)
	{
		m_enrollmentThread->wait();
		delete m_enrollmentThread;
	}

	delete ui;
}



void ConnectionSecurityPage::resetWidgets()
{
	const auto& configuration = VeyonCore::config();

	{
		// the effective values (invalid ones are shown as what they are handled as), without
		// writing them back
		const QSignalBlocker serverModeBlocker(ui->tlsServerMode);
		const QSignalBlocker clientModeBlocker(ui->tlsClientMode);
		const QSignalBlocker credentialPolicyBlocker(ui->tlsAllowCredentialsOverUnverifiedChannel);
		const QSignalBlocker ipTargetPolicyBlocker(ui->tlsIpTargetPolicy);
		setCurrentEnumValue(ui->tlsServerMode, TlsConfiguration::serverMode(configuration));
		setCurrentEnumValue(ui->tlsClientMode, TlsConfiguration::clientMode(configuration));
		setCurrentEnumValue(ui->tlsAllowCredentialsOverUnverifiedChannel, TlsConfiguration::credentialPolicy(configuration));
		setCurrentEnumValue(ui->tlsIpTargetPolicy, TlsConfiguration::ipTargetPolicy(configuration));
	}

	// drops a staged token (e.g. configuration reverted)
	m_enrollmentTokenField->setSecretProperty(&configuration.tlsEnrollmentTokenProperty());

	updatePinnedKeysTable();
	updateRevokedSerialsList();
	updateSettingsState();

	for (const auto& tab : std::as_const(m_extensionTabs))
	{
		if (tab.resetWidgets)
		{
			tab.resetWidgets();
		}
	}

	if (isVisible())
	{
		updateStatus(true);
	}
}



void ConnectionSecurityPage::connectWidgetsToProperties()
{
	const auto& configuration = VeyonCore::config();

	connectEnumComboBox(ui->tlsServerMode, configuration.tlsServerModeProperty());
	connectEnumComboBox(ui->tlsClientMode, configuration.tlsClientModeProperty());
	connectEnumComboBox(ui->tlsAllowCredentialsOverUnverifiedChannel, configuration.tlsAllowCredentialsOverUnverifiedChannelProperty());
	connectEnumComboBox(ui->tlsIpTargetPolicy, configuration.tlsIpTargetPolicyProperty());
}



void ConnectionSecurityPage::applyConfiguration()
{
	// e.g. the enrollment starts now
	if (isVisible())
	{
		updateStatus(true);
	}
}



void ConnectionSecurityPage::showTab(int tab)
{
	ui->tabWidget->setCurrentIndex(tab == int(Tab::Settings) ? ui->tabWidget->indexOf(ui->settingsTab) :
															   ui->tabWidget->indexOf(ui->statusTab));
}



void ConnectionSecurityPage::showTabByTitle(const QString& title)
{
	for (int index = 0; index < ui->tabWidget->count(); ++index)
	{
		if (ui->tabWidget->tabText(index) == title)
		{
			ui->tabWidget->setCurrentIndex(index);
			return;
		}
	}
}



void ConnectionSecurityPage::setExtension(ConnectionSecurityExtension* extension)
{
	m_extension = extension;

	createExtensionTabs();
	if (isVisible())
	{
		updateStatus(true);
	}
}



bool ConnectionSecurityPage::applyPendingChanges()
{
	if (m_applyPendingChanges)
	{
		return m_applyPendingChanges();
	}

	// MainWindow of the configurator (not linked into the plugin)
	bool pending = false;
	if (QMetaObject::invokeMethod(window(), "hasUnappliedChanges", Q_RETURN_ARG(bool, pending)) == false || pending == false)
	{
		return true;
	}

	if (showPlainTextMessage(this, QMessageBox::Question, tr("Apply pending changes"),
							 tr("This saves the configuration. There are changes that haven't been applied yet. "
								"Apply them first?"),
							 QMessageBox::Yes | QMessageBox::Cancel) != QMessageBox::Yes)
	{
		return false;
	}

	return saveConfiguration();
}



bool ConnectionSecurityPage::saveConfiguration()
{
	if (QMetaObject::invokeMethod(window(), "apply") == false)
	{
		return false;
	}

	// apply() reports errors itself and keeps the changes pending
	bool pending = false;
	QMetaObject::invokeMethod(window(), "hasUnappliedChanges", Q_RETURN_ARG(bool, pending));
	return pending == false;
}



void ConnectionSecurityPage::enrollNow()
{
	if (m_privileged == false || m_enrollmentThread || applyPendingChanges() == false)
	{
		return;
	}

	ui->enrollNowButton->setEnabled(false);
	ui->enrollmentBusyIndicator->show();

	auto step = m_enrollmentStep;
	auto result = std::make_shared<PkiEnrollmentClientState>();
	m_enrollmentThread = QThread::create([step, result]() { *result = step(); });
	connect(m_enrollmentThread, &QThread::finished, this, [this, result]() {
		m_enrollmentThread->wait();
		m_enrollmentThread->deleteLater();
		m_enrollmentThread = nullptr;
		ui->enrollNowButton->setEnabled(m_privileged);
		// the result is in enrollment.json, except if the step didn't run
		updateStatus(true);
		if (result->lastError == PkiPlugin::enrollmentBusyError())
		{
			showPlainTextMessage(this, QMessageBox::Information, tr("Enroll now"),
								 tr("The Veyon Service is requesting this computer's certificate right now. Please "
									"try again in a minute."));
		}
	});
	m_enrollmentThread->start();
}



void ConnectionSecurityPage::harden()
{
	HardenDialog::Dependencies dependencies;
	dependencies.privileged = m_privileged;
	dependencies.probe = m_hardenProbe;
	if (m_extension)
	{
		dependencies.issuedHostNames = m_extension->issuedHostNames();
	}
	if (dependencies.issuedHostNames.has_value() == false)
	{
		dependencies.directory = m_directory ? m_directory : VeyonCore::objectDirectoryManager().configuredDirectory();
	}
	dependencies.applyPendingChanges = [this]() { return applyPendingChanges(); };
	dependencies.saveConfiguration = [this]() { return saveConfiguration(); };
	if (window()->metaObject()->indexOfMethod("saveSettingsToFile()") >= 0)
	{
		dependencies.exportConfiguration = [this]() { QMetaObject::invokeMethod(window(), "saveSettingsToFile"); };
	}

	auto dialog = new HardenDialog(dependencies, this);
	if (m_hardenDialogHook)
	{
		m_hardenDialogHook(dialog);
		return;
	}

	dialog->exec();
	delete dialog;
	resetWidgets();
}



void ConnectionSecurityPage::addPinEntries(const QStringList& entries)
{
	QList<TlsPinCollector::Entry> acceptedEntries;
	for (const auto& entry : entries)
	{
		const auto pin = TlsClientPolicy::parsePinEntry(entry);
		if (pin.has_value())
		{
			TlsPinCollector::Entry acceptedEntry{pin->host};
			acceptedEntry.pinHost = pin->host;
			acceptedEntry.spkiSha256 = pin->spkiSha256;
			acceptedEntries.append(acceptedEntry);
		}
	}

	VeyonCore::config().setTlsPinnedFingerprints(
		TlsPinCollector::updatedPinEntries(VeyonCore::config().tlsPinnedFingerprints(), acceptedEntries));

	updatePinnedKeysTable();
}



void ConnectionSecurityPage::setPrivileged(bool privileged)
{
	m_privileged = privileged;

	// 09-ui.md §2.6: unprivileged, the status tab works except for importing a trust bundle
	ui->privilegeInfoLabel->setVisible(privileged == false);
	ui->importTrustBundleButton->setEnabled(privileged);

	for (auto widget : std::initializer_list<QWidget*>{
			 ui->tlsServerMode, ui->tlsClientMode, ui->tlsAllowCredentialsOverUnverifiedChannel, ui->tlsIpTargetPolicy,
			 ui->collectPinsButton, ui->addPinFromCertificateButton, ui->addPinButton, ui->importRevokedSerialsButton})
	{
		widget->setEnabled(privileged);
	}
	ui->removePinButton->setEnabled(privileged && ui->pinnedKeysTable->selectedItems().isEmpty() == false);
	ui->enrollNowButton->setEnabled(privileged && m_enrollmentThread == nullptr);

	createExtensionTabs();
}



void ConnectionSecurityPage::showEvent(QShowEvent* event)
{
	updateStatus(true);

	ConfigurationPage::showEvent(event);
}



void ConnectionSecurityPage::updateStatus(bool force)
{
	const auto& configuration = VeyonCore::config();

	const QFileInfo certificateFile(TlsHostCredentials::certificateFilePath(configuration));
	const auto fileStamp = QStringList{certificateFile.absoluteFilePath(), QString::number(certificateFile.size()),
									   certificateFile.lastModified().toString(Qt::ISODateWithMs)}
							   .join(QLatin1Char('|'));
	if (force || fileStamp != m_hostCertificateFileStamp)
	{
		m_hostCertificateFileStamp = fileStamp;
		m_hostCertificateStatus = TlsHostCredentials::status(configuration);
	}

	const auto hostCertificate = ConnectionSecurityStatus::hostCertificate(configuration, m_hostCertificateStatus);
	showRow(ui->hostCertificateState, hostCertificate.state);
	ui->hostCertificateDetails->setText(hostCertificate.details.join(QLatin1Char('\n')));
	ui->hostCertificateDetails->setVisible(hostCertificate.details.isEmpty() == false);
	showRow(ui->certificateKind, hostCertificate.kind);
	ui->certificateHint->setText(hostCertificate.hint);
	ui->certificateHint->setVisible(hostCertificate.hint.isEmpty() == false);

	showRow(ui->serverModeState, ConnectionSecurityStatus::serverMode(configuration));
	showRow(ui->clientModeState, ConnectionSecurityStatus::clientMode(configuration));
	showRow(ui->trustAnchorsState, ConnectionSecurityStatus::trustAnchors(configuration));
	showRow(ui->pinsState, ConnectionSecurityStatus::pins(configuration));

	// enrollment.json is small and readable by everyone; re-read on every refresh
	const auto enrollment = ConnectionSecurityStatus::enrollment(
		configuration, PkiEnrollmentClientState::load(PkiEnrollmentClientState::filePath(configuration)));
	ui->enrollmentLabel->setVisible(enrollment.visible);
	ui->enrollmentState->setVisible(enrollment.visible);
	ui->enrollmentBusyIndicator->setVisible(enrollment.visible && enrollment.busy);
	if (enrollment.visible)
	{
		showRow(ui->enrollmentState, enrollment.state);
	}
	// "Enroll now" needs an enrollment address (06-pki.md §11)
	ui->enrollNowButton->setVisible(configuration.tlsEnrollmentUrl().isEmpty() == false);
	if (m_enrollmentThread)
	{
		ui->enrollmentBusyIndicator->show();
	}

	updateCaStatus();

	const auto interval = enrollment.busy ? BusyStatusUpdateInterval : StatusUpdateInterval;
	if (m_statusUpdateTimer && m_statusUpdateTimer->interval() != interval)
	{
		m_statusUpdateTimer->setInterval(interval);
	}
}



void ConnectionSecurityPage::createExtensionTabs()
{
	for (const auto& tab : std::as_const(m_extensionTabs))
	{
		ui->tabWidget->removeTab(ui->tabWidget->indexOf(tab.widget));
		delete tab.widget;
	}
	m_extensionTabs.clear();

	if (m_extension)
	{
		ConnectionSecurityExtension::PageCallbacks callbacks;
		callbacks.caStateChanged = [this]() {
			// the wizard saved the configuration with its own changes: reset the Apply state of the
			// configurator (pending changes were applied before the wizard, Q8)
			bool pending = false;
			if (m_applyPendingChanges == nullptr &&
				QMetaObject::invokeMethod(window(), "hasUnappliedChanges", Q_RETURN_ARG(bool, pending)) && pending)
			{
				saveConfiguration();
			}
			const auto current = ui->tabWidget->tabText(ui->tabWidget->currentIndex());
			createExtensionTabs();
			resetWidgets();
			showTabByTitle(current);
			updateStatus(true);
		};
		callbacks.applyPendingChanges = [this]() { return applyPendingChanges(); };
		callbacks.showTab = [this](const QString& title) { showTabByTitle(title); };
		m_extensionTabs = m_extension->createTabs(ui->tabWidget, m_privileged, callbacks);
	}
	else
	{
		// 09-ui.md §2.3: builds without the authority plugin
		auto label = new QLabel(tr("This installation of Veyon can't act as certificate authority. Set up the "
								   "certificate authority on another computer and import its trust bundle on the "
								   "Status tab."),
								ui->tabWidget);
		label->setWordWrap(true);
		label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		label->setMargin(12);
		m_extensionTabs.append({tr("Certificate authority"), label});
	}

	for (const auto& tab : std::as_const(m_extensionTabs))
	{
		ui->tabWidget->addTab(tab.widget, tab.title);
	}
}



void ConnectionSecurityPage::updateCaStatus()
{
	const auto rows = m_extension ? m_extension->caStatusRows() : QList<ConnectionSecurityExtension::StatusRow>{};

	auto layout = qobject_cast<QFormLayout*>(ui->caStatusGroupBox->layout());
	while (layout->rowCount() > 0)
	{
		layout->removeRow(0);
	}

	for (const auto& row : rows)
	{
		auto label = new QLabel(row.label + QLatin1Char(':'), ui->caStatusGroupBox);
		label->setTextFormat(Qt::PlainText);
		auto text = new QLabel(ui->caStatusGroupBox);
		text->setWordWrap(true);
		const auto color = row.level == ConnectionSecurityExtension::StatusRow::Level::Error ?
			QStringLiteral("#c62828") :
			(row.level == ConnectionSecurityExtension::StatusRow::Level::Warning ? QStringLiteral("#b35c00") : QString{});
		auto html = row.text.toHtmlEscaped();
		if (color.isEmpty() == false)
		{
			html = QStringLiteral("<span style=\"color:%1\">%2</span>").arg(color, html);
		}
		if (row.tab.isEmpty() == false)
		{
			html += QStringLiteral(" <a href=\"tab\">%1</a>").arg(tr("Show").toHtmlEscaped());
			connect(text, &QLabel::linkActivated, this, [this, tab = row.tab]() { showTabByTitle(tab); });
		}
		text->setTextFormat(Qt::RichText);
		text->setText(html);
		layout->addRow(label, text);
	}

	ui->caStatusGroupBox->setVisible(rows.isEmpty() == false);
}



void ConnectionSecurityPage::populateComboBoxes()
{
	ui->tlsServerMode->addItem(tr("Disabled"), int(VeyonCore::TlsServerMode::Disabled));
	ui->tlsServerMode->addItem(tr("Optional – accept TLS and unencrypted"), int(VeyonCore::TlsServerMode::Optional));
	ui->tlsServerMode->addItem(tr("Required – TLS only"), int(VeyonCore::TlsServerMode::Required));

	ui->tlsClientMode->addItem(tr("Disabled"), int(VeyonCore::TlsClientMode::Disabled));
	// the stored value stays "Prefer" (configurations, trust bundles), only the label changes
	ui->tlsClientMode->addItem(tr("TLS (default)"), int(VeyonCore::TlsClientMode::Prefer));
	ui->tlsClientMode->addItem(tr("Required – verified TLS only"), int(VeyonCore::TlsClientMode::Required));

	ui->tlsAllowCredentialsOverUnverifiedChannel->addItem(tr("Automatic – until connection security is set up"),
														  int(VeyonCore::TlsCredentialPolicy::Auto));
	ui->tlsAllowCredentialsOverUnverifiedChannel->addItem(tr("Never"), int(VeyonCore::TlsCredentialPolicy::Never));
	ui->tlsAllowCredentialsOverUnverifiedChannel->addItem(tr("Always (insecure)"), int(VeyonCore::TlsCredentialPolicy::Always));

	ui->tlsIpTargetPolicy->addItem(tr("Require IP address in certificate"), int(VeyonCore::TlsIpTargetPolicy::RequireIpSan));
	ui->tlsIpTargetPolicy->addItem(tr("Accept certificate of the host name from the directory"),
								   int(VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname));
	ui->tlsIpTargetPolicy->addItem(tr("Accept certificate of the reverse DNS name (insecure in networks without DNS)"),
								   int(VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithReverseDnsHostname));
}



void ConnectionSecurityPage::updateSettingsState()
{
	// 09-ui.md §2.2: Always, and Auto as long as no trust anchor exists, send passwords to computers
	// whose identity was not verified
	const auto credentialPolicy = VeyonCore::TlsCredentialPolicy(ui->tlsAllowCredentialsOverUnverifiedChannel->currentData().toInt());
	const auto hasTrustAnchor = ConnectionSecurityStatus::hasTrustAnchor(VeyonCore::config());
	const auto showWarning = credentialPolicy == VeyonCore::TlsCredentialPolicy::Always ||
		(credentialPolicy == VeyonCore::TlsCredentialPolicy::Auto && hasTrustAnchor == false);

	ui->credentialsWarningLabel->setVisible(showWarning);
	ui->credentialsWarningLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; font-weight: bold; }")
												   .arg(palette().color(QPalette::Window).lightness() < 128 ?
															QStringLiteral("#ff6e6e") :
															QStringLiteral("#c62828")));

	updatePinnedKeysTable();
	updateRevokedSerialsList();
}



void ConnectionSecurityPage::updatePinnedKeysTable()
{
	const auto entries = VeyonCore::config().tlsPinnedFingerprints();
	// keeps the selection while other settings change
	if (entries == m_shownPinEntries && ui->pinnedKeysTable->rowCount() == entries.size())
	{
		return;
	}
	m_shownPinEntries = entries;

	ui->pinnedKeysTable->setRowCount(int(entries.size()));
	for (int row = 0; row < entries.size(); ++row)
	{
		const auto& entry = entries.at(row);
		const auto pin = TlsClientPolicy::parsePinEntry(entry);

		QString computer;
		QString fingerprint;
		QString state;
		if (pin.has_value())
		{
			computer = pin->host;
			fingerprint = QStringLiteral("sha256:") + QString::fromLatin1(pin->spkiSha256.toHex());
			state = tr("valid");
		}
		else
		{
			const auto separator = entry.indexOf(QLatin1Char('='));
			computer = separator > 0 ? TlsPinCollector::printable(entry.left(separator)) : QString{};
			fingerprint = TlsPinCollector::printable(separator >= 0 ? entry.mid(separator + 1) : entry);
			state = separator < 0 && TlsClientPolicy::parseFingerprint(entry.trimmed()).has_value() ?
				tr("ignored: no computer") :
				tr("ignored: invalid entry");
		}

		const QStringList texts{computer, fingerprint, state};
		for (int column = 0; column < texts.size(); ++column)
		{
			auto item = new QTableWidgetItem(texts.at(column));
			item->setData(PinEntryRole, entry);
			if (pin.has_value() == false)
			{
				item->setForeground(QColor(0xd3, 0x2f, 0x2f));
			}
			ui->pinnedKeysTable->setItem(row, column, item);
		}
	}
}



void ConnectionSecurityPage::updateRevokedSerialsList()
{
	const auto revokedSerials = VeyonCore::config().tlsRevokedSerials();
	if (revokedSerials == m_shownRevokedSerials && ui->revokedSerialsList->count() == revokedSerials.size())
	{
		return;
	}
	m_shownRevokedSerials = revokedSerials;

	ui->revokedSerialsList->clear();
	for (const auto& serial : revokedSerials)
	{
		const auto normalizedSerial = TlsClientPolicy::normalizedSerialNumber(serial);
		ui->revokedSerialsList->addItem(normalizedSerial.isEmpty() ?
											tr("%1 (invalid)").arg(TlsPinCollector::printable(serial)) :
											normalizedSerial);
	}
}



void ConnectionSecurityPage::runCheck()
{
	using Level = ConnectionSecurityStatus::Level;

	const auto& configuration = VeyonCore::config();
	updateStatus(true);

	const auto results = ConnectionSecurityStatus::check(configuration, m_hostCertificateStatus, [](int port) {
		TlsPinCollector::Entry entry;
		std::unique_ptr<QThread> thread(QThread::create([&entry, port]() {
			entry = TlsPinCollector::probe(QStringLiteral("localhost"), port, LocalServerProbeTimeout);
		}));
		QEventLoop eventLoop;
		connect(thread.get(), &QThread::finished, &eventLoop, &QEventLoop::quit);
		QApplication::setOverrideCursor(Qt::WaitCursor);
		thread->start();
		eventLoop.exec(QEventLoop::ExcludeUserInputEvents);
		thread->wait();
		QApplication::restoreOverrideCursor();
		return entry;
	});

	auto worstLevel = Level::Normal;
	QString text = QStringLiteral("<ul>");
	for (const auto& result : std::as_const(results))
	{
		worstLevel = std::max(worstLevel, result.level);
		const auto color = result.level == Level::Error ? QStringLiteral("#c62828") :
														  (result.level == Level::Warning ? QStringLiteral("#b35c00") : QString{});
		const auto line = result.text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
		text += color.isEmpty() ? QStringLiteral("<li>%1</li>").arg(line) :
								  QStringLiteral("<li><span style=\"color:%1\">%2</span></li>").arg(color, line);
	}
	text += QStringLiteral("</ul>");

	QMessageBox messageBox(worstLevel == Level::Error ?
							   QMessageBox::Critical :
							   (worstLevel == Level::Warning ? QMessageBox::Warning : QMessageBox::Information),
						   tr("Connection security check"), text, QMessageBox::Ok, this);
	messageBox.setTextFormat(Qt::RichText);
	messageBox.exec();
}



void ConnectionSecurityPage::importTrustBundle()
{
	if (m_privileged == false)
	{
		return;
	}

	const auto fileName = QFileDialog::getOpenFileName(this, tr("Import trust bundle"), {},
													   tr("Trust bundles (*.json);;All files (*)"));
	if (fileName.isEmpty())
	{
		return;
	}

	QString errorMessage;
	auto json = readFile(fileName, TrustBundle::MaximumSize, &errorMessage);
	if (json.isEmpty())
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Import trust bundle"), tr("Could not read the file %1: %2").arg(fileName, errorMessage));
		return;
	}

	auto bundle = TrustBundle::fromJson(json);
	// the bundle contains the enrollment token
	json.fill(0);
	if (bundle.has_value() == false)
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Import trust bundle"), tr("The file %1 is not a valid trust bundle.").arg(fileName));
		return;
	}

	// 06-pki.md §4: the bundle has no signature of its own, the administrator compares the CA with the
	// one shown on the CA host
	QStringList certificates;
	for (const auto& certificate : bundle->caCertificates)
	{
		certificates.append(tr("%1\nKey fingerprint (SHA-256): %2").arg(certificate.subject(), certificate.spkiFingerprint()));
	}

	QString text = tr("Do you want to trust the following certificate authority? Please compare the fingerprint with "
					  "the one shown on the CA host.") +
		QStringLiteral("\n\n") + certificates.join(QStringLiteral("\n\n"));
	if (bundle->serverMode.has_value() || bundle->clientMode.has_value())
	{
		// the bundle has no signature and may also lower the modes (review A7)
		const auto modeText = [](const QComboBox* comboBox, int value) {
			return comboBox->itemText(comboBox->findData(value));
		};
		const auto& configuration = VeyonCore::config();
		QStringList modes;
		if (bundle->serverMode.has_value())
		{
			auto line = tr("Incoming connections: %1").arg(modeText(ui->tlsServerMode, int(*bundle->serverMode)));
			if (*bundle->serverMode < TlsConfiguration::serverMode(configuration))
			{
				line += QStringLiteral(" – ") + tr("less secure than the current setting (%1)").arg(modeText(ui->tlsServerMode, int(TlsConfiguration::serverMode(configuration))));
			}
			modes.append(line);
		}
		if (bundle->clientMode.has_value())
		{
			auto line = tr("Outgoing connections: %1").arg(modeText(ui->tlsClientMode, int(*bundle->clientMode)));
			if (*bundle->clientMode < TlsConfiguration::clientMode(configuration))
			{
				line += QStringLiteral(" – ") + tr("less secure than the current setting (%1)").arg(modeText(ui->tlsClientMode, int(TlsConfiguration::clientMode(configuration))));
			}
			modes.append(line);
		}
		text += QStringLiteral("\n\n") + tr("The bundle also changes the TLS modes of this computer:") +
			QLatin1Char('\n') + modes.join(QLatin1Char('\n'));
	}
	if (bundle->enrollmentUrl.isEmpty() == false)
	{
		text += QStringLiteral("\n\n") + tr("This computer will request a certificate from the enrollment service %1.").arg(bundle->enrollmentUrl);
	}

	if (showPlainTextMessage(this, QMessageBox::Question, tr("Import trust bundle"), text, QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	auto& configuration = VeyonCore::config();

	// the token takes effect together with URL and CA on Apply (written right before the
	// configuration, 06-pki.md §4); a bundle for another enrollment server without a token removes
	// the previous one
	const auto changesToken = bundle->enrollmentToken.isEmpty() == false ||
		(bundle->enrollmentUrl.isEmpty() == false && bundle->enrollmentUrl != configuration.tlsEnrollmentUrl());
	if (changesToken && (SecretStore::isAvailable() == false || m_enrollmentTokenField->state() == Configuration::SecretField::State::Unknown || m_enrollmentTokenField->state() == Configuration::SecretField::State::NotRegistered))
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Import trust bundle"),
							 tr("The enrollment token can't be saved in the secure secret storage. Please check the log file for details."));
		return;
	}

	// replaces the configured CA certificates (06-pki.md §4)
	configuration.setTlsCaCertificate(bundle->caCertificatesPem());
	if (bundle->enrollmentUrl.isEmpty() == false)
	{
		configuration.setTlsEnrollmentUrl(bundle->enrollmentUrl);
	}
	if (bundle->renewBeforeDays.has_value())
	{
		configuration.setTlsEnrollmentRenewBeforeDays(*bundle->renewBeforeDays);
	}
	if (bundle->serverMode.has_value())
	{
		configuration.setTlsServerMode(*bundle->serverMode);
	}
	if (bundle->clientMode.has_value())
	{
		configuration.setTlsClientMode(*bundle->clientMode);
	}

	resetWidgets();
	if (bundle->enrollmentToken.isEmpty() == false)
	{
		m_enrollmentTokenField->setPendingSecret(std::move(bundle->enrollmentToken));
	}
	else if (changesToken && m_enrollmentTokenField->state() != Configuration::SecretField::State::NotSet)
	{
		m_enrollmentTokenField->setPendingRemoval();
	}
	updateStatus(true);

	showPlainTextMessage(this, QMessageBox::Information, tr("Import trust bundle"),
						 bundle->enrollmentUrl.isEmpty() ?
							 tr("The trust bundle has been imported. Apply the configuration to save it.") :
							 tr("The trust bundle has been imported. Apply the configuration to save it. This computer "
								"then requests its certificate; the progress is shown on the Status tab."));
}



void ConnectionSecurityPage::collectPins()
{
	auto directory = m_directory ? m_directory : VeyonCore::objectDirectoryManager().configuredDirectory();

	PinCollectDialog dialog(directory, TlsClientPolicy::fromConfiguration(VeyonCore::config()).pins, this);
	if (dialog.exec() != QDialog::Accepted)
	{
		return;
	}

	VeyonCore::config().setTlsPinnedFingerprints(
		TlsPinCollector::updatedPinEntries(VeyonCore::config().tlsPinnedFingerprints(), dialog.acceptedEntries()));

	updatePinnedKeysTable();
}



void ConnectionSecurityPage::addPinFromCertificateFile()
{
	const auto fileName = QFileDialog::getOpenFileName(this, tr("Add from certificate file"), {},
													   tr("Certificates (*.pem *.crt *.cer *.der);;All files (*)"));
	if (fileName.isEmpty())
	{
		return;
	}

	QString errorMessage;
	const auto data = readFile(fileName, Veyon::Crypto::Certificate::MaximumPemSize, &errorMessage);
	if (data.isEmpty())
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Add from certificate file"), tr("Could not read the file %1: %2").arg(fileName, errorMessage));
		return;
	}

	auto certificate = Veyon::Crypto::Certificate::fromDer(data);
	if (certificate.has_value() == false)
	{
		const auto chain = Veyon::Crypto::Certificate::chainFromPem(data);
		if (chain.has_value() && chain->isEmpty() == false)
		{
			certificate = chain->first();
		}
	}

	if (certificate.has_value() == false)
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Add from certificate file"), tr("The file %1 does not contain a valid certificate.").arg(fileName));
		return;
	}

	// TlsPeerVerifier never accepts such a certificate by pin
	if (certificate->isCa() || certificate->hasUnsupportedCriticalExtension())
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Add from certificate file"),
							 tr("The certificate in the file %1 cannot be pinned (CA certificate or unsupported "
								"critical extension).")
								 .arg(fileName));
		return;
	}

	// prefilled with the first subject alternative name
	auto computer = certificate->dnsNames().value(0);
	if (computer.isEmpty() && certificate->ipAddresses().isEmpty() == false)
	{
		computer = certificate->ipAddresses().constFirst().toString();
	}

	PinEntryDialog dialog(TlsPeerVerifier::normalizedHost(computer), certificate->spkiFingerprint(), this);
	if (dialog.exec() == QDialog::Accepted && confirmReplacingPin(dialog.pinEntry()))
	{
		addPinEntries({dialog.pinEntry()});
	}
}



void ConnectionSecurityPage::addPin()
{
	PinEntryDialog dialog({}, {}, this);
	if (dialog.exec() != QDialog::Accepted)
	{
		return;
	}

	const auto entry = dialog.pinEntry();
	if (confirmReplacingPin(entry))
	{
		addPinEntries({entry});
	}
}



bool ConnectionSecurityPage::confirmReplacingPin(const QString& entry)
{
	const auto pin = TlsClientPolicy::parsePinEntry(entry);
	if (pin.has_value() == false)
	{
		return false;
	}

	for (const auto& configuredEntry : VeyonCore::config().tlsPinnedFingerprints())
	{
		const auto configuredPin = TlsClientPolicy::parsePinEntry(configuredEntry);
		if (configuredPin.has_value() && configuredPin->host == pin->host && configuredPin->spkiSha256 != pin->spkiSha256)
		{
			return showPlainTextMessage(this, QMessageBox::Question, tr("Add pinned server key"),
										tr("A different key is pinned for %1. Do you want to replace it?").arg(pin->host),
										QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes;
		}
	}

	return true;
}



void ConnectionSecurityPage::removePins()
{
	QList<int> rows;
	const auto selectedItems = ui->pinnedKeysTable->selectedItems();
	for (const auto item : selectedItems)
	{
		if (rows.contains(item->row()) == false)
		{
			rows.append(item->row());
		}
	}
	if (rows.isEmpty())
	{
		return;
	}

	std::sort(rows.begin(), rows.end(), std::greater<>());

	auto entries = VeyonCore::config().tlsPinnedFingerprints();
	for (const auto row : std::as_const(rows))
	{
		if (row < entries.size())
		{
			entries.removeAt(row);
		}
	}

	VeyonCore::config().setTlsPinnedFingerprints(entries);
	updatePinnedKeysTable();
}



void ConnectionSecurityPage::importRevokedSerials()
{
	const auto fileName = QFileDialog::getOpenFileName(this, tr("Import revoked certificates"), {},
													   tr("Certificates or lists of serial numbers (*.pem *.crt *.cer *.txt);;All files (*)"));
	if (fileName.isEmpty())
	{
		return;
	}

	QString errorMessage;
	const auto data = readFile(fileName, Veyon::Crypto::Certificate::MaximumPemSize, &errorMessage);
	if (data.isEmpty())
	{
		showPlainTextMessage(this, QMessageBox::Critical, tr("Import revoked certificates"), tr("Could not read the file %1: %2").arg(fileName, errorMessage));
		return;
	}

	QStringList serials;
	if (data.contains("-----BEGIN"))
	{
		const auto certificates = Veyon::Crypto::Certificate::chainFromPem(data);
		if (certificates.has_value() == false)
		{
			showPlainTextMessage(this, QMessageBox::Critical, tr("Import revoked certificates"), tr("The file %1 contains invalid certificates.").arg(fileName));
			return;
		}
		for (const auto& certificate : *certificates)
		{
			serials.append(certificate.serialNumberHex());
		}
	}
	else
	{
		// one serial number per line, "#" starts a comment
		const auto lines = QString::fromUtf8(data).split(QLatin1Char('\n'));
		for (int lineNumber = 0; lineNumber < lines.size(); ++lineNumber)
		{
			const auto line = lines.at(lineNumber).section(QLatin1Char('#'), 0, 0).trimmed();
			if (line.isEmpty())
			{
				continue;
			}
			const auto serial = TlsClientPolicy::normalizedSerialNumber(line);
			if (serial.isEmpty())
			{
				showPlainTextMessage(this, QMessageBox::Critical, tr("Import revoked certificates"),
									 tr("Line %1 of the file %2 is not a valid serial number.").arg(lineNumber + 1).arg(fileName));
				return;
			}
			serials.append(serial);
		}
	}

	auto revokedSerials = VeyonCore::config().tlsRevokedSerials();
	QStringList knownSerials;
	for (const auto& serial : std::as_const(revokedSerials))
	{
		knownSerials.append(TlsClientPolicy::normalizedSerialNumber(serial));
	}

	QStringList newSerials;
	for (const auto& serial : std::as_const(serials))
	{
		const auto normalizedSerial = TlsClientPolicy::normalizedSerialNumber(serial);
		if (normalizedSerial.isEmpty() == false && knownSerials.contains(normalizedSerial) == false &&
			newSerials.contains(normalizedSerial) == false)
		{
			newSerials.append(normalizedSerial);
		}
	}

	if (newSerials.isEmpty())
	{
		showPlainTextMessage(this, QMessageBox::Information, tr("Import revoked certificates"), tr("The file contains no new serial numbers."));
		return;
	}

	if (showPlainTextMessage(this, QMessageBox::Question, tr("Import revoked certificates"),
							 tr("Add %n serial number(s) to the revoked certificates?", "", int(newSerials.size())) +
								 QStringLiteral("\n\n") + newSerials.join(QLatin1Char('\n')),
							 QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	revokedSerials.append(newSerials);
	VeyonCore::config().setTlsRevokedSerials(revokedSerials);
	updateRevokedSerialsList();
}



void ConnectionSecurityPage::showRow(QLabel* label, const ConnectionSecurityStatus::Row& row)
{
	label->setText(row.text);

	const auto isDark = label->palette().color(QPalette::Window).lightness() < 128;
	switch (row.level)
	{
	case ConnectionSecurityStatus::Level::Normal: label->setStyleSheet({}); break;
	case ConnectionSecurityStatus::Level::Warning:
		label->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(isDark ? QStringLiteral("#ffb74d") : QStringLiteral("#b35c00")));
		break;
	case ConnectionSecurityStatus::Level::Error:
		label->setStyleSheet(QStringLiteral("QLabel { color: %1; font-weight: bold; }")
								 .arg(isDark ? QStringLiteral("#ff6e6e") : QStringLiteral("#c62828")));
		break;
	}
}
