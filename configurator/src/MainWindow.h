// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMainWindow>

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

	Ui::MainWindow* ui;
	bool m_configChanged;
};
