// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMainWindow>

#include "Configuration/Object.h"
#include "SecureBuffer.h"

#include <map>

class QAbstractButton;
class ConfigurationPage;

namespace Ui {
class MainWindow;
}

class MainWindow : public QMainWindow
{
	Q_OBJECT
public:
	explicit MainWindow(QWidget* parent = nullptr);
	~MainWindow() override;

	void reset(bool onlyUI = false);
	// also called by configuration pages of plugins (e.g. the trust setup wizard, 09-ui.md §3)
	Q_INVOKABLE void apply();
	Q_INVOKABLE bool hasUnappliedChanges() const
	{
		return m_configChanged;
	}

protected:
	void resizeEvent(QResizeEvent* event) override;

private Q_SLOTS:
	void configurationChanged();
	void resetOrApply(QAbstractButton* btn);
	void loadSettingsFromFile();
	void saveSettingsToFile();
	void resetConfiguration();
	void aboutVeyon();

private:
	void updateSizes();
	void updateView();

	void switchToStandardView();
	void switchToAdvancedView();

	void loadConfigurationPages();
	void addConfigurationPage(ConfigurationPage* page, int index = -1);

	// the page "Connection security" of the PKI plugin (09-ui.md §2) with the given tab (0: status)
	void showConnectionSecurityPage(int tab);

	void closeEvent(QCloseEvent* closeEvent) override;

	// the system configuration as stored when it was loaded or saved last: apply() takes over what
	// other programs (veyon-cli, e.g. removed pins or revoked serials) have changed in the store since,
	// instead of overwriting it with the values loaded earlier
	static Configuration::Object::DataMap storedConfiguration();
	Configuration::Object::DataMap m_storedConfiguration;

	// passwords of a loaded settings file, by secret key (an empty one: no secret): written to the
	// SecretStore when the configuration is applied, by their secret field if a page has one
	// (showPendingSecrets()), otherwise by apply(); dropped by reset()
	std::map<QString, Veyon::Crypto::SecureBuffer> m_pendingSecrets;
	void showPendingSecrets();
	bool applyPendingSecrets();

	Ui::MainWindow* ui;
	bool m_configChanged;
};
