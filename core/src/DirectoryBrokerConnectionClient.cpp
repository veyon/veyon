// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDeadlineTimer>
#include <QHostAddress>
#include <QThread>

#include "ComputerConnection.h"
#include "ComputerController.h"
#include "DirectoryBrokerConnectionClient.h"
#include "DirectoryBrokerLimits.h"
#include "FeatureMessage.h"
#include "VeyonConfiguration.h"


using namespace DirectoryBrokerProtocol;


DirectoryBrokerConnectionClient::DirectoryBrokerConnectionClient(const QString& host, QObject* parent) :
	QObject(parent),
	m_host(host),
	m_isLocalHost(isLocalHost(host)),
	m_requestQueue(new DirectoryBrokerRequestQueue(
		m_pendingRequests, [this](const DirectoryBrokerMessage::Request& request) { sendRequest(request); },
		tr("no reply from the directory broker"), this))
{
	if (m_isLocalHost == false)
	{
		vCritical() << "DirectoryBroker/Host" << host << "is not the local computer - a central directory broker "
														 "requires a verified TLS connection, refusing all directory broker requests";
	}
}



DirectoryBrokerConnectionClient::~DirectoryBrokerConnectionClient()
{
	(void)m_pendingRequests.removeAll();

	m_stateMutex.lock();
	m_connection = nullptr;
	m_stateMutex.unlock();

	if (m_computerController)
	{
		// the VNC connection thread calls updateState() and handleFeatureMessage() directly, so
		// disconnect and stop it synchronously before this object goes away - also at process exit,
		// when the event loop no longer processes the deferred deletion of the connection
		if (const auto connection = m_computerController->connection())
		{
			disconnect(connection, nullptr, this, nullptr);
			if (const auto vncConnection = connection->vncConnection())
			{
				disconnect(vncConnection, nullptr, this, nullptr);
				vncConnection->stop();
				if (vncConnection->wait(ShutdownTimeout) == false)
				{
					vWarning() << "connection thread did not finish in time";
				}
			}
		}

		delete m_computerController;
	}
}



DirectoryBrokerClient::Reply DirectoryBrokerConnectionClient::request(const QString& command, const QVariantMap& arguments)
{
	if (m_isLocalHost == false)
	{
		return DirectoryBrokerMessage::error(0, Error::Unavailable, tr("directory host identity not verified"));
	}

	const QDeadlineTimer deadline(DirectoryBrokerLimits::RequestTimeout);

	if (QThread::currentThread() == thread())
	{
		start();
	}
	else
	{
		QMetaObject::invokeMethod(this, [this]() { start(); }, Qt::QueuedConnection);
	}

	m_stateMutex.lock();
	while (m_state != VncConnection::State::Connected && isFailedState(m_state) == false)
	{
		if (m_stateChanged.wait(&m_stateMutex, deadline) == false)
		{
			break;
		}
	}
	const auto state = m_state;
	const auto connection = m_connection;
	m_stateMutex.unlock();

	if (state != VncConnection::State::Connected || connection == nullptr)
	{
		const auto message = stateErrorMessage(state);
		vWarning() << "directory broker not available:" << message;
		return DirectoryBrokerMessage::error(0, Error::Unavailable, message);
	}

	for (;;)
	{
		const auto requestId = m_pendingRequests.add(command);

		FeatureMessage message{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(DirectoryBrokerMessage::Request{requestId, command, arguments}, message);
		connection->sendFeatureMessage(message);

		const auto reply = m_pendingRequests.wait(requestId, deadline);
		if (reply.has_value() == false)
		{
			vWarning() << "no reply from directory broker for" << command;
			return DirectoryBrokerMessage::error(requestId, Error::Timeout, tr("no reply from the directory broker"));
		}

		// bursts (many pages, MAC address lookups for many computers) exceed the request rate of
		// the connection: retry within the request's deadline
		if (reply->errorCode() == Error::RateLimited && deadline.remainingTime() > RateLimitRetryDelay)
		{
			QThread::msleep(RateLimitRetryDelay);
			continue;
		}

		return *reply;
	}
}



void DirectoryBrokerConnectionClient::requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler)
{
	requestAsync(command, arguments, handler, Priority::Normal);
}



void DirectoryBrokerConnectionClient::raisePriority(const QString& command, const QVariantMap& arguments, Priority priority)
{
	m_requestQueue->raisePriority(command, arguments, priority);
}



void DirectoryBrokerConnectionClient::requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler,
												   Priority priority)
{
	if (m_isLocalHost == false)
	{
		QMetaObject::invokeMethod(this, [handler]() {
			handler(DirectoryBrokerMessage::error(0, Error::Unavailable, tr("directory host identity not verified")));
		}, Qt::QueuedConnection);
		return;
	}

	m_requestQueue->enqueue(command, arguments, handler, priority);

	start();
}



void DirectoryBrokerConnectionClient::start()
{
	QMutexLocker locker(&m_stateMutex);

	if (m_started)
	{
		return;
	}

	m_started = true;
	locker.unlock();

	// the local session server of this session, as for the master's local session control
	// connect to the loopback address, not to whatever "localhost" resolves to
	const auto connectHost = m_host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ? QHostAddress(QHostAddress::LocalHost).toString() : m_host;
	m_computerController = new ComputerController(Computer(DirectoryObject::Uid::createUuid(),
														   QStringLiteral("DirectoryBroker"), connectHost),
												  VeyonCore::config().veyonServerPort() + VeyonCore::sessionId(),
												  this);
	m_computerController->start({}, ComputerController::UpdateMode::FeatureControlOnly);

	const auto connection = m_computerController->connection();
	if (connection == nullptr)
	{
		vCritical() << "failed to create connection to directory broker host" << m_host;
		locker.relock();
		m_state = VncConnection::State::ConnectionFailed;
		m_stateChanged.wakeAll();
		locker.unlock();
		QMetaObject::invokeMethod(this, [this]() { updateRequestQueue(); }, Qt::QueuedConnection);
		return;
	}

	connect(connection, &ComputerConnection::featureMessageReceived,
			this, &DirectoryBrokerConnectionClient::handleFeatureMessage, Qt::DirectConnection);
	connect(connection->vncConnection(), &VncConnection::stateChanged,
			this, &DirectoryBrokerConnectionClient::updateState, Qt::DirectConnection);
	connect(m_computerController, &ComputerController::stateChanged,
			this, &DirectoryBrokerConnectionClient::updateAccessControlState);

	locker.relock();
	m_connection = connection;
	locker.unlock();

	updateState();
}



void DirectoryBrokerConnectionClient::updateState()
{
	m_stateMutex.lock();
	if (m_connection)
	{
		// the connection is stopped after access has been denied
		const auto state = m_connection->state();
		if (m_accessControlFailed == false || state != VncConnection::State::Disconnected)
		{
			m_state = state;
			m_accessControlFailed = false;
		}
	}
	m_stateChanged.wakeAll();
	m_stateMutex.unlock();

	QMetaObject::invokeMethod(this, [this]() { updateRequestQueue(); }, Qt::QueuedConnection);
}



void DirectoryBrokerConnectionClient::updateAccessControlState()
{
	if (m_computerController && m_computerController->state() == ComputerController::State::AccessControlFailed)
	{
		m_stateMutex.lock();
		m_accessControlFailed = true;
		m_state = VncConnection::State::AccessControlFailed;
		m_stateChanged.wakeAll();
		m_stateMutex.unlock();

		updateRequestQueue();
	}
}



void DirectoryBrokerConnectionClient::handleFeatureMessage(const FeatureMessage& message)
{
	if (message.featureUid() != DirectoryBrokerMessage::featureUid())
	{
		return;
	}

	const auto reply = DirectoryBrokerMessage::replyFromFeatureMessage(message);
	if (reply.has_value() == false)
	{
		vWarning() << "discarding malformed directory broker reply";
		return;
	}

	ReplyHandler handler;
	if (m_pendingRequests.complete(*reply, handler) && handler)
	{
		const auto completedReply = *reply;
		QMetaObject::invokeMethod(this, [handler, completedReply]() { handler(completedReply); }, Qt::QueuedConnection);
	}
}



void DirectoryBrokerConnectionClient::sendRequest(const DirectoryBrokerMessage::Request& request)
{
	m_stateMutex.lock();
	const auto connection = m_connection;
	m_stateMutex.unlock();

	// without connection the request times out
	if (connection)
	{
		FeatureMessage message{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(request, message);
		connection->sendFeatureMessage(message);
	}
}



void DirectoryBrokerConnectionClient::updateRequestQueue()
{
	m_stateMutex.lock();
	const auto state = m_state;
	const auto connection = m_connection;
	m_stateMutex.unlock();

	if (state == VncConnection::State::Connected && connection)
	{
		m_requestQueue->setTransportState(DirectoryBrokerRequestQueue::TransportState::Ready);
	}
	else
	{
		m_requestQueue->setTransportState(isFailedState(state) ? DirectoryBrokerRequestQueue::TransportState::Failed : DirectoryBrokerRequestQueue::TransportState::Connecting,
										  stateErrorMessage(state));
	}
}



bool DirectoryBrokerConnectionClient::isFailedState(VncConnection::State state)
{
	switch (state)
	{
	case VncConnection::State::HostOffline:
	case VncConnection::State::HostNameResolutionFailed:
	case VncConnection::State::ServerNotRunning:
	case VncConnection::State::AuthenticationFailed:
	case VncConnection::State::AccessControlFailed:
	case VncConnection::State::ConnectionFailed:
	case VncConnection::State::TransportSecurityFailed:
		return true;
	default:
		break;
	}

	return false;
}



QString DirectoryBrokerConnectionClient::stateErrorMessage(VncConnection::State state)
{
	switch (state)
	{
	case VncConnection::State::ServerNotRunning:
	case VncConnection::State::HostOffline:
		return tr("the Veyon Server of this computer is not running");
	case VncConnection::State::AuthenticationFailed:
		return tr("authentication at the Veyon Server of this computer failed");
	case VncConnection::State::AccessControlFailed:
		return tr("access to the Veyon Server of this computer denied by access control");
	case VncConnection::State::Connected:
		return {};
	default:
		break;
	}

	return tr("no connection to the Veyon Server of this computer");
}
