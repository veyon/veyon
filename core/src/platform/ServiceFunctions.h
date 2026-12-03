// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <functional>

namespace Veyon::Platform {

// system services of the platform (ServiceFunctionsLinux.cpp, ServiceFunctionsWindows.cpp)
class VEYON_CORE_EXPORT ServiceFunctions
{
public:
	using ServiceEntryPoint = std::function<void(void)>;

	enum class StartMode {
		Disabled,
		Manual,
		Auto
	};

	QString veyonServiceName() const;

	bool isRegistered(const QString& name);
	bool isRunning(const QString& name);
	bool start(const QString& name);
	bool stop(const QString& name);
	bool install(const QString& name, const QString& filePath, StartMode startMode, const QString& displayName);
	bool uninstall(const QString& name);
	bool setStartMode(const QString& name, StartMode startMode);
	bool runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint);
	void manageServerInstances();
};

} // namespace Veyon::Platform
