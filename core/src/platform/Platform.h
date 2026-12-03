// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

class QObject;

namespace Veyon::Platform {

// creates the platform implementation of this build (LinuxPlatformPlugin, WindowsPlatformPlugin),
// which implements PlatformPluginInterface; implemented in the platform's plugin class source
QObject* create(QObject* parent);

}
