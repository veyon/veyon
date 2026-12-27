// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QSet>

#include "AuthenticationLimiter.h"
#include "LinuxLogind.h"
#include "ServiceDataManager.h"
#include "SessionManager.h"
#include "VeyonCore.h"

#include <sys/types.h>

class LinuxServerProcess;

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT LinuxServiceCore : public QObject
{
	Q_OBJECT
public:
	explicit LinuxServiceCore(QObject* parent = nullptr);
	~LinuxServiceCore() override;

	void run();

private Q_SLOTS:
	void startServer(const QString& login1SessionId, const QDBusObjectPath& sessionObjectPath);
	void stopServer(const QString& login1SessionId, const QDBusObjectPath& sessionObjectPath);

private:
	static constexpr auto LoginManagerReconnectInterval = 3000;
	static constexpr auto SessionEnvironmentProbingInterval = 1000;
	static constexpr auto SessionStateProbingInterval = 1000;
	static constexpr auto ServerRestartInterval = 5000;
	static constexpr auto ServerWatchdogInterval = 10000;

	void connectToLoginManager();
	void startServers();
	void startServer(const QString& sessionPath);
	void deferServerStart(const QString& sessionPath, int delay);
	void retryServerStart(const QString& sessionPath);
	void stopServer(const QString& sessionPath);
	void stopAllServers();

	void checkSessionState(const QString& sessionPath);

	LinuxLogind::DBusInterfacePointer m_loginManager{LinuxLogind::systemdLoginManager()};
	QMap<QString, LinuxServerProcess*> m_serverProcesses;
	QStringList m_deferredServerSessions;
	QSet<QString> m_sessionsWithUnknownState;
	QSet<QString> m_sessionsWithPendingStateRecheck;

	// limits the password checks of the server IPC (02-ipc.md §6b)
	const std::shared_ptr<AuthenticationLimiter> m_authenticationLimiter{AuthenticationLimiter::create()};

	ServiceDataManager m_dataManager{};
	Veyon::Platform::SessionManager m_sessionManager{};
};
