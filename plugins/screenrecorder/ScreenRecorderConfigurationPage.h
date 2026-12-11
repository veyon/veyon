// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - configuration page for Veyon Configurator

#pragma once

#include "ConfigurationPage.h"

class QLineEdit;
class QSpinBox;
class ScreenRecorderConfiguration;

class ScreenRecorderConfigurationPage : public ConfigurationPage
{
	Q_OBJECT
public:
	explicit ScreenRecorderConfigurationPage(ScreenRecorderConfiguration& configuration, QWidget* parent = nullptr);
	~ScreenRecorderConfigurationPage() override;

	void resetWidgets() override;
	void connectWidgetsToProperties() override;
	void applyConfiguration() override;

private:
	// widgets are named after the configuration properties so the mapping macros can be used
	struct Ui
	{
		QLineEdit* outputDirectory{nullptr};
		QLineEdit* ffmpegPath{nullptr};
		QSpinBox* frameRate{nullptr};
		QSpinBox* maximumVideoWidth{nullptr};
		QLineEdit* encoderArguments{nullptr};
	};

	Ui* ui;
	ScreenRecorderConfiguration& m_configuration;
};
