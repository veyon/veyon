// SPDX-FileCopyrightText: 2016-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QMessageBox>

#include "AuthenticationCredentials.h"
#include "Configuration/UiMapping.h"
#include "FilesystemBrowser.h"
#include "GeneralConfigurationPage.h"
#include "LocalCredentialsVerifier.h"
#include "ObjectDirectoryManager.h"
#include "Paths.h"
#include "PluginManager.h"
#include "UserGroupsBackendManager.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"
#include "VeyonServiceController.h"
#include "pki/TlsConfiguration.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"

#include <algorithm>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "ui_GeneralConfigurationPage.h"


GeneralConfigurationPage::GeneralConfigurationPage() :
	ConfigurationPage(),
	ui(new Ui::GeneralConfigurationPage)
{
	ui->setupUi(this);

	// retrieve list of builtin translations and populate language combobox
	QStringList languages;
	const auto qmFiles = QDir(VeyonCore::translationsDirectory()).entryList({QStringLiteral("veyon*.qm")});

	languages.reserve(qmFiles.count());

	for (const auto& qmFile : qmFiles)
	{
		QLocale loc(qmFile.split(QLatin1Char('_')).mid(1).join(QLatin1Char('_')));
		if (loc.language() == QLocale::C)
		{
			loc = QLocale(QLocale::English);
		}
		languages += QStringLiteral("%1 - %2 (%3)").arg(QLocale::languageToString(loc.language()), loc.nativeLanguageName(), loc.name());
	}

	std::sort(languages.begin(), languages.end());

	ui->uiLanguage->addItems(languages);

	const auto backends = VeyonCore::userGroupsBackendManager().availableBackends();
	if (backends.count() <= 0)
	{
		QMessageBox::critical(this,
							  tr("Missing user groups backend"),
							  tr("No user groups plugin was found. Please check your installation!"));
		qFatal("GeneralConfigurationPage: missing user groups backend");
	}

	for (auto it = backends.constBegin(), end = backends.constEnd(); it != end; ++it)
	{
		ui->userGroupsBackend->addItem(it.value(), it.key());
	}

	connect(ui->testAuthenticationButton, &QPushButton::clicked, this, &GeneralConfigurationPage::testAuthentication);
	connect(ui->openLogFileDirectory, &QPushButton::clicked, this, &GeneralConfigurationPage::openLogFileDirectory);
	connect(ui->clearLogFiles, &QPushButton::clicked, this, &GeneralConfigurationPage::clearLogFiles);
	connect(ui->logFileDirectory, &QLineEdit::textChanged, this, &GeneralConfigurationPage::updateLogFileLocations);
	connect(ui->userGroupsBackend, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
		const auto plugin = VeyonCore::pluginManager().pluginInterface(ui->userGroupsBackend->currentData().toUuid());
		ui->useDomainUserGroups->setEnabled(plugin && plugin->flags().testFlag(Plugin::ProvidesDefaultImplementation));
	});

	populateObjectDirectories();

	Configuration::UiMapping::setFlags(ui->directoryAccessGroupBox, Configuration::Property::Flag::Advanced);

	connect(ui->logonAuthenticationWarningLabel, &QLabel::linkActivated, this,
			&GeneralConfigurationPage::connectionSecurityPageRequested);
	connect(&VeyonCore::config(), &VeyonConfiguration::configurationChanged, this,
			&GeneralConfigurationPage::updateLogonAuthenticationWarning);
	ui->logonAuthenticationWarningLabel->setStyleSheet(
		QStringLiteral("QLabel { color: %1; }")
			.arg(palette().color(QPalette::Window).lightness() < 128 ? QStringLiteral("#ffb74d") : QStringLiteral("#b35c00")));
}



GeneralConfigurationPage::~GeneralConfigurationPage()
{
	delete ui;
}



void GeneralConfigurationPage::resetWidgets()
{
	FOREACH_VEYON_UI_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_LOGGING_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_OBJECT_DIRECTORY_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_USER_GROUPS_BACKEND_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
	FOREACH_VEYON_AUTHENTICATION_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);

	// 04-directory-broker.md §2; the default host "localhost" is shown as placeholder
	Configuration::UiMapping::initWidgetFromProperty(VeyonCore::config().directoryBrokerModeProperty(), ui->directoryBrokerMode);
	const auto brokerHost = VeyonCore::config().directoryBrokerHost();
	ui->directoryBrokerHost->setText(brokerHost.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ? QString{} : brokerHost);

	updateLogFileLocations();
	updateLogonAuthenticationWarning();
}



void GeneralConfigurationPage::connectWidgetsToProperties()
{
	FOREACH_VEYON_UI_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_LOGGING_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_OBJECT_DIRECTORY_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_USER_GROUPS_BACKEND_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);
	FOREACH_VEYON_AUTHENTICATION_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY);

	Configuration::UiMapping::connectWidgetToProperty(VeyonCore::config().directoryBrokerModeProperty(), ui->directoryBrokerMode);
	connect(ui->directoryBrokerHost, &QLineEdit::textChanged, this, [](const QString& host) {
		const auto localHost = QStringLiteral("localhost");
		if (host.trimmed().isEmpty() && VeyonCore::config().directoryBrokerHost().compare(localHost, Qt::CaseInsensitive) == 0)
		{
			return;
		}
		VeyonCore::config().setDirectoryBrokerHost(host.trimmed().isEmpty() ? localHost : host.trimmed());
	});
}



void GeneralConfigurationPage::applyConfiguration()
{
	VeyonCore::userGroupsBackendManager().reloadConfiguration();
}



// 09-ui.md §6: Logon passwords are sent only to verified computers once a trust anchor exists
// (05-tls.md §6), which is the setup Logon authentication needs
void GeneralConfigurationPage::updateLogonAuthenticationWarning()
{
	const auto& configuration = VeyonCore::config();
	const auto showWarning =
		configuration.authenticationMethod() == VeyonCore::AuthenticationMethod::LogonAuthentication &&
		TlsConfiguration::clientMode(configuration) != VeyonCore::TlsClientMode::Required &&
		TlsConfiguration::hasTrustAnchor(configuration) == false;

	ui->logonAuthenticationWarningLabel->setVisible(showWarning);
}



void GeneralConfigurationPage::testAuthentication()
{
	switch (VeyonCore::config().authenticationMethod())
	{
	case VeyonCore::AuthenticationMethod::LogonAuthentication:
		if (testLogonAuthentication() == false)
		{
			return;
		}
		break;
	case VeyonCore::AuthenticationMethod::KeyFileAuthentication:
		if (testKeyFileAuthentication() == false)
		{
			return;
		}
		break;
	}

	QMessageBox::information(this, authenticationTestTitle(),
							 tr("Authentication is set up properly on this computer."));
}



bool GeneralConfigurationPage::testLogonAuthentication()
{
	if (VeyonCore::instance()->initAuthentication() == false)
	{
		return false;
	}

	const auto& credentials = VeyonCore::authenticationCredentials();
	switch (LocalCredentialsVerifier::verify(credentials.logonUsername(),
											 credentials.logonPassword()))
	{
	case LocalCredentialsVerifier::Result::Valid:
		return true;
	case LocalCredentialsVerifier::Result::Invalid:
		QMessageBox::critical(this, authenticationTestTitle(),
							  tr("Logon failed with given username and password."));
		break;
	case LocalCredentialsVerifier::Result::Unavailable:
		QMessageBox::information(this, authenticationTestTitle(),
								 tr("Logon authentication can only be tested while Veyon Server is running on "
									"this computer."));
		break;
	case LocalCredentialsVerifier::Result::ServerNotVerified:
		QMessageBox::warning(this, authenticationTestTitle(),
							 tr("Logon authentication could not be tested since the Veyon Server on this computer "
								"did not prove the host certificate of this computer. The password was not sent."));
		break;
	}

	return false;
}



bool GeneralConfigurationPage::testKeyFileAuthentication()
{
	if (VeyonCore::instance()->initAuthentication() == false)
	{
		QMessageBox::critical(this, authenticationTestTitle(),
							  tr("Authentication keys are not set up properly on this computer."));
		return false;
	}

	return true;
}



void GeneralConfigurationPage::openLogFileDirectory()
{
	FilesystemBrowser(FilesystemBrowser::ExistingDirectory, this).exec(ui->logFileDirectory);
}



void GeneralConfigurationPage::updateLogFileLocations()
{
	const auto& filesystemFunctions = VeyonCore::platform().filesystemFunctions();
	const auto baseDirectory = VeyonCore::paths().expandPath(ui->logFileDirectory->text());

	ui->logFileLocations->setText(
		tr("Log files of the Veyon Service and other privileged processes are written to %1, log files of "
		   "processes of logged on users to %2.")
			.arg(QDir::toNativeSeparators(filesystemFunctions.systemLogFileDirectory()),
				 QDir::toNativeSeparators(filesystemFunctions.userLogFileDirectory(baseDirectory, AllUsersPattern))));
}



void GeneralConfigurationPage::clearLogFiles()
{
	bool serviceStopped = false;

	VeyonServiceController serviceControl(this);

	if (serviceControl.isServiceRunning())
	{
		if (QMessageBox::question(this, tr("Veyon service"),
								  tr("The Veyon service needs to be stopped temporarily "
									 "in order to remove the log files. Continue?"),
								  QMessageBox::Yes | QMessageBox::No,
								  QMessageBox::Yes) == QMessageBox::Yes)
		{
			serviceControl.stopService();
			serviceStopped = true;
		}
		else
		{
			return;
		}
	}

	bool success = true;
	QStringList perUserDirectories;
	const auto directories = logFileDirectories(&perUserDirectories);
	for (const auto& directory : directories)
	{
		success &= removeLogFiles(directory, perUserDirectories.contains(directory));
	}

	if (serviceStopped)
	{
		serviceControl.startService();
	}

	if (success)
	{
		QMessageBox::information(this, tr("Log files cleared"),
								 tr("All log files were cleared successfully."));
	}
	else
	{
		QMessageBox::critical(this, tr("Error"),
							  tr("Could not remove all log files."));
	}
}



bool GeneralConfigurationPage::removeLogFiles(const QString& directory, bool ownerControlled)
{
	const QStringList logFilesFilter({QStringLiteral("Veyon*.log"), QStringLiteral("Veyon*.log.*")});
	// the log file of this process is still open
	const auto ownLogFilePrefix = QLatin1String("VeyonConfigurator");
	auto success = true;

#ifdef Q_OS_UNIX
	// the files are removed relative to the opened directory, so that it can't be exchanged between
	// listing and removing
	const auto directoryFd = ::open(QFile::encodeName(directory).constData(),
									O_RDONLY | O_DIRECTORY | O_CLOEXEC | (ownerControlled ? O_NOFOLLOW : 0));
	if (directoryFd < 0)
	{
		if (errno != ENOENT)
		{
			vWarning() << "not removing log files from" << directory << "-" << strerror(errno);
		}
		return true;
	}

	auto directoryStream = fdopendir(directoryFd);
	if (directoryStream == nullptr)
	{
		::close(directoryFd);
		return false;
	}

	while (const auto entry = readdir(directoryStream))
	{
		const auto name = QFile::decodeName(entry->d_name);
		struct stat status{};
		if (QDir::match(logFilesFilter, name) == false ||
			fstatat(directoryFd, entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0 || S_ISDIR(status.st_mode))
		{
			continue;
		}
		if (unlinkat(directoryFd, entry->d_name, 0) != 0 && name.startsWith(ownLogFilePrefix) == false)
		{
			success = false;
		}
	}

	closedir(directoryStream);
#else
	const QFileInfo directoryInfo(directory);
	if (ownerControlled && (directoryInfo.isSymLink()
#if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
							|| directoryInfo.isJunction()
#endif
								))
	{
		vWarning() << "not removing log files from" << directory << "- it is a link";
		return true;
	}

	QDir logFileDirectory(directory);
	const auto logFileNames = logFileDirectory.entryList(logFilesFilter, QDir::Files | QDir::System);
	for (const auto& logFileName : logFileNames)
	{
		if (logFileDirectory.remove(logFileName) == false && logFileName.startsWith(ownLogFilePrefix) == false)
		{
			success = false;
		}
	}
#endif

	return success;
}



QStringList GeneralConfigurationPage::logFileDirectories(QStringList* perUserDirectories)
{
	const auto& filesystemFunctions = VeyonCore::platform().filesystemFunctions();
	const auto baseDirectory = VeyonCore::paths().expandPath(VeyonCore::config().logFileDirectory());

	QStringList directories{filesystemFunctions.systemLogFileDirectory()};

	// a pattern if there's one directory per user (Linux), otherwise the directory itself
	const QFileInfo userDirectories(filesystemFunctions.userLogFileDirectory(baseDirectory, AllUsersPattern));
	if (userDirectories.fileName().contains(AllUsersPattern))
	{
		const auto parentDirectory = userDirectories.dir();
		const auto names = parentDirectory.entryList({userDirectories.fileName()},
													 QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
		for (const auto& name : names)
		{
			directories.append(parentDirectory.filePath(name));
			if (perUserDirectories)
			{
				perUserDirectories->append(parentDirectory.filePath(name));
			}
		}
	}
	else
	{
		directories.append(userDirectories.filePath());
	}

	// shared locations used by earlier versions
	directories.append(baseDirectory);
	directories.append(filesystemFunctions.globalTempPath());

	directories.removeDuplicates();

	return directories;
}



void GeneralConfigurationPage::populateObjectDirectories()
{
	const auto directories = VeyonCore::objectDirectoryManager().availableDirectories();

	for (auto it = directories.constBegin(), end = directories.constEnd(); it != end; ++it)
	{
		ui->objectDirectoryPlugin->addItem(it.value(), it.key());
	}
}
