// SPDX-FileCopyrightText: 2021-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcess>

#include "LinuxLogind.h"
#include "LinuxUserAccounts.h"
#include "SecureBuffer.h"
#include "VeyonCore.h"

class ServiceDataManager;

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT LinuxServerProcess : public QProcess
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

	void start();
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
	void setProcessUserId();

	bool createIpcEndpoint(LinuxUserAccounts::UserId serverUserId, const QString& tlsHostKeyRefusal);
	void removeIpcEndpoint();
	void sendIpcCredentials();

	bool hasDesktopPortalRegistry();
	static QString nonDumpableFromExecFailure();
	void startInSystemdScope(const QString& systemdRun);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	void setupChildProcess() override
	{
		if (m_sessionType == LinuxLogind::Type::Wayland)
		{
			setProcessUserId();
		}
	}
#endif

	static constexpr auto ServerShutdownTimeout = 1000;
	static constexpr auto ServerTerminateTimeout = 3000;
	static constexpr auto ServerKillTimeout = 3000;
	static constexpr auto ServerWaitSleepInterval = 100;

	const QString m_sessionPath;
	int m_sessionId;
	const LinuxLogind::Type m_sessionType;
	LinuxUserAccounts::UserId m_sessionUserId{LinuxUserAccounts::InvalidUserId};
	// as determined by veyon-service, before LinuxSessionEnvironment::forServer()
	QProcessEnvironment m_sessionEnvironment;
	ServiceDataManager& m_dataManager;

	QString m_ipcEndpointName;
	Veyon::Crypto::SecureBuffer m_ipcCredentialsLine;
};
