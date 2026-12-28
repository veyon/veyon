// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerLimits.h"
#include "DirectoryBrokerPendingRequests.h"

#include <deque>
#include <functional>
#include <memory>

// Send queue for the asynchronous directory broker requests of one connection to a session server
// (04-directory-broker.md §5): the session server accepts only a few requests per second and even
// fewer outstanding ones per connection, while a view may ask for the objects of hundreds of
// locations at once. Requests are therefore sent one after the other, staying below both limits,
// and the timeout of a request starts when it is sent. Requests the server still rejects as
// rate-limited are sent again for some time. While the transport is not ready, requests wait for
// the request timeout at most.
//
// All functions have to be called in the thread of the queue; the handler of a request is called
// exactly once in that thread, never before enqueue() has returned.
class VEYON_CORE_EXPORT DirectoryBrokerRequestQueue : public QObject
{
	Q_OBJECT
public:
	using Reply = DirectoryBrokerMessage::Reply;
	using ReplyHandler = std::function<void(const Reply&)>;
	using SendFunction = std::function<void(const DirectoryBrokerMessage::Request&)>;

	// requests of a higher priority are sent before all waiting requests of a lower one
	using Priority = DirectoryBrokerClient::Priority;

	enum class TransportState {
		Connecting,
		Ready,
		Failed,
	};

	// one outstanding request and a part of the rate are left to synchronous requests
	static constexpr int MaximumRequestsInFlight = DirectoryBrokerLimits::MaximumOutstandingRequestsPerMaster - 1;
	static constexpr int MaximumRequestsPerSecond = DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster - 2;
	static constexpr int RateLimitRetryDelay = 100;

	// replies have to be passed to the handlers of pendingRequests in the thread of the queue
	DirectoryBrokerRequestQueue(DirectoryBrokerPendingRequests& pendingRequests, const SendFunction& sendFunction,
								const QString& timeoutMessage, QObject* parent = nullptr);

	void enqueue(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler,
				 Priority priority = Priority::Normal);

	// moves waiting requests with this command and these arguments in front of those of a lower priority
	void raisePriority(const QString& command, const QVariantMap& arguments, Priority priority);

	// errorMessage: why requests cannot be sent (Connecting, Failed)
	void setTransportState(TransportState state, const QString& errorMessage = {});

	int queuedRequests() const
	{
		return int(m_queue.size());
	}

	int requestsInFlight() const
	{
		return m_requestsInFlight;
	}

private:
	static constexpr qint64 RateWindow = 1000;

	struct Entry
	{
		QString command;
		QVariantMap arguments;
		ReplyHandler handler;
		// while the transport is not ready
		QDeadlineTimer queueDeadline;
		// for sending the request again after it has been rejected as rate-limited
		QDeadlineTimer retryDeadline{QDeadlineTimer::Forever};
		bool sent = false;
		Priority priority = Priority::Normal;
	};
	using EntryPointer = std::shared_ptr<Entry>;

	void insert(const EntryPointer& entry);
	void processQueue();
	void send(const EntryPointer& entry);
	void finish(const EntryPointer& entry, const Reply& reply);
	void failQueuedRequests(bool expiredOnly);

	DirectoryBrokerPendingRequests& m_pendingRequests;
	const SendFunction m_sendFunction;
	const QString m_timeoutMessage;

	TransportState m_transportState = TransportState::Connecting;
	QString m_errorMessage;

	std::deque<EntryPointer> m_queue;
	int m_requestsInFlight = 0;
	bool m_processing = false;

	QElapsedTimer m_clock;
	std::deque<qint64> m_sendTimes;
	qint64 m_sendNotBefore = 0;
	QTimer m_timer;
};
