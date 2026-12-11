// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - configuration

#pragma once

#include <QDir>

#include "Configuration/Proxy.h"

#define FOREACH_SCREEN_RECORDER_CONFIG_PROPERTY(OP) \
	OP(ScreenRecorderConfiguration, m_configuration, QString, outputDirectory, setOutputDirectory, "OutputDirectory", "ScreenRecorder", QDir::toNativeSeparators(QStringLiteral("%VIDEOS%/Veyon")), Configuration::Property::Flag::Standard) \
	OP(ScreenRecorderConfiguration, m_configuration, QString, ffmpegPath, setFfmpegPath, "FfmpegPath", "ScreenRecorder", QString(), Configuration::Property::Flag::Standard) \
	OP(ScreenRecorderConfiguration, m_configuration, int, frameRate, setFrameRate, "FrameRate", "ScreenRecorder", 5, Configuration::Property::Flag::Standard) \
	OP(ScreenRecorderConfiguration, m_configuration, int, maximumVideoWidth, setMaximumVideoWidth, "MaximumVideoWidth", "ScreenRecorder", 1920, Configuration::Property::Flag::Standard) \
	OP(ScreenRecorderConfiguration, m_configuration, QString, encoderArguments, setEncoderArguments, "EncoderArguments", "ScreenRecorder", QStringLiteral("-c:v libx264 -preset veryfast -crf 26 -bf 0"), Configuration::Property::Flag::Advanced)

DECLARE_CONFIG_PROXY(ScreenRecorderConfiguration, FOREACH_SCREEN_RECORDER_CONFIG_PROPERTY)
