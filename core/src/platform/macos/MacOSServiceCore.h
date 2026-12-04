// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QTimer>

#include "AuthenticationLimiter.h"
#include "MacOSSessions.h"
#include "ServiceDataManager.h"
#include "SessionManager.h"

#include <dispatch/dispatch.h>
#include <functional>
#include <map>
#include <memory>

class MacOSServerProcess;

typedef const struct __SCDynamicStore* SCDynamicStoreRef;

// supervisor in veyon-service: starts a session server in the GUI login session of each user that should have
// one (MacOSServerLauncher), hands it the IPC credentials over stdin, restarts it when it exits and stops it
// when the session ends, like LinuxServiceCore and WindowsServiceCore
class VEYON_CORE_EXPORT MacOSServiceCore : public QObject
{
	Q_OBJECT
public:
	using GuiSession = MacOSSessions::GuiSession;
	using SessionSource = std::function<QList<GuiSession>()>;

	explicit MacOSServiceCore(const SessionSource& sessionSource = &MacOSSessions::guiSessions,
							  QObject* parent = nullptr);
	~MacOSServiceCore() override;

	// prepares and runs the event loop; stays up idle (retrying) on configuration errors instead of exiting into
	// a KeepAlive restart loop
	void run();

	bool prepare();
	void reconcile();

	// users whose GUI login session should have a server: outside multi-session mode all servers use the same
	// ports, so only the session on the console gets one
	static QList<uid_t> desiredSessions(const QList<GuiSession>& sessions, bool multiSession);

	// first image loaded into this process which violates the path trust rule (empty if none)
	static QString untrustedLoadedImage();

	// ServiceIpcCommandHandler::Authenticator: OpenDirectory in a worker thread
	static void authenticate(const QString& username, Veyon::Crypto::SecureBuffer&& password, QObject* context,
							 const ServiceIpcCommandHandler::AuthenticationResultHandler& resultHandler);

private:
	static constexpr int ServerRestartInterval = 5000;
	static constexpr int WatchdogInterval = 10000;
	static constexpr int PrepareRetryInterval = 300000; // configuration errors (server missing/untrusted)

	struct Server
	{
		MacOSServerProcess* process{nullptr};
		int sessionId{-1};
		QString endpointName{};
		Veyon::Crypto::SecureBuffer credentialsLine{};
		QElapsedTimer exitTimer{}; // valid while waiting for the restart
	};

	bool prepareFailed(const QString& message);

	void startServer(uid_t userId);
	void launchServer(uid_t userId);
	void handleServerExit(uid_t userId);
	void stopServers(const QList<uid_t>& userIds);
	void stopAllServers();
	void removeIpcEndpoint(Server& server);

	bool watchConsoleUser();

	const SessionSource m_sessionSource;
	QString m_serverPath;
	QString m_helperPath;

	QTimer m_watchdogTimer{};
	QTimer m_prepareTimer{};
	QString m_lastPrepareError;
	QString m_lastTlsHostKeyRefusal;
	bool m_prepared{false};

	SCDynamicStoreRef m_store{nullptr};
	dispatch_queue_t m_storeQueue{nullptr};

	std::map<uid_t, Server> m_servers;

	// limits the password checks of the server IPC (02-ipc.md §6b)
	const std::shared_ptr<AuthenticationLimiter> m_authenticationLimiter{AuthenticationLimiter::create()};

	ServiceDataManager m_dataManager{};
	Veyon::Platform::SessionManager m_sessionManager{};
};
