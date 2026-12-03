// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QFile>

#include "Logger.h"

#include <memory>

class QScreen;
class QWidget;

namespace Veyon::Platform {

class CoreFunctionsPrivate;

// core functions of the platform (CoreFunctionsLinux.cpp, CoreFunctionsWindows.cpp)
class VEYON_CORE_EXPORT CoreFunctions
{
public:
	using ProcessId = qint64;
	static constexpr ProcessId InvalidProcessId = -1;

	CoreFunctions();
	~CoreFunctions();

	bool applyConfiguration();

	bool prepareSessionBusAccess();

	void initNativeLoggingSystem(const QString& appName);
	void writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel);

	void reboot();
	void powerDown(bool installUpdates);

	void raiseWindow(QWidget* widget, bool stayOnTop);

	void disableScreenSaver();
	void restoreScreenSaverSettings();

	void setSystemUiState(bool enabled);

	QString activeDesktopName();

	bool isRunningAsAdmin() const;
	bool runProgramAsAdmin(const QString& program, const QStringList& parameters);

	bool runProgramAsUser(const QString& program, const QStringList& parameters, const QString& username,
						  const QString& desktop, const QByteArray& stdInData = {});

	QString genericUrlHandler() const;

	QString queryDisplayDeviceName(const QScreen& screen) const;

	QString getApplicationName(ProcessId processId) const;

private:
	std::unique_ptr<CoreFunctionsPrivate> d;
};

} // namespace Veyon::Platform
