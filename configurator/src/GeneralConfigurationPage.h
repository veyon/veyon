// SPDX-FileCopyrightText: 2016-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPage.h"

namespace Ui {
class GeneralConfigurationPage;
}

class GeneralConfigurationPage : public ConfigurationPage
{
	Q_OBJECT
public:
	GeneralConfigurationPage();
	~GeneralConfigurationPage() override;

	void resetWidgets() override;
	void connectWidgetsToProperties() override;
	void applyConfiguration() override;

Q_SIGNALS:
	void connectionSecurityPageRequested();

private:
	void updateLogonAuthenticationWarning();

	void testAuthentication();
	bool testLogonAuthentication();
	bool testKeyFileAuthentication();

	void openLogFileDirectory();
	void updateLogFileLocations();
	void clearLogFiles();
	// all directories with log files; perUserDirectories: those of them a user owns
	static QStringList logFileDirectories(QStringList* perUserDirectories = nullptr);
	// removes the log files of the directory; false if one of them (other than the log file of this
	// process) could not be removed. A directory of a user is never reached through a symbolic link
	// (ownerControlled): this process may run as root, and the owner could replace the directory by
	// a link to another one.
	static bool removeLogFiles(const QString& directory, bool ownerControlled);

	void populateObjectDirectories();

	// login name for Veyon::Platform::FilesystemFunctions::userLogFileDirectory() matching all users
	static constexpr auto AllUsersPattern = QLatin1String("*");

	static QString authenticationTestTitle()
	{
		return tr("Authentication test");
	}

	Ui::GeneralConfigurationPage* ui;
};
