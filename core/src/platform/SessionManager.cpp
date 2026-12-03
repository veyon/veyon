// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutexLocker>

#include "SessionManager.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"


namespace Veyon::Platform {

SessionManager::SessionManager(QObject* parent) :
	QThread(parent),
	m_mode(VeyonCore::config().multiSessionModeEnabled() ? Mode::Multi :
			   VeyonCore::config().activeSessionModeEnabled() ?
														   Mode::Active :
														   Mode::Local),
	m_maximumSessionCount(VeyonCore::config().maximumSessionCount())
{
	vDebug();

	start();
}



SessionManager::~SessionManager()
{
	vDebug();

	quit();
	wait();
}



void SessionManager::run()
{
	if (mode() == Mode::Multi)
	{
		auto server = new QLocalServer;
		server->setSocketOptions(QLocalServer::WorldAccessOption);
#ifdef Q_OS_MACOS
		// a socket left behind by a crashed service would make listen() fail
		QLocalServer::removeServer(serverName());
#endif
		if (server->listen(serverName()) == false)
		{
			vWarning() << "could not listen on" << serverName() << ":" << server->errorString();
		}

		connect(server, &QLocalServer::newConnection, server, [this, server]() {
			auto connection = server->nextPendingConnection();
			connect(connection, &QLocalSocket::disconnected, connection, &QLocalSocket::deleteLater);

			m_mutex.lock();
			VariantArrayMessage(connection).write(m_sessions).send();
			m_mutex.unlock();

			connection->flush();
			connection->disconnectFromServer();
		});
	}

	QThread::run();
}

SessionManager::SessionId SessionManager::openSession(const PlatformSessionId& platformSessionId)
{
	QMutexLocker l(&m_mutex);

	const auto sessionIds = m_sessions.values();

	for (SessionId i = 0; i < m_maximumSessionCount; ++i)
	{
		if (sessionIds.contains(i) == false)
		{
			vDebug() << "Opening session" << i << "for platform session" << platformSessionId;
			m_sessions[platformSessionId] = i;

			return i;
		}
	}

	vWarning() << "Failed to allocate session for platform session" << platformSessionId;

	return SessionFunctions::InvalidSessionId;
}



void SessionManager::closeSession(const PlatformSessionId& platformSessionId)
{
	QMutexLocker l(&m_mutex);

	const auto closedSessionId = m_sessions.take(platformSessionId).toInt();

	vDebug() << "Closing session" << closedSessionId << "for platform session" << platformSessionId;
}



SessionManager::SessionId SessionManager::sessionId(const PlatformSessionId& platformSessionId)
{
	QMutexLocker l(&m_mutex);

	return m_sessions.value(platformSessionId, SessionFunctions::InvalidSessionId).toInt();
}



SessionManager::SessionId SessionManager::resolveSessionId(const PlatformSessionId& platformSessionId)
{
	if (VeyonCore::component() == VeyonCore::Component::Service)
	{
		return SessionFunctions::DefaultSessionId;
	}

	QLocalSocket socket;
	socket.connectToServer(serverName(), QLocalSocket::ReadOnly);
	if (socket.waitForConnected(ServerConnectTimeout) == false)
	{
		if (VeyonCore::component() != VeyonCore::Component::CLI &&
			VeyonCore::component() != VeyonCore::Component::Configurator)
		{
			vCritical() << "could not read session map";
		}

		return SessionFunctions::InvalidSessionId;
	}

	if (waitForMessage(&socket))
	{
		VariantArrayMessage message(&socket);
		message.receive();
		return message.read().toMap().value(platformSessionId, SessionFunctions::InvalidSessionId).toInt();
	}

	vCritical() << "could not receive session map";

	return SessionFunctions::InvalidSessionId;
}



bool SessionManager::waitForMessage(QLocalSocket* socket)
{
	// wait for acknowledge
	QElapsedTimer messageTimeoutTimer;
	messageTimeoutTimer.start();

	VariantArrayMessage inMessage(socket);
	while (messageTimeoutTimer.elapsed() < MessageReadTimeout &&
		   inMessage.isReadyForReceive() == false)
	{
		socket->waitForReadyRead(SocketWaitTimeout);
	}

	return inMessage.isReadyForReceive();
}

} // namespace Veyon::Platform
