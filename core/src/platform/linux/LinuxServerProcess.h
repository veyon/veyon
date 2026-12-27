// SPDX-FileCopyrightText: 2021-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "LinuxLogind.h"
#include "LinuxUserAccounts.h"
#include "LinuxUserProcess.h"
#include "SecureBuffer.h"
#include "VeyonCore.h"

class ServiceDataManager;

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT LinuxServerProcess : public LinuxUserProcess
{
	Q_OBJECT
public:
	explicit LinuxServerProcess(const QProcessEnvironment& processEnvironment,
								const QString& sessionPath, int sessionId,
								LinuxUserAccounts::UserId sessionUserId,
								LinuxLogind::Type sessionType,
								ServiceDataManager& dataManager,
								QObject* parent = nullptr);
	~LinuxServerProcess() override;

	// false if the server could not be started at all, i.e. no state change will follow
	[[nodiscard]] bool start();
	void stop();

	LinuxUserAccounts::UserId sessionUserId() const
	{
		return m_sessionUserId;
	}

	const QString& ipcEndpointName() const
	{
		return m_ipcEndpointName;
	}

private:
	bool createIpcEndpoint(LinuxUserAccounts::UserId serverUserId, const QString& tlsHostKeyRefusal);
	void removeIpcEndpoint();
	void sendIpcCredentials();

	bool hasDesktopPortalRegistry();
	static QString nonDumpableFromExecFailure();
	[[nodiscard]] bool startInSystemdScope(const QString& systemdRun);
	// whether the process is gone (and reaped if it was a child of this process)
	static bool waitForExit(pid_t pid, int timeout);

	static constexpr auto ServerShutdownTimeout = 1000;
	static constexpr auto ServerTerminateTimeout = 3000;
	static constexpr auto ServerKillTimeout = 3000;
	static constexpr auto ServerWaitSleepInterval = 20;
	static constexpr auto PortalProbeTimeout = 3000;
	static constexpr auto MaximumPortalProbeFailures = 3;

	const QString m_sessionPath;
	int m_sessionId;
	const LinuxLogind::Type m_sessionType;
	LinuxUserAccounts::UserId m_sessionUserId{LinuxUserAccounts::InvalidUserId};
	// as determined by veyon-service, before LinuxSessionEnvironment::forServer()
	QProcessEnvironment m_sessionEnvironment;
	ServiceDataManager& m_dataManager;

	// a server which was started and not stopped by stop() yet
	bool m_started{false};
	// result of the portal probe, which is not repeated for every restart of the server
	std::optional<bool> m_hasDesktopPortalRegistry;
	int m_portalProbeFailures{0};

	QString m_ipcEndpointName;
	Veyon::Crypto::SecureBuffer m_ipcCredentialsLine;
};
