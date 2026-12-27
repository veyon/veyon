// SPDX-FileCopyrightText: 2021-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include "LinuxLogind.h"
#include "LinuxProcesses.h"
#include "LinuxServerHostKeyPolicy.h"
#include "LinuxServerProcess.h"
#include "LinuxSessionEnvironment.h"
#include "LinuxUserAccounts.h"
#include "Paths.h"
#include "Random.h"
#include "ServiceDataManager.h"
#include "VeyonConfiguration.h"

#include <csignal>
#include <grp.h>
#include <pwd.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>


LinuxServerProcess::LinuxServerProcess(const QProcessEnvironment& processEnvironment,
									   const QString& sessionPath, int sessionId,
									   LinuxUserAccounts::UserId sessionUserId,
									   LinuxLogind::Type sessionType,
									   ServiceDataManager& dataManager,
									   QObject* parent) :
	QProcess(parent),
	m_sessionPath(sessionPath),
	m_sessionId(sessionId),
	m_sessionType(sessionType),
	m_sessionUserId(sessionUserId),
	m_dataManager(dataManager)
{
	setProcessEnvironment(processEnvironment);
	m_sessionEnvironment = processEnvironment;

	connect(this, &QProcess::started, this, &LinuxServerProcess::sendIpcCredentials);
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

	// Debug wrappers (VEYON_VALGRIND_SERVERS, catchsegv) run the server as root. catchsegv starts it
	// as its own child, so the server's PID differs from processId() and the endpoint's PID check
	// rejects it (fail closed, the server then exits) - there is deliberately no bypass.
	const auto catchsegv{QStringLiteral("/usr/bin/catchsegv")};
	const auto runAsSessionUser = qEnvironmentVariableIsSet("VEYON_VALGRIND_SERVERS") == false &&
		(VeyonCore::isDebugging() && QFileInfo::exists(catchsegv)) == false &&
		m_sessionType == LinuxLogind::Type::Wayland &&
		m_sessionUserId != LinuxUserAccounts::InvalidUserId;

	// the launch path is decided before the endpoint since it matters for the TLS host key
	const auto debugWrapper = qEnvironmentVariableIsSet("VEYON_VALGRIND_SERVERS") ||
		(VeyonCore::isDebugging() && QFileInfo::exists(catchsegv));
	// xdg-desktop-portal < 1.20 needs the server in a systemd scope (02 §2a.1)
	const auto useSystemdScope = debugWrapper == false && m_sessionType == LinuxLogind::Type::Wayland &&
		hasDesktopPortalRegistry() == false;
	const auto systemdRun = useSystemdScope ? QStandardPaths::findExecutable(QStringLiteral("systemd-run"),
																			 {QStringLiteral("/usr/bin"), QStringLiteral("/bin")}) :
											  QString{};
	if (useSystemdScope && systemdRun.isEmpty())
	{
		vWarning() << "xdg-desktop-portal < 1.20 and systemd-run not available - launching server directly;"
				   << "the portal may not detect the app ID io.veyon.veyon-server and portal permissions may not work";
	}

	// a root server never runs with the toolkit, desktop or XDG configuration of the session user
	// (02-ipc.md §1a.8, security review S1); a server running as that user gets no toolkit plugin
	// chosen by the user
	const auto serviceAccount = LinuxUserAccounts::userEntry(geteuid());
	setProcessEnvironment(LinuxSessionEnvironment::forServer(
		m_sessionEnvironment,
		runAsSessionUser ? LinuxSessionEnvironment::ServerUser::SessionUser : LinuxSessionEnvironment::ServerUser::Root,
		m_sessionUserId,
		serviceAccount && serviceAccount->homeDirectory.isEmpty() == false ? QString::fromLocal8Bit(serviceAccount->homeDirectory) : QStringLiteral("/root"),
		m_sessionType == LinuxLogind::Type::Wayland));

	if (runAsSessionUser == false && m_sessionType != LinuxLogind::Type::Wayland &&
		processEnvironment().contains(QStringLiteral("DISPLAY")) == false)
	{
		// only local X displays (":n[.m]") are passed to a root server
		vWarning() << "no valid local X display for session" << m_sessionPath << "- the server will fail to start";
	}

	LinuxServerHostKeyPolicy::Conditions hostKeyConditions;
	hostKeyConditions.runAsSessionUser = runAsSessionUser;
	hostKeyConditions.ptraceRestricted = LinuxServerHostKeyPolicy::isPtraceRestricted();
	hostKeyConditions.launchedThroughSystemdRun = systemdRun.isEmpty() == false;
	hostKeyConditions.nonDumpableFromExecFailure = nonDumpableFromExecFailure();

	// a new endpoint and token for every start, created before the server starts (02 §1); a
	// server running as the session user (Wayland) connects to a socket owned by that user
	if (createIpcEndpoint(runAsSessionUser ? m_sessionUserId : 0, LinuxServerHostKeyPolicy::refusal(hostKeyConditions)) == false)
	{
		vCritical() << "not starting server for session" << m_sessionPath << "without IPC endpoint";
		return;
	}

	if (qEnvironmentVariableIsSet("VEYON_VALGRIND_SERVERS"))
	{
		QProcess::start(QStringLiteral("/usr/bin/valgrind"),
						{QStringLiteral("--error-limit=no"),
						 QStringLiteral("--log-file=valgrind-veyon-server-%1.log").arg(m_sessionId),
						 VeyonCore::paths().serverFilePath()});
	}
	else if (VeyonCore::isDebugging() && QFileInfo::exists(catchsegv))
	{
		QProcess::start(catchsegv, {VeyonCore::paths().serverFilePath()});
	}
	else if (m_sessionType == LinuxLogind::Type::Wayland)
	{
		if (m_sessionUserId == LinuxUserAccounts::InvalidUserId)
		{
			vCritical() << "failed to determine user ID of session user for" << m_sessionPath;
		}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		setChildProcessModifier([this] { setProcessUserId(); });
#endif

		if (systemdRun.isEmpty())
		{
			vDebug() << "launching server directly";
			QProcess::start(VeyonCore::paths().serverFilePath(), QStringList{});
		}
		else
		{
			startInSystemdScope(systemdRun);
		}
	}
	else
	{
		QProcess::start(VeyonCore::paths().serverFilePath(), QStringList{});
	}
}



void LinuxServerProcess::stop()
{
	const auto sendSignalRecursively = [](pid_t pid, int sig) {
		if (pid > 0)
		{
			LinuxProcesses::forEachChildProcess(pid, true, false, [=](const LinuxProcesses::ProcessInfo& process) {
				if (process.pid > 0 && ::kill(process.pid, sig) < 0 && errno != ESRCH)
				{
					vCritical() << "kill() failed with" << errno;
				}
				return true;
			});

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

	if (LinuxProcesses::waitForProcess(pid, ServerShutdownTimeout, ServerWaitSleepInterval) == false)
	{
		sendSignalRecursively(pid, SIGTERM);

		if (LinuxProcesses::waitForProcess(pid, ServerTerminateTimeout, ServerWaitSleepInterval) == false)
		{
			vWarning() << "server for session" << m_sessionPath << "still running - killing now";
			sendSignalRecursively(pid, SIGKILL);
			LinuxProcesses::waitForProcess(pid, ServerKillTimeout, ServerWaitSleepInterval);
		}
	}

	removeIpcEndpoint();
}



void LinuxServerProcess::setProcessUserId()
{
	if (m_sessionUserId != LinuxUserAccounts::InvalidUserId)
	{
		// Look up the user's full credential data before dropping privileges (in the child process,
		// which has this thread only)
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



bool LinuxServerProcess::createIpcEndpoint(LinuxUserAccounts::UserId serverUserId, const QString& tlsHostKeyRefusal)
{
	removeIpcEndpoint();

	IpcServer::PeerPolicy peerPolicy;
	peerPolicy.userId = qint64(serverUserId);
	peerPolicy.socketOwnerUserId = qint64(serverUserId);
	peerPolicy.checkProcessId = true;

	// the server's VeyonCore uses the default session ID unless in multi session mode
	const auto ipcSessionId = VeyonCore::config().multiSessionModeEnabled() ? m_sessionId :
																			  Veyon::Platform::SessionFunctions::DefaultSessionId;

	// session data (logon credentials) is handed over from the login screen server to the one of
	// the new login screen after the display manager restart, which runs in a new logind session
	// on the same seat - bind it to the seat (or the session if it has none, e.g. remote sessions)
	const auto sessionPath = m_sessionPath;
	auto platformSessionId = LinuxLogind::getSessionSeat(sessionPath).id;
	if (platformSessionId.isEmpty())
	{
		platformSessionId = sessionPath;
	}

	auto endpoint = m_dataManager.createServerEndpoint(ipcSessionId, platformSessionId, peerPolicy, [sessionPath]() {
		// only a login screen session has no logged on user
		return LinuxLogind::getSessionClass(sessionPath) != LinuxLogind::Class::Greeter;
	}, tlsHostKeyRefusal);

	if (endpoint.has_value() == false)
	{
		return false;
	}

	m_ipcEndpointName = endpoint->name;
	m_ipcCredentialsLine = std::move(endpoint->credentialsLine);

	return true;
}



void LinuxServerProcess::removeIpcEndpoint()
{
	m_ipcCredentialsLine.clear();

	if (m_ipcEndpointName.isEmpty() == false)
	{
		m_dataManager.removeServerEndpoint(m_ipcEndpointName);
		m_ipcEndpointName.clear();
	}
}



void LinuxServerProcess::sendIpcCredentials()
{
	if (m_ipcEndpointName.isEmpty() == false && m_ipcCredentialsLine.isEmpty() == false)
	{
		// the endpoint only accepts this process, so register it before it can read the token
		m_dataManager.setServerProcessId(m_ipcEndpointName, processId());
		write(m_ipcCredentialsLine.constData(), m_ipcCredentialsLine.size());
	}

	m_ipcCredentialsLine.clear();
	closeWriteChannel();
}



bool LinuxServerProcess::hasDesktopPortalRegistry()
{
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
}



void LinuxServerProcess::startInSystemdScope(const QString& systemdRun)
{
	// xdg-desktop-portal < 1.20 derives the app ID from the systemd unit of the caller. Instead of
	// D-Bus activation (the server would not be our child and not get the IPC token via stdin)
	// systemd-run registers a transient scope and then executes the server itself, so it keeps
	// our PID and stdin (02 §2a.1). The suffix after the app ID must be a single alphanumeric
	// token, otherwise the portal derives a wrong app ID.
	const auto unitSuffix = Veyon::Crypto::Random::hex(IpcProtocol::EndpointRandomSize);

	if (unitSuffix.has_value() == false)
	{
		vCritical() << "failed to generate systemd unit name";
		return;
	}

	vDebug() << "xdg-desktop-portal < 1.20, launching server in systemd scope";

	auto environment = processEnvironment();
	environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/run/user/%1").arg(m_sessionUserId));
	environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
					   QStringLiteral("unix:path=/run/user/%1/bus").arg(m_sessionUserId));
	setProcessEnvironment(environment);

	const auto unitName = QStringLiteral("app-io.veyon.veyon\\x2dserver-s%1%2").arg(m_sessionId).arg(*unitSuffix);

	QProcess::start(systemdRun, {QStringLiteral("--user"), QStringLiteral("--scope"), QStringLiteral("--collect"), QStringLiteral("--unit=%1").arg(unitName), QStringLiteral("--"), VeyonCore::paths().serverFilePath()});
}



QString LinuxServerProcess::nonDumpableFromExecFailure()
{
	const auto serverFilePath = VeyonCore::paths().serverFilePath();
	struct stat status{};
	const auto statSucceeded = stat(QFile::encodeName(serverFilePath).constData(), &status) == 0;
	struct statfs fileSystemStatus{};
	const auto statfsSucceeded = statfs(QFile::encodeName(serverFilePath).constData(), &fileSystemStatus) == 0;
	// f_type is signed on 32 bit systems
	const auto fileSystemType = statfsSucceeded ? quint32(fileSystemStatus.f_type) : 0U;

	QFile suidDumpableFile(QStringLiteral("/proc/sys/fs/suid_dumpable"));
	const auto suidDumpable = suidDumpableFile.open(QFile::ReadOnly) ? suidDumpableFile.readAll() : QByteArray{};

	return LinuxServerHostKeyPolicy::nonDumpableFromExecFailure(serverFilePath, statSucceeded, status.st_uid,
																status.st_mode, fileSystemType, suidDumpable);
}
