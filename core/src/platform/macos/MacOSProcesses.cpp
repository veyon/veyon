// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFileInfo>

#include "MacOSCoreNative.h"
#include "MacOSProcesses.h"


QStringList MacOSProcesses::adminScriptArguments(const QString& program, const QStringList& parameters,
												 bool withAdministratorPrivileges)
{
	// Constant script: program and parameters are data (argv of the script), each one is quoted for /bin/sh by
	// AppleScript itself. The command runs from "/" with an empty environment except for a fixed PATH so that
	// nothing of the caller (DYLD_*, QT_PLUGIN_PATH, HOME, working directory) reaches the elevated program.
	// The prompt is a constant as well: nothing the caller passes can change what the dialog says.
	const auto runStatement = QStringLiteral("do shell script \"cd / && /usr/bin/env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin \" & cmd") +
		(withAdministratorPrivileges ?
			 QStringLiteral(" with prompt \"Veyon wants to change system-wide settings of this computer "
							"(the Veyon configuration or the Veyon Service).\" with administrator privileges") :
			 QString());

	return QStringList{
			   QStringLiteral("-e"), QStringLiteral("on run argv"),
			   QStringLiteral("-e"), QStringLiteral("set cmd to \"\""),
			   QStringLiteral("-e"), QStringLiteral("repeat with a in argv"),
			   QStringLiteral("-e"), QStringLiteral("set cmd to cmd & quoted form of (a as text) & \" \""),
			   QStringLiteral("-e"), QStringLiteral("end repeat"),
			   QStringLiteral("-e"), runStatement,
			   QStringLiteral("-e"), QStringLiteral("end run"),
			   program} +
		parameters;
}



QStringList MacOSProcesses::userProgramCommand(const QString& program, const QStringList& parameters)
{
	const auto openApplication = [&parameters](const QString& bundlePath) {
		auto command = QStringList{QStringLiteral("/usr/bin/open"), QStringLiteral("-a"), bundlePath};
		if (parameters.isEmpty() == false)
		{
			command += QStringLiteral("--args");
			command += parameters;
		}
		return command;
	};

	const auto isApplicationBundle = [&program]() {
		return program.endsWith(QLatin1String(".app"), Qt::CaseInsensitive) ||
			program.endsWith(QLatin1String(".app/"), Qt::CaseInsensitive);
	};

	if (program.isEmpty())
	{
		return {};
	}

	if (program.contains(QLatin1Char('/')))
	{
		if (isApplicationBundle() && QFileInfo(program).isDir())
		{
			return openApplication(QFileInfo(program).absoluteFilePath());
		}
		return QStringList{program} + parameters;
	}

	// bare name: an executable in the fixed search path (the PATH of launchd agents is not under Veyon's
	// control), otherwise an installed application such as "Safari" or "Calculator.app"
	if (isApplicationBundle() == false)
	{
		for (const auto& directory : QString::fromLatin1(UserProgramSearchPath).split(QLatin1Char(':')))
		{
			const QFileInfo candidate(directory + QLatin1Char('/') + program);
			if (candidate.isFile() && candidate.isExecutable())
			{
				return QStringList{candidate.absoluteFilePath()} + parameters;
			}
		}
	}

	const auto bundlePath = MacOSCoreNative::applicationBundlePath(program);
	if (bundlePath.isEmpty() == false)
	{
		return openApplication(bundlePath);
	}

	return {};
}
