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
	void apply();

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
	void addConfigurationPage(ConfigurationPage* page);

	void closeEvent(QCloseEvent* closeEvent) override;

	Ui::MainWindow* ui;
	bool m_configChanged;
};
