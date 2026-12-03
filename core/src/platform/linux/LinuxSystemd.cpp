// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QProcess>

#include "LinuxSystemd.h"
#include "ProcessHelper.h"


static QString systemctlPath()
{
	static const auto DefaultSystemctlPath = QStringLiteral("/usr/bin/systemctl");
	static const auto LegacySystemctlPath = QStringLiteral("/bin/systemctl");

	if (QFile::exists(DefaultSystemctlPath))
	{
		return DefaultSystemctlPath;
	}

	if (QFile::exists(LegacySystemctlPath))
	{
		return LegacySystemctlPath;
	}

	return {};
}



bool LinuxSystemd::isSystemdManaged()
{
	if (QFile::exists(QStringLiteral("/sbin/systemd")) == false &&
		QFile::exists(QStringLiteral("/usr/sbin/systemd")) == false &&
		QFile::exists(QStringLiteral("/lib/systemd/systemd")) == false)
	{
		return false;
	}

	const auto status = ProcessHelper(::systemctlPath(), {QStringLiteral("is-system-running")}).runAndReadAll().trimmed();
	return status.isEmpty() == false && status != "offline";
}



int LinuxSystemd::systemctl(const QStringList& arguments)
{
	QProcess process;
	process.start(::systemctlPath(),
				  QStringList({QStringLiteral("--no-pager"), QStringLiteral("-q")}) + arguments);

	if (process.waitForFinished() && process.exitStatus() == QProcess::NormalExit)
	{
		return process.exitCode();
	}

	return -1;
}



void LinuxSystemd::restartDisplayManagers()
{
	for (const auto& displayManager : {
			 QStringLiteral("gdm"),
			 QStringLiteral("lightdm"),
			 QStringLiteral("lxdm"),
			 QStringLiteral("nodm"),
			 QStringLiteral("sddm"),
			 QStringLiteral("wdm"),
			 QStringLiteral("xdm")})
	{
		systemctl({QStringLiteral("restart"), displayManager});
	}
}
