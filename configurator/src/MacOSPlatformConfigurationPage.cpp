// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PlatformConfigurationPage.h"


ConfigurationPage* createPlatformConfigurationPage()
{
	// the macOS platform layer has no settings of its own (MainWindow skips a missing page)
	return nullptr;
}
