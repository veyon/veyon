// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTimer>
#include <QVariantMap>

#include "ComputerController.h"
#include "DemoTls.h"

// Master side of a demo server (05-tls.md §8a.2): decides by the transport of the connection to the
// demo server host whether the demo runs with TLS and, if so, waits for the certificate pin the demo
// server reports through that connection. Demo clients are started only then; the pin is kept for
// clients added later (further computers, mode enforcement) as long as the demo server runs.
class DemoServerPinRequest : public QObject
{
	Q_OBJECT
public:
	static constexpr int DefaultTimeout = 10000;

	struct DemoClientStart
	{
		Feature::Uid featureUid;
		QVariantMap arguments;
		ComputerControllerList computerControllers;
	};
	using DemoClientStarts = QList<DemoClientStart>;

	explicit DemoServerPinRequest(VeyonCore::TlsClientMode clientMode, int timeout = DefaultTimeout,
								  QObject* parent = nullptr);

	// the connection to the demo server host, at the start and whenever its state or transport changes;
	// the transport is only taken into account while connected, since a disconnected or reconnecting
	// connection still reports the transport of its last attempt (review F4); a changed connection serial
	// (ComputerController::connectionSerial(), 0: unknown) is a reconnect, also if the state was read as
	// Connected each time; a transport error of a failed connection (e.g. tls-required-peer-plain) ends
	// the request at once where waiting can't help
	void setConnectionState(VncConnection::State connectionState, TransportState transportState,
							quint64 connectionSerial = 0, TlsError transportError = TlsError::None);

	// the computer that shares its screen, named in the messages
	void setHostName(const QString& hostName)
	{
		m_hostName = hostName;
	}

	// random, sent with StartDemoServer and echoed with the status of the demo server; a new one when
	// the status is asked for again after a reconnect (statusRequested())
	const QString& requestId() const
	{
		return m_requestId;
	}

	// the status reported by the demo server (DemoFeaturePlugin::FeatureCommand::ReportDemoServerStatus);
	// ignored for another request id, e.g. a late reply of a demo server stopped meanwhile (review F3)
	void handleServerStatus(const QString& requestId, const QString& pin, DemoTls::ServerError error);

	// started through startDemoClients() once the pin is known, at once if it is known already
	void addDemoClientStarts(const DemoClientStarts& demoClientStarts);

	// computers whose demo was stopped before the demo server reported its pin
	void removeComputerControllers(const ComputerControllerList& computerControllers);

	// whether a demo client started with the current pin was not removed meanwhile
	bool hasStartedDemoClient(const ComputerController::Pointer& computerController) const;

	bool hasPendingDemoClientStarts() const
	{
		return m_pendingDemoClientStarts.isEmpty() == false;
	}

	bool isReady() const
	{
		return m_state == State::Ready;
	}

	bool isFailed() const
	{
		return m_state == State::Failed;
	}

	// empty for a plain demo or as long as the pin is not known
	const QString& pin() const
	{
		return m_pin;
	}

	static QString serverErrorMessage(DemoTls::ServerError error);

	// the demo must not start without TLS (TLS/ClientMode=Required, 05-tls.md §8a.5)
	static QString refusedWithoutTlsMessage(const QString& hostName);
	// the demo server host can't be connected since it does not support encrypted connections
	static QString unsupportedHostMessage(const QString& hostName);

Q_SIGNALS:
	// start these demo clients with this pin; an empty pin means a plain demo
	void startDemoClients(const DemoServerPinRequest::DemoClientStarts& demoClientStarts, const QString& pin);
	// the connection to the demo server host was re-established while the demo runs with a pin: the
	// demo server (worker) may have been restarted with a new key, so its status is asked for again
	// with this request id; until the reply, demo clients are held back, and without a reply in time
	// the known pin stays in use
	void statusRequested(const QString& requestId);
	// the demo must not start (emitted once); message is user-visible; stopDemoServer is false if the
	// demo server belongs to someone else (another master's demo running without TLS)
	void failed(const QString& message, bool stopDemoServer);

private:
	enum class State {
		Waiting,
		Ready,
		Refreshing, // reconnected to the demo server host: the demo server may have a new key
		Failed,
	};

	void refresh();

	void finish(const QString& pin);
	void fail(const QString& message, bool stopDemoServer = true);

	const VeyonCore::TlsClientMode m_clientMode;
	QString m_requestId;
	QTimer m_timeoutTimer{this};
	State m_state{State::Waiting};
	const int m_timeout;
	VncConnection::State m_connectionState{VncConnection::State::Disconnected};
	quint64 m_connectionSerial{0};
	bool m_pinRequested{false};
	QString m_hostName;
	QString m_pin;
	DemoClientStarts m_pendingDemoClientStarts;
	// demo clients started with m_pin: started again when the demo server has a new key
	DemoClientStarts m_startedDemoClientStarts;
};
