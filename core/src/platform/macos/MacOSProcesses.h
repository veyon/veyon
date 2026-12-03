// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "VeyonCore.h"

// command lines of the programs CoreFunctions::runProgramAsAdmin() and runProgramAsUser() start on macOS
class VEYON_CORE_EXPORT MacOSProcesses
{
public:
	static constexpr auto UserProgramSearchPath = "/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/opt/homebrew/bin";

	// /usr/bin/osascript arguments: constant script, program and parameters passed as argv only and quoted
	// with "quoted form of", executed from "/" with an empty environment except for a fixed PATH;
	// withAdministratorPrivileges = false only for tests of the quoting and the environment
	static QStringList adminScriptArguments(const QString& program, const QStringList& parameters,
											bool withAdministratorPrivileges = true);

	// program and arguments actually started by runProgramAsUser(): application bundles (".app" directories
	// or the bare name of an installed application) through /usr/bin/open -a, bare executable names
	// resolved against UserProgramSearchPath; empty program if nothing can be found
	static QStringList userProgramCommand(const QString& program, const QStringList& parameters);
};
