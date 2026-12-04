// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DemoServerPinRequest.h"


DemoServerPinRequest::DemoServerPinRequest(VeyonCore::TlsClientMode clientMode, int timeout, QObject* parent) :
	QObject(parent),
	m_clientMode(clientMode)
{
	m_timeoutTimer.setSingleShot(true);
	connect(&m_timeoutTimer, &QTimer::timeout, this, [this]() {
		vWarning() << "demo server did not report its certificate pin in time";
		fail(m_pinRequested ? tr("The demo server did not respond in time.") :
							  tr("The computer that shares its screen could not be reached in time."));
	});
	m_timeoutTimer.start(timeout);
}



void DemoServerPinRequest::setTransportState(TransportState transportState)
{
	if (m_finished)
	{
		return;
	}

	switch (DemoTls::startAction(transportState, m_clientMode))
	{
	case DemoTls::StartAction::WaitForTransport:
		break;

	case DemoTls::StartAction::RequestPin:
		m_pinRequested = true;
		break;

	case DemoTls::StartAction::StartPlain:
		if (m_pinRequested == false)
		{
			vWarning() << "running demo without TLS since the connection to the demo server host is not encrypted";
			finish({});
		}
		break;

	case DemoTls::StartAction::Refuse:
		if (m_pinRequested == false)
		{
			fail(tr("The connection to the computer that shares its screen is not encrypted, "
					"but encrypted connections are required by the configuration."));
		}
		break;
	}
}



void DemoServerPinRequest::handleServerStatus(const QString& pin, DemoTls::ServerError error)
{
	if (m_finished)
	{
		return;
	}

	if (error != DemoTls::ServerError::None)
	{
		vWarning() << "demo server reported error" << int(error);
		fail(serverErrorMessage(error));
	}
	else if (TlsClientPolicy::parseFingerprint(pin).has_value())
	{
		finish(pin);
	}
	else
	{
		vWarning() << "demo server reported an invalid certificate pin";
		fail(serverErrorMessage(DemoTls::ServerError::KeyGenerationFailed));
	}
}



QString DemoServerPinRequest::serverErrorMessage(DemoTls::ServerError error)
{
	switch (error)
	{
	case DemoTls::ServerError::TlsRequiredWithoutKey:
	case DemoTls::ServerError::RunningWithoutTls:
		return tr("The demo server could not be started since it requires encrypted connections.");
	case DemoTls::ServerError::ListenFailed:
		return tr("The demo server could not be started since its network port is not available.");
	case DemoTls::ServerError::KeyGenerationFailed:
	case DemoTls::ServerError::None:
		break;
	}

	return tr("The demo server could not set up encrypted connections.");
}



void DemoServerPinRequest::finish(const QString& pin)
{
	m_finished = true;
	m_timeoutTimer.stop();

	Q_EMIT ready(pin);
}



void DemoServerPinRequest::fail(const QString& message)
{
	m_finished = true;
	m_timeoutTimer.stop();

	Q_EMIT failed(message);
}
