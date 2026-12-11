// SPDX-License-Identifier: GPL-2.0-or-later
//
// Veyon-specific calls used by the screen recorder plugin.

#pragma once

#include <QString>

#include "ComputerControlInterface.h"

namespace Configuration
{
class Object;
}

namespace VeyonAdapter
{

bool isMaster();
Configuration::Object& configuration();
QString applicationVersion();
QString executableSuffix();
QString expandPath(const QString& path);
bool ensurePathExists(const QString& path);
QString stripDomain(const QString& loginName);
void setMinimumFramebufferUpdateInterval(const ComputerControlInterface::Pointer& controlInterface, int interval);

} // namespace VeyonAdapter
