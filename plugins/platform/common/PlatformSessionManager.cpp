// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutexLocker>

#include "PlatformSessionManager.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"


#ifdef Q_OS_MACOS
namespace {
QString g_serverNameOverride;
}

void PlatformSessionManager::setServerNameForTesting(const QString& serverName)
{
	g_serverNameOverride = serverName;
}



QString PlatformSessionManager::macServerName()
{
	if (g_serverNameOverride.isEmpty() == false)
	{
		return g_serverNameOverride;
	}

	return QStringLiteral("/var/run/io.veyon.VeyonSessionManager");
}
#endif



PlatformSessionManager::PlatformSessionManager(QObject* parent) :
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



PlatformSessionManager::~PlatformSessionManager()
{
	vDebug();

	quit();
	wait();
}



void PlatformSessionManager::run()
{
	if (mode() == Mode::Multi)
	{
		auto server = new QLocalServer;
		server->setSocketOptions(QLocalServer::WorldAccessOption);
#ifdef Q_OS_MACOS
		QLocalServer::removeServer(serverName());
		if (server->listen(serverName()) == false)
		{
			vWarning() << "could not listen on" << serverName() << ":" << server->errorString();
		}
#else
		server->listen(serverName());
#endif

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

PlatformSessionManager::SessionId PlatformSessionManager::openSession(const PlatformSessionId& platformSessionId)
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

	return PlatformSessionFunctions::InvalidSessionId;
}



void PlatformSessionManager::closeSession(const PlatformSessionId& platformSessionId)
{
	QMutexLocker l(&m_mutex);

	const auto closedSessionId = m_sessions.take(platformSessionId).toInt();

	vDebug() << "Closing session" << closedSessionId << "for platform session" << platformSessionId;
}



PlatformSessionManager::SessionId PlatformSessionManager::resolveSessionId(const PlatformSessionId& platformSessionId)
{
	if (VeyonCore::component() == VeyonCore::Component::Service)
	{
		return PlatformSessionFunctions::DefaultSessionId;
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

		return PlatformSessionFunctions::InvalidSessionId;
	}

	if (waitForMessage(&socket))
	{
		VariantArrayMessage message(&socket);
		message.receive();
		return message.read().toMap().value(platformSessionId, PlatformSessionFunctions::InvalidSessionId).toInt();
	}

	vCritical() << "could not receive session map";

	return PlatformSessionFunctions::InvalidSessionId;
}



bool PlatformSessionManager::waitForMessage(QLocalSocket* socket)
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
