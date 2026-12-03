// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>
#include <QThread>

#include "SessionFunctions.h"
#include "VeyonCore.h"

class QLocalSocket;

namespace Veyon::Platform {

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT SessionManager : public QThread
{
	Q_OBJECT
public:
	enum class Mode {
		Local,
		Active,
		Multi
	};
	Q_ENUM(Mode)

	using SessionId = SessionFunctions::SessionId;
	using PlatformSessionId = QString;

	SessionManager(QObject* parent = nullptr);
	~SessionManager() override;

	SessionId openSession(const PlatformSessionId& platformSessionId);
	void closeSession(const PlatformSessionId& platformSessionId);

	static SessionId resolveSessionId(const PlatformSessionId& platformSessionId);

	// session ID of an open session, InvalidSessionId if not open
	SessionId sessionId(const PlatformSessionId& platformSessionId);

	Mode mode() const
	{
		return m_mode;
	}

	int maximumSessionCount() const
	{
		return m_maximumSessionCount;
	}

	using SessionMap = QMap<PlatformSessionId, SessionId>;

protected:
	void run() override;

private:
	static constexpr auto ServerConnectTimeout = 5000;
	static constexpr auto SocketWaitTimeout = 1000;
	static constexpr auto MessageReadTimeout = 10000;

	static QString serverName()
	{
#ifdef Q_OS_MACOS
		// QLocalServer places relative names in the per-user temporary directory on macOS, so use a fixed
		// path in /var/run (writable by root only) which is the same for the service and all session users
		return QStringLiteral("/var/run/io.veyon.VeyonSessionManager");
#else
		return QStringLiteral("VeyonSessionManager");
#endif
	}

	static bool waitForMessage(QLocalSocket* socket);

	const Mode m_mode;
	const int m_maximumSessionCount;

	QMutex m_mutex;
	QVariantMap m_sessions;
};

} // namespace Veyon::Platform
