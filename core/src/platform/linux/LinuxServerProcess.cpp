// SPDX-FileCopyrightText: 2021-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QStandardPaths>
#include <QThread>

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
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>


namespace {

// what is known about xdg-desktop-portal of a session (by its path); only used by the thread of
// the service core
struct PortalState
{
	std::optional<bool> registry;
	int unansweredProbes = 0;
};

QHash<QString, PortalState> portalStates;

} // namespace



LinuxServerProcess::LinuxServerProcess(const QProcessEnvironment& processEnvironment,
									   const QString& sessionPath, int sessionId,
									   LinuxUserAccounts::UserId sessionUserId,
									   LinuxLogind::Type sessionType,
									   ServiceDataManager& dataManager,
									   QObject* parent) :
	LinuxUserProcess(parent),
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



bool LinuxServerProcess::start()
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
	const auto serviceAccount = credentials(geteuid());
	const auto serviceHomeDirectory = serviceAccount.has_value() && serviceAccount->homeDirectory.isEmpty() == false ?
		serviceAccount->homeDirectory :
		QStringLiteral("/root");
	setProcessEnvironment(LinuxSessionEnvironment::forServer(
		m_sessionEnvironment,
		runAsSessionUser ? LinuxSessionEnvironment::ServerUser::SessionUser : LinuxSessionEnvironment::ServerUser::Root,
		m_sessionUserId,
		serviceHomeDirectory,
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
		return false;
	}

	// only a server in a Wayland session runs as the session user
	unsetUser();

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
		else
		{
			// never a server with the user ID of the session user and the groups of the service
			const auto sessionUser = credentials(m_sessionUserId);
			if (sessionUser.has_value() == false)
			{
				vCritical() << "not starting server for session" << m_sessionPath << "without the groups of its user";
				removeIpcEndpoint();
				return false;
			}
			setUser(*sessionUser);
		}

		if (systemdRun.isEmpty())
		{
			vDebug() << "launching server directly";
			QProcess::start(VeyonCore::paths().serverFilePath(), QStringList{});
		}
		else if (startInSystemdScope(systemdRun) == false)
		{
			removeIpcEndpoint();
			return false;
		}
	}
	else
	{
		QProcess::start(VeyonCore::paths().serverFilePath(), QStringList{});
	}

	m_started = true;

	return true;
}



void LinuxServerProcess::stop()
{
	// processId() still is the ID of a server which was reaped below, so never signal twice
	// (stopping and destroying the object): the ID may belong to another process by then
	const auto pid = m_started ? pid_t(processId()) : 0;
	m_started = false;

	// manually set process state since we're managing the process termination on our own
	setProcessState(QProcess::NotRunning);

	if (pid > 0)
	{
		// tell x11vnc and child processes (in case spawned via catchsegv) to shutdown
		LinuxProcesses::sendSignalToProcessTree(pid, SIGINT);

		if (waitForExit(pid, ServerShutdownTimeout) == false)
		{
			LinuxProcesses::sendSignalToProcessTree(pid, SIGTERM);

			if (waitForExit(pid, ServerTerminateTimeout) == false)
			{
				vWarning() << "server for session" << m_sessionPath << "still running - killing now";
				LinuxProcesses::sendSignalToProcessTree(pid, SIGKILL);
				waitForExit(pid, ServerKillTimeout);
			}
		}
	}

	removeIpcEndpoint();
}



bool LinuxServerProcess::waitForExit(pid_t pid, int timeout)
{
	QElapsedTimer timer;
	timer.start();

	for (;;)
	{
		// an exited child stays in /proc until it is reaped
		const auto result = waitpid(pid, nullptr, WNOHANG | __WALL);
		if (result == pid)
		{
			return true;
		}

		// not our child (any more), e.g. reaped by QProcess already
		if (result < 0 && errno != EINTR && QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid)) == false)
		{
			return true;
		}

		if (timer.elapsed() >= timeout)
		{
			return false;
		}

		QThread::msleep(ServerWaitSleepInterval);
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



bool LinuxServerProcess::hasDesktopPortalRegistry() const
{
	const auto state = portalStates.constFind(m_sessionPath);
	return state != portalStates.constEnd() && state->registry.value_or(false);
}



bool LinuxServerProcess::probeDesktopPortal(const QString& sessionPath, LinuxUserAccounts::UserId sessionUserId)
{
	auto& state = portalStates[sessionPath];
	if (state.registry.has_value())
	{
		return true;
	}

	// The session bus and the portal belong to the session user, who thus decides whether and when
	// they answer. Therefore they are queried by a short-lived process of that user with a deadline
	// instead of this process (xdg-desktop-portal >= 1.20 has the interface
	// org.freedesktop.host.portal.Registry). Right after login the portal is often still starting,
	// so an attempt without answer is repeated later by the caller instead of waiting any longer.
	const auto decide = [&](bool registry, const char* reason) {
		vDebug() << "xdg-desktop-portal of session" << sessionPath << (registry ? "has a registry" : "has no registry") << reason;
		state.registry = registry;
		return true;
	};

	const auto busctl = QStandardPaths::findExecutable(QStringLiteral("busctl"), {QStringLiteral("/usr/bin"), QStringLiteral("/bin")});
	if (busctl.isEmpty())
	{
		return decide(false, "(busctl not available)");
	}

	const auto sessionUser = credentials(sessionUserId);
	if (sessionUser.has_value() == false)
	{
		return decide(false, "(unknown user)");
	}

	QProcessEnvironment environment;
	environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));

	LinuxUserProcess probe;
	probe.setUser(*sessionUser);
	probe.setProcessEnvironment(environment);
	probe.setStandardInputFile(QProcess::nullDevice());
	probe.setStandardErrorFile(QProcess::nullDevice());
	probe.start(busctl, {
							QStringLiteral("--address=unix:path=/run/user/%1/bus").arg(sessionUserId),
							// only a backstop for the deadline below
							QStringLiteral("--timeout=%1").arg(2 * PortalProbeTimeout / 1000),
							QStringLiteral("call"),
							QStringLiteral("org.freedesktop.portal.Desktop"),
							QStringLiteral("/org/freedesktop/portal/desktop"),
							QStringLiteral("org.freedesktop.DBus.Introspectable"),
							QStringLiteral("Introspect"),
						});

	// the answer is read in pieces, so that the user's bus can't make this process buffer more
	// than the limit
	QByteArray answer;
	QDeadlineTimer deadline(PortalProbeTimeout);
	while (probe.state() != QProcess::NotRunning && deadline.hasExpired() == false && answer.size() <= PortalProbeAnswerLimit)
	{
		probe.waitForReadyRead(int(qMax<qint64>(1, deadline.remainingTime())));
		answer += probe.read(PortalProbeAnswerLimit + 1 - answer.size());
	}

	const auto finished = probe.state() == QProcess::NotRunning;
	if (finished == false)
	{
		probe.kill();
		probe.waitForFinished(PortalProbeKillTimeout);
	}

	if (answer.size() > PortalProbeAnswerLimit)
	{
		return decide(false, "(answer too large)");
	}

	// An error is treated like no answer: right after login the bus of the user or the activation
	// of the portal may fail once, which must not decide for the whole session.
	const auto failed = finished && (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0);
	if (finished == false || failed)
	{
		if (++state.unansweredProbes >= MaximumUnansweredPortalProbes)
		{
			return decide(false, failed ? "(query failed)" : "(no answer)");
		}
		vDebug() << "xdg-desktop-portal of session" << sessionPath
				 << (failed ? "could not be queried" : "did not answer in time");
		return false;
	}

	answer += probe.read(PortalProbeAnswerLimit + 1 - answer.size());

	return decide(answer.contains("org.freedesktop.host.portal.Registry"), "");
}



void LinuxServerProcess::forgetDesktopPortal(const QString& sessionPath)
{
	portalStates.remove(sessionPath);
}



bool LinuxServerProcess::startInSystemdScope(const QString& systemdRun)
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
		return false;
	}

	vDebug() << "xdg-desktop-portal < 1.20, launching server in systemd scope";

	auto environment = processEnvironment();
	environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/run/user/%1").arg(m_sessionUserId));
	environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
					   QStringLiteral("unix:path=/run/user/%1/bus").arg(m_sessionUserId));
	setProcessEnvironment(environment);

	const auto unitName = QStringLiteral("app-io.veyon.veyon\\x2dserver-s%1%2").arg(m_sessionId).arg(*unitSuffix);

	QProcess::start(systemdRun, {QStringLiteral("--user"), QStringLiteral("--scope"), QStringLiteral("--collect"), QStringLiteral("--unit=%1").arg(unitName), QStringLiteral("--"), VeyonCore::paths().serverFilePath()});

	return true;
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
