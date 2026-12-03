// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

class ConfigurationPage;

// the configuration page of the platform layer of this build (LinuxPlatformConfigurationPage,
// WindowsPlatformConfigurationPage), nullptr if it has none (macOS)
ConfigurationPage* createPlatformConfigurationPage();
