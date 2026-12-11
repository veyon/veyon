// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - configuration page for Veyon Configurator

#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include "Configuration/UiMapping.h"
#include "FileSystemBrowser.h"
#include "ScreenRecorderConfiguration.h"
#include "ScreenRecorderConfigurationPage.h"


static QWidget* createBrowseRow(QLineEdit* lineEdit, QToolButton* browseButton, QWidget* parent)
{
	auto row = new QWidget(parent);
	auto layout = new QHBoxLayout(row);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(lineEdit);
	browseButton->setText(QStringLiteral("..."));
	layout->addWidget(browseButton);
	return row;
}



ScreenRecorderConfigurationPage::ScreenRecorderConfigurationPage(ScreenRecorderConfiguration& configuration,
																 QWidget* parent) :
	ConfigurationPage(parent),
	ui(new Ui),
	m_configuration(configuration)
{
	setWindowTitle(tr("Screen recorder"));
	setWindowIcon(QIcon(QStringLiteral(":/screenrecorder/screen-recorder.png")));

	auto mainLayout = new QVBoxLayout(this);
	mainLayout->setContentsMargins(0, 0, 0, 0);

	// recordings
	auto recordingsGroup = new QGroupBox(tr("Recordings"), this);
	auto recordingsLayout = new QFormLayout(recordingsGroup);

	ui->outputDirectory = new QLineEdit(recordingsGroup);
	auto browseOutputDirectory = new QToolButton(recordingsGroup);
	recordingsLayout->addRow(tr("Directory for recordings"),
							 createBrowseRow(ui->outputDirectory, browseOutputDirectory, recordingsGroup));

	ui->frameRate = new QSpinBox(recordingsGroup);
	ui->frameRate->setRange(1, 30);
	ui->frameRate->setSuffix(tr(" frames per second"));
	recordingsLayout->addRow(tr("Frame rate"), ui->frameRate);

	ui->maximumVideoWidth = new QSpinBox(recordingsGroup);
	ui->maximumVideoWidth->setRange(0, 7680);
	ui->maximumVideoWidth->setSingleStep(160);
	ui->maximumVideoWidth->setSuffix(tr(" px"));
	ui->maximumVideoWidth->setSpecialValueText(tr("Do not scale down"));
	recordingsLayout->addRow(tr("Maximum video width"), ui->maximumVideoWidth);

	mainLayout->addWidget(recordingsGroup);

	// encoder
	auto encoderGroup = new QGroupBox(tr("Video encoder (FFmpeg)"), this);
	auto encoderLayout = new QFormLayout(encoderGroup);

	ui->ffmpegPath = new QLineEdit(encoderGroup);
	ui->ffmpegPath->setPlaceholderText(tr("Search automatically (Veyon program directory, PATH)"));
	auto browseFfmpegPath = new QToolButton(encoderGroup);
	encoderLayout->addRow(tr("FFmpeg program file"),
						  createBrowseRow(ui->ffmpegPath, browseFfmpegPath, encoderGroup));

	// the encoder arguments are an advanced setting, so the label has to be hidden together
	// with the input field in the standard view of Veyon Configurator
	ui->encoderArguments = new QLineEdit(encoderGroup);
	auto encoderArgumentsLabel = new QLabel(tr("Encoder arguments"), encoderGroup);
	Configuration::UiMapping::setFlags(encoderArgumentsLabel, Configuration::Property::Flag::Advanced);
	encoderLayout->addRow(encoderArgumentsLabel, ui->encoderArguments);

	mainLayout->addWidget(encoderGroup);

	auto hint = new QLabel(tr("Recording takes place on the computer running Veyon Master and requires the free "
							  "FFmpeg program (ffmpeg.exe on Windows). Higher frame rates and video widths increase "
							  "the CPU load and network traffic for every recorded computer."), this);
	hint->setWordWrap(true);
	mainLayout->addWidget(hint);

	mainLayout->addStretch();

	connect(browseOutputDirectory, &QAbstractButton::clicked, this, [this]() {
		FileSystemBrowser(FileSystemBrowser::ExistingDirectory, this).exec(ui->outputDirectory);
	});

	connect(browseFfmpegPath, &QAbstractButton::clicked, this, [this]() {
		FileSystemBrowser(FileSystemBrowser::ExistingFile, this).exec(ui->ffmpegPath);
	});
}



ScreenRecorderConfigurationPage::~ScreenRecorderConfigurationPage()
{
	delete ui;
}



void ScreenRecorderConfigurationPage::resetWidgets()
{
	FOREACH_SCREEN_RECORDER_CONFIG_PROPERTY(INIT_WIDGET_FROM_PROPERTY);
}



void ScreenRecorderConfigurationPage::connectWidgetsToProperties()
{
	FOREACH_SCREEN_RECORDER_CONFIG_PROPERTY(CONNECT_WIDGET_TO_PROPERTY)
}



void ScreenRecorderConfigurationPage::applyConfiguration()
{
}
