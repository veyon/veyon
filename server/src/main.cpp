// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QGuiApplication>
#ifdef Q_OS_MACOS
#include <QProcess>

#include <unistd.h>
#endif

#include "ComputerControlServer.h"


#ifdef Q_OS_MACOS
// macOS reopens the application through LaunchServices after the user changed its privacy settings ("Quit & Reopen").
// Such an instance would compete with the one launchd restarts for the same ports, so leave the session to launchd.
static bool isLaunchedBesidesLaunchAgent()
{
	const auto serviceName = qgetenv("XPC_SERVICE_NAME");
	if (serviceName.startsWith("application.io.veyon.veyonserver.") == false)
	{
		return false;
	}

	QProcess launchctl;
	launchctl.setStandardOutputFile(QProcess::nullDevice());
	launchctl.setStandardErrorFile(QProcess::nullDevice());
	launchctl.start(QStringLiteral("/bin/launchctl"),
					{QStringLiteral("print"), QStringLiteral("gui/%1/io.veyon.veyon-server").arg(getuid())});

	return launchctl.waitForFinished() && launchctl.exitStatus() == QProcess::NormalExit && launchctl.exitCode() == 0;
}
#endif


int main(int argc, char** argv)
{
	VeyonCore::setupApplicationParameters();

	QGuiApplication app(argc, argv);
	QGuiApplication::setDesktopFileName(QStringLiteral("io.veyon.veyon-server"));

#ifdef Q_OS_MACOS
	if (isLaunchedBesidesLaunchAgent())
	{
		return 0;
	}
#endif

	VeyonCore core(&app, VeyonCore::Component::Server, QStringLiteral("Server"));

	ComputerControlServer server(&core);
	if (server.start() == false)
	{
		vCritical() << "Failed to start server";
		return -1;
	}

	return core.exec();
}
