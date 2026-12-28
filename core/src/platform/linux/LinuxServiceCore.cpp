// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusReply>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QSocketNotifier>
#include <QTimer>

#include "LinuxAuthHelperClient.h"
#include "LinuxLogind.h"
#include "LinuxPlatformConfiguration.h"
#include "LinuxServerProcess.h"
#include "LinuxServiceCore.h"
#include "LinuxSessionEnvironment.h"
#include "LinuxUserAccounts.h"
#include "VeyonConfiguration.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>


static const QStringList safeSessionEnvironmentVariables = {
	// Session / login identity
	QStringLiteral("XDG_SESSION_ID"),
	QStringLiteral("XDG_SESSION_CLASS"),
	QStringLiteral("XDG_SESSION_TYPE"),
	QStringLiteral("XDG_SEAT"),
	QStringLiteral("HOME"),
	QStringLiteral("USER"),
	QStringLiteral("LOGNAME"),
	QStringLiteral("SHELL"),

	// Desktop/session identification
	QStringLiteral("XDG_CURRENT_DESKTOP"),
	QStringLiteral("XDG_SESSION_DESKTOP"),
	QStringLiteral("DESKTOP_SESSION"),
	QStringLiteral("KDE_SESSION_VERSION"),
	QStringLiteral("KDE_FULL_SESSION"),
	QStringLiteral("GNOME_DESKTOP_SESSION_ID"),
	QStringLiteral("GDMSESSION"),

	// Display server (X11)
	QStringLiteral("DISPLAY"),
	QStringLiteral("XAUTHORITY"),

	// Display server (Wayland)
	QStringLiteral("WAYLAND_DISPLAY"),
	QStringLiteral("XDG_RUNTIME_DIR"),

	// IPC / bus infrastructure
	QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
	QStringLiteral("DBUS_STARTER_ADDRESS"),

	// XDG base directories
	QStringLiteral("XDG_DATA_HOME"),
	QStringLiteral("XDG_CONFIG_HOME"),
	QStringLiteral("XDG_CACHE_HOME"),
	QStringLiteral("XDG_STATE_HOME"),
	QStringLiteral("XDG_DATA_DIRS"),
	QStringLiteral("XDG_CONFIG_DIRS"),

	// Locale / internationalization
	QStringLiteral("LANG"),
	QStringLiteral("LANGUAGE"),
	QStringLiteral("LC_ALL"),
	QStringLiteral("LC_CTYPE"),
	QStringLiteral("LC_NUMERIC"),
	QStringLiteral("LC_TIME"),
	QStringLiteral("LC_COLLATE"),
	QStringLiteral("LC_MONETARY"),
	QStringLiteral("LC_MESSAGES"),
	QStringLiteral("LC_PAPER"),
	QStringLiteral("LC_NAME"),
	QStringLiteral("LC_ADDRESS"),
	QStringLiteral("LC_TELEPHONE"),
	QStringLiteral("LC_MEASUREMENT"),
	QStringLiteral("LC_IDENTIFICATION"),

	// Toolkit-specific
	QStringLiteral("QT_QPA_PLATFORM"),
	QStringLiteral("QT_QPA_PLATFORMTHEME"),
	QStringLiteral("QT_STYLE_OVERRIDE"),
	QStringLiteral("QT_SCALE_FACTOR"),
	QStringLiteral("QT_AUTO_SCREEN_SCALE_FACTOR"),
	QStringLiteral("GTK_THEME"),
	QStringLiteral("GDK_BACKEND"),
	QStringLiteral("GDK_SCALE"),
	QStringLiteral("GDK_DPI_SCALE"),

	// Audio
	QStringLiteral("PULSE_SERVER"),
	QStringLiteral("PULSE_COOKIE"),

	// Misc desktop-integration
	QStringLiteral("_LXSESSION_PID"),
	QStringLiteral("XDG_SESSION_COOKIE"),
	QStringLiteral("SSH_AUTH_SOCK"),
};


static bool isValidLocaleValue(const QString& value)
{
	// Reject empty or overly long values (defense against parser bugs / DoS)
	if (value.isEmpty() || value.length() > 64)
	{
		return false;
	}

	// Valid POSIX locale names look like: en_US.UTF-8, de_DE, C, C.UTF-8, POSIX
	// Also allow modifiers e.g. en_US.UTF-8@euro and multi-value LANGUAGE lists (en_US:de_DE)
	static const QRegularExpression validLocalePattern(QStringLiteral(R"(^[A-Za-z0-9_.@:\-]+$)"));

	if (validLocalePattern.match(value).hasMatch() == false)
	{
		return false;
	}

	// Explicitly reject path traversal / injection characters just in case
	if (value.contains(QLatin1Char('/')) ||
		value.contains(QLatin1Char('\\')) ||
		value.contains(QLatin1Char('\n')) ||
		value.contains(QLatin1Char('\r')) ||
		value.contains(QLatin1Char('\0')))
	{
		return false;
	}

	return true;
}


static QProcessEnvironment sessionToServerEnvironment(const QProcessEnvironment& sessionEnvironment)
{
	QProcessEnvironment serverEnvironment;

	for (const auto& key : sessionEnvironment.keys())
	{
		if (safeSessionEnvironmentVariables.contains(key) == false)
		{
			continue;
		}

		const auto value = sessionEnvironment.value(key);

		// additionally validate LC_*/LANG/LANGUAGE values against the expected locale format
		if ((key == QLatin1String("LANGUAGE") ||
			 key.startsWith(QLatin1String("LC_")) ||
			 key == QLatin1String("LANG")) &&
			isValidLocaleValue(value) == false)
		{
			vWarning() << "discarding suspicious locale value for" << key;
			continue;
		}

		serverEnvironment.insert(key, value);
	}

	serverEnvironment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"));
	return serverEnvironment;
}


// Resolves a path, following symlinks, and verifies it is owned by the given uid
// and not writable by other users (for sockets: located in a directory private
// to the given uid). Returns false if the path is missing, owned by
// someone else, or looks unsafe.
static bool isPathOwnedBySessionUser(const QString& path, uint expectedUid)
{
	if (path.isEmpty())
	{
		return false;
	}

	struct stat st{};
	// use stat() (not lstat()) so we resolve through symlinks and check the
	// real target - a malicious symlink pointing elsewhere will still be
	// caught because the resolved target's ownership is what's checked
	if (::stat(path.toUtf8().constData(), &st) != 0)
	{
		if (errno == ENOENT)
		{
			vDebug() << "path" << path << "does not exist";
		}
		else
		{
			vWarning() << "could not stat path" << path << "-" << strerror(errno);
		}
		return false;
	}

	if (st.st_uid != expectedUid)
	{
		vWarning() << "path" << path << "is not owned by expected session user (uid"
				   << expectedUid << ") but by uid" << st.st_uid;
		return false;
	}

	if (S_ISSOCK(st.st_mode))
	{
		// sockets such as /run/user/<uid>/bus are usually created with mode 0666
		// since connecting requires write permission - access is restricted by the
		// containing directory instead, so verify that one is private to the user
		const auto directory = QFileInfo(path).canonicalPath();
		struct stat directorySt{};
		if (directory.isEmpty() || ::stat(directory.toUtf8().constData(), &directorySt) != 0)
		{
			vWarning() << "could not stat directory of socket" << path;
			return false;
		}

		if (directorySt.st_uid != expectedUid || (directorySt.st_mode & (S_IRWXG | S_IRWXO)))
		{
			vWarning() << "directory" << directory << "of socket" << path
					   << "is not private to session user (uid" << expectedUid << "), rejecting";
			return false;
		}

		return true;
	}

	// reject world- or group-writable files to avoid TOCTOU / hijack via
	// another local user replacing the target after our check
	if (st.st_mode & (S_IWGRP | S_IWOTH))
	{
		vWarning() << "path" << path << "is group- or world-writable, rejecting";
		return false;
	}

	return true;
}

// Validates a "unix:path=/run/user/<uid>/bus"-style D-Bus address: exactly one unix:path= entry
// (libdbus starts the program of a unixexec: entry also in a list after a valid entry, security
// review S1), and the socket exists and belongs to expectedUid
static bool isValidDBusSessionBusAddress(const QString& address, uint expectedUid)
{
	const auto canonicalAddress = LinuxSessionEnvironment::canonicalDBusSessionBusAddress(address);
	if (canonicalAddress.isEmpty())
	{
		vWarning() << "unsupported or unparsable D-Bus session bus address:" << address;
		return false;
	}

	return isPathOwnedBySessionUser(canonicalAddress.mid(QStringLiteral("unix:path=").size()), expectedUid);
}



// written to by the signal handler, read by the event loop of LinuxServiceCore::run()
static std::array<int, 2> terminationSignalPipe{-1, -1};

// set by LinuxServiceCore::run(): a forked child has the handler until it executes its program
static pid_t terminationSignalProcessId = -1;

static void handleTerminationSignal(int)
{
	if (getpid() != terminationSignalProcessId)
	{
		_exit(128 + SIGTERM);
	}

	const auto savedErrno = errno;
	const char byte = 0;
	(void)!::write(terminationSignalPipe[1], &byte, sizeof(byte));
	errno = savedErrno;
}



LinuxServiceCore::LinuxServiceCore(QObject* parent) :
	QObject(parent)
{
	if (terminationSignalPipe[0] < 0 && pipe2(terminationSignalPipe.data(), O_CLOEXEC | O_NONBLOCK) != 0)
	{
		vWarning() << "could not create pipe for termination signals";
	}

	connectToLoginManager();

	connect(&m_dataManager, &ServiceDataManager::serverEndpointFailed, this, [this](const QString& endpointName) {
		for (auto it = m_serverProcesses.constBegin(); it != m_serverProcesses.constEnd(); ++it)
		{
			if (it.value()->ipcEndpointName() == endpointName)
			{
				// the regular supervision (checkSessionState()) restarts it with a new endpoint
				vCritical() << "IPC endpoint of server for session" << it.key() << "failed - stopping server";
				it.value()->stop();
				break;
			}
		}
	});
}



LinuxServiceCore::~LinuxServiceCore()
{
	stopAllServers();
}



void LinuxServiceCore::run()
{
	// session servers send their authentication requests through the IPC (02-ipc.md §6b)
	m_dataManager.setAuthenticator(&LinuxAuthHelperClient::authenticate, m_authenticationLimiter);

	startServers();

	// in single session mode a start may have been given up on (e.g. failed D-Bus queries
	// on a slow system right after login) without any later event retriggering it
	QTimer serverWatchdog;
	connect(&serverWatchdog, &QTimer::timeout, this, [this]() {
		if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Multi &&
			m_serverProcesses.isEmpty() && m_deferredServerSessions.isEmpty())
		{
			startServers();
		}
	});
	serverWatchdog.start(ServerWatchdogInterval);

	QEventLoop eventLoop;

	// systemd stops the service with SIGTERM: leave the event loop, so that the servers are stopped
	// by this process. Servers in a scope of the session user (see LinuxServerProcess) are not
	// members of the control group of the service and thus not stopped by systemd.
	QSocketNotifier terminationNotifier(terminationSignalPipe[0], QSocketNotifier::Read);
	connect(&terminationNotifier, &QSocketNotifier::activated, &eventLoop, [&]() {
		terminationNotifier.setEnabled(false);
		vInfo() << "termination requested - stopping servers";
		eventLoop.quit();
	});

	if (terminationSignalPipe[0] >= 0)
	{
		terminationSignalProcessId = getpid();

		struct sigaction action{};
		action.sa_handler = handleTerminationSignal;
		action.sa_flags = SA_RESTART;
		sigemptyset(&action.sa_mask);
		sigaction(SIGTERM, &action, nullptr);
		sigaction(SIGINT, &action, nullptr);
	}

	eventLoop.exec();

	stopAllServers();
}



void LinuxServiceCore::startServer(const QString& login1SessionId, const QDBusObjectPath& sessionObjectPath)
{
	Q_UNUSED(login1SessionId)

	const auto sessionPath = sessionObjectPath.path();

	vDebug() << "new session" << sessionPath;

	startServer(sessionPath);
}



void LinuxServiceCore::stopServer(const QString& login1SessionId, const QDBusObjectPath& sessionObjectPath)
{
	Q_UNUSED(login1SessionId)

	const auto sessionPath = sessionObjectPath.path();

	vDebug() << "session removed" << sessionPath;

	LinuxServerProcess::forgetDesktopPortal(sessionPath);

	if (m_serverProcesses.contains(sessionPath))
	{
		stopServer(sessionPath);

		// make sure to (re-)start server instances for preempted/suspended sessions such as the login manager session
		if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Multi)
		{
			startServers();
		}
	}
}



void LinuxServiceCore::connectToLoginManager()
{
	bool success = true;

	const auto service = m_loginManager->service();
	const auto path = m_loginManager->path();
	const auto interface = m_loginManager->interface();

	success &= QDBusConnection::systemBus().connect(service, path, interface, QStringLiteral("SessionNew"),
													this, SLOT(startServer(QString, QDBusObjectPath)));

	success &= QDBusConnection::systemBus().connect(service, path, interface, QStringLiteral("SessionRemoved"),
													this, SLOT(stopServer(QString, QDBusObjectPath)));

	if (success == false)
	{
		vWarning() << "could not connect to login manager! retrying in" << LoginManagerReconnectInterval << "msecs";
		QTimer::singleShot(LoginManagerReconnectInterval, this, &LinuxServiceCore::connectToLoginManager);
	}
	else
	{
		vDebug() << "connected to login manager";
	}
}



void LinuxServiceCore::startServers()
{
	vDebug();

	const auto sessions = LinuxLogind::listSessions();

	for (const auto& s : sessions)
	{
		if (m_serverProcesses.contains(s) == false &&
			m_deferredServerSessions.contains(s) == false &&
			(m_sessionManager.mode() == Veyon::Platform::SessionManager::Mode::Multi || m_serverProcesses.isEmpty()))
		{
			startServer(s);
		}
	}
}



void LinuxServiceCore::startServer(const QString& sessionPath)
{
	// a pending deferral (if any) is handled now - re-added below whenever the start is deferred
	// again, so that a session given up on here is not skipped forever by startServers()
	m_deferredServerSessions.removeAll(sessionPath);

	const auto sessionType = LinuxLogind::getSessionType(sessionPath);

	// do not start server for non-graphical sessions
	if (sessionType == LinuxLogind::Type::TTY)
	{
		vDebug() << "Not starting Veyon Server in TTY session";
		return;
	}

	// do not start server for sessions with unspecified type
	if (sessionType == LinuxLogind::Type::Unspecified)
	{
		vDebug() << "Not starting Veyon Server in a session with unspecified type";
		return;
	}

	const auto sessionState = LinuxLogind::getSessionState(sessionPath);
	if (sessionState == LinuxLogind::State::Opening)
	{
		vDebug() << "Session" << sessionPath << "still is being opening - retrying in" << SessionStateProbingInterval << "msecs";
		deferServerStart(sessionPath, SessionStateProbingInterval);
		return;
	}

	// only start server for online or active sessions
	if (sessionState != LinuxLogind::State::Online &&
		sessionState != LinuxLogind::State::Active)
	{
		vInfo() << "Not starting server for session" << sessionPath << "in state" << sessionState;
		return;
	}

	const auto sessionLeader = LinuxLogind::getSessionLeaderPid(sessionPath);
	if (sessionLeader < 0)
	{
		vCritical() << "No leader available for session" << sessionPath;
		return;
	}

	const auto sessionEnvironment = LinuxLogind::getSessionEnvironment(sessionLeader);
	if (sessionEnvironment.isEmpty())
	{
		vWarning() << "Environment for session" << sessionPath << "not yet available - retrying in"
				   << SessionEnvironmentProbingInterval << "msecs";
		deferServerStart(sessionPath, SessionEnvironmentProbingInterval);
		return;
	}

	const auto sessionUptime = LinuxLogind::getSessionUptimeSeconds(sessionPath);
	const auto minimumSessionUptime = LinuxPlatformConfiguration(&VeyonCore::config()).minimumUserSessionLifetime();

	if (sessionUptime >= 0 &&
		sessionUptime < minimumSessionUptime)
	{
		vDebug() << "Session" << sessionPath << "too young - retrying in" << minimumSessionUptime - sessionUptime << "secs";
		// MinimumUserSessionLifetime and the session uptime are in seconds
		deferServerStart(sessionPath, int(minimumSessionUptime - sessionUptime) * 1000);
		return;
	}

	auto serverEnvironment = sessionToServerEnvironment(sessionEnvironment);
	serverEnvironment.insert(LinuxLogind::sessionPathEnvVarName(), sessionPath);

	// always from logind: the session's value is set by the user, and a root server terminates the
	// session of this ID on logoff (security review S1)
	const auto logindSessionId = LinuxLogind::getSessionId(sessionPath);
	if (logindSessionId.isEmpty())
	{
		serverEnvironment.remove(LinuxLogind::xdgSessionIdEnvVarName());
	}
	else
	{
		serverEnvironment.insert(LinuxLogind::xdgSessionIdEnvVarName(), logindSessionId);
	}

	// resolve the session user's uid up front so path-valued environment variables
	// can be checked against it
	const auto sessionUserPath = LinuxLogind::getSessionUser(sessionPath);
	if (sessionUserPath.isEmpty())
	{
		vCritical() << "session" << sessionPath << "in state" << sessionState << "has no resolvable user - not starting server";
		return;
	}

	const auto sessionUid = LinuxLogind::getUserProperty(sessionUserPath, QStringLiteral("UID")).toUInt();

	// the session environment is merged from all processes of the session, some of which may
	// not belong to the user (e.g. helpers started by PAM modules with HOME=/), so always use
	// the user's identity and home directory from the password database
	if (sessionUid > 0 &&
		LinuxUserAccounts::setUserEnvironment(serverEnvironment, sessionUid) == false)
	{
		vWarning() << "could not set user environment for session" << sessionPath;
	}

	// workaround for #817 where LinuxLogind::getSessionEnvironment() does not return all
	// environment variables when executed via systemd for an established KDE session and xdg-open fails
	if (sessionType != LinuxLogind::Type::Wayland &&
		serverEnvironment.value(LinuxLogind::xdgCurrentDesktopEnvVarName()) == QLatin1String("KDE") &&
		serverEnvironment.contains(LinuxLogind::kdeSessionVersionEnvVarName()) == false)
	{
		serverEnvironment.insert(LinuxLogind::xdgCurrentDesktopEnvVarName(), QStringLiteral("X-Generic"));
	}

	// Wayland: inject critical environment variables from well-known paths
	// if they were not captured from the session leader's process tree.
	// This ensures DBUS_SESSION_BUS_ADDRESS, XDG_RUNTIME_DIR and
	// WAYLAND_DISPLAY are always available for the portal-based screen
	// capture even if /proc/<pid>/environ could not provide them.
	if (sessionType == LinuxLogind::Type::Wayland)
	{
		if (sessionUid > 0)
		{
			if (serverEnvironment.contains(QStringLiteral("DBUS_SESSION_BUS_ADDRESS")) == false)
			{
				serverEnvironment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
										 QStringLiteral("unix:path=/run/user/%1/bus").arg(sessionUid));
				vDebug() << "Wayland: injected DBUS_SESSION_BUS_ADDRESS from known path";
			}

			if (serverEnvironment.contains(QStringLiteral("XDG_RUNTIME_DIR")) == false)
			{
				serverEnvironment.insert(QStringLiteral("XDG_RUNTIME_DIR"),
										 QStringLiteral("/run/user/%1").arg(sessionUid));
			}

			if (serverEnvironment.contains(QStringLiteral("WAYLAND_DISPLAY")) == false)
			{
				QDir dir(QStringLiteral("/run/user/%1").arg(sessionUid));
				const auto sockets = dir.entryList({QStringLiteral("wayland-*")}, QDir::System);
				if (sockets.isEmpty() == false)
				{
					serverEnvironment.insert(QStringLiteral("WAYLAND_DISPLAY"), sockets.first());
				}
			}
		}

		// Warn about any remaining missing critical variables
		static const QStringList criticalVars = {
			QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
			QStringLiteral("WAYLAND_DISPLAY"),
			QStringLiteral("XDG_RUNTIME_DIR"),
		};
		for (const auto& var : criticalVars)
		{
			if (serverEnvironment.contains(var) == false)
			{
				vWarning() << "Wayland session:" << var
						   << "not available - Portal/RemoteDesktop screen capture may not work";
			}
		}
	}

	if (sessionUid > 0)
	{
		if (serverEnvironment.contains(QStringLiteral("XAUTHORITY")) &&
			isPathOwnedBySessionUser(serverEnvironment.value(QStringLiteral("XAUTHORITY")), sessionUid) == false)
		{
			vDebug() << "discarding untrusted XAUTHORITY for session" << sessionPath;
			serverEnvironment.remove(QStringLiteral("XAUTHORITY"));
		}

		if (serverEnvironment.contains(QStringLiteral("PULSE_COOKIE")) &&
			isPathOwnedBySessionUser(serverEnvironment.value(QStringLiteral("PULSE_COOKIE")), sessionUid) == false)
		{
			vDebug() << "discarding untrusted PULSE_COOKIE for session" << sessionPath;
			serverEnvironment.remove(QStringLiteral("PULSE_COOKIE"));
		}

		if (serverEnvironment.contains(QStringLiteral("DBUS_SESSION_BUS_ADDRESS")) &&
			isValidDBusSessionBusAddress(serverEnvironment.value(QStringLiteral("DBUS_SESSION_BUS_ADDRESS")), sessionUid) == false)
		{
			vDebug() << "discarding untrusted DBUS_SESSION_BUS_ADDRESS for session" << sessionPath;
			serverEnvironment.remove(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"));
		}
	}
	else
	{
		vWarning() << "could not resolve session user uid for" << sessionPath
				   << "- discarding path-valued environment variables as a precaution";
		serverEnvironment.remove(QStringLiteral("XAUTHORITY"));
		serverEnvironment.remove(QStringLiteral("PULSE_COOKIE"));
		serverEnvironment.remove(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"));
	}

	// before the other servers are stopped, since the portal may take a while to answer right
	// after login
	if (sessionType == LinuxLogind::Type::Wayland && sessionUid > 0 &&
		LinuxServerProcess::probeDesktopPortal(sessionPath, sessionUid) == false)
	{
		deferServerStart(sessionPath, LinuxServerProcess::PortalProbeRetryInterval);
		return;
	}

	if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Multi)
	{
		// make sure no other server is still running - not before the new server can be started,
		// since the port is free for other programs in between
		stopAllServers();
	}

	const auto sessionId = m_sessionManager.openSession(sessionPath);

	vInfo() << "Starting server for new session" << sessionPath
			<< "with ID" << sessionId
			<< "at seat" << LinuxLogind::getSessionSeat(sessionPath).path;

	const auto serverUserId = sessionUid > 0 ?
		static_cast<LinuxUserAccounts::UserId>(sessionUid) :
		LinuxUserAccounts::InvalidUserId;

	auto serverProcess = new LinuxServerProcess(serverEnvironment, sessionPath, sessionId,
												serverUserId,
												sessionType, m_dataManager, this);
	connect(serverProcess, &QProcess::stateChanged, this, [=, this]() { checkSessionState(sessionPath); });

	m_serverProcesses[sessionPath] = serverProcess;
	m_deferredServerSessions.removeAll(sessionPath);

	if (serverProcess->start() == false)
	{
		retryServerStart(sessionPath);
	}
}



void LinuxServiceCore::retryServerStart(const QString& sessionPath)
{
	// no state change will follow for a server which could not be started at all, so the regular
	// supervision does not apply
	vWarning() << "server for session" << sessionPath << "could not be started - retrying in"
			   << ServerRestartInterval << "msecs";
	stopServer(sessionPath);
	deferServerStart(sessionPath, ServerRestartInterval);
}



void LinuxServiceCore::deferServerStart(const QString& sessionPath, int delay)
{
	QTimer::singleShot(delay, this, [=, this]() { startServer(sessionPath); });

	if (m_deferredServerSessions.contains(sessionPath) == false)
	{
		m_deferredServerSessions.append(sessionPath);
	}
}



void LinuxServiceCore::stopServer(const QString& sessionPath)
{
	m_sessionManager.closeSession(sessionPath);

	m_sessionsWithUnknownState.remove(sessionPath);
	m_sessionsWithPendingStateRecheck.remove(sessionPath);

	if (m_serverProcesses.contains(sessionPath) == false)
	{
		return;
	}

	vInfo() << "stopping server for removed session" << sessionPath;

	auto serverProcess = std::as_const(m_serverProcesses)[sessionPath];
	serverProcess->disconnect(this);
	serverProcess->stop();
	serverProcess->deleteLater();

	m_serverProcesses.remove(sessionPath);
}



void LinuxServiceCore::stopAllServers()
{
	while (m_serverProcesses.isEmpty() == false)
	{
		stopServer(m_serverProcesses.firstKey());
	}
}



void LinuxServiceCore::checkSessionState(const QString& sessionPath)
{
	// a re-check after an unknown state is already scheduled: don't decide on another
	// stateChanged() in the meantime
	if (m_sessionsWithPendingStateRecheck.contains(sessionPath))
	{
		return;
	}

	const auto sessionState = LinuxLogind::getSessionState(sessionPath);

	// an unknown state usually means a failed or timed out D-Bus query (e.g. while the system is
	// still busy after login) rather than a vanished session - re-check once before giving up
	if (sessionState == LinuxLogind::State::Unknown &&
		m_sessionsWithUnknownState.contains(sessionPath) == false)
	{
		m_sessionsWithUnknownState.insert(sessionPath);
		m_sessionsWithPendingStateRecheck.insert(sessionPath);
		vDebug() << "State of session" << sessionPath << "unknown - checking again in" << SessionStateProbingInterval << "msecs";
		QTimer::singleShot(SessionStateProbingInterval, this, [=, this]() {
			m_sessionsWithPendingStateRecheck.remove(sessionPath);
			if (m_serverProcesses.contains(sessionPath))
			{
				checkSessionState(sessionPath);
			}
		});
		return;
	}

	m_sessionsWithUnknownState.remove(sessionPath);

	if (sessionState == LinuxLogind::State::Closing ||
		sessionState == LinuxLogind::State::Unknown)
	{
		vDebug() << "Stopping server for currently closing session" << sessionPath;
		stopServer(sessionPath);

		// as when a session is removed: (re-)start servers for other sessions, e.g. the one
		// preempted by the closing session
		if (m_sessionManager.mode() != Veyon::Platform::SessionManager::Mode::Multi)
		{
			startServers();
		}
	}
	else
	{
		// restart server if crashed
		const auto serverProcess = m_serverProcesses.value(sessionPath);
		if (serverProcess && serverProcess->state() == QProcess::NotRunning)
		{
			QTimer::singleShot(ServerRestartInterval, serverProcess, [this, serverProcess, sessionPath]() {
				if (serverProcess->start() == false)
				{
					retryServerStart(sessionPath);
				}
			});
		}
	}
}
