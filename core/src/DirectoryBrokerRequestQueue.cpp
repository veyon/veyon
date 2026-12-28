// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DirectoryBrokerProtocol.h"
#include "DirectoryBrokerRequestQueue.h"


using namespace DirectoryBrokerProtocol;


DirectoryBrokerRequestQueue::DirectoryBrokerRequestQueue(DirectoryBrokerPendingRequests& pendingRequests,
														 const SendFunction& sendFunction,
														 const QString& timeoutMessage, QObject* parent) :
	QObject(parent),
	m_pendingRequests(pendingRequests),
	m_sendFunction(sendFunction),
	m_timeoutMessage(timeoutMessage)
{
	m_clock.start();

	m_timer.setSingleShot(true);
	connect(&m_timer, &QTimer::timeout, this, &DirectoryBrokerRequestQueue::processQueue);
}



void DirectoryBrokerRequestQueue::enqueue(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler,
										  Priority priority)
{
	const auto entry = std::make_shared<Entry>(Entry{command, arguments, handler,
													 QDeadlineTimer(DirectoryBrokerLimits::RequestTimeout)});
	entry->priority = priority;
	insert(entry);

	// never call the handler before returning
	m_timer.start(0);
}



void DirectoryBrokerRequestQueue::raisePriority(const QString& command, const QVariantMap& arguments, Priority priority)
{
	std::deque<EntryPointer> entries;

	for (auto it = m_queue.begin(); it != m_queue.end();)
	{
		if ((*it)->priority < priority && (*it)->command == command && (*it)->arguments == arguments)
		{
			entries.push_back(*it);
			it = m_queue.erase(it);
		}
		else
		{
			++it;
		}
	}

	for (const auto& entry : entries)
	{
		entry->priority = priority;
		insert(entry);
	}
}



void DirectoryBrokerRequestQueue::insert(const EntryPointer& entry)
{
	// behind the waiting requests of the same and of higher priorities
	auto position = m_queue.begin();
	while (position != m_queue.end() && (*position)->priority >= entry->priority)
	{
		++position;
	}

	m_queue.insert(position, entry);
}



void DirectoryBrokerRequestQueue::setTransportState(TransportState state, const QString& errorMessage)
{
	if (state == TransportState::Connecting && m_transportState == TransportState::Ready)
	{
		// the requests have been waiting for their turn so far, not for the transport
		for (const auto& entry : m_queue)
		{
			entry->queueDeadline = QDeadlineTimer(DirectoryBrokerLimits::RequestTimeout);
		}
	}

	m_transportState = state;
	m_errorMessage = errorMessage;

	processQueue();
}



void DirectoryBrokerRequestQueue::processQueue()
{
	// handlers may enqueue further requests or change the state of the transport
	if (m_processing)
	{
		m_timer.start(0);
		return;
	}

	m_processing = true;
	m_timer.stop();

	qint64 nextRun = -1;

	switch (m_transportState)
	{
	case TransportState::Failed:
		failQueuedRequests(false);
		break;
	case TransportState::Connecting:
		failQueuedRequests(true);
		for (const auto& entry : m_queue)
		{
			const auto remainingTime = entry->queueDeadline.remainingTime();
			nextRun = nextRun < 0 ? remainingTime : qMin(nextRun, remainingTime);
		}
		break;
	case TransportState::Ready:
		while (m_queue.empty() == false && m_requestsInFlight < MaximumRequestsInFlight)
		{
			const auto now = m_clock.elapsed();
			while (m_sendTimes.empty() == false && now - m_sendTimes.front() >= RateWindow)
			{
				m_sendTimes.pop_front();
			}

			if (int(m_sendTimes.size()) >= MaximumRequestsPerSecond)
			{
				nextRun = m_sendTimes.front() + RateWindow - now;
				break;
			}

			if (now < m_sendNotBefore)
			{
				nextRun = m_sendNotBefore - now;
				break;
			}

			const auto entry = m_queue.front();
			m_queue.pop_front();
			m_sendTimes.push_back(now);
			send(entry);
		}
		break;
	}

	m_processing = false;

	if (nextRun >= 0 && m_timer.isActive() == false)
	{
		m_timer.start(int(qMax<qint64>(1, nextRun)));
	}
}



void DirectoryBrokerRequestQueue::send(const EntryPointer& entry)
{
	if (entry->sent == false)
	{
		entry->sent = true;
		entry->retryDeadline = QDeadlineTimer(DirectoryBrokerLimits::RequestTimeout);
	}

	++m_requestsInFlight;

	const auto requestId = m_pendingRequests.add(entry->command, [this, entry](const Reply& reply) { finish(entry, reply); });

	QTimer::singleShot(DirectoryBrokerLimits::RequestTimeout, this, [this, requestId, command = entry->command]() {
		const auto handler = m_pendingRequests.remove(requestId);
		if (handler.has_value())
		{
			vWarning() << "no reply from directory broker for" << command;
			(*handler)(DirectoryBrokerMessage::error(requestId, Error::Timeout, m_timeoutMessage));
		}
	});

	m_sendFunction({requestId, entry->command, entry->arguments});
}



void DirectoryBrokerRequestQueue::finish(const EntryPointer& entry, const Reply& reply)
{
	--m_requestsInFlight;

	// requests of other users of the connection count against the limits of the server as well
	if (reply.errorCode() == Error::RateLimited && entry->retryDeadline.remainingTime() > RateLimitRetryDelay)
	{
		// it has had its turn already, but must not hold up requests of higher priorities
		auto position = m_queue.begin();
		while (position != m_queue.end() && (*position)->priority > entry->priority)
		{
			++position;
		}
		m_queue.insert(position, entry);
		m_sendNotBefore = m_clock.elapsed() + RateLimitRetryDelay;
	}
	else
	{
		entry->handler(reply);
	}

	processQueue();
}



void DirectoryBrokerRequestQueue::failQueuedRequests(bool expiredOnly)
{
	std::deque<EntryPointer> failedEntries;

	for (auto it = m_queue.begin(); it != m_queue.end();)
	{
		if (expiredOnly == false || (*it)->queueDeadline.hasExpired())
		{
			failedEntries.push_back(*it);
			it = m_queue.erase(it);
		}
		else
		{
			++it;
		}
	}

	if (failedEntries.empty() == false)
	{
		vWarning() << "directory broker not available:" << m_errorMessage;
	}

	for (const auto& entry : failedEntries)
	{
		entry->handler(DirectoryBrokerMessage::error(0, Error::Unavailable, m_errorMessage));
	}
}
