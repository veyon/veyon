// SPDX-FileCopyrightText: 2021-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDir>
#include <QFileInfo>

#include <csignal>
#include <grp.h>
#include <pwd.h>
#ifdef HAVE_LIBPROCPS
#include <proc/readproc.h>
#endif
#include "Filesystem.h"
#include "LinuxCoreFunctions.h"
#include "LinuxServerProcess.h"
#include "LinuxSessionEnvironment.h"
#include "LinuxUserFunctions.h"
#include "VeyonConfiguration.h"

#include <sys/errno.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>


LinuxServerProcess::LinuxServerProcess(const QProcessEnvironment& processEnvironment,
									   const QString& sessionPath, int sessionId,
									   LinuxUserFunctions::UserId sessionUserId,
									   LinuxSessionFunctions::Type sessionType,
									   QObject* parent) :
	QProcess(parent),
	m_sessionPath(sessionPath),
	m_sessionId(sessionId),
	m_sessionType(sessionType),
	m_sessionUserId(sessionUserId),
	m_sessionEnvironment(processEnvironment)
{
	setProcessEnvironment(processEnvironment);
}



LinuxServerProcess::~LinuxServerProcess()
{
	stop();
}



void LinuxServerProcess::start()
{
	if (VeyonCore::config().logToSystem())
	{
		setProcessChannelMode(QProcess::ForwardedChannels);
	}

	const auto catchsegv{QStringLiteral("/usr/bin/catchsegv")};

	// a root server never runs with the toolkit, desktop or XDG configuration of the session user,
	// which would let the user load code into it (e.g. GTK modules via Qt's gtk3 platform theme);
	// a server running as the session user (Wayland) gets no toolkit plugin chosen by the user
	const auto runAsSessionUser = qEnvironmentVariableIsSet("VEYON_VALGRIND_SERVERS") == false &&
		(VeyonCore::isDebugging() && QFileInfo::exists(catchsegv)) == false &&
		m_sessionType == LinuxSessionFunctions::Type::Wayland && m_sessionUserId != LinuxUserFunctions::InvalidUserId;
	const auto* serviceAccount = getpwuid(geteuid());
	setProcessEnvironment(LinuxSessionEnvironment::forServer(
		m_sessionEnvironment,
		runAsSessionUser ? LinuxSessionEnvironment::ServerUser::SessionUser : LinuxSessionEnvironment::ServerUser::Root,
		m_sessionUserId,
		serviceAccount && serviceAccount->pw_dir ? QString::fromLocal8Bit(serviceAccount->pw_dir) : QStringLiteral("/root"),
		m_sessionType == LinuxSessionFunctions::Type::Wayland));
	if (qEnvironmentVariableIsSet("VEYON_VALGRIND_SERVERS"))
	{
		QProcess::start(QStringLiteral("/usr/bin/valgrind"),
						{QStringLiteral("--error-limit=no"),
						 QStringLiteral("--log-file=valgrind-veyon-server-%1.log").arg(m_sessionId),
						 VeyonCore::filesystem().serverFilePath()});
	}
	else if (VeyonCore::isDebugging() && QFileInfo::exists(catchsegv))
	{
		QProcess::start(catchsegv, {VeyonCore::filesystem().serverFilePath()});
	}
	else if (m_sessionType == LinuxSessionFunctions::Type::Wayland)
	{
		if (m_sessionUserId == LinuxUserFunctions::InvalidUserId)
		{
			vCritical() << "failed to determine user ID of session user for" << m_sessionPath;
		}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		setChildProcessModifier([this] { setProcessUserId(); });
#endif

		const auto desktopPortalHasRegistry = [this]() {
			const auto originalUserId = getuid();
			if (seteuid(m_sessionUserId) != 0)
			{
				vWarning() << "failed to impersonate session user - xdg-desktop-portal version detection likely will fail";
			}
			const auto revertUserIdGuard = qScopeGuard([=]() {
				if (seteuid(originalUserId) != 0)
				{
					vWarning() << "failed to revert session user impersonation";
				}
			});

			// Connect to the user's session D-Bus via the known socket path to
			// check for xdg-desktop-portal >= 1.20 (presence of the
			// org.freedesktop.host.portal.Registry service). The system service
			// runs as root and cannot rely on DBUS_SESSION_BUS_ADDRESS in its
			// own environment, so we connect directly.
			const auto busAddress = QStringLiteral("unix:path=/run/user/%1/bus").arg(m_sessionUserId);
			const auto portalBusName = QStringLiteral("portal-check");

			auto portalBus = QDBusConnection::connectToBus(busAddress, portalBusName);
			if (portalBus.isConnected() == false)
			{
				vCritical() << "could not connect to session bus";
				return false;
			}

			auto portalConnectionGuard = qScopeGuard([=]() { QDBusConnection::disconnectFromBus(portalBusName); });

			QDBusInterface introspectIface(
				QStringLiteral("org.freedesktop.portal.Desktop"),
				QStringLiteral("/org/freedesktop/portal/desktop"),
				QStringLiteral("org.freedesktop.DBus.Introspectable"),
				portalBus);


			if (!introspectIface.isValid())
			{
				return false;
			}

			QDBusReply<QString> reply = introspectIface.call(QStringLiteral("Introspect"));
			if (!reply.isValid())
			{
				return false;
			}

			return reply.value().contains(QStringLiteral("org.freedesktop.host.portal.Registry"));
		};

		// with D-Bus activation the server is started by the session's activation environment, not as
		// our child, so a launcher running as the session user gets the unchanged session environment
		// it needs for finding the desktop (never a launcher that stays root)
		const auto setLauncherEnvironment = [this]() {
			if (m_sessionUserId != LinuxUserFunctions::InvalidUserId)
			{
				setProcessEnvironment(m_sessionEnvironment);
			}
		};

		if (desktopPortalHasRegistry())
		{
			vDebug() << "xdg-desktop-portal >= 1.20 detected, launching server directly";
			QProcess::start(VeyonCore::filesystem().serverFilePath(), QStringList{});
		}
		else
		{
			vDebug() << "xdg-desktop-portal < 1.20, falling back to D-Bus activation";

			const auto desktopEnvironment = LinuxSessionFunctions::getSessionDesktopEnvironment(m_sessionPath);
			const auto desktopFile = VeyonCore::applicationsDirectory() + QDir::separator() + QStringLiteral("io.veyon.veyon-server.desktop");
			switch (desktopEnvironment)
			{
			case LinuxSessionFunctions::DesktopEnvironment::KDE:
				setLauncherEnvironment();
				QProcess::start(QStringLiteral("kioclient"), {QStringLiteral("exec"), desktopFile});
				break;
			case LinuxSessionFunctions::DesktopEnvironment::GNOME:
				setLauncherEnvironment();
				QProcess::start(QStringLiteral("gio"), {QStringLiteral("launch"), desktopFile});
				break;
			default:
				vWarning() << "Unsupported desktop environment with Wayland session, launching server directly";
				QProcess::start(VeyonCore::filesystem().serverFilePath(), QStringList{});
				break;
			}
		}
	}
	else
	{
		QProcess::start(VeyonCore::filesystem().serverFilePath(), QStringList{});
	}
}



void LinuxServerProcess::stop()
{
	const auto sendSignalRecursively = [](pid_t pid, int sig) {
		if (pid > 0)
		{
#ifdef HAVE_LIBPROCPS
			LinuxCoreFunctions::forEachChildProcess(
				[=](proc_t* procInfo) {
				if (procInfo->tid > 0 && ::kill(procInfo->tid, sig) < 0 && errno != ESRCH)
				{
					vCritical() << "kill() failed with" << errno;
				}
				return true;
			},
				pid, 0, true);
#elif defined(HAVE_LIBPROC2)
			LinuxCoreFunctions::forEachChildProcess([=](const pids_stack* stack) {
				const pid_t tid = PIDS_VAL(0, s_int, stack);
				if (tid > 0 && ::kill(tid, sig) < 0 && errno != ESRCH)
				{
					vCritical() << "kill() failed with" << errno;
				}
				return true;
			}, pid, {}, true);
#endif

			if (::kill(pid, sig) < 0 && errno != ESRCH)
			{
				vCritical() << "kill() failed with" << errno;
			}

			// clean up process
			waitpid(pid, nullptr, WNOHANG);
		}
	};

	const auto pid = pid_t(processId());

	// manually set process state since we're managing the process termination on our own
	setProcessState(QProcess::NotRunning);

	// tell x11vnc and child processes (in case spawned via catchsegv) to shutdown
	sendSignalRecursively(pid, SIGINT);

	if (LinuxCoreFunctions::waitForProcess(pid, ServerShutdownTimeout, ServerWaitSleepInterval) == false)
	{
		sendSignalRecursively(pid, SIGTERM);

		if (LinuxCoreFunctions::waitForProcess(pid, ServerTerminateTimeout, ServerWaitSleepInterval) == false)
		{
			vWarning() << "server for session" << m_sessionPath << "still running - killing now";
			sendSignalRecursively(pid, SIGKILL);
			LinuxCoreFunctions::waitForProcess(pid, ServerKillTimeout, ServerWaitSleepInterval);
		}
	}
}



void LinuxServerProcess::setProcessUserId()
{
	if (m_sessionUserId != LinuxUserFunctions::InvalidUserId)
	{
		// Look up the user's full credential data before dropping privileges
		const auto pw_entry = getpwuid(m_sessionUserId);
		if (pw_entry != nullptr)
		{
			// Set supplementary groups first (needs EUID=root)
			initgroups(pw_entry->pw_name, pw_entry->pw_gid);
			// Set primary group GID
			if (setgid(pw_entry->pw_gid) != 0)
			{
				vCritical() << "failed to set GID";
			}
		}
		// Set UID last — after this the process has no more root privileges
		if (setuid(m_sessionUserId) != 0)
		{
			vCritical() << "failed to set UID";
		}
	}
}
