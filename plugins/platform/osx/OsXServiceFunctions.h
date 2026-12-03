/*
 * OsXServiceFunctions.h - declaration of OsXServiceFunctions class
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

#include "OsXLaunchd.h"
#include "PlatformServiceFunctions.h"

// clazy:excludeall=copyable-polymorphic

// Veyon Service = launchd job; production uses the system domain (LaunchDaemon), tests the user's GUI domain
class OsXServiceFunctions : public PlatformServiceFunctions
{
public:
	explicit OsXServiceFunctions(const OsXLaunchdDomain& domain = OsXLaunchdDomain::system());

	QString veyonServiceName() const override;

	bool isRegistered(const QString& name) override;
	bool isRunning(const QString& name) override;
	bool start(const QString& name) override;
	bool stop(const QString& name) override;
	bool install(const QString& name, const QString& filePath,
				 StartMode startMode, const QString& displayName) override;
	bool uninstall(const QString& name) override;
	bool setStartMode(const QString& name, StartMode startMode) override;
	bool runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint) override;
	void manageServerInstances() override;

	// lower-level install() taking a complete argument vector (install() passes { filePath }); refuses to replace an
	// existing registration (like the Windows service manager), so "unregister" has to come first
	bool installJob(const QString& name, const QStringList& programArguments, StartMode startMode);

	static QVariantMap jobDescription(const QString& name, const QStringList& programArguments, StartMode startMode);

	// M1 for an executable: the executable, every image dyld maps for it and every plugin (and its images) in the
	// Veyon plugin directory next to it must be trusted
	static QList<OsXLaunchdJob::UntrustedImage> untrustedExecutableImages(const QString& filePath);
	static bool isTrustedExecutable(const QString& filePath, QString* reason = nullptr);

	// everything a program of an application bundle loads before its own code can check anything:
	// untrustedExecutableImages() plus the Qt, QCA and OpenSSL plugins of the bundle
	static QList<OsXLaunchdJob::UntrustedImage> untrustedBundleImages(const QString& filePath);

	// everything the Veyon Service loads as root: untrustedExecutableImages() plus the Qt, QCA and OpenSSL plugin
	// search paths, and the server executable it starts in every session
	static QList<OsXLaunchdJob::UntrustedImage> untrustedServiceImages(const QString& filePath);

	// the veyon-server the service at this path would start
	static QString serverFilePath(const QString& serviceExecutable);

private:
	static constexpr auto StartTimeout = 10000;
	static constexpr auto PollInterval = 100;

	enum class Operation {
		Start,
		Stop,
		Register,
		Unregister,
		SetStartMode
	};

	// true if the operation may be carried out by this process; otherwise *result holds the outcome of the
	// elevated delegation (configurator) or false (any other unprivileged caller)
	bool checkPrivileges(const QString& name, Operation operation, bool* result) const;

	bool hasStartMode(const OsXLaunchdJob& job, StartMode startMode) const;

	static void reportError(const QString& message);

	// files of a plugin directory (two levels deep): libraries are returned, everything else must be trusted
	static void collectPluginDirectory(const QString& path, int depth, QStringList* libraries,
									   QList<OsXLaunchdJob::UntrustedImage>* untrusted);

	bool isSystemDomain() const
	{
		return m_domain.target == QLatin1String("system");
	}

	OsXLaunchdJob job(const QString& name) const
	{
		return OsXLaunchdJob(m_domain, name);
	}

	const OsXLaunchdDomain m_domain;
};
