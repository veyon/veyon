// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include "CommandLineIO.h"
#include "CoreFunctions.h"
#include "MacOSFileTrust.h"
#include "MacOSLaunchd.h"
#include "MacOSServiceCore.h"
#include "Platform.h"
#include "ServiceFunctions.h"

#include <dispatch/dispatch.h>
#include <signal.h>
#include <unistd.h>
#include <veyonconfig.h>

// Veyon Service = launchd job in the system domain (LaunchDaemon)

namespace {

using StartMode = Veyon::Platform::ServiceFunctions::StartMode;

constexpr auto StartTimeout = 10000;
constexpr auto PollInterval = 100;

enum class Operation {
	Start,
	Stop,
	Register,
	Unregister,
	SetStartMode
};



MacOSLaunchdJob job(const QString& name)
{
	return MacOSLaunchdJob(MacOSLaunchdDomain::system(), name);
}



void reportError(const QString& message)
{
	vCritical() << qUtf8Printable(message);
	if (VeyonCore::instance() && VeyonCore::component() == VeyonCore::Component::CLI)
	{
		CommandLineIO::error(message);
	}
}



// true if the operation may be carried out by this process; otherwise *result holds the outcome of the
// elevated delegation (configurator) or false (any other unprivileged caller)
bool checkPrivileges(const QString& name, Operation operation, bool* result)
{
	*result = false;

	if (geteuid() == 0)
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
		verb.isEmpty() == false && name == VeyonCore::platform().serviceFunctions().veyonServiceName())
	{
		// the command line tool next to the configurator; runProgramAsAdmin() refuses it unless only root
		// can modify it
		const auto cli = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("veyon-cli"));
		*result = VeyonCore::platform().coreFunctions().runProgramAsAdmin(cli, {QStringLiteral("service"), verb});
		return false;
	}

	reportError(QStringLiteral("managing the system service %1 requires root - run with sudo").arg(name));
	return false;
}



QVariantMap jobDescription(const QString& name, const QStringList& programArguments, StartMode startMode)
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



bool hasStartMode(const MacOSLaunchdJob& job, StartMode startMode)
{
	const auto plist = job.readPlist();
	const auto autoStart = startMode == StartMode::Auto;

	return plist.value(QStringLiteral("RunAtLoad")).toBool() == autoStart &&
		plist.contains(QStringLiteral("KeepAlive")) == autoStart &&
		job.isDisabled() == (startMode == StartMode::Disabled);
}

}



namespace Veyon::Platform {

QString ServiceFunctions::veyonServiceName() const
{
	return QStringLiteral("io.veyon.veyon-service");
}



bool ServiceFunctions::isRegistered(const QString& name)
{
	return MacOSLaunchdJob::isValidLabel(name) && job(name).hasValidPlist();
}



bool ServiceFunctions::isRunning(const QString& name)
{
	return MacOSLaunchdJob::isValidLabel(name) && job(name).pid() > 0;
}



bool ServiceFunctions::start(const QString& name)
{
	bool result = false;
	if (MacOSLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Start, &result) == false)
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
			if (launchdJob.legacyStatus() == MacOSLaunchdJob::LegacyStatus::RequiresApproval)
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



bool ServiceFunctions::stop(const QString& name)
{
	bool result = false;
	if (MacOSLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Stop, &result) == false)
	{
		return result;
	}

	// launchd sends SIGTERM, waits ExitTimeOut seconds, then SIGKILL; booting out also keeps KeepAlive from restarting it
	const auto launchdJob = job(name);

	return launchdJob.bootout() && launchdJob.pid() <= 0;
}



bool ServiceFunctions::install(const QString& name, const QString& filePath, StartMode startMode,
							   const QString& displayName)
{
	vDebug() << name << filePath << int(startMode) << displayName << "(display name not used by launchd)";

	bool result = false;
	if (MacOSLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Register, &result) == false)
	{
		return result;
	}

	// dyld maps the libraries and Qt/QCA load their plugins before any code of the service can check anything,
	// so all of them have to be trusted before root ever starts the service
	const auto untrusted = MacOSFileTrust::untrustedServiceImages(filePath);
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

#if defined(VEYON_WITH_TESTS)
	if (name == veyonServiceName())
	{
		// test builds contain test seams (e.g. plugins from the build tree) which must never run as root
		reportError(QStringLiteral("refusing to register %1 from a build with tests enabled (WITH_TESTS)").arg(name));
		return false;
	}
#endif

	const auto program = QFileInfo(filePath).canonicalFilePath();
	if (program.isEmpty() || QFileInfo(program).isExecutable() == false)
	{
		vCritical() << "service executable" << filePath << "does not exist";
		return false;
	}

	const auto launchdJob = job(name);

	// rewriting the plist of a loaded job would leave the old program running while start() reports success;
	// like the Windows service manager an existing registration is never replaced
	if (isRegistered(name) || launchdJob.isLoaded())
	{
		reportError(QStringLiteral("service %1 is already registered - unregister it first").arg(name));
		return false;
	}

	QString reason;
	if (MacOSFileTrust::isTrustedExecutable(program, &reason) == false)
	{
		reportError(QStringLiteral("refusing to register %1 as a system service: %2").arg(program, reason));
		return false;
	}

	if (launchdJob.writePlist(jobDescription(name, {program}, startMode)) == false)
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



bool ServiceFunctions::uninstall(const QString& name)
{
	bool result = false;
	if (MacOSLaunchdJob::isValidLabel(name) == false || checkPrivileges(name, Operation::Unregister, &result) == false)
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



bool ServiceFunctions::setStartMode(const QString& name, StartMode startMode)
{
	if (MacOSLaunchdJob::isValidLabel(name) == false)
	{
		return false;
	}

	const auto launchdJob = job(name);

	// the LaunchDaemon only exists after "veyon-cli service register", which sets the start mode itself, so
	// there is nothing to configure before (ConfigurationManager applies the autostart setting on every apply)
	if (isRegistered(name) == false)
	{
		vDebug() << "service" << name << "is not registered - not changing its start mode";
		return true;
	}

	// nothing to change: succeed without privileges
	if (hasStartMode(launchdJob, startMode))
	{
		return true;
	}

	bool result = false;
	if (checkPrivileges(name, Operation::SetStartMode, &result) == false)
	{
		return result;
	}

	const auto programArguments = launchdJob.readPlist().value(QStringLiteral("ProgramArguments")).toStringList();
	if (programArguments.isEmpty())
	{
		vCritical() << "service" << name << "is not registered";
		return false;
	}

	// a loaded job keeps running (like "systemctl disable"), the new mode applies when it is loaded next time
	return launchdJob.writePlist(jobDescription(name, programArguments, startMode)) &&
		launchdJob.setEnabled(startMode != StartMode::Disabled);
}



bool ServiceFunctions::runAsService(const QString& name, const ServiceEntryPoint& serviceEntryPoint)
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



void ServiceFunctions::manageServerInstances()
{
	MacOSServiceCore serviceCore;
	serviceCore.run();
}

} // namespace Veyon::Platform
