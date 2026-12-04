// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcess>
#include <QTimer>

#include "SecureBuffer.h"
#include "VeyonCore.h"

#include <functional>
#include <optional>
#include <sys/types.h>

// one session server, started by veyon-service in the GUI login session of a user through MacOSServerLauncher
class VEYON_CORE_EXPORT MacOSServerProcess : public QObject
{
	Q_OBJECT
public:
	// called once the server's process ID is known and verified (before the server runs): registers it with the
	// IPC endpoint and returns the credentials line for the server's stdin; std::nullopt cancels the start
	using CredentialsProvider = std::function<std::optional<Veyon::Crypto::SecureBuffer>(pid_t serverProcessId)>;

	MacOSServerProcess(uid_t userId, const QString& serverPath, const QString& helperPath,
					   const QStringList& serverArguments = {}, QObject* parent = nullptr);
	~MacOSServerProcess() override;

	void start(const CredentialsProvider& credentialsProvider);

	// SIGTERM, SIGKILL after terminateTimeout; blocks until the server is gone (or killTimeout passed after SIGKILL)
	void stop(int terminateTimeout = DefaultTerminateTimeout);

	// asynchronous stop(): SIGTERM now, SIGKILL after terminateTimeout if still running; finished() follows
	void terminate(int terminateTimeout = DefaultTerminateTimeout);

	// the steps of stop() for stopping several servers at once
	void requestStop();
	bool waitForStopped(int timeout);
	void kill();

	bool isRunning() const;

	uid_t userId() const
	{
		return m_userId;
	}

	// valid once the start has been confirmed
	pid_t serverProcessId() const
	{
		return m_serverProcessId;
	}

	static constexpr int DefaultTerminateTimeout = 9000; // the server leaves on its own after 8 s (VncServer)
	static constexpr int KillTimeout = 3000;

Q_SIGNALS:
	// the server (or a start that did not get as far as the server) has ended
	void finished();

private:
	static constexpr int ExitPollInterval = 1000;
	// for launchctl and the helper to report the process ID
	static constexpr int StartTimeout = 30000;
	static constexpr int WaitInterval = 100;

	void readLauncherOutput();
	void confirmStart(pid_t processId);
	void cancelStart(const char* reason);
	void handleLauncherFinished();
	void checkServerExited();
	bool isServerAlive() const;

	const uid_t m_userId;
	const QString m_serverPath;
	const QString m_helperPath;
	const QStringList m_serverArguments;

	QProcess m_launcher{};
	QTimer m_exitPollTimer{};
	QTimer m_startTimer{};
	CredentialsProvider m_credentialsProvider{};
	QByteArray m_launcherOutput{};
	pid_t m_serverProcessId{-1};
	quint64 m_serverStartTime{0}; // with the process ID it identifies the server after the launcher exited
	bool m_startCancelled{false};
};
