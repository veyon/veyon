/*
 * OsXCoreFunctions.h - declaration of OsXCoreFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#pragma once

#include "OsXCoreNative.h"
#include "PlatformCoreFunctions.h"

#include <functional>
#include <sys/stat.h>

class OsXCoreFunctions : public PlatformCoreFunctions
{
public:
	bool applyConfiguration() override;

	bool prepareSessionBusAccess() override;

	void initNativeLoggingSystem(const QString& appName) override;
	void writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel) override;

	StandardInputReader* createStandardInputReader(QObject* parent) override;

	void reboot() override;
	void powerDown(bool installUpdates) override;

	void raiseWindow(QWidget* widget, bool stayOnTop) override;

	void disableScreenSaver() override;
	void restoreScreenSaverSettings() override;

	void setSystemUiState(bool enabled) override;

	QString activeDesktopName() override;

	bool isRunningAsAdmin() const override;
	bool runProgramAsAdmin(const QString& program, const QStringList& parameters) override;
	bool runProgramAsUser(const QString& program,
						  const QStringList& parameters,
						  const QString& username,
						  const QString& desktop,
						  const QByteArray& stdInData) override;

	QString genericUrlHandler() const override;

	QString queryDisplayDeviceName(const QScreen& screen) const override;

	QString getApplicationName(ProcessId processId) const override;

	// trust rule for everything which is executed or loaded with elevated privileges: owned by root and writable
	// by root only (group-writable only for wheel), no extended ACL granting write/append/delete/ownership
	// changes, on a local volume of the boot disk's container; returns an empty string or the reason
	static QString untrustedNodeReason(const QString& path, const struct stat& st);

	// applies untrustedNodeReason() to the file and every ancestor directory up to "/"; returns the canonical
	// path or an empty string (reason in *reason) if the path must not be executed with elevated privileges
	static QString trustedCanonicalPath(const QString& path, QString* reason = nullptr);

	// description of the first extended ACL entry of path (not following a symbolic link) which allows
	// somebody to modify, delete, add/delete entries or change ownership/permissions, empty if there is none
	static QString writableAclEntry(const QString& path);

	// /usr/bin/osascript arguments: constant script, program and parameters passed as argv only and quoted
	// with "quoted form of", executed from "/" with an empty environment except for a fixed PATH;
	// withAdministratorPrivileges = false only for tests of the quoting and the environment
	static QStringList adminScriptArguments(const QString& program, const QStringList& parameters,
											bool withAdministratorPrivileges = true);

	// program and arguments actually started by runProgramAsUser(): application bundles (".app" directories
	// or the bare name of an installed application) through /usr/bin/open -a, bare executable names
	// resolved against UserProgramSearchPath; empty program if nothing can be found
	static QStringList userProgramCommand(const QString& program, const QStringList& parameters);

	static constexpr auto UserProgramSearchPath = "/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/opt/homebrew/bin";

	// tests only: called instead of running /sbin/shutdown or sending the loginwindow event, with the mechanism
	// and the command ({"/sbin/shutdown", "-r", "now"} or {"loginwindow", "restart"/"shutdown"}); nothing is
	// executed while a handler is set. Pass an empty function to restore the real behaviour.
	using PowerRequestHandler = std::function<void(OsXCoreNative::PowerMechanism, const QStringList&)>;
	static void setPowerRequestHandler(const PowerRequestHandler& handler);
	static bool hasPowerRequestHandler();

private:
	void requestPowerAction(OsXCoreNative::PowerAction action);
};
