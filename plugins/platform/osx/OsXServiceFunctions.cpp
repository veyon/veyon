/*
 * OsXServiceFunctions.cpp - implementation of OsXServiceFunctions class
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


#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLibrary>
#include <QThread>
#include <QtCrypto>

#include "CommandLineIO.h"
#include "Filesystem.h"
#include "OsXServiceCore.h"
#include "OsXServiceFunctions.h"
#include "PlatformCoreFunctions.h"
#include "PlatformPluginInterface.h"
#include "VeyonCore.h"

#include <dispatch/dispatch.h>
#include <signal.h>
#include <unistd.h>


OsXServiceFunctions::OsXServiceFunctions(const OsXLaunchdDomain& domain) :
	m_domain(domain)
{
}



QString OsXServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("io.veyon.veyon-service");
}



bool OsXServiceFunctions::isRegistered(const QString& name)
{
	return OsXLaunchdJob::isValidLabel(name) && job(name).hasValidPlist();
}



bool OsXServiceFunctions::isRunning(const QString& name)
{
	return OsXLaunchdJob::isValidLabel(name) && job(name).pid() > 0;
}



bool OsXServiceFunctions::start(const QString& name)
{
	bool result = false;
	if (OsXLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Start, &result) == false)
	{
		return result;
	}

	const auto launchdJob = job(name);

	if (launchdJob.isLoaded() == false)
	{
		if (isRegistered(name) == false)
		{
			vCritical() << "service" << name << "is not registered";
			return false;
		}

		if (launchdJob.bootstrap() == false)
		{
			if (launchdJob.legacyStatus() == OsXLaunchdJob::LegacyStatus::RequiresApproval)
			{
				vCritical() << "service" << name << "is disabled in System Settings > General > Login Items";
			}
			else
			{
				vCritical() << "service" << name << "could not be loaded (start mode \"disabled\"?)";
			}
			return false;
		}
	}

	if (launchdJob.pid() <= 0)
	{
		launchdJob.kickstart();
	}

	QElapsedTimer timer;
	timer.start();
	while (launchdJob.pid() <= 0)
	{
		if (timer.elapsed() > StartTimeout)
		{
			vWarning() << "service" << name << "could not be started";
			return false;
		}
		QThread::msleep(PollInterval);
	}

	return true;
}



bool OsXServiceFunctions::stop(const QString& name)
{
	bool result = false;
	if (OsXLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Stop, &result) == false)
	{
		return result;
	}

	// launchd sends SIGTERM, waits ExitTimeOut seconds, then SIGKILL; booting out also keeps KeepAlive from restarting it
	const auto launchdJob = job(name);

	return launchdJob.bootout() && launchdJob.pid() <= 0;
}



bool OsXServiceFunctions::install(const QString& name, const QString& filePath,
								  StartMode startMode, const QString& displayName)
{
	vDebug() << name << filePath << int(startMode) << displayName << "(display name not used by launchd)";

	bool result = false;
	if (OsXLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Register, &result) == false)
	{
		return result;
	}

	if (isSystemDomain())
	{
		// dyld maps the libraries and Qt/QCA load their plugins before any code of the service can check anything,
		// so all of them have to be trusted before root ever starts the service
		const auto untrusted = untrustedServiceImages(filePath);
		if (untrusted.isEmpty() == false)
		{
			for (const auto& image : untrusted)
			{
				vDebug() << "untrusted:" << image.path << image.reason;
			}
			reportError(QStringLiteral("refusing to register %1 as a system service: %2 is not trusted (%3; %4 untrusted "
									   "file(s) in total) - install Veyon into a root-owned location")
							.arg(filePath, untrusted.first().path, untrusted.first().reason)
							.arg(untrusted.size()));
			return false;
		}

#if defined(VEYON_OSX_TEST_BUILD)
		if (name == veyonServiceName())
		{
			// test builds contain test seams (e.g. a replaceable session map socket) which must never run as root
			reportError(QStringLiteral("refusing to register %1 from a build with tests enabled (WITH_TESTS)").arg(name));
			return false;
		}
#endif
	}

	return installJob(name, {filePath}, startMode);
}



bool OsXServiceFunctions::uninstall(const QString& name)
{
	bool result = false;
	if (OsXLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Unregister, &result) == false)
	{
		return result;
	}

	const auto launchdJob = job(name);

	// the enable/disable override stays in launchd's database; install() rewrites it anyway. Unregistering a service
	// which is not registered succeeds (unlike on Windows); no caller depends on the return value, the CLI checks
	// isRegistered() afterwards
	if (launchdJob.bootout() == false || launchdJob.removePlist() == false)
	{
		vCritical() << "failed to unregister service" << name;
	}

	return isRegistered(name) == false;
}



bool OsXServiceFunctions::setStartMode(const QString& name, StartMode startMode)
{
	if (OsXLaunchdJob::isValidLabel(name) == false)
	{
		return false;
	}

	const auto launchdJob = job(name);

	// nothing to change: succeed without privileges (the configurator applies the autostart setting on every apply)
	if (isRegistered(name) && hasStartMode(launchdJob, startMode))
	{
		return true;
	}

	bool result = false;
	if (checkPrivileges(name, Operation::SetStartMode, &result) == false)
	{
		return result;
	}

	const auto programArguments = launchdJob.readPlist().value(QStringLiteral("ProgramArguments")).toStringList();
	if (isRegistered(name) == false || programArguments.isEmpty())
	{
		vCritical() << "service" << name << "is not registered";
		return false;
	}

	// a loaded job keeps running (like "systemctl disable"), the new mode applies when it is loaded next time
	return launchdJob.writePlist(jobDescription(name, programArguments, startMode)) &&
		launchdJob.setEnabled(startMode != StartMode::Disabled);
}



bool OsXServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
{
	Q_UNUSED(name)

	// launchd stops the service with SIGTERM; quit the event loop so that the service core can boot out the
	// server instances it started instead of being killed while they remain loaded
	QList<dispatch_source_t> signalSources;
	for (const auto signalNumber : {SIGTERM, SIGINT})
	{
		signal(signalNumber, SIG_IGN);
		auto source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, uintptr_t(signalNumber), 0,
											 dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0));
		dispatch_source_set_event_handler_f(source, [](void*) {
			if (const auto app = QCoreApplication::instance())
			{
				QMetaObject::invokeMethod(app, []() { QCoreApplication::exit(0); }, Qt::QueuedConnection);
			}
		});
		dispatch_resume(source);
		signalSources.append(source);
	}

	serviceEntryPoint();

	for (auto source : std::as_const(signalSources))
	{
		dispatch_source_cancel(source);
		dispatch_release(source);
	}
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);

	return true;
}



void OsXServiceFunctions::manageServerInstances()
{
	OsXServiceCore serviceCore;
	serviceCore.run();
}



bool OsXServiceFunctions::installJob(const QString& name, const QStringList& programArguments, StartMode startMode)
{
	bool result = false;
	if (OsXLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Register, &result) == false)
	{
		return result;
	}

	auto arguments = programArguments;
	const auto program = QFileInfo(arguments.value(0)).canonicalFilePath();
	if (program.isEmpty() || QFileInfo(program).isExecutable() == false)
	{
		vCritical() << "service executable" << arguments.value(0) << "does not exist";
		return false;
	}
	arguments[0] = program;

	const auto launchdJob = job(name);

	// rewriting the plist of a loaded job would leave the old program running while start() reports success
	if (isRegistered(name) || launchdJob.isLoaded())
	{
		reportError(QStringLiteral("service %1 is already registered - unregister it first").arg(name));
		return false;
	}

	if (isSystemDomain())
	{
		QString reason;
		if (isTrustedExecutable(program, &reason) == false)
		{
			reportError(QStringLiteral("refusing to register %1 as a system service: %2").arg(program, reason));
			return false;
		}
	}

	if (launchdJob.writePlist(jobDescription(name, arguments, startMode)) == false)
	{
		return false;
	}

	// Windows semantics: registered but not started; an "auto" job starts at the next boot or with start()
	if (launchdJob.setEnabled(startMode != StartMode::Disabled) == false)
	{
		vCritical() << "failed to set the start mode of" << name;
		launchdJob.removePlist();
		return false;
	}

	return isRegistered(name);
}



QVariantMap OsXServiceFunctions::jobDescription(const QString& name, const QStringList& programArguments,
												StartMode startMode)
{
	QVariantMap job{
		{QStringLiteral("Label"), name},
		{QStringLiteral("ProgramArguments"), programArguments},
		{QStringLiteral("RunAtLoad"), startMode == StartMode::Auto},
		{QStringLiteral("ProcessType"), QStringLiteral("Standard")},
		{QStringLiteral("ExitTimeOut"), 30}, // time for booting out all server instances on SIGTERM
		{QStringLiteral("ThrottleInterval"), 10},
		{QStringLiteral("AssociatedBundleIdentifiers"), QStringList{QStringLiteral("io.veyon.veyonconfigurator")}},
	};

	if (startMode == StartMode::Auto)
	{
		// restart after crashes; a clean exit (SIGTERM from "kill" or launchd) is not fought
		job[QStringLiteral("KeepAlive")] = QVariantMap{{QStringLiteral("SuccessfulExit"), false}};
	}

	return job;
}



QList<OsXLaunchdJob::UntrustedImage> OsXServiceFunctions::untrustedExecutableImages(const QString& filePath)
{
	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return {{filePath, QStringLiteral("\"%1\" does not exist").arg(filePath)}};
	}

	// the executable loads every plugin from this directory
	QList<OsXLaunchdJob::UntrustedImage> pluginDirectoryEntries;
	QStringList plugins;
	const auto pluginDirectory = QFileInfo(executable).absolutePath() + QLatin1Char('/') + VeyonCore::pluginDir();
	collectPluginDirectory(pluginDirectory, 1, &plugins, &pluginDirectoryEntries);

	return OsXLaunchdJob::untrustedImages(executable, plugins) + pluginDirectoryEntries;
}



bool OsXServiceFunctions::isTrustedExecutable(const QString& filePath, QString* reason)
{
	const auto untrusted = untrustedExecutableImages(filePath);
	if (untrusted.isEmpty())
	{
		return true;
	}

	if (reason)
	{
		*reason = QStringLiteral("%1: %2").arg(untrusted.first().path, untrusted.first().reason);
	}

	return false;
}



QList<OsXLaunchdJob::UntrustedImage> OsXServiceFunctions::untrustedBundleImages(const QString& filePath)
{
	auto untrusted = untrustedExecutableImages(filePath);

	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return untrusted;
	}

	const auto executableDirectory = QFileInfo(executable).absolutePath();

	// Qt reads the plugin directory from qt.conf in the resources of the bundle (also in its *.lproj directories)
	// or next to the executable before VeyonCore restricts the plugin paths (QLibraryInfo, findConfiguration())
	const QStringList directories{
		executableDirectory + QStringLiteral("/../PlugIns"),
		executableDirectory + QStringLiteral("/../Frameworks/ossl-modules"),
		executableDirectory + QStringLiteral("/../Resources"),
	};

	QStringList plugins;
	for (const auto& directory : directories)
	{
		collectPluginDirectory(directory, 0, &plugins, &untrusted);
	}

	for (const auto& configuration : {QStringLiteral("/qt6.conf"), QStringLiteral("/qt.conf")})
	{
		bool exists = false;
		QString reason;
		if (OsXLaunchdJob::isTrustedOrUncreatablePath(executableDirectory + configuration, &exists, nullptr, &reason) == false)
		{
			untrusted.append({executableDirectory + configuration, reason});
		}
	}
	untrusted.append(OsXLaunchdJob::untrustedImages(executable, plugins));

	return untrusted;
}



QList<OsXLaunchdJob::UntrustedImage> OsXServiceFunctions::untrustedServiceImages(const QString& filePath)
{
	auto untrusted = untrustedExecutableImages(filePath);

	const auto executable = QFileInfo(filePath).canonicalFilePath();
	if (executable.isEmpty())
	{
		return untrusted;
	}

	// plugin search paths of Qt (QCoreApplication::libraryPaths() of the same Qt installation incl. the PlugIns
	// directory of a bundle), QCA and OpenSSL. A bundle which ships the QCA plugin never scans QCA's plugin
	// paths (CryptoCore) and only loads OpenSSL providers from its own directory (VeyonCore). The directory of the
	// executable and the resources of the bundle are the places Qt reads qt.conf from.
	const auto executableDirectory = QFileInfo(executable).absolutePath();
	QStringList directories = QCoreApplication::libraryPaths();
	if (QFileInfo::exists(executableDirectory + QStringLiteral("/../PlugIns/crypto/libqca-ossl.dylib")) == false)
	{
		directories += QCA::pluginPaths();
	}
	directories += {
		executableDirectory,
		executableDirectory + QStringLiteral("/../PlugIns"),
		executableDirectory + QStringLiteral("/../Frameworks/ossl-modules"),
		executableDirectory + QStringLiteral("/../Resources"),
	};
	directories.removeDuplicates();

	QStringList plugins;
	for (const auto& directory : std::as_const(directories))
	{
		collectPluginDirectory(directory, 0, &plugins, &untrusted);
	}
	untrusted.append(OsXLaunchdJob::untrustedImages(executable, plugins));

	// the server executable the service starts in every GUI session
	untrusted.append(untrustedExecutableImages(serverFilePath(executable)));

	QList<OsXLaunchdJob::UntrustedImage> result;
	QSet<QString> paths;
	for (const auto& image : std::as_const(untrusted))
	{
		if (paths.contains(image.path) == false)
		{
			paths.insert(image.path);
			result.append(image);
		}
	}

	return result;
}



QString OsXServiceFunctions::serverFilePath(const QString& serviceExecutable)
{
	// what Filesystem::serverFilePath() resolves to in veyon-service at this location: both are part of
	// veyon-server.app/Contents/MacOS (BUILD-MACOS.md, "Installing")
	const QDir directory(QFileInfo(serviceExecutable).absolutePath());
	const auto serverName = QStringLiteral("veyon-server");

	const auto local = directory.absoluteFilePath(serverName);
	if (QFileInfo::exists(local))
	{
		return local;
	}

	return VeyonCore::instance() ? VeyonCore::filesystem().serverFilePath() : serverName;
}



void OsXServiceFunctions::collectPluginDirectory(const QString& path, int depth, QStringList* libraries,
												 QList<OsXLaunchdJob::UntrustedImage>* untrusted)
{
	static constexpr auto MaximumDepth = 2;

	bool exists = false;
	QString reason;
	if (OsXLaunchdJob::isTrustedOrUncreatablePath(path, &exists, nullptr, &reason) == false)
	{
		untrusted->append({QDir::cleanPath(path), reason});
	}

	if (exists == false)
	{
		return;
	}

	const auto entries = QDir(path).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
	for (const auto& entry : entries)
	{
		if (entry.isDir())
		{
			if (depth < MaximumDepth)
			{
				collectPluginDirectory(entry.absoluteFilePath(), depth + 1, libraries, untrusted);
			}
		}
		else if (QLibrary::isLibrary(entry.fileName()))
		{
			libraries->append(entry.absoluteFilePath());
		}
		else if (OsXLaunchdJob::isTrustedPath(entry.absoluteFilePath(), &reason) == false)
		{
			untrusted->append({QDir::cleanPath(entry.absoluteFilePath()), reason});
		}
	}
}



bool OsXServiceFunctions::hasStartMode(const OsXLaunchdJob& job, StartMode startMode) const
{
	const auto plist = job.readPlist();
	const auto autoStart = startMode == StartMode::Auto;

	return plist.value(QStringLiteral("RunAtLoad")).toBool() == autoStart &&
		plist.contains(QStringLiteral("KeepAlive")) == autoStart &&
		job.isDisabled() == (startMode == StartMode::Disabled);
}



void OsXServiceFunctions::reportError(const QString& message)
{
	vCritical() << qUtf8Printable(message);
	if (VeyonCore::instance() && VeyonCore::component() == VeyonCore::Component::CLI)
	{
		CommandLineIO::error(message);
	}
}



bool OsXServiceFunctions::checkPrivileges(const QString& name, Operation operation, bool* result) const
{
	*result = false;

	if (isSystemDomain() == false || geteuid() == 0)
	{
		return true;
	}

	// unprivileged configurator: run the matching CLI command through the elevation dialog; the elevated
	// veyon-cli runs as root and therefore never delegates again
	const auto verb = [operation]() -> QString {
		switch (operation)
		{
		case Operation::Start: return QStringLiteral("start");
		case Operation::Stop: return QStringLiteral("stop");
		case Operation::Register: return QStringLiteral("register");
		case Operation::Unregister: return QStringLiteral("unregister");
		case Operation::SetStartMode: break;
		}
		return {};
	}();

	if (VeyonCore::instance() && VeyonCore::component() == VeyonCore::Component::Configurator &&
		verb.isEmpty() == false && name == veyonServiceName())
	{
		// the command line tool of veyon-server.app, which only root can replace
		const auto cli = VeyonCore::filesystem().resolveExecutable(QStringLiteral("veyon-cli"));
		*result = VeyonCore::platform().coreFunctions().runProgramAsAdmin(cli, {QStringLiteral("service"), verb});
		return false;
	}

	reportError(QStringLiteral("managing the system service %1 requires root - run with sudo").arg(name));
	return false;
}
