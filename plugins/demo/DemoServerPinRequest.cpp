// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QUuid>

#include "DemoServerPinRequest.h"

#include <algorithm>


DemoServerPinRequest::DemoServerPinRequest(VeyonCore::TlsClientMode clientMode, int timeout, QObject* parent) :
	QObject(parent),
	m_clientMode(clientMode),
	m_requestId(QUuid::createUuid().toString(QUuid::WithoutBraces)),
	m_timeout(timeout)
{
	m_timeoutTimer.setSingleShot(true);
	connect(&m_timeoutTimer, &QTimer::timeout, this, [this]() {
		if (m_state == State::Refreshing)
		{
			vWarning() << "demo server did not report its certificate pin again - keeping the known one";
			finish(m_pin);
			return;
		}
		vWarning() << "demo server did not report its certificate pin in time";
		fail(m_pinRequested ? tr("The demo server did not respond in time.") :
							  tr("The computer that shares its screen could not be reached in time."));
	});
	m_timeoutTimer.start(timeout);
}



void DemoServerPinRequest::setConnectionState(VncConnection::State connectionState, TransportState transportState,
											  quint64 connectionSerial, TlsError transportError)
{
	auto reconnected = false;
	if (connectionSerial != 0)
	{
		reconnected = m_connectionSerial != 0 && connectionSerial != m_connectionSerial;
		m_connectionSerial = connectionSerial;
	}
	else
	{
		reconnected = m_connectionState != VncConnection::State::Connected &&
			connectionState == VncConnection::State::Connected;
	}
	m_connectionState = connectionState;

	// a restarted demo server worker has a new key (follow-up N1); a reconnect during a refresh asks
	// the new connection again, before the timeout of the first one keeps the old pin (review D2); a
	// remembered plain result is not asked again after a reconnect with TLS: such a demo server runs
	// with TLS Optional, so plain late joiners still work
	if ((m_state == State::Ready || m_state == State::Refreshing) && reconnected && m_pin.isEmpty() == false)
	{
		refresh();
	}

	// a reconnect without TLS (only with ClientMode=Disabled) or a failed one never brings a pin, so don't
	// hold late joiners back until the timeout (review D3); a worker restarted meanwhile runs without key
	// and its clients fail closed; a Failed transport seen with a Connected connection is the stale state
	// of an earlier attempt (the transport state is updated by a queued signal), not a failed reconnect
	const auto connected = connectionState == VncConnection::State::Connected;
	if (m_state == State::Refreshing &&
		((connected && transportState == TransportState::Plain) ||
		 (connected == false && transportState == TransportState::Failed)))
	{
		vWarning() << "reconnect to the demo server host without TLS or failed - keeping the known demo server pin";
		finish(m_pin);
		return;
	}

	// a computer without encrypted connections (Veyon 4.11, encryption disabled on it) can't share its
	// screen, waiting for the timeout doesn't change that
	if (m_state == State::Waiting && connected == false && transportState == TransportState::Failed &&
		transportError == TlsError::TlsRequiredPeerPlain)
	{
		vWarning() << "demo server host does not support encrypted connections";
		fail(unsupportedHostMessage(m_hostName));
		return;
	}

	if (m_state != State::Waiting)
	{
		return;
	}

	const auto action = connected ? DemoTls::startAction(transportState, m_clientMode) :
									DemoTls::StartAction::WaitForTransport;
	switch (action)
	{
	case DemoTls::StartAction::WaitForTransport:
		break;

	case DemoTls::StartAction::RequestPin:
		m_pinRequested = true;
		break;

	case DemoTls::StartAction::StartPlain:
		// plain only where TLS was disabled on purpose (ClientMode=Disabled, or this computer's server
		// with ServerMode=Disabled), so no warning
		if (m_pinRequested == false)
		{
			vDebug() << "running demo without TLS since the connection to the demo server host is not encrypted";
			finish({});
		}
		break;

	case DemoTls::StartAction::Refuse:
		if (m_pinRequested == false)
		{
			fail(refusedWithoutTlsMessage(m_hostName));
		}
		break;
	}
}



void DemoServerPinRequest::handleServerStatus(const QString& requestId, const QString& pin, DemoTls::ServerError error)
{
	// a demo server worker that was restarted without a reconnect (e.g. after a crash) reports its new key
	// unasked: a reason to ask for the pin, never the pin itself (review D1)
	if (requestId.isEmpty())
	{
		if (m_state == State::Ready && m_pin.isEmpty() == false && error == DemoTls::ServerError::None &&
			pin != m_pin)
		{
			vDebug() << "demo server reported a new key";
			refresh();
		}
		return;
	}

	if (m_state != State::Waiting && m_state != State::Refreshing)
	{
		return;
	}

	if (requestId != m_requestId)
	{
		vDebug() << "ignoring status of another demo server request";
		return;
	}

	if (error != DemoTls::ServerError::None)
	{
		vWarning() << "demo server reported error" << int(error);
		// RunningWithoutTls: the demo server was started by another master without TLS and keeps running
		fail(serverErrorMessage(error), error != DemoTls::ServerError::RunningWithoutTls);
	}
	else if (TlsClientPolicy::parseFingerprint(pin).has_value())
	{
		if (m_state == State::Refreshing && m_pin.isEmpty() == false && pin != m_pin)
		{
			// they refuse the new key and are started again with the new pin (finish())
			vDebug() << "the demo server key changed - starting the demo clients again with the new pin";
		}
		finish(pin);
	}
	else
	{
		vWarning() << "demo server reported an invalid certificate pin";
		fail(tr("The demo server reported an invalid identity."));
	}
}



QString DemoServerPinRequest::refusedWithoutTlsMessage(const QString& hostName)
{
	if (hostName.isEmpty())
	{
		return tr("Demo not possible without TLS on the computer that shares its screen. "
				  "Encrypted connections are required by the configuration.");
	}

	return tr("Demo not possible without TLS on %1. Encrypted connections are required by the configuration.").arg(hostName);
}



QString DemoServerPinRequest::unsupportedHostMessage(const QString& hostName)
{
	if (hostName.isEmpty())
	{
		return tr("Demo not possible: the computer that shares its screen does not support encrypted connections. "
				  "Please update Veyon on that computer to 4.12.");
	}

	return tr("Demo not possible: %1 does not support encrypted connections. Please update Veyon on that computer "
			  "to 4.12.")
		.arg(hostName);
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



void DemoServerPinRequest::addDemoClientStarts(const DemoClientStarts& demoClientStarts)
{
	switch (m_state)
	{
	case State::Waiting:
	case State::Refreshing:
		m_pendingDemoClientStarts.append(demoClientStarts);
		break;
	case State::Ready:
		m_startedDemoClientStarts.append(demoClientStarts);
		Q_EMIT startDemoClients(demoClientStarts, m_pin);
		break;
	case State::Failed:
		break;
	}
}



void DemoServerPinRequest::removeComputerControllers(const ComputerControllerList& computerControllers)
{
	const auto hasNoComputers = [](const DemoClientStart& demoClientStart) {
		return demoClientStart.computerControllers.isEmpty();
	};

	for (auto* demoClientStarts : {&m_pendingDemoClientStarts, &m_startedDemoClientStarts})
	{
		for (auto& demoClientStart : *demoClientStarts)
		{
			for (const auto& computerController : computerControllers)
			{
				demoClientStart.computerControllers.removeAll(computerController);
			}
		}

		// QList::removeIf() needs Qt 6.1
		demoClientStarts->erase(std::remove_if(demoClientStarts->begin(), demoClientStarts->end(), hasNoComputers),
								demoClientStarts->end());
	}
}



bool DemoServerPinRequest::hasStartedDemoClient(const ComputerController::Pointer& computerController) const
{
	return std::any_of(m_startedDemoClientStarts.cbegin(), m_startedDemoClientStarts.cend(),
					   [&computerController](const DemoClientStart& demoClientStart) {
		return demoClientStart.computerControllers.contains(computerController);
	});
}



void DemoServerPinRequest::refresh()
{
	m_state = State::Refreshing;
	m_requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	m_timeoutTimer.start(m_timeout);

	Q_EMIT statusRequested(m_requestId);
}



void DemoServerPinRequest::finish(const QString& pin)
{
	const auto pinChanged = m_pin.isEmpty() == false && pin != m_pin;

	m_state = State::Ready;
	m_pin = pin;
	m_timeoutTimer.stop();

	auto demoClientStarts = std::exchange(m_pendingDemoClientStarts, {});
	if (pinChanged)
	{
		// the running demo clients refuse the new key of a restarted demo server: they get the new pin
		// (only with a pin; a demo server without key ends the demo instead, see setConnectionState())
		demoClientStarts = m_startedDemoClientStarts + demoClientStarts;
		m_startedDemoClientStarts.clear();
	}
	m_startedDemoClientStarts.append(demoClientStarts);

	Q_EMIT startDemoClients(demoClientStarts, m_pin);
}



void DemoServerPinRequest::fail(const QString& message, bool stopDemoServer)
{
	m_state = State::Failed;
	m_timeoutTimer.stop();
	m_pendingDemoClientStarts.clear();

	Q_EMIT failed(message, stopDemoServer);
}
