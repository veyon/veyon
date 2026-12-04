// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QtConcurrent>

#include "MacOSFileTrust.h"
#include "MacOSLaunchd.h"
#include "MacOSServerLauncher.h"
#include "MacOSServerProcess.h"
#include "MacOSServiceCore.h"
#include "MacOSUserNative.h"
#include "Paths.h"

#include <SystemConfiguration/SystemConfiguration.h>
#include <mach-o/dyld.h>
#include <unistd.h>


MacOSServiceCore::MacOSServiceCore(const SessionSource& sessionSource, QObject* parent) :
	QObject(parent),
	m_sessionSource(sessionSource)
{
	m_watchdogTimer.setInterval(WatchdogInterval);
	connect(&m_watchdogTimer, &QTimer::timeout, this, &MacOSServiceCore::reconcile);

	connect(&m_prepareTimer, &QTimer::timeout, this, [this]() {
		if (prepare())
		{
			m_prepareTimer.stop();
		}
	});

	connect(&m_dataManager, &ServiceDataManager::serverEndpointFailed, this, [this](const QString& endpointName) {
		for (auto& [userId, server] : m_servers)
		{
			if (server.endpointName == endpointName && server.process)
			{
				// restarted with a new endpoint through the regular supervision
				vCritical() << "IPC endpoint of server for uid" << userId << "failed - stopping server";
				// without blocking the other sessions, restarted when it has exited
				server.process->terminate();
				break;
			}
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
}



void MacOSServiceCore::run()
{
	if (prepare() == false)
	{
		// a configuration error does not go away by restarting: stay up idle and check again from time to time
		// instead of exiting into a KeepAlive restart loop
		vWarning() << "not starting any server instances, retrying every" << PrepareRetryInterval / 1000 << "s";
		m_prepareTimer.start(PrepareRetryInterval);
	}

	QCoreApplication::exec();
}



bool MacOSServiceCore::prepare()
{
	if (m_prepared)
	{
		return true;
	}

	const auto configuredServer = VeyonCore::paths().serverFilePath();
	const auto serverPath = QFileInfo(configuredServer).canonicalFilePath();
	if (serverPath.isEmpty() || QFileInfo(serverPath).isExecutable() == false)
	{
		return prepareFailed(QStringLiteral("server executable \"%1\" not found").arg(configuredServer));
	}

	// the server runs in every session with the user's TCC grants: the binary and everything dyld maps for it
	// must be trusted
	QString reason;
	if (MacOSFileTrust::isTrustedExecutable(serverPath, &reason) == false)
	{
		return prepareFailed(QStringLiteral("refusing to run untrusted server executable \"%1\": %2").arg(serverPath, reason));
	}

	// this executable runs as the helper of MacOSServerLauncher (as root in the user's GUI session)
	const auto helperPath = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
	if (geteuid() == 0)
	{
		// this process already runs as root (the initialisers of its libraries ran already, so this is a
		// diagnostic for an installation that bypassed install()): stop if it was started from an untrusted location
		const auto untrustedImage = untrustedLoadedImage();
		if (untrustedImage.isEmpty() == false || MacOSFileTrust::isTrustedExecutable(helperPath, &reason) == false)
		{
			return prepareFailed(QStringLiteral("refusing to run from an untrusted location: %1 %2").arg(untrustedImage, reason));
		}
	}
	else
	{
		return prepareFailed(QStringLiteral("session servers can only be started by veyon-service running as root"));
	}

	m_serverPath = serverPath;
	m_helperPath = helperPath;
	m_prepared = true;
	m_lastPrepareError.clear();

	// session servers send their authentication requests through the IPC (02-ipc.md §6b)
	m_dataManager.setAuthenticator(&MacOSServiceCore::authenticate, m_authenticationLimiter);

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

	const auto desired = desiredSessions(m_sessionSource(),
										 m_sessionManager.mode() == Veyon::Platform::SessionManager::Mode::Multi);

	QList<uid_t> obsolete;
	for (const auto& [userId, server] : m_servers)
	{
		if (desired.contains(userId) == false)
		{
			obsolete.append(userId);
		}
	}
	// first, so that outside multi-session mode the ports are free for the server of the new console user
	stopServers(obsolete);

	for (const auto userId : desired)
	{
		const auto it = m_servers.find(userId);
		if (it == m_servers.end())
		{
			startServer(userId);
		}
		else if (it->second.process->isRunning() == false && it->second.exitTimer.isValid() &&
				 it->second.exitTimer.elapsed() >= ServerRestartInterval)
		{
			vInfo() << "restarting server for uid" << userId;
			launchServer(userId);
		}
	}
}



QList<uid_t> MacOSServiceCore::desiredSessions(const QList<GuiSession>& sessions, bool multiSession)
{
	QList<uid_t> userIds;

	for (const auto& session : sessions)
	{
		if (session.uid == 0 || session.loginDone == false || (multiSession == false && session.onConsole == false) ||
			userIds.contains(session.uid))
		{
			continue;
		}

		userIds.append(session.uid);

		if (multiSession == false)
		{
			break;
		}
	}

	return userIds;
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



void MacOSServiceCore::authenticate(const QString& username, Veyon::Crypto::SecureBuffer&& password,
									QObject* context,
									const ServiceIpcCommandHandler::AuthenticationResultHandler& resultHandler)
{
	using AuthenticationResult = ServiceIpcCommandHandler::AuthenticationResult;

	// the AuthenticationLimiter admits at most MaximumConcurrentAuthentications checks at once
	static QThreadPool threadPool;
	threadPool.setMaxThreadCount(AuthenticationLimiter::MaximumConcurrentAuthentications);

	auto* watcher = new QFutureWatcher<AuthenticationResult>(context);
	QObject::connect(watcher, &QFutureWatcherBase::finished, context, [watcher, resultHandler]() {
		const auto result = watcher->result();
		watcher->deleteLater();
		resultHandler(result);
	});

	const auto sharedPassword = std::make_shared<Veyon::Crypto::SecureBuffer>(std::move(password));
	watcher->setFuture(QtConcurrent::run(&threadPool, [username, sharedPassword]() {
		const auto verification = MacOSUserNative::verifyPassword(username, *sharedPassword);
		sharedPassword->clear();
		switch (verification)
		{
		case MacOSUserNative::PasswordVerification::Verified: return AuthenticationResult::Authenticated;
		case MacOSUserNative::PasswordVerification::Failed: return AuthenticationResult::Failed;
		case MacOSUserNative::PasswordVerification::Error: break;
		}
		// no verdict on the password
		return AuthenticationResult::NoVerdict;
	}));
}



void MacOSServiceCore::startServer(uid_t userId)
{
	const auto sessionId = m_sessionManager.openSession(QString::number(userId));
	if (sessionId == Veyon::Platform::SessionFunctions::InvalidSessionId)
	{
		vWarning() << "no free session for uid" << userId;
		return;
	}

	auto& server = m_servers[userId];
	server.sessionId = sessionId;
	server.process = new MacOSServerProcess(userId, m_serverPath, m_helperPath, {}, this);
	connect(server.process, &MacOSServerProcess::finished, this, [this, userId]() { handleServerExit(userId); });

	vInfo() << "starting server for uid" << userId << "with session ID" << sessionId;

	launchServer(userId);
}



void MacOSServiceCore::launchServer(uid_t userId)
{
	auto& server = m_servers.at(userId);
	server.exitTimer.invalidate();

	removeIpcEndpoint(server);

	IpcServer::PeerPolicy peerPolicy;
	peerPolicy.userId = qint64(userId);
	peerPolicy.socketOwnerUserId = qint64(userId);
	peerPolicy.checkProcessId = true;

	// the server's VeyonCore uses the default session ID unless in multi session mode
	const auto ipcSessionId = m_sessionManager.mode() == Veyon::Platform::SessionManager::Mode::Multi ?
		server.sessionId :
		Veyon::Platform::SessionFunctions::DefaultSessionId;

	// a new endpoint and token for every start, created before the server starts (02 §1); servers only run in
	// sessions with a logged-on user (there is no server at the login window)
	const auto tlsHostKeyRefusal = MacOSServerLauncher::tlsHostKeyRefusal({m_serverPath, m_helperPath});
	if (tlsHostKeyRefusal != m_lastTlsHostKeyRefusal)
	{
		// e.g. development and CI builds, which are not signed with the hardened runtime
		if (tlsHostKeyRefusal.isEmpty() == false)
		{
			vCritical() << qUtf8Printable(tlsHostKeyRefusal);
		}
		m_lastTlsHostKeyRefusal = tlsHostKeyRefusal;
	}

	auto endpoint = m_dataManager.createServerEndpoint(ipcSessionId, QString::number(userId), peerPolicy,
													   []() { return true; }, tlsHostKeyRefusal);
	if (endpoint.has_value() == false)
	{
		vCritical() << "not starting server for uid" << userId << "without IPC endpoint";
		server.exitTimer.start();
		QTimer::singleShot(ServerRestartInterval, this, &MacOSServiceCore::reconcile);
		return;
	}

	server.endpointName = endpoint->name;
	server.credentialsLine = std::move(endpoint->credentialsLine);

	server.process->start([this, userId](pid_t serverProcessId) -> std::optional<Veyon::Crypto::SecureBuffer> {
		const auto it = m_servers.find(userId);
		if (it == m_servers.end() || it->second.endpointName.isEmpty() || it->second.credentialsLine.isEmpty())
		{
			return std::nullopt;
		}

		// the endpoint only accepts this process, so register it before it can read the token
		m_dataManager.setServerProcessId(it->second.endpointName, serverProcessId);
		return std::move(it->second.credentialsLine);
	});
}



void MacOSServiceCore::handleServerExit(uid_t userId)
{
	const auto it = m_servers.find(userId);
	if (it == m_servers.end())
	{
		return;
	}

	vWarning() << "server for uid" << userId << "exited - restarting it in" << ServerRestartInterval << "ms";

	removeIpcEndpoint(it->second);
	it->second.exitTimer.start();

	// a little later than due, so that the restart is due when the timer fires
	QTimer::singleShot(ServerRestartInterval + 100, this, &MacOSServiceCore::reconcile);
}



void MacOSServiceCore::stopServers(const QList<uid_t>& userIds)
{
	// in parallel, so that the time is bounded by the slowest server (below the service's ExitTimeOut of 30 s
	// when stopping all, so that launchd does not SIGKILL the service while servers are still running)
	QList<uid_t> stopping;
	for (const auto userId : userIds)
	{
		const auto it = m_servers.find(userId);
		if (it != m_servers.end())
		{
			vInfo() << "stopping server for uid" << userId;
			it->second.process->disconnect(this);
			it->second.process->requestStop();
			stopping.append(userId);
		}
	}

	QElapsedTimer timer;
	timer.start();
	for (const auto userId : std::as_const(stopping))
	{
		auto* process = m_servers.at(userId).process;
		const auto remaining = qMax(0, MacOSServerProcess::DefaultTerminateTimeout - int(timer.elapsed()));
		if (process->waitForStopped(remaining) == false)
		{
			vWarning() << "server for uid" << userId << "still running - killing it";
			process->kill();
		}
	}

	for (const auto userId : std::as_const(stopping))
	{
		auto& server = m_servers.at(userId);
		server.process->waitForStopped(MacOSServerProcess::KillTimeout);
		delete server.process;
		removeIpcEndpoint(server);
		m_sessionManager.closeSession(QString::number(userId));
		m_servers.erase(userId);
	}
}



void MacOSServiceCore::stopAllServers()
{
	QList<uid_t> userIds;
	for (const auto& [userId, server] : m_servers)
	{
		userIds.append(userId);
	}

	stopServers(userIds);
}



void MacOSServiceCore::removeIpcEndpoint(Server& server)
{
	server.credentialsLine.clear();

	if (server.endpointName.isEmpty() == false)
	{
		m_dataManager.removeServerEndpoint(server.endpointName);
		server.endpointName.clear();
	}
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

	const auto key = SCDynamicStoreKeyCreateConsoleUser(nullptr);
	const void* keyValues[] = {key};
	const auto keys = CFArrayCreate(nullptr, keyValues, 1, &kCFTypeArrayCallBacks);
	const auto success = SCDynamicStoreSetNotificationKeys(m_store, keys, nullptr) &&
		SCDynamicStoreSetDispatchQueue(m_store, m_storeQueue);
	CFRelease(keys);
	CFRelease(key);

	return success;
}
