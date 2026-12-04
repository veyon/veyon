// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTimer>

#include "DemoTls.h"

// Master side of a demo start (05-tls.md §8a.2): decides by the transport of the connection to the
// demo server host whether the demo runs with TLS and, if so, waits for the certificate pin the demo
// server reports through that connection. Emits exactly one of ready() and failed().
class DemoServerPinRequest : public QObject
{
	Q_OBJECT
public:
	static constexpr int DefaultTimeout = 10000;

	explicit DemoServerPinRequest(VeyonCore::TlsClientMode clientMode, int timeout = DefaultTimeout,
								  QObject* parent = nullptr);

	// the transport of the connection to the demo server host, at the start and whenever it changes
	void setTransportState(TransportState transportState);

	// the status reported by the demo server (DemoFeaturePlugin::FeatureCommand::ReportDemoServerStatus)
	void handleServerStatus(const QString& pin, DemoTls::ServerError error);

	bool isFinished() const
	{
		return m_finished;
	}

	static QString serverErrorMessage(DemoTls::ServerError error);

Q_SIGNALS:
	// start the demo clients with this pin; an empty pin means a plain demo
	void ready(const QString& pin);
	// the demo must not start; message is user-visible
	void failed(const QString& message);

private:
	void finish(const QString& pin);
	void fail(const QString& message);

	const VeyonCore::TlsClientMode m_clientMode;
	QTimer m_timeoutTimer{this};
	bool m_pinRequested{false};
	bool m_finished{false};
};
