// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QActionGroup>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QTimer>

#include "AboutDialog.h"
#include "Configuration/JsonStore.h"
#include "Configuration/LegacySecretMigration.h"
#include "Configuration/SecretField.h"
#include "Configuration/SecretPropertyRegistry.h"
#include "Configuration/UiMapping.h"
#include "ConfigurationManager.h"
#include "ConfigurationPagePluginInterface.h"
#include "ConnectionSecurityInfoBar.h"
#include "MainWindow.h"
#include "PlatformConfigurationPage.h"
#include "PluginManager.h"
#include "SecretStore.h"
#include "VeyonConfiguration.h"

#include "ui_MainWindow.h"


// object name of the page "Connection security" of the PKI plugin
static constexpr auto ConnectionSecurityPageName = QLatin1String("ConnectionSecurityPage");



MainWindow::MainWindow(QWidget* parent) :
	QMainWindow(parent),
	m_storedConfiguration(storedConfiguration()),
	ui(new Ui::MainWindow),
	m_configChanged(false)
{
	ui->setupUi(this);

	setWindowTitle(tr("Veyon Configurator %1").arg(VeyonCore::versionString()));

	loadConfigurationPages();

	// reset all widget's values to current configuration
	reset(true);

	// if local configuration is incomplete, re-enable the apply button
	if (VeyonConfiguration().data().size() < VeyonCore::config().data().size())
	{
		configurationChanged();
	}

	const auto pages = findChildren<ConfigurationPage*>();
	for (auto page : pages)
	{
		page->connectWidgetsToProperties();
		connect(page, &ConfigurationPage::widgetsChanged, this, &MainWindow::updateView);
	}

	connect(ui->buttonBox, &QDialogButtonBox::clicked, this, &MainWindow::resetOrApply);

	// Ctrl+S applies the configuration - use a separate shortcut so the button keeps its mnemonic;
	// click() does nothing while the apply button is disabled
	auto applyButton = ui->buttonBox->button(QDialogButtonBox::Apply);
	auto applyShortcut = new QShortcut(QKeySequence::Save, this);
	connect(applyShortcut, &QShortcut::activated, applyButton, &QAbstractButton::click);
	applyButton->setToolTip(tr("Apply configuration (%1)").arg(applyShortcut->key().toString(QKeySequence::NativeText)));

	connect(ui->actionLoadSettings, &QAction::triggered, this, &MainWindow::loadSettingsFromFile);
	connect(ui->actionSaveSettings, &QAction::triggered, this, &MainWindow::saveSettingsToFile);

	auto viewModeGroup = new QActionGroup(this);
	viewModeGroup->addAction(ui->viewModeStandard);
	viewModeGroup->addAction(ui->viewModeAdvanced);
	viewModeGroup->setExclusive(true);
	ui->viewModeStandard->setChecked(true);

	connect(viewModeGroup, &QActionGroup::triggered, this, &MainWindow::updateView);

	connect(ui->actionAboutQt, &QAction::triggered, QApplication::instance(), &QApplication::aboutQt);

	connect(&VeyonCore::config(), &VeyonConfiguration::configurationChanged, this, &MainWindow::configurationChanged);

	connect(ui->configPages, &QStackedWidget::currentChanged, this, &MainWindow::updateSizes);

	// 09-ui.md §5, §6: hints leading to the "Connection security" page
	connect(ui->connectionSecurityInfoBar, &ConnectionSecurityInfoBar::setUpRequested, this,
			[this]() { showConnectionSecurityPage(0); });
	connect(ui->generalConfigurationPage, &GeneralConfigurationPage::connectionSecurityPageRequested, this,
			[this]() { showConnectionSecurityPage(0); });
	ui->connectionSecurityInfoBar->updateFromConfiguration(VeyonCore::config());

	resize(ui->pageSelector->width() + ui->generalConfigurationPage->minimumSizeHint().width(),
		   ui->generalConfigurationPage->minimumSizeHint().height());

	updateView();
}



MainWindow::~MainWindow()
{
	delete ui;
}



void MainWindow::reset(bool onlyUI)
{
	if (onlyUI == false)
	{
		VeyonCore::config().clear();
		VeyonCore::config().reloadFromStore();
		m_storedConfiguration = storedConfiguration();
		m_pendingSecrets.clear();
	}

	const auto pages = findChildren<ConfigurationPage*>();
	for (auto page : pages)
	{
		page->resetWidgets();
	}

	// also widgets of plugins which are not re-initialized by their page
	const auto secretFields = findChildren<Configuration::SecretField*>();
	for (auto secretField : secretFields)
	{
		secretField->reset();
	}

	ui->buttonBox->setEnabled(false);
	m_configChanged = false;
}



void MainWindow::apply()
{
	const auto showError = [this](const ConfigurationManager& configurationManager) {
		vCritical() << configurationManager.errorString().toUtf8().constData();

		QMessageBox::critical(this, tr("Veyon Configurator"), configurationManager.errorString());
	};

	// changed or removed secrets are written now (09-ui.md §6.1); a failure keeps the configuration
	// unsaved so that the user can retry
	const auto secretFields = findChildren<Configuration::SecretField*>();
	for (auto secretField : secretFields)
	{
		if (secretField->applyPendingChange() == false)
		{
			QMessageBox::critical(this, tr("Veyon Configurator"),
								  tr("Could not save a secret in the secure secret storage. Secrets changed "
									 "before it may already have been saved, the configuration was not saved. "
									 "Please check the log file for details."));
			return;
		}
	}
	if (applyPendingSecrets() == false)
	{
		QMessageBox::critical(this, tr("Veyon Configurator"),
							  tr("Could not save a secret in the secure secret storage. Secrets changed "
								 "before it may already have been saved, the configuration was not saved. "
								 "Please check the log file for details."));
		return;
	}

	// saving replaces the whole stored configuration: keep what other programs changed meanwhile,
	// unless the same value was changed here as well
	const auto adoptedValues = VeyonCore::config().adoptChanges(m_storedConfiguration, storedConfiguration());
	if (adoptedValues > 0)
	{
		vInfo() << "kept" << adoptedValues << "configuration value(s) changed by another program since the configuration was loaded";
	}

	ConfigurationManager configurationManager;
	if (configurationManager.saveConfiguration())
	{
		m_storedConfiguration = storedConfiguration();

		if (configurationManager.applyConfiguration() == false)
		{
			showError(configurationManager);
		}

		const auto pages = findChildren<ConfigurationPage*>();
		for (auto page : pages)
		{
			page->applyConfiguration();
			if (adoptedValues > 0)
			{
				page->resetWidgets();
			}
		}

		ui->buttonBox->setEnabled(false);
		m_configChanged = false;
	}
	else
	{
		showError(configurationManager);
	}
}



void MainWindow::showPendingSecrets()
{
	const auto secretFields = findChildren<Configuration::SecretField*>();
	for (auto secretField : secretFields)
	{
		const auto pendingSecret = m_pendingSecrets.find(secretField->secretKey());
		if (pendingSecret == m_pendingSecrets.end())
		{
			continue;
		}
		if (pendingSecret->second.isEmpty())
		{
			secretField->setPendingRemoval();
		}
		else
		{
			secretField->setPendingSecret(pendingSecret->second.clone());
		}
	}
}



bool MainWindow::applyPendingSecrets()
{
	// the secret fields have applied theirs (also if the user changed or removed them again since)
	QStringList fieldKeys;
	const auto secretFields = findChildren<Configuration::SecretField*>();
	for (auto secretField : secretFields)
	{
		fieldKeys.append(secretField->secretKey());
	}

	for (auto it = m_pendingSecrets.begin(); it != m_pendingSecrets.end(); it = m_pendingSecrets.erase(it))
	{
		if (fieldKeys.contains(it->first))
		{
			continue;
		}
		const auto stored = it->second.isEmpty() ? SecretStore::remove(it->first) : SecretStore::write(it->first, it->second);
		if (stored == false)
		{
			vCritical() << "failed to store secret" << it->first;
			return false;
		}
	}

	return true;
}



Configuration::Object::DataMap MainWindow::storedConfiguration()
{
	return VeyonConfiguration().data();
}



void MainWindow::resizeEvent(QResizeEvent* event)
{
	QMainWindow::resizeEvent(event);

	updateSizes();
}



void MainWindow::configurationChanged()
{
	ui->buttonBox->setEnabled(true);
	m_configChanged = true;

	ui->connectionSecurityInfoBar->updateFromConfiguration(VeyonCore::config());
}



void MainWindow::resetOrApply(QAbstractButton* btn)
{
	if (ui->buttonBox->standardButton(btn) & QDialogButtonBox::Apply)
	{
		apply();
	}
	else if (ui->buttonBox->standardButton(btn) & QDialogButtonBox::Reset)
	{
		reset();
	}
}



void MainWindow::loadSettingsFromFile()
{
	QString fileName = QFileDialog::getOpenFileName(this, tr("Load settings from file"),
													QDir::homePath(), tr("JSON files (*.json)"));
	if (!fileName.isEmpty())
	{
		// check file before loading it since JsonStore::load() only logs errors
		QFile jsonFile(fileName);
		if (jsonFile.open(QFile::ReadOnly) == false)
		{
			QMessageBox::critical(this, tr("Load settings from file"),
								  tr("Could not open the file %1 for reading: %2").arg(fileName, jsonFile.errorString()));
			return;
		}

		QJsonParseError parseError{};
		const auto jsonDocument = QJsonDocument::fromJson(jsonFile.readAll(), &parseError);
		jsonFile.close();

		if (parseError.error != QJsonParseError::NoError || jsonDocument.isObject() == false)
		{
			auto message = tr("The file %1 does not contain valid settings.").arg(fileName);
			if (parseError.error != QJsonParseError::NoError)
			{
				message += QLatin1Char('\n') + parseError.errorString();
			}
			QMessageBox::critical(this, tr("Load settings from file"), message);
			return;
		}

		Configuration::JsonStore jsonStore(Configuration::JsonStore::Scope::System, fileName);
		VeyonConfiguration importedConfiguration(&jsonStore);

		// encrypted secrets of an export can only be imported with veyon-cli (passphrase), and secret
		// properties never refer to other keys than their own
		Configuration::LegacySecretMigration::scrubConfiguration(importedConfiguration);

		// never store legacy ciphertext (readable with the public default-pkey.pem) again
		if (Configuration::LegacySecretMigration::hasLegacySecrets(importedConfiguration))
		{
			if (SecretStore::isAvailable() == false)
			{
				QMessageBox::critical(this, tr("Load settings from file"),
									  tr("The file contains legacy encrypted passwords. Loading it requires "
										 "administrator privileges so that they can be moved to the secure "
										 "secret storage."));
				return;
			}
			// the SecretStore is only written when the configuration is applied
			auto secrets = Configuration::LegacySecretMigration::takeLegacySecrets(importedConfiguration, VeyonCore::cryptoCore());
			if (secrets.has_value() == false)
			{
				QMessageBox::critical(this, tr("Load settings from file"),
									  tr("Could not migrate the legacy encrypted passwords of the file."));
				return;
			}

			const auto storedKeys = SecretStore::keys();
			QStringList replacedSecretKeys;
			for (const auto& secret : *secrets)
			{
				if (storedKeys.contains(secret.secretKey))
				{
					replacedSecretKeys.append(secret.secretKey);
				}
			}
			if (replacedSecretKeys.isEmpty() == false &&
				QMessageBox::question(this, tr("Load settings from file"),
									  tr("The file contains passwords for the following stored secrets: %1\n\n"
										 "The stored secrets are replaced when the configuration is applied. "
										 "Load the file?")
										  .arg(replacedSecretKeys.join(QStringLiteral(", ")))) != QMessageBox::Yes)
			{
				return;
			}

			for (auto& secret : *secrets)
			{
				m_pendingSecrets.insert_or_assign(secret.secretKey, std::move(secret.secret));
			}
		}

		VeyonCore::config() += importedConfiguration;
		reset(true);
		showPendingSecrets();
		configurationChanged(); // give user a chance to apply possible changes
	}
}



void MainWindow::saveSettingsToFile()
{
	QString fileName = QFileDialog::getSaveFileName(this, tr("Save settings to file"),
													QDir::homePath(), tr("JSON files (*.json)"));
	if (!fileName.isEmpty())
	{
		if (!fileName.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
		{
			fileName += QStringLiteral(".json");
		}

		// check file before writing to it since JsonStore::flush() only logs errors - don't truncate
		// an existing file here
		QFile outputFile(fileName);
		if (outputFile.open(QFile::WriteOnly | QFile::Append) == false)
		{
			QMessageBox::critical(this, tr("Save settings to file"),
								  tr("Could not open the file %1 for writing: %2").arg(fileName, outputFile.errorString()));
			return;
		}
		outputFile.close();

		bool configChangedPrevious = m_configChanged;

		// write current configuration to output file - with references to secrets only
		Configuration::Object exportedConfiguration(VeyonCore::config());
		(void)Configuration::LegacySecretMigration::removeLegacySecrets(exportedConfiguration);
		Configuration::JsonStore(Configuration::JsonStore::Scope::System, fileName).flush(&exportedConfiguration);

		m_configChanged = configChangedPrevious;
		ui->buttonBox->setEnabled(m_configChanged);

		// verify the written file to also report errors while writing (e.g. disk full)
		QJsonParseError parseError{};
		if (outputFile.open(QFile::ReadOnly) == false ||
			QJsonDocument::fromJson(outputFile.readAll(), &parseError).isObject() == false ||
			parseError.error != QJsonParseError::NoError)
		{
			QMessageBox::critical(this, tr("Save settings to file"),
								  tr("Could not write the settings to the file %1.").arg(fileName));
		}
	}
}



void MainWindow::resetConfiguration()
{
	if (QMessageBox::warning(this, tr("Reset configuration"),
							 tr("Do you really want to reset the local configuration and revert "
								"all settings to their defaults? All stored secrets such as the LDAP bind "
								"password are deleted as well, except host keys, CA keys and the backup "
								"of the configuration before the migration of legacy passwords."),
							 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) ==
		QMessageBox::Yes)
	{
		// like veyon-cli config clear: a reset configuration must not keep old secrets effective,
		// including those of plugins which are not loaded (the removed keys are logged)
		if (SecretStore::isAvailable())
		{
			QString failedKey;
			if (Configuration::SecretPropertyRegistry::removeUnreservedSecrets(&failedKey).has_value() == false)
			{
				QMessageBox::critical(this, tr("Reset configuration"), tr("Could not remove secret %1.").arg(failedKey));
				return;
			}
		}
		else
		{
			QMessageBox::warning(this, tr("Reset configuration"),
								 tr("Stored secrets have not been removed (requires administrator privileges)."));
		}

		ConfigurationManager().clearConfiguration();
		reset(false);
	}
}



void MainWindow::aboutVeyon()
{
	AboutDialog(this).exec();
}



void MainWindow::updateSizes()
{
	ui->configPages->setMinimumSize(ui->scrollArea->width() - ui->scrollArea->verticalScrollBar()->width(),
									ui->configPages->currentWidget()->minimumSizeHint().height());
}



void MainWindow::updateView()
{
	if (ui->viewModeAdvanced->isChecked())
	{
		switchToAdvancedView();
	}
	else
	{
		switchToStandardView();
	}

	QTimer::singleShot(0, this, &MainWindow::updateSizes);
}



void MainWindow::switchToStandardView()
{
	const auto widgets = findChildren<QWidget*>();

	// hide widgets with advanced property flag
	for (auto widget : widgets)
	{
		const auto flags = Configuration::UiMapping::flags(widget);
		if (flags & Configuration::Property::Flag::Hidden)
		{
			widget->hide();
		}
		else if (flags & Configuration::Property::Flag::Advanced)
		{
			widget->hide();
		}
	}

	// hide page selector items for advanced pages
	for (int i = 0; i < ui->pageSelector->count(); ++i)
	{
		auto item = ui->pageSelector->item(i);
		auto page = item->data(Qt::UserRole).value<ConfigurationPage*>();
		if (page)
		{
			const auto flags = Configuration::UiMapping::flags(page);

			ui->pageSelector->setRowHidden(i, flags & Configuration::Property::Flag::Advanced);
			ui->configPages->widget(i)->setVisible(i == ui->pageSelector->currentRow());
			if (flags & Configuration::Property::Flag::Advanced &&
				i == ui->pageSelector->currentRow())
			{
				ui->pageSelector->setCurrentRow(0);
			}
		}
	}
}



void MainWindow::switchToAdvancedView()
{
	const auto widgets = findChildren<QWidget*>();
	for (auto widget : widgets)
	{
		const auto flags = Configuration::UiMapping::flags(widget);
		if (flags & Configuration::Property::Flag::Advanced)
		{
			widget->show();
		}
	}

	for (int i = 0; i < ui->pageSelector->count(); ++i)
	{
		ui->pageSelector->setRowHidden(i, false);
		ui->configPages->widget(i)->setVisible(i == ui->pageSelector->currentRow());
	}
}



void MainWindow::loadConfigurationPages()
{
	// the platform layer is part of veyon-core, its page comes first like the former platform plugin
	addConfigurationPage(createPlatformConfigurationPage());

	for (auto pluginObject : std::as_const(VeyonCore::pluginManager().pluginObjects()))
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto configurationPagePluginInterface = qobject_cast<ConfigurationPagePluginInterface*>(pluginObject);

		if (pluginInterface && configurationPagePluginInterface)
		{
			auto page = configurationPagePluginInterface->createConfigurationPage();
			// 09-ui.md §2: "Connection security" follows "Service"
			const auto index = page && page->objectName() == ConnectionSecurityPageName ?
				ui->configPages->indexOf(ui->serviceConfigurationPage) + 1 :
				-1;
			addConfigurationPage(page, index);
		}
	}

	// adjust minimum size
	ui->pageSelector->setMinimumSize(ui->pageSelector->sizeHintForColumn(0) + 3 * ui->pageSelector->spacing(),
									 ui->pageSelector->minimumHeight());
}



void MainWindow::addConfigurationPage(ConfigurationPage* page, int index)
{
	if (page)
	{
		if (index < 0 || index > ui->configPages->count())
		{
			index = ui->configPages->count();
		}
		ui->configPages->insertWidget(index, page);

		auto item = new QListWidgetItem(page->windowIcon(), page->windowTitle());
		item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
		item->setData(Qt::UserRole, QVariant::fromValue(page));
		ui->pageSelector->insertItem(index, item);
	}
}



void MainWindow::showConnectionSecurityPage(int tab)
{
	for (int i = 0; i < ui->configPages->count(); ++i)
	{
		auto page = ui->configPages->widget(i);
		if (page->objectName() == ConnectionSecurityPageName)
		{
			ui->pageSelector->setCurrentRow(i);
			QMetaObject::invokeMethod(page, "showTab", Q_ARG(int, tab));
			return;
		}
	}
}



void MainWindow::closeEvent(QCloseEvent* closeEvent)
{
	if (m_configChanged &&
		QMessageBox::question(this, tr("Unsaved settings"),
							  tr("There are unsaved settings. "
								 "Quit anyway?"),
							  QMessageBox::Yes | QMessageBox::No) !=
			QMessageBox::Yes)
	{
		closeEvent->ignore();
		return;
	}

	closeEvent->accept();
	QMainWindow::closeEvent(closeEvent);
}
