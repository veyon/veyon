/*
 * OsXCoreFunctions.cpp - implementation of OsXCoreFunctions class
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

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScreen>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QWidget>

#include "Logger.h"
#include "OsXCoreFunctions.h"
#include "OsXCoreNative.h"
#include "OsXServiceFunctions.h"
#include "StandardInputReader.h"
#include "VeyonCore.h"

#include <cerrno>
#include <memory>
#include <pwd.h>
#include <sys/acl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

OsXCoreFunctions::PowerRequestHandler& powerRequestHandler()
{
	static OsXCoreFunctions::PowerRequestHandler handler;
	return handler;
}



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



// "/dev/disk3s" for a boot volume "/dev/disk3s1s1": every volume of the APFS container of the boot disk
// (system, data, preboot with the cryptexes) is mounted from a slice with this prefix
QString bootContainerDevicePrefix()
{
	struct statfs fs{};
	if (statfs("/", &fs) != 0)
	{
		return {};
	}

	static const QRegularExpression devicePattern(QStringLiteral("^(/dev/disk[0-9]+s)"));
	return devicePattern.match(QString::fromUtf8(fs.f_mntfromname)).captured(1);
}



}



bool OsXCoreFunctions::applyConfiguration()
{
	// N/A on macOS: nothing platform-specific is configurable. Autostart and firewall settings
	// (handled by Windows/Linux elsewhere) are managed by launchd and the Application Firewall
	// outside of Veyon's configuration, so there is nothing to apply and this always succeeds.
	return true;
}



bool OsXCoreFunctions::prepareSessionBusAccess()
{
	// N/A on macOS: the only caller is the PipeWire VNC server (Linux) which needs the D-Bus
	// session bus of the logged-on user. macOS has no D-Bus session bus, so nothing to prepare.
	return true;
}



void OsXCoreFunctions::initNativeLoggingSystem(const QString& appName)
{
	OsXCoreNative::initLogging(appName);
}



void OsXCoreFunctions::writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel)
{
	OsXCoreNative::writeLog(message, loglevel);
}



StandardInputReader* OsXCoreFunctions::createStandardInputReader(QObject* parent)
{
	auto reader = new StandardInputReader(parent);

	// Read the file descriptor directly instead of using QTextStream(stdin), which buffers
	// and can swallow more than one line, and report EOF instead of spinning on it.
	auto notifier = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, reader);
	auto buffer = std::make_shared<QByteArray>();
	auto receivedAnything = std::make_shared<bool>(false);

	QObject::connect(notifier, &QSocketNotifier::activated,
					 reader, [reader, notifier, buffer, receivedAnything]() {
		char data[4096];
		const auto size = ::read(STDIN_FILENO, data, sizeof(data));
		if (size < 0 && (errno == EAGAIN || errno == EINTR))
		{
			return;
		}

		if (size > 0)
		{
			*receivedAnything = true;
			buffer->append(data, int(size));

			qsizetype newline;
			while ((newline = buffer->indexOf('\n')) >= 0)
			{
				auto line = buffer->left(newline);
				buffer->remove(0, newline + 1);
				if (line.endsWith('\r'))
				{
					line.chop(1);
				}
				Q_EMIT reader->lineRead(QString::fromUtf8(line));
			}
			return;
		}

		// EOF or read error: stop watching, deliver an unterminated last line and, like the Linux
		// implementation (null line from QTextStream), an empty line if nothing was ever received
		notifier->setEnabled(false);
		if (buffer->isEmpty() == false || *receivedAnything == false)
		{
			const auto rest = QString::fromUtf8(*buffer);
			buffer->clear();
			Q_EMIT reader->lineRead(rest);
		}
	});

	return reader;
}



void OsXCoreFunctions::reboot()
{
	requestPowerAction(OsXCoreNative::PowerAction::Restart);
}



void OsXCoreFunctions::powerDown(bool installUpdates)
{
	// installUpdates is N/A: softwareupdate needs root and has its own restart flow
	if (installUpdates)
	{
		vInfo() << "installing updates while powering down is not supported on macOS - powering down only";
	}

	requestPowerAction(OsXCoreNative::PowerAction::ShutDown);
}



void OsXCoreFunctions::raiseWindow(QWidget* widget, bool stayOnTop)
{
	OsXCoreNative::raiseWindow(widget, stayOnTop);
}



void OsXCoreFunctions::disableScreenSaver()
{
	if (OsXCoreNative::preventDisplaySleep() == false)
	{
		vWarning() << "could not create power assertion to disable screen saver";
	}
}



void OsXCoreFunctions::restoreScreenSaverSettings()
{
	OsXCoreNative::allowDisplaySleep();
}



void OsXCoreFunctions::setSystemUiState(bool enabled)
{
	// effective only while the application is frontmost
	if (OsXCoreNative::setSystemUiState(enabled) == false)
	{
		vDebug() << "no NSApplication - system UI state not changed";
	}
}



QString OsXCoreFunctions::activeDesktopName()
{
	// N/A on macOS: the name is only passed through to runProgramAsUser() as "desktop" argument,
	// which is meaningful for Windows (window station/desktop) only. The user's GUI session is
	// addressed by user ID there, so like on Linux no name is returned.
	return {};
}



bool OsXCoreFunctions::isRunningAsAdmin() const
{
	return getuid() == 0 || geteuid() == 0;
}



bool OsXCoreFunctions::runProgramAsAdmin(const QString& program, const QStringList& parameters)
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
	const auto trustedProgram = trustedCanonicalPath(program, &reason);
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
			untrustedNodeReason(siblingPath, st) :
			QStringLiteral("cannot stat %1").arg(siblingPath);
		if (reason.isEmpty() == false)
		{
			vCritical() << "refusing to run" << program << "with administrator privileges:" << reason;
			return false;
		}
	}

	const auto untrustedImages = OsXServiceFunctions::untrustedBundleImages(trustedProgram);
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
	osascript.start(QStringLiteral("/usr/bin/osascript"), adminScriptArguments(trustedProgram, parameters));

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



bool OsXCoreFunctions::runProgramAsUser(const QString& program,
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

	const auto command = userProgramCommand(program, parameters);
	if (command.isEmpty())
	{
		vCritical() << "failed to start" << program << ": neither an executable in" << UserProgramSearchPath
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



QString OsXCoreFunctions::genericUrlHandler() const
{
	// absolute path since the result is executed from services with a minimal PATH
	return QStringLiteral("/usr/bin/open");
}



QString OsXCoreFunctions::queryDisplayDeviceName(const QScreen& screen) const
{
	// Qt takes the name from NSScreen.localizedName, e.g. "Built-in Retina Display" or the
	// monitor model name
	return screen.name();
}



QString OsXCoreFunctions::getApplicationName(ProcessId processId) const
{
	return OsXCoreNative::applicationName(processId);
}



QString OsXCoreFunctions::untrustedNodeReason(const QString& path, const struct stat& st)
{
	static constexpr gid_t WheelGroupId = 0;

	if (st.st_uid != 0)
	{
		return QStringLiteral("%1 is not owned by root").arg(path);
	}
	if (st.st_mode & S_IWOTH)
	{
		return QStringLiteral("%1 is writable by others").arg(path);
	}

	if ((st.st_mode & S_IWGRP) && st.st_gid != WheelGroupId)
	{
		return QStringLiteral("%1 is writable by group %2").arg(path).arg(st.st_gid);
	}

	const auto aclEntry = writableAclEntry(path);
	if (aclEntry.isEmpty() == false)
	{
		return QStringLiteral("%1 has an ACL entry granting write access (%2)").arg(path, aclEntry);
	}

	struct statfs fs{};
	if (statfs(QFile::encodeName(path).constData(), &fs) != 0)
	{
		return QStringLiteral("cannot determine the volume of %1").arg(path);
	}
	if ((fs.f_flags & MNT_LOCAL) == 0 || (fs.f_flags & MNT_IGNORE_OWNERSHIP))
	{
		return QStringLiteral("%1 is on a non-local volume or one which ignores ownership (%2)")
			.arg(path, QString::fromUtf8(fs.f_mntonname));
	}
	static const auto bootPrefix = bootContainerDevicePrefix();
	if (bootPrefix.isEmpty())
	{
		// fail closed: without the boot disk nothing can be attributed to it
		return QStringLiteral("cannot determine the boot disk to check the volume of %1").arg(path);
	}
	if (QString::fromUtf8(fs.f_mntfromname).startsWith(bootPrefix) == false)
	{
		return QStringLiteral("%1 is not on a volume of the boot disk (%2)").arg(path, QString::fromUtf8(fs.f_mntfromname));
	}

	return {};
}



QString OsXCoreFunctions::trustedCanonicalPath(const QString& path, QString* reason)
{
	const auto fail = [reason](const QString& message) {
		if (reason)
		{
			*reason = message;
		}
		return QString();
	};

	if (QFileInfo(path).isAbsolute() == false)
	{
		return fail(QStringLiteral("path is not absolute"));
	}

	// resolves symbolic links and ".." so that exactly the checked file is executed
	const auto canonicalPath = QFileInfo(path).canonicalFilePath();
	if (canonicalPath.isEmpty())
	{
		return fail(QStringLiteral("path does not exist"));
	}

	auto current = canonicalPath;
	while (true)
	{
		struct stat st{};
		if (lstat(QFile::encodeName(current).constData(), &st) != 0)
		{
			return fail(QStringLiteral("cannot stat %1").arg(current));
		}
		const auto nodeReason = untrustedNodeReason(current, st);
		if (nodeReason.isEmpty() == false)
		{
			return fail(nodeReason);
		}
		if (current == canonicalPath && S_ISREG(st.st_mode) == false)
		{
			return fail(QStringLiteral("%1 is not a regular file").arg(current));
		}

		if (current == QDir::rootPath())
		{
			break;
		}
		current = QFileInfo(current).path();
	}

	return canonicalPath;
}



QString OsXCoreFunctions::writableAclEntry(const QString& path)
{
	errno = 0;
	const auto acl = acl_get_link_np(QFile::encodeName(path).constData(), ACL_TYPE_EXTENDED);
	if (acl == nullptr)
	{
		const auto error = errno;
		if (error == ENOENT)
		{
			// no extended ACL
			return {};
		}
		// fail closed: an ACL which cannot be read may grant anything
		return QStringLiteral("unreadable ACL, error %1").arg(error);
	}

	static constexpr std::pair<acl_perm_t, const char*> WritePermissions[] = {
		{ACL_WRITE_DATA, "write/add_file"},
		{ACL_APPEND_DATA, "append/add_subdirectory"},
		{ACL_DELETE, "delete"},
		{ACL_DELETE_CHILD, "delete_child"},
		{ACL_WRITE_SECURITY, "writesecurity"},
		{ACL_CHANGE_OWNER, "chown"},
	};

	QString result;
	acl_entry_t entry = nullptr;
	for (int entryId = ACL_FIRST_ENTRY; result.isEmpty() && acl_get_entry(acl, entryId, &entry) == 0; entryId = ACL_NEXT_ENTRY)
	{
		acl_tag_t tag{};
		acl_permset_t permissions = nullptr;
		if (acl_get_tag_type(entry, &tag) != 0 || acl_get_permset(entry, &permissions) != 0)
		{
			result = QStringLiteral("unreadable entry");
			break;
		}
		if (tag != ACL_EXTENDED_ALLOW)
		{
			continue;
		}
		for (const auto& permission : WritePermissions)
		{
			if (acl_get_perm_np(permissions, permission.first) == 1)
			{
				result = QStringLiteral("allow %1").arg(QLatin1String(permission.second));
				break;
			}
		}
	}

	acl_free(acl);

	return result;
}



QStringList OsXCoreFunctions::adminScriptArguments(const QString& program, const QStringList& parameters,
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



QStringList OsXCoreFunctions::userProgramCommand(const QString& program, const QStringList& parameters)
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

	const auto bundlePath = OsXCoreNative::applicationBundlePath(program);
	if (bundlePath.isEmpty() == false)
	{
		return openApplication(bundlePath);
	}

	return {};
}



void OsXCoreFunctions::setPowerRequestHandler(const PowerRequestHandler& handler)
{
	powerRequestHandler() = handler;
}



bool OsXCoreFunctions::hasPowerRequestHandler()
{
	return bool(powerRequestHandler());
}



void OsXCoreFunctions::requestPowerAction(OsXCoreNative::PowerAction action)
{
	const auto mechanism = OsXCoreNative::powerMechanism(isRunningAsAdmin());

	if (mechanism == OsXCoreNative::PowerMechanism::ShutdownTool)
	{
		// root: shutdown(8) signals all processes and restarts/halts without asking anybody (like a forced
		// shutdown on Windows); absolute path and argument list, no shell
		const auto program = QStringLiteral("/sbin/shutdown");
		const auto arguments = OsXCoreNative::shutdownToolArguments(action);
		if (powerRequestHandler())
		{
			powerRequestHandler()(mechanism, QStringList{program} + arguments);
		}
		else if (QProcess::startDetached(program, arguments, QDir::rootPath()) == false)
		{
			vCritical() << "failed to run /sbin/shutdown";
		}
		return;
	}

	// Session user: loginwindow performs the restart/shutdown like the Apple menu item without its
	// confirmation dialog. Unlike a forced shutdown on Windows, applications with unsaved documents can still
	// veto it (they ask the user and the request is cancelled if nobody answers). Checks the Automation
	// permission for loginwindow first and logs a missing grant.
	if (powerRequestHandler())
	{
		powerRequestHandler()(mechanism, {QStringLiteral("loginwindow"), action == OsXCoreNative::PowerAction::Restart ? QStringLiteral("restart") : QStringLiteral("shutdown")});
	}
	else if (OsXCoreNative::sendLoginWindowEvent(action) == false)
	{
		vWarning() << "failed to send power event to loginwindow";
	}
}
