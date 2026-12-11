// SPDX-License-Identifier: GPL-2.0-or-later
//
// Veyon-specific calls used by the screen recorder plugin.

#include "BuiltinFeatures.h"
#include "Configuration/Object.h"
#include "Filesystem.h"
#include "MonitoringMode.h"
#include "VeyonCore.h"
#include "VeyonConfiguration.h"

#include "VeyonAdapter.h"

namespace VeyonAdapter
{

bool isMaster()
{
	return VeyonCore::component() == VeyonCore::Component::Master;
}



Configuration::Object& configuration()
{
	return VeyonCore::config();
}



QString applicationVersion()
{
	return VeyonCore::versionString();
}



QString executableSuffix()
{
	return VeyonCore::executableSuffix();
}



QString expandPath(const QString& path)
{
	return VeyonCore::filesystem().expandPath(path);
}



bool ensurePathExists(const QString& path)
{
	return VeyonCore::filesystem().ensurePathExists(path);
}



QString stripDomain(const QString& loginName)
{
	return VeyonCore::stripDomain(loginName);
}



void setMinimumFramebufferUpdateInterval(const ComputerControlInterface::Pointer& controlInterface, int interval)
{
	if (controlInterface &&
		controlInterface->serverVersion() >= VeyonCore::ApplicationVersion::Version_4_7)
	{
		VeyonCore::builtinFeatures().monitoringMode().setMinimumFramebufferUpdateInterval({controlInterface}, interval);
	}
}

} // namespace VeyonAdapter
