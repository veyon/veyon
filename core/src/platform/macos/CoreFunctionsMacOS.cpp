// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScreen>
#include <QWidget>

#include "CoreFunctions.h"
#include "MacOSCoreNative.h"
#include "MacOSFileTrust.h"
#include "MacOSProcesses.h"
#include "MacOSSessionControl.h"

#include <cerrno>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>


namespace {

// child processes of Veyon Server must neither inherit its file descriptors (e.g. the listening VNC sockets,
// which libvncserver opens without FD_CLOEXEC) nor its process group: launchd kills the process group of an
// agent when it exits, so programs started for the user would die with every server restart
constexpr auto ChildProcessFlags = QProcess::UnixProcessFlag::CloseFileDescriptors |
	QProcess::UnixProcessFlag::ResetSignalHandlers |
	QProcess::UnixProcessFlag::CreateNewSession;

// upper bound for delivering standard input data before runProgramAsUser() returns
constexpr int StandardInputWriteTimeout = 5000;

// upper bound for /usr/bin/open handing an application over to LaunchServices
constexpr int OpenApplicationTimeout = 15000;

}



namespace Veyon::Platform {

// no state on macOS, so d stays null; defined only for the destructor of std::unique_ptr
class CoreFunctionsPrivate
{
};



CoreFunctions::CoreFunctions() = default;



CoreFunctions::~CoreFunctions() = default;



bool CoreFunctions::applyConfiguration()
{
	// N/A on macOS: nothing platform-specific is configurable. Autostart and firewall settings
	// (handled by Windows/Linux elsewhere) are managed by launchd and the Application Firewall
	// outside of Veyon's configuration, so there is nothing to apply and this always succeeds.
	return true;
}



bool CoreFunctions::prepareSessionBusAccess()
{
	// N/A on macOS: the only caller is the PipeWire VNC server (Linux) which needs the D-Bus
	// session bus of the logged-on user. macOS has no D-Bus session bus, so nothing to prepare.
	return true;
}



void CoreFunctions::initNativeLoggingSystem(const QString& appName)
{
	MacOSCoreNative::initLogging(appName);
}



void CoreFunctions::writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel)
{
	MacOSCoreNative::writeLog(message, loglevel);
}



void CoreFunctions::reboot()
{
	MacOSSessionControl::requestPowerAction(MacOSCoreNative::PowerAction::Restart);
}



void CoreFunctions::powerDown(bool installUpdates)
{
	// installUpdates is N/A: softwareupdate needs root and has its own restart flow
	if (installUpdates)
	{
		vInfo() << "installing updates while powering down is not supported on macOS - powering down only";
	}

	MacOSSessionControl::requestPowerAction(MacOSCoreNative::PowerAction::ShutDown);
}



void CoreFunctions::raiseWindow(QWidget* widget, bool stayOnTop)
{
	MacOSCoreNative::raiseWindow(widget, stayOnTop);
}



void CoreFunctions::disableScreenSaver()
{
	if (MacOSCoreNative::preventDisplaySleep() == false)
	{
		vWarning() << "could not create power assertion to disable screen saver";
	}
}



void CoreFunctions::restoreScreenSaverSettings()
{
	MacOSCoreNative::allowDisplaySleep();
}



void CoreFunctions::setSystemUiState(bool enabled)
{
	// effective only while the application is frontmost
	if (MacOSCoreNative::setSystemUiState(enabled) == false)
	{
		vDebug() << "no NSApplication - system UI state not changed";
	}
}



QString CoreFunctions::activeDesktopName()
{
	// N/A on macOS: the name is only passed through to runProgramAsUser() as "desktop" argument,
	// which is meaningful for Windows (window station/desktop) only. The user's GUI session is
	// addressed by user ID there, so like on Linux no name is returned.
	return {};
}



bool CoreFunctions::isRunningAsAdmin() const
{
	return getuid() == 0 || geteuid() == 0;
}



bool CoreFunctions::runProgramAsAdmin(const QString& program, const QStringList& parameters)
{
	// The elevated command must not be replaceable by the (unprivileged) caller or by any other process of an
	// administrator account between the administrator's consent and its execution. Members of group admin can
	// modify /Applications (root:admin 0775) without a password, so this requires the strict rule.
	//
	// Covered: the executable file, every directory up to "/" and every entry of the executable's own directory
	// (no sibling executable, library or plugin there can be added, replaced or renamed, symbolic links among
	// them are checked themselves but not their targets). The environment (DYLD_*, QT_PLUGIN_PATH, ...) and the
	// working directory of the caller are not passed on (see adminScriptArguments()).
	// The libraries dyld maps for the program and the plugins of its bundle are loaded before any code of the
	// elevated program could check them, so they have to pass the same rule (see below).
	QString reason;
	const auto trustedProgram = MacOSFileTrust::trustedCanonicalPath(program, &reason);
	if (trustedProgram.isEmpty())
	{
		vCritical() << "refusing to run" << program << "with administrator privileges:" << reason;
		return false;
	}

	if (trustedProgram.contains(QLatin1Char('=')))
	{
		// env(1) takes every leading argument with "=" as a variable and would run the first parameter instead
		vCritical() << "refusing to run" << program << "with administrator privileges: the path contains \"=\"";
		return false;
	}

	const auto programDirectory = QFileInfo(trustedProgram).path();
	const auto siblings = QDir(programDirectory).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
	for (const auto& sibling : siblings)
	{
		struct stat st{};
		const auto siblingPath = sibling.absoluteFilePath();
		reason = lstat(QFile::encodeName(siblingPath).constData(), &st) == 0 ?
			MacOSFileTrust::untrustedNodeReason(siblingPath, st) :
			QStringLiteral("cannot stat %1").arg(siblingPath);
		if (reason.isEmpty() == false)
		{
			vCritical() << "refusing to run" << program << "with administrator privileges:" << reason;
			return false;
		}
	}

	const auto untrustedImages = MacOSFileTrust::untrustedBundleImages(trustedProgram);
	if (untrustedImages.isEmpty() == false)
	{
		vCritical() << "refusing to run" << program << "with administrator privileges:"
					<< untrustedImages.first().path << untrustedImages.first().reason;
		return false;
	}

	QProcess osascript;
	osascript.setProcessChannelMode(QProcess::ForwardedChannels);
	osascript.setStandardInputFile(QProcess::nullDevice());
	// osascript runs the command through a shell as root, so nothing of the caller's environment which a shell
	// interprets (exported functions, ENV, IFS, ...) may reach it
	QProcessEnvironment environment;
	environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin:/usr/sbin:/sbin"));
	for (const auto& name : {QStringLiteral("HOME"), QStringLiteral("USER"), QStringLiteral("LOGNAME"),
							 QStringLiteral("LANG"), QStringLiteral("__CF_USER_TEXT_ENCODING")})
	{
		if (qEnvironmentVariableIsSet(qPrintable(name)))
		{
			environment.insert(name, qEnvironmentVariable(qPrintable(name)));
		}
	}
	osascript.setProcessEnvironment(environment);
	osascript.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors | QProcess::UnixProcessFlag::ResetSignalHandlers);
	osascript.start(QStringLiteral("/usr/bin/osascript"), MacOSProcesses::adminScriptArguments(trustedProgram, parameters));

	// blocks while the authorization dialog is shown, like pkexec on Linux
	if (osascript.waitForStarted() == false || osascript.waitForFinished(-1) == false)
	{
		vCritical() << "failed to run osascript:" << osascript.errorString();
		return false;
	}

	// exit code 1 if the user cancelled the dialog or the program failed
	if (osascript.exitStatus() != QProcess::NormalExit || osascript.exitCode() != 0)
	{
		vWarning() << "running" << trustedProgram << parameters << "with administrator privileges failed or was cancelled";
		return false;
	}

	return true;
}



bool CoreFunctions::runProgramAsUser(const QString& program,
									 const QStringList& parameters,
									 const QString& username,
									 const QString& desktop,
									 const QByteArray& stdInData)
{
	// N/A on macOS: GUI sessions are identified by the user, not by a desktop name
	Q_UNUSED(desktop)

	const auto userName = VeyonCore::stripDomain(username);
	const auto userNameUtf8 = userName.toUtf8();

	// getpwnam() returns a pointer to static storage which lookups in other threads overwrite
	static constexpr size_t DefaultPasswdBufferSize = 4096;
	static constexpr size_t MaxPasswdBufferSize = 1024 * 1024;
	const auto suggestedBufferSize = sysconf(_SC_GETPW_R_SIZE_MAX);
	std::vector<char> pwBuffer(suggestedBufferSize > 0 ? size_t(suggestedBufferSize) : DefaultPasswdBufferSize);
	struct passwd pwStorage{};
	struct passwd* pwEntry = nullptr;
	if (userName.isEmpty() == false)
	{
		int result = 0;
		while ((result = getpwnam_r(userNameUtf8.constData(), &pwStorage, pwBuffer.data(), pwBuffer.size(), &pwEntry)) == ERANGE &&
			   pwBuffer.size() < MaxPasswdBufferSize)
		{
			pwBuffer.resize(pwBuffer.size() * 2);
		}
		if (result != 0)
		{
			pwEntry = nullptr;
		}
	}
	if (pwEntry == nullptr)
	{
		vCritical() << "failed to resolve user" << username;
		return false;
	}

	// Veyon Server runs as the user of the session (launchd agent), so the program is always started by
	// that user. Switching to another user would require root, and `launchctl asuser` does not change
	// the credentials of the started process anyway.
	if (pwEntry->pw_uid != geteuid())
	{
		vCritical() << "running a program in another user's session is not supported on macOS"
					<< "( target user" << userName << "uid" << pwEntry->pw_uid << ", running as uid" << geteuid() << ")";
		return false;
	}

	const auto command = MacOSProcesses::userProgramCommand(program, parameters);
	if (command.isEmpty())
	{
		vCritical() << "failed to start" << program << ": neither an executable in" << MacOSProcesses::UserProgramSearchPath
					<< "nor an installed application";
		return false;
	}

	// no shell, no launchctl: arguments are passed as they are; the process inherits environment and working
	// directory but no file descriptors, runs in a session of its own and keeps running independently of the
	// caller, the QProcess object is deleted once the program has finished
	auto process = new QProcess;
	process->setProcessChannelMode(QProcess::ForwardedChannels);
	process->setUnixProcessParameters(ChildProcessFlags);
	if (stdInData.isEmpty())
	{
		process->setStandardInputFile(QProcess::nullDevice());
	}
	QObject::connect(process, &QProcess::finished, process, &QObject::deleteLater);

	process->start(command.first(), command.mid(1));
	if (process->waitForStarted() == false)
	{
		vCritical() << "failed to start" << program << ":" << process->errorString();
		delete process;
		return false;
	}

	const auto viaLaunchServices = command.first() == QLatin1String("/usr/bin/open") &&
		QFileInfo(program).fileName() != QLatin1String("open");
	if (viaLaunchServices)
	{
		// application bundle: LaunchServices starts the application (outside of this process tree) or activates
		// an already running instance, open(1) only reports whether that worked
		if (stdInData.isEmpty() == false)
		{
			vWarning() << "standard input data is not passed to applications started through LaunchServices";
		}
		process->closeWriteChannel();
		if (process->waitForFinished(OpenApplicationTimeout) == false)
		{
			vWarning() << "opening" << command.value(2) << "did not finish in time";
			return true;
		}
		if (process->exitStatus() != QProcess::NormalExit || process->exitCode() != 0)
		{
			vCritical() << "failed to open application" << command.value(2);
			return false;
		}
		return true;
	}

	if (stdInData.isEmpty() == false)
	{
		// written here instead of by the caller's event loop (which may never run again), EOF follows once
		// everything has been written; bounded so that a program which never reads cannot block the caller.
		// The data (e.g. a worker authentication token) is never logged.
		process->write(stdInData);
		process->closeWriteChannel();

		const QDeadlineTimer deadline(StandardInputWriteTimeout);
		while (process->bytesToWrite() > 0 &&
			   process->waitForBytesWritten(int(qMax<qint64>(1, deadline.remainingTime()))) &&
			   deadline.hasExpired() == false)
		{
		}

		if (process->bytesToWrite() > 0)
		{
			vWarning() << program << "did not read its standard input within" << StandardInputWriteTimeout
					   << "ms -" << process->bytesToWrite() << "bytes left to the event loop";
		}
	}

	return true;
}



QString CoreFunctions::genericUrlHandler() const
{
	// absolute path since the result is executed from services with a minimal PATH
	return QStringLiteral("/usr/bin/open");
}



QString CoreFunctions::queryDisplayDeviceName(const QScreen& screen) const
{
	// Qt takes the name from NSScreen.localizedName, e.g. "Built-in Retina Display" or the
	// monitor model name
	return screen.name();
}



QString CoreFunctions::getApplicationName(ProcessId processId) const
{
	return MacOSCoreNative::applicationName(processId);
}

} // namespace Veyon::Platform
