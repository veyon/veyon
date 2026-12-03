// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QFileInfo>
#include <QThread>

#include "MacOSFileTrust.h"
#include "MacOSServiceCore.h"
#include "Paths.h"
#include "SessionManager.h"

#include <SystemConfiguration/SystemConfiguration.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <unistd.h>


MacOSServiceCore::MacOSServiceCore(const SessionSource& sessionSource, const QString& agentPlistDirectory,
								   const QString& agentLabel, const QStringList& serverProgramArguments, QObject* parent) :
	QObject(parent),
	m_sessionSource(sessionSource),
	m_agentPlistDirectory(agentPlistDirectory),
	m_agentLabel(agentLabel),
	m_serverProgramArguments(serverProgramArguments.isEmpty() ? QStringList{VeyonCore::paths().serverFilePath()} : serverProgramArguments),
	m_requireRootOwnership(geteuid() == 0),
	m_sessionManager(std::make_unique<Veyon::Platform::SessionManager>())
{
	m_watchdogTimer.setInterval(m_timing.watchdogInterval);
	connect(&m_watchdogTimer, &QTimer::timeout, this, &MacOSServiceCore::reconcile);

	m_bootoutTimer.setInterval(BootoutPollInterval);
	connect(&m_bootoutTimer, &QTimer::timeout, this, &MacOSServiceCore::pollBootouts);

	connect(&m_prepareTimer, &QTimer::timeout, this, [this]() {
		if (prepare())
		{
			m_prepareTimer.stop();
		}
	});
}



MacOSServiceCore::~MacOSServiceCore()
{
	if (m_store)
	{
		SCDynamicStoreSetDispatchQueue(m_store, nullptr);
		// drain callbacks which might still be running on the queue
		dispatch_sync_f(m_storeQueue, nullptr, [](void*) {});
		CFRelease(m_store);
		dispatch_release(m_storeQueue);
	}

	stopAllServers();

	if (m_prepared)
	{
		agentJob(0).removePlist();
	}
}



void MacOSServiceCore::setTiming(const Timing& timing)
{
	m_timing = timing;
	m_watchdogTimer.setInterval(m_timing.watchdogInterval);
}



void MacOSServiceCore::setConsoleUserKeyForTesting(const QString& key)
{
	m_consoleUserKey = key;
}



void MacOSServiceCore::run()
{
	if (prepare() == false)
	{
		// a configuration error does not go away by restarting: stay up idle and check again from time to time
		// instead of exiting into a KeepAlive restart loop
		vWarning() << "not starting any server instances, retrying every" << m_timing.prepareRetryInterval / 1000 << "s";
		m_prepareTimer.start(m_timing.prepareRetryInterval);
	}

	QCoreApplication::exec();
}



bool MacOSServiceCore::prepare()
{
	if (m_prepared)
	{
		return true;
	}

	if (MacOSLaunchdJob::isValidLabel(m_agentLabel) == false)
	{
		return prepareFailed(QStringLiteral("invalid server agent label %1").arg(m_agentLabel));
	}

	const auto configuredProgram = m_serverProgramArguments.value(0);
	const auto program = QFileInfo(configuredProgram).canonicalFilePath();
	if (program.isEmpty() || QFileInfo(program).isExecutable() == false)
	{
		return prepareFailed(QStringLiteral("server executable \"%1\" not found").arg(configuredProgram));
	}

	// the server runs in every session with the user's TCC grants: the binary and everything dyld maps for it
	// must be trusted
	QString reason;
	if (MacOSFileTrust::isTrustedExecutable(program, &reason) == false)
	{
		return prepareFailed(QStringLiteral("refusing to run untrusted server executable \"%1\": %2").arg(program, reason));
	}
	m_serverProgramArguments[0] = program;

	if (geteuid() == 0)
	{
		// this process already runs as root (the initialisers of its libraries ran already, so this is a
		// diagnostic for an installation that bypassed install()): stop if it was started from an untrusted location
		const auto untrustedImage = untrustedLoadedImage();
		if (untrustedImage.isEmpty() == false ||
			MacOSFileTrust::isTrustedExecutable(QCoreApplication::applicationFilePath(), &reason) == false)
		{
			return prepareFailed(QStringLiteral("refusing to run from an untrusted location: %1 %2").arg(untrustedImage, reason));
		}
	}

	if (agentJob(0).writePlist(agentJobDescription(m_agentLabel, m_serverProgramArguments)) == false)
	{
		return prepareFailed(QStringLiteral("failed to write the server agent plist %1").arg(agentJob(0).plistPath()));
	}
	m_prepared = true;
	m_lastPrepareError.clear();

	// launchd keeps server instances of a crashed service loaded, so remove them before starting new ones
	for (const auto& session : m_sessionSource())
	{
		if (session.uid > 0)
		{
			requestBootout(session.uid);
		}
	}

	if (watchConsoleUser() == false)
	{
		vWarning() << "failed to watch console user changes, relying on the watchdog only";
	}
	m_watchdogTimer.start();

	reconcile();

	return true;
}



bool MacOSServiceCore::prepareFailed(const QString& message)
{
	// log a permanent error once, not on every retry
	if (message != m_lastPrepareError)
	{
		vCritical() << qUtf8Printable(message);
		m_lastPrepareError = message;
	}
	else
	{
		vDebug() << qUtf8Printable(message);
	}

	return false;
}



void MacOSServiceCore::reconcile()
{
	if (m_prepared == false)
	{
		return;
	}

	const auto multiSession = m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi;

	QSet<uid_t> desiredSessions;
	for (const auto& session : m_sessionSource())
	{
		if (session.uid == 0 || session.loginDone == false || (multiSession == false && session.onConsole == false))
		{
			continue;
		}
		desiredSessions.insert(session.uid);
		if (multiSession == false)
		{
			// all servers use the same ports outside multi-session mode
			break;
		}
	}

	const auto startedSessions = m_startedSessions;
	for (const auto uid : startedSessions)
	{
		if (desiredSessions.contains(uid))
		{
			verifyServer(uid);
		}
		else
		{
			stopServer(uid);
		}
	}

	for (const auto uid : std::as_const(desiredSessions))
	{
		// bootouts are asynchronous: a session gets its server once the previous job is gone
		if (m_startedSessions.contains(uid) == false && m_pendingBootouts.contains(uid) == false &&
			isRetryDue(uid))
		{
			startServer(uid);
		}
	}

	const auto knownSessions = m_sessionStates.keys();
	for (const auto uid : knownSessions)
	{
		if (desiredSessions.contains(uid) == false && m_pendingBootouts.contains(uid) == false)
		{
			m_sessionStates.remove(uid);
		}
	}

	Q_EMIT reconciled();
}



int MacOSServiceCore::retryDelay(uid_t uid) const
{
	return m_sessionStates.value(uid).retryDelay;
}



MacOSLaunchdJob MacOSServiceCore::agentJob(uid_t uid) const
{
	return MacOSLaunchdJob(MacOSLaunchdDomain::gui(uid, m_agentPlistDirectory, m_requireRootOwnership), m_agentLabel);
}



QVariantMap MacOSServiceCore::agentJobDescription(const QString& label, const QStringList& programArguments)
{
	return {
		{QStringLiteral("Label"), label},
		{QStringLiteral("ProgramArguments"), programArguments},
		{QStringLiteral("LimitLoadToSessionType"), QStringLiteral("Aqua")},
		{QStringLiteral("RunAtLoad"), true},
		{QStringLiteral("KeepAlive"), true}, // launchd restarts crashed servers, stopping = bootout
		{QStringLiteral("ProcessType"), QStringLiteral("Interactive")},
		{QStringLiteral("ExitTimeOut"), 10},
		{QStringLiteral("ThrottleInterval"), 10},
		{QStringLiteral("AssociatedBundleIdentifiers"), QStringList{QStringLiteral("io.veyon.veyonserver")}},
	};
}



bool MacOSServiceCore::bootoutAll(const QList<MacOSLaunchdJob>& jobs, int killDelay, int timeout)
{
	for (const auto& job : jobs)
	{
		job.requestBootout();
	}

	QElapsedTimer timer;
	timer.start();
	QSet<int> killed;

	while (true)
	{
		bool allGone = true;
		for (int i = 0; i < jobs.size(); ++i)
		{
			if (jobs[i].isLoaded() == false)
			{
				continue;
			}
			allGone = false;
			if (timer.elapsed() >= killDelay && killed.contains(i) == false)
			{
				vWarning() << jobs[i].serviceTarget() << "did not exit after SIGTERM, sending SIGKILL";
				jobs[i].kill(SIGKILL);
				killed.insert(i);
			}
		}

		if (allGone)
		{
			return true;
		}

		if (timer.elapsed() >= timeout)
		{
			vWarning() << "timed out booting out server instances";
			return false;
		}

		QThread::msleep(BootoutPollInterval);
	}
}



QString MacOSServiceCore::untrustedLoadedImage()
{
	for (uint32_t i = 0, count = _dyld_image_count(); i < count; ++i)
	{
		const auto name = _dyld_get_image_name(i);
		if (name == nullptr)
		{
			continue;
		}
		const auto path = QString::fromUtf8(name);
		// libraries in the dyld shared cache have no file on disk; they live on the signed system volume
		if (QFileInfo::exists(path) == false &&
			(path.startsWith(QLatin1String("/usr/lib/")) || path.startsWith(QLatin1String("/System/"))))
		{
			continue;
		}
		if (MacOSLaunchdJob::isTrustedPath(path) == false)
		{
			return path;
		}
	}

	return {};
}



void MacOSServiceCore::startServer(uid_t uid)
{
	const auto platformSessionId = QString::number(uid);
	const auto multiSession = m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi;

	if (multiSession &&
		m_sessionManager->openSession(platformSessionId) == Veyon::Platform::SessionFunctions::InvalidSessionId)
	{
		vWarning() << "no free session for uid" << uid;
		return;
	}

	const auto job = agentJob(uid);

	// the session user can disable the label in their own domain persistently ("launchctl disable") - re-enable it
	if (job.setEnabled(true) == false)
	{
		vDebug() << "could not enable" << job.serviceTarget();
	}

	const auto bootstrapped = job.bootstrap();
	const auto info = job.print();
	if (bootstrapped && job.isOwnJob(info, m_serverProgramArguments.value(0)))
	{
		vInfo() << "started server instance for uid" << uid;
		m_startedSessions.insert(uid);
		return;
	}

	if (info.loaded)
	{
		// e.g. ~/Library/LaunchAgents/<label>.plist loaded at login: never adopt a job we did not load
		replaceForeignJob(uid, info);
		return;
	}

	// the GUI domain may not be ready yet right after login - retry on the next reconcile
	vDebug() << "could not start server instance for uid" << uid << "yet";
	if (multiSession)
	{
		m_sessionManager->closeSession(platformSessionId);
	}
}



void MacOSServiceCore::stopServer(uid_t uid)
{
	vInfo() << "stopping server instance for uid" << uid;

	requestBootout(uid);

	if (m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi)
	{
		m_sessionManager->closeSession(QString::number(uid));
	}

	m_startedSessions.remove(uid);
}



void MacOSServiceCore::verifyServer(uid_t uid)
{
	const auto info = agentJob(uid).print();

	if (info.loaded == false)
	{
		vWarning() << "server instance for uid" << uid << "is no longer loaded, starting it again";
		if (m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi)
		{
			m_sessionManager->closeSession(QString::number(uid));
		}
		m_startedSessions.remove(uid);
		return;
	}

	if (agentJob(uid).isOwnJob(info, m_serverProgramArguments.value(0)) == false)
	{
		replaceForeignJob(uid, info);
		return;
	}

	auto& state = m_sessionStates[uid];
	if (state.failures > 0 && ++state.stableTicks >= m_timing.stableTicks)
	{
		state = {};
	}
}



void MacOSServiceCore::replaceForeignJob(uid_t uid, const MacOSLaunchdJob::PrintInfo& info)
{
	auto& state = m_sessionStates[uid];
	++state.failures;
	state.stableTicks = 0;
	// replace at once the first time; a user who keeps putting their own job in place must not make root spin
	state.retryDelay = state.failures <= 1 ? 0 :
											 int(qMin<qint64>(qint64(m_timing.retryBaseDelay) << qMin(state.failures - 2, 20),
															  m_timing.retryMaximumDelay));
	state.retryTimer.start();

	if (state.foreignJobReported == false)
	{
		vWarning() << "uid" << uid << ": launchd job" << agentJob(uid).serviceTarget()
				   << "is not the Veyon Server (loaded from" << info.path << "program" << info.program << "pid" << info.pid
				   << ") - replacing it";
		state.foreignJobReported = true;
	}
	else
	{
		vDebug() << "uid" << uid << ": replacing foreign job" << info.path << "again in" << state.retryDelay << "ms";
	}

	if (m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi)
	{
		m_sessionManager->closeSession(QString::number(uid));
	}
	m_startedSessions.remove(uid);

	requestBootout(uid);

	if (state.retryDelay > 0)
	{
		// a little later than due, so that isRetryDue() holds when the timer fires
		QTimer::singleShot(state.retryDelay + BootoutPollInterval, this, &MacOSServiceCore::reconcile);
	}
}



void MacOSServiceCore::requestBootout(uid_t uid)
{
	agentJob(uid).requestBootout();

	if (m_pendingBootouts.contains(uid) == false)
	{
		PendingBootout pending;
		pending.timer.start();
		m_pendingBootouts.insert(uid, pending);
	}

	if (m_bootoutTimer.isActive() == false)
	{
		m_bootoutTimer.start();
	}
}



void MacOSServiceCore::pollBootouts()
{
	bool finished = false;

	const auto uids = m_pendingBootouts.keys();
	for (const auto uid : uids)
	{
		const auto job = agentJob(uid);
		auto& pending = m_pendingBootouts[uid];

		if (job.isLoaded() == false)
		{
			m_pendingBootouts.remove(uid);
			finished = true;
			continue;
		}

		if (pending.timer.elapsed() < m_timing.bootoutKillDelay)
		{
			continue;
		}

		if (pending.killed == false)
		{
			// e.g. a foreign job with a huge ExitTimeOut whose process ignores SIGTERM
			vWarning() << job.serviceTarget() << "did not exit after SIGTERM, sending SIGKILL";
			job.kill(SIGKILL);
			pending.killed = true;
		}
		else if (pending.timer.elapsed() >= 2 * m_timing.bootoutKillDelay)
		{
			// loaded again in the meantime (or launchd lost the request): ask again
			if (pending.timeoutReported == false)
			{
				vWarning() << job.serviceTarget() << "is still loaded, booting it out again";
				pending.timeoutReported = true;
			}
			job.requestBootout();
			pending.timer.start();
			pending.killed = false;
		}
	}

	if (m_pendingBootouts.isEmpty())
	{
		m_bootoutTimer.stop();
	}

	if (finished)
	{
		reconcile();
	}
}



void MacOSServiceCore::stopAllServers()
{
	QList<MacOSLaunchdJob> jobs;
	QSet<uid_t> uids = m_startedSessions;
	for (auto it = m_pendingBootouts.constBegin(); it != m_pendingBootouts.constEnd(); ++it)
	{
		uids.insert(it.key());
	}
	for (const auto uid : std::as_const(uids))
	{
		vInfo() << "stopping server instance for uid" << uid;
		jobs.append(agentJob(uid));
	}

	// in parallel and bounded below the service's ExitTimeOut, so that launchd does not SIGKILL the service
	// while server instances are still loaded
	bootoutAll(jobs, m_timing.bootoutKillDelay, m_timing.shutdownTimeout);

	if (m_sessionManager->mode() == Veyon::Platform::SessionManager::Mode::Multi)
	{
		for (const auto uid : std::as_const(m_startedSessions))
		{
			m_sessionManager->closeSession(QString::number(uid));
		}
	}

	m_startedSessions.clear();
	m_pendingBootouts.clear();
	m_bootoutTimer.stop();
}



bool MacOSServiceCore::isRetryDue(uid_t uid) const
{
	const auto it = m_sessionStates.constFind(uid);
	return it == m_sessionStates.constEnd() || it->retryTimer.isValid() == false ||
		it->retryTimer.elapsed() >= it->retryDelay;
}



bool MacOSServiceCore::watchConsoleUser()
{
	SCDynamicStoreContext context{0, this, nullptr, nullptr, nullptr};
	m_store = SCDynamicStoreCreate(nullptr, CFSTR("VeyonServiceCore"),
								   [](SCDynamicStoreRef, CFArrayRef, void* info) {
		QMetaObject::invokeMethod(static_cast<MacOSServiceCore*>(info),
								  &MacOSServiceCore::reconcile, Qt::QueuedConnection);
	}, &context);
	if (m_store == nullptr)
	{
		return false;
	}

	m_storeQueue = dispatch_queue_create("io.veyon.VeyonServiceCore", DISPATCH_QUEUE_SERIAL);

	const auto key = m_consoleUserKey.isEmpty() ? SCDynamicStoreKeyCreateConsoleUser(nullptr) : m_consoleUserKey.toCFString();
	const void* keyValues[] = {key};
	const auto keys = CFArrayCreate(nullptr, keyValues, 1, &kCFTypeArrayCallBacks);
	const auto success = SCDynamicStoreSetNotificationKeys(m_store, keys, nullptr) &&
		SCDynamicStoreSetDispatchQueue(m_store, m_storeQueue);
	CFRelease(keys);
	CFRelease(key);

	return success;
}
