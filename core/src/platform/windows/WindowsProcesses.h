// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <windows.h>

#include <QStringList>

#include "CoreFunctions.h"
#include "WindowsSmartObjects.h"

// processes of this system and of user sessions
class VEYON_CORE_EXPORT WindowsProcesses
{
public:
	using ProcessId = Veyon::Platform::CoreFunctions::ProcessId;

	static SmartHandle runProgramInSession(const QString& program,
										   const QStringList& parameters,
										   const QStringList& extraEnvironment,
										   DWORD baseProcessId,
										   const QString& desktop,
										   const QByteArray& stdInData);

	static QStringList queryProcessEnvironmentVariables(DWORD processId);

	static bool terminateProcess(ProcessId processId, DWORD timeout = DefaultProcessTerminationTimeout);

private:
	static constexpr DWORD DefaultProcessTerminationTimeout = 5000;
	static constexpr auto MaximumEnvironmentBlockSize = 1024 * 1024;

	static wchar_t* appendToEnvironmentBlock(const wchar_t* env, const QStringList& strings);
};
