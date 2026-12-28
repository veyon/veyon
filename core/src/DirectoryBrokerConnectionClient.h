// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDeadlineTimer>
#include <QMutex>
#include <QWaitCondition>

#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerPendingRequests.h"
#include "DirectoryBrokerRequestQueue.h"
#include "VncConnection.h"

class ComputerController;
class FeatureMessage;
class ComputerConnection;

// Directory broker client of the master, CLI and configurator (04-directory-broker.md §3): sends
// broker feature messages over the normal authenticated Veyon connection to the session server on
// DirectoryBroker/Host, which forwards them to its service if the connection passed access control.
// The connection is opened on first use. Only the local session server is supported: a central
// DirectoryBroker/Host requires a TLS connection with verified host identity (05 §4.7), which this
// build does not provide, so requests to other hosts are refused.
//
// request() may be called from any thread (replies are received in the connection's thread),
// requestAsync() only in the thread of this object; asynchronous requests are sent through a
// DirectoryBrokerRequestQueue.
class VEYON_CORE_EXPORT DirectoryBrokerConnectionClient : public QObject, public DirectoryBrokerClient
{
	Q_OBJECT
public:
	explicit DirectoryBrokerConnectionClient(const QString& host, QObject* parent = nullptr);
	~DirectoryBrokerConnectionClient() override;

	Reply request(const QString& command, const QVariantMap& arguments) override;
	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler) override;
	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler,
					  Priority priority) override;
	void raisePriority(const QString& command, const QVariantMap& arguments, Priority priority) override;

private:
	static constexpr int RateLimitRetryDelay = 100;
	static constexpr int ShutdownTimeout = 5000;

	void start();
	void updateState();
	void updateAccessControlState();
	void handleFeatureMessage(const FeatureMessage& message);
	void sendRequest(const DirectoryBrokerMessage::Request& request);
	void updateRequestQueue();

	static bool isFailedState(VncConnection::State state);
	static QString stateErrorMessage(VncConnection::State state);

	const QString m_host;
	const bool m_isLocalHost;

	// main thread only
	ComputerController* m_computerController = nullptr;
	DirectoryBrokerRequestQueue* m_requestQueue;

	mutable QMutex m_stateMutex;
	QWaitCondition m_stateChanged;
	bool m_started = false;
	VncConnection::State m_state = VncConnection::State::None;
	// the server closed the connection after denying access: failed until the next connection attempt
	bool m_accessControlFailed = false;
	ComputerConnection* m_connection = nullptr;

	DirectoryBrokerPendingRequests m_pendingRequests;
};
