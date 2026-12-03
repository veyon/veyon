// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QTimer>

#include "MacOSLaunchd.h"
#include "MacOSSessions.h"

#include <dispatch/dispatch.h>
#include <functional>
#include <memory>

namespace Veyon::Platform {
class SessionManager;
}

typedef const struct __SCDynamicStore* SCDynamicStoreRef;

// supervisor in veyon-service: bootstraps the server agent into the GUI domain of each session that should have a
// server instance and boots it out again when the session ends; launchd supervises the processes themselves
class VEYON_CORE_EXPORT MacOSServiceCore : public QObject
{
	Q_OBJECT
public:
	using GuiSession = MacOSSessions::GuiSession;
	using SessionSource = std::function<QList<GuiSession>()>;

	static constexpr auto DefaultAgentPlistDirectory = "/Library/Application Support/Veyon";
	static constexpr auto DefaultAgentLabel = "io.veyon.veyon-server";

	struct Timing
	{
		int watchdogInterval{10000};
		int bootoutKillDelay{10000}; // SIGKILL a job that is still loaded this long after its bootout
		int shutdownTimeout{20000};	 // below the service's ExitTimeOut (30 s)
		int retryBaseDelay{10000};	 // back-off after a foreign job was replaced (doubled every time)
		int retryMaximumDelay{600000};
		int prepareRetryInterval{300000}; // configuration errors (server missing/untrusted)
		int stableTicks{6};				  // watchdog ticks with our own job before the back-off is reset
	};

	explicit MacOSServiceCore(const SessionSource& sessionSource = &MacOSSessions::guiSessions,
							  const QString& agentPlistDirectory = QString::fromLatin1(DefaultAgentPlistDirectory),
							  const QString& agentLabel = QString::fromLatin1(DefaultAgentLabel),
							  const QStringList& serverProgramArguments = {},
							  QObject* parent = nullptr);
	~MacOSServiceCore() override;

	// before prepare()
	void setTiming(const Timing& timing);
	void setConsoleUserKeyForTesting(const QString& key);

	// prepares and runs the event loop; stays up idle (retrying) on configuration errors instead of exiting into
	// a KeepAlive restart loop
	void run();

	bool prepare();
	void reconcile();

	const QSet<uid_t>& startedSessions() const
	{
		return m_startedSessions;
	}

	bool hasPendingBootout(uid_t uid) const
	{
		return m_pendingBootouts.contains(uid);
	}

	bool isWatchingConsoleUser() const
	{
		return m_store != nullptr;
	}

	int retryDelay(uid_t uid) const;

	MacOSLaunchdJob agentJob(uid_t uid) const;

	static QVariantMap agentJobDescription(const QString& label, const QStringList& programArguments);

	// boots out all jobs at once and waits until they are gone; jobs still loaded after killDelay get SIGKILL
	static bool bootoutAll(const QList<MacOSLaunchdJob>& jobs, int killDelay, int timeout);

	// first image loaded into this process which violates the path trust rule (empty if none)
	static QString untrustedLoadedImage();

Q_SIGNALS:
	void reconciled();

private:
	static constexpr auto BootoutPollInterval = 200;

	struct SessionState
	{
		int failures{0};
		int stableTicks{0};
		bool foreignJobReported{false};
		QElapsedTimer retryTimer{};
		int retryDelay{0};
	};

	struct PendingBootout
	{
		QElapsedTimer timer{};
		bool killed{false};
		bool timeoutReported{false};
	};

	bool prepareFailed(const QString& message);

	void startServer(uid_t uid);
	void stopServer(uid_t uid);
	void verifyServer(uid_t uid);
	void replaceForeignJob(uid_t uid, const MacOSLaunchdJob::PrintInfo& info);
	void requestBootout(uid_t uid);
	void pollBootouts();
	void stopAllServers();

	bool isRetryDue(uid_t uid) const;

	bool watchConsoleUser();

	const SessionSource m_sessionSource;
	const QString m_agentPlistDirectory;
	const QString m_agentLabel;
	QStringList m_serverProgramArguments;
	const bool m_requireRootOwnership;
	Timing m_timing{};
	QString m_consoleUserKey;

	const std::unique_ptr<Veyon::Platform::SessionManager> m_sessionManager;
	QTimer m_watchdogTimer{};
	QTimer m_bootoutTimer{};
	QTimer m_prepareTimer{};
	QString m_lastPrepareError;

	SCDynamicStoreRef m_store{nullptr};
	dispatch_queue_t m_storeQueue{nullptr};

	QSet<uid_t> m_startedSessions;
	QHash<uid_t, SessionState> m_sessionStates;
	QHash<uid_t, PendingBootout> m_pendingBootouts;
	bool m_prepared{false};
};
