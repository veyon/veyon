// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QThread>

#include "MacOSServerLauncher.h"
#include "MacOSServerProcess.h"

#include <csignal>


MacOSServerProcess::MacOSServerProcess(uid_t userId, const QString& serverPath, const QString& helperPath,
									   const QStringList& serverArguments, QObject* parent) :
	QObject(parent),
	m_userId(userId),
	m_serverPath(serverPath),
	m_helperPath(helperPath),
	m_serverArguments(serverArguments)
{
	m_launcher.setProgram(QString::fromLatin1(MacOSServerLauncher::LaunchctlPath));
	// stdout carries the process ID line only, the output of the server goes to the service's stderr
	m_launcher.setProcessChannelMode(QProcess::ForwardedErrorChannel);
	QProcessEnvironment environment;
	environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin:/usr/sbin:/sbin"));
	m_launcher.setProcessEnvironment(environment);
	m_launcher.setWorkingDirectory(QStringLiteral("/"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
	// veyon-service ignores SIGTERM and SIGINT, which children would inherit (the helper resets them again)
	m_launcher.setUnixProcessParameters(QProcess::UnixProcessFlag::ResetSignalHandlers |
										QProcess::UnixProcessFlag::CloseFileDescriptors);
#endif

	connect(&m_launcher, &QProcess::readyReadStandardOutput, this, &MacOSServerProcess::readLauncherOutput);
	connect(&m_launcher, &QProcess::finished, this, &MacOSServerProcess::handleLauncherFinished);
	connect(&m_launcher, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
		if (error == QProcess::FailedToStart)
		{
			vCritical() << "failed to start" << m_launcher.program() << m_launcher.errorString();
			handleLauncherFinished();
		}
	});

	// a launcher or helper which hangs before reporting the process ID must not keep the session without server
	m_startTimer.setSingleShot(true);
	m_startTimer.setInterval(StartTimeout);
	connect(&m_startTimer, &QTimer::timeout, this, [this]() {
		if (m_serverProcessId <= 0 && m_launcher.state() != QProcess::NotRunning)
		{
			cancelStart("no process ID reported in time");
			m_launcher.kill();
		}
	});

	m_exitPollTimer.setInterval(ExitPollInterval);
	connect(&m_exitPollTimer, &QTimer::timeout, this, &MacOSServerProcess::checkServerExited);
}



MacOSServerProcess::~MacOSServerProcess()
{
	if (isRunning())
	{
		stop();
	}

	// QProcess' destructor must not call back into this partly destroyed object
	m_launcher.disconnect(this);
}



void MacOSServerProcess::start(const CredentialsProvider& credentialsProvider)
{
	if (isRunning())
	{
		vWarning() << "server for uid" << m_userId << "is already running";
		return;
	}

	m_credentialsProvider = credentialsProvider;
	m_launcherOutput.clear();
	m_serverProcessId = -1;
	m_startCancelled = false;

	m_launcher.setArguments(MacOSServerLauncher::launchArguments(m_userId, m_helperPath, m_serverPath, m_serverArguments));
	m_startTimer.start();
	m_launcher.start();
}



void MacOSServerProcess::stop(int terminateTimeout)
{
	requestStop();

	if (waitForStopped(terminateTimeout) == false)
	{
		vWarning() << "server for uid" << m_userId << "still running - killing it";
		kill();
		if (waitForStopped(KillTimeout) == false)
		{
			vCritical() << "server for uid" << m_userId << "could not be killed";
		}
	}
}



void MacOSServerProcess::terminate(int terminateTimeout)
{
	requestStop();

	const auto launcherProcessId = m_launcher.processId();
	QTimer::singleShot(terminateTimeout, this, [this, launcherProcessId]() {
		// unless it has been restarted in the meantime
		if (isRunning() && m_launcher.processId() == launcherProcessId)
		{
			vWarning() << "server for uid" << m_userId << "still running - killing it";
			kill();
		}
	});
}



void MacOSServerProcess::requestStop()
{
	if (m_serverProcessId > 0)
	{
		if (isServerAlive())
		{
			::kill(m_serverProcessId, SIGTERM);
		}
	}
	else if (m_launcher.state() != QProcess::NotRunning)
	{
		// not started yet: the helper exits as soon as stdin is closed
		m_startCancelled = true;
		m_credentialsProvider = {};
		m_launcher.closeWriteChannel();
	}
}



bool MacOSServerProcess::waitForStopped(int timeout)
{
	QElapsedTimer timer;
	timer.start();

	while (isRunning())
	{
		const auto remaining = timeout - int(timer.elapsed());
		if (remaining <= 0)
		{
			return false;
		}

		if (m_launcher.state() != QProcess::NotRunning)
		{
			m_launcher.waitForFinished(qMin(remaining, WaitInterval));
		}
		else
		{
			QThread::msleep(qMin(remaining, WaitInterval));
			checkServerExited();
		}
	}

	return true;
}



void MacOSServerProcess::kill()
{
	if (isServerAlive())
	{
		::kill(m_serverProcessId, SIGKILL);
	}

	if (m_launcher.state() != QProcess::NotRunning)
	{
		m_launcher.kill();
	}
}



bool MacOSServerProcess::isRunning() const
{
	return m_launcher.state() != QProcess::NotRunning || m_exitPollTimer.isActive();
}



void MacOSServerProcess::readLauncherOutput()
{
	const auto output = m_launcher.readAllStandardOutput();
	if (m_serverProcessId > 0 || m_startCancelled)
	{
		return;
	}

	m_launcherOutput.append(output);

	const auto lineEnd = m_launcherOutput.indexOf('\n');
	if (lineEnd < 0)
	{
		if (m_launcherOutput.size() > MacOSServerLauncher::MaximumProcessIdLineLength)
		{
			cancelStart("invalid output of the launcher");
		}
		return;
	}

	const auto processId = MacOSServerLauncher::parseProcessIdLine(m_launcherOutput.left(lineEnd + 1));
	if (processId <= 0 || lineEnd + 1 != m_launcherOutput.size())
	{
		cancelStart("invalid process ID line");
		return;
	}

	confirmStart(processId);
}



void MacOSServerProcess::confirmStart(pid_t processId)
{
	// only the launcher and the helper (both root) can write to the pipe; verify anyway that it is our helper,
	// which waits for the confirmation and therefore cannot have exited in the meantime
	if (MacOSServerLauncher::isHelperProcess(processId, pid_t(m_launcher.processId()), m_helperPath) == false)
	{
		cancelStart("the reported process is not the helper started by the launcher");
		return;
	}

	// the helper is waiting for the confirmation, so this is its start time, which the server keeps (exec)
	const auto startTime = MacOSServerLauncher::processStartTime(processId);
	if (startTime == 0)
	{
		cancelStart("the start time of the helper is not available");
		return;
	}

	std::optional<Veyon::Crypto::SecureBuffer> credentialsLine;
	if (m_credentialsProvider)
	{
		credentialsLine = m_credentialsProvider(processId);
	}
	m_credentialsProvider = {};
	if (credentialsLine.has_value() == false)
	{
		cancelStart("no IPC credentials");
		return;
	}

	m_serverProcessId = processId;
	m_serverStartTime = startTime;
	m_startTimer.stop();

	m_launcher.write(&MacOSServerLauncher::ContinueByte, 1);
	m_launcher.write(credentialsLine->constData(), credentialsLine->size());
	credentialsLine->clear();
	m_launcher.closeWriteChannel();

	vDebug() << "server for uid" << m_userId << "has process ID" << processId;
}



void MacOSServerProcess::cancelStart(const char* reason)
{
	vCritical() << "not starting server for uid" << m_userId << "-" << reason;

	m_startCancelled = true;
	m_credentialsProvider = {};
	// the helper exits when stdin is closed without the confirmation
	m_launcher.closeWriteChannel();
}



void MacOSServerProcess::handleLauncherFinished()
{
	m_startTimer.stop();

	// launchctl usually waits for the helper (and therefore the server) to exit, but if it executed the helper
	// directly or left it running on its own, the server outlives the launcher
	if (m_serverProcessId > 0 && isServerAlive())
	{
		m_exitPollTimer.start();
		return;
	}

	vDebug() << "server for uid" << m_userId << "exited, launcher exit code" << m_launcher.exitCode();
	m_serverProcessId = -1;
	Q_EMIT finished();
}



void MacOSServerProcess::checkServerExited()
{
	if (m_exitPollTimer.isActive() && isServerAlive() == false)
	{
		m_exitPollTimer.stop();
		m_serverProcessId = -1;
		Q_EMIT finished();
	}
}



bool MacOSServerProcess::isServerAlive() const
{
	if (m_serverProcessId <= 0 || MacOSServerLauncher::processStartTime(m_serverProcessId) != m_serverStartTime)
	{
		return false;
	}

	// before the helper executes the server the process still runs the helper as root
	bool ok = false;
	const auto userId = MacOSServerLauncher::processUserId(m_serverProcessId, &ok);
	return ok && (userId == m_userId || userId == 0) &&
		MacOSServerLauncher::isProcessOf(m_serverProcessId, {m_serverPath, m_helperPath});
}
