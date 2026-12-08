// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostAddress>
#include <QMetaEnum>

#include "AccessControlProvider.h"
#include "BuiltinFeatures.h"
#include "Computer.h"
#include "ComputerConnection.h"
#include "ComputerController.h"
#include "FeatureManager.h"
#include "HostAddress.h"
#include "MonitoringMode.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"


ComputerController::ComputerController(const Computer& computer, int port, QObject* parent) :
	QObject(parent),
	m_computer(computer),
	m_port(port),
	m_computerNameSource(VeyonCore::config().computerNameSource())
{
	m_pingTimer.setInterval(ConnectionWatchdogPingDelay);
	m_pingTimer.setSingleShot(true);
	connect(&m_pingTimer, &QTimer::timeout, this, &ComputerController::ping);

	m_connectionWatchdogTimer.setInterval(ConnectionWatchdogTimeout);
	m_connectionWatchdogTimer.setSingleShot(true);
	connect(&m_connectionWatchdogTimer, &QTimer::timeout, this, &ComputerController::restartConnection);

	m_serverVersionQueryTimer.setInterval(ServerVersionQueryTimeout);
	m_serverVersionQueryTimer.setSingleShot(true);
	connect(&m_serverVersionQueryTimer, &QTimer::timeout, this, [this]() {
		setServerVersion(VeyonCore::ApplicationVersion::Unknown);
	});

	connect(&m_statePollingTimer, &QTimer::timeout, this, [this]() {
		updateUser();
		updateSessionInfo();
		updateActiveFeatures();
	});
}



ComputerController::~ComputerController()
{
	// no signals of an object being destroyed
	blockSignals(true);
	stop();
}



void ComputerController::start(QSize scaledFramebufferSize, UpdateMode updateMode, AuthenticationProxy* authenticationProxy)
{
	// make sure we do not leak
	stop();

	m_scaledFramebufferSize = scaledFramebufferSize;

	if (m_computer.hostName().isEmpty() == false)
	{
		m_connection = new ComputerConnection;
		m_connection->setAuthenticationProxy(authenticationProxy);

		auto vncConnection = m_connection->vncConnection();
		vncConnection->setHost(m_computer.hostName());
		if (m_computer.isAddressAuthoritative() == false)
		{
			vncConnection->setAddressAuthoritative(false);
		}
		else if (QHostAddress(vncConnection->host()).isNull() == false)
		{
			// the DNS name the directory declares for the computer, never its display name
			vncConnection->setDirectoryHostName(m_computer.dnsHostName());
		}
		if (m_port > 0)
		{
			vncConnection->setPort(m_port);
		}
		if (m_tlsClientPolicy.has_value())
		{
			vncConnection->setTlsClientPolicy(*m_tlsClientPolicy);
		}
		vncConnection->setScaledSize(m_scaledFramebufferSize);
		connect(vncConnection, &VncConnection::framebufferUpdateComplete, this, &ComputerController::resetWatchdog);
		connect(vncConnection, &VncConnection::framebufferUpdateComplete, this, &ComputerController::framebufferUpdated);

		connect(vncConnection, &VncConnection::framebufferSizeChanged, this, &ComputerController::framebufferSizeChanged);

		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateState);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::setMinimumFramebufferUpdateInterval);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateServerVersion);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateUser);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateSessionInfo);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateActiveFeatures);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::updateScreens);
		connect(vncConnection, &VncConnection::stateChanged, this, &ComputerController::stateChanged);
		connect(vncConnection, &VncConnection::transportStateChanged, this, &ComputerController::updateTransportState);

		connect(m_connection, &ComputerConnection::featureMessageReceived, this, &ComputerController::handleFeatureMessage);
		connect(m_connection, &ComputerConnection::featureMessageReceived, this, &ComputerController::resetWatchdog);

		setUpdateMode(updateMode);

		vncConnection->start();
	}
	else
	{
		vWarning() << "computer host address is empty!";
	}
}



void ComputerController::stop()
{
	if (m_connection)
	{
		m_connection->stopAndDeleteLater();
		m_connection = nullptr;
	}

	m_pingTimer.stop();
	m_connectionWatchdogTimer.stop();

	m_state = State::Disconnected;

	// a new connection starts at Unknown and only reports changes (e.g. not for an unreachable host)
	lock();
	const auto transportChanged = m_transportState != TransportState::Unknown || m_transportError != TlsError::None ||
		m_verifiedHostName.isEmpty() == false;
	m_transportState = TransportState::Unknown;
	m_transportError = TlsError::None;
	m_verifiedHostName.clear();
	unlock();

	if (transportChanged)
	{
		Q_EMIT transportStateChanged();
	}
}



QString ComputerController::credentialRefusalReason() const
{
	if (VncClientTransport::allowsCredentialArguments(m_transportState, TlsClientPolicy::fromConfiguration()))
	{
		return {};
	}

	return QStringLiteral("credentials not sent: server identity not verified (transport %1)")
		.arg(QString::fromLatin1(QMetaEnum::fromType<TransportState>().valueToKey(int(m_transportState))));
}



bool ComputerController::isOwnServerLoopbackTransport() const
{
	// the host without port as the connection uses it
	const auto host = vncConnection() ? vncConnection()->host() : m_computer.hostName();
	return (m_transportState == TransportState::Plain || m_transportState == TransportState::TlsEphemeral) &&
		VncClientTransport::isLoopbackTarget(host);
}



QString ComputerController::tileName() const
{
	if (m_computer.isAddressAuthoritative() == false && m_verifiedHostName.isEmpty() == false)
	{
		return m_verifiedHostName;
	}

	return computerName();
}



QString ComputerController::computerName() const
{
	const auto propertyOrFallback = [this](const QString& value) {
		return value.isEmpty() ?
			(computer().displayName().isEmpty() ? computer().hostName() : computer().displayName()) :
			value;
	};

	switch (computerNameSource())
	{
	case Computer::NameSource::HostAddress: return propertyOrFallback(computer().hostName());
	case Computer::NameSource::SessionClientName: return propertyOrFallback(sessionInfo().clientName);
	case Computer::NameSource::SessionClientAddress: return propertyOrFallback(sessionInfo().clientAddress);
	case Computer::NameSource::SessionHostName: return propertyOrFallback(sessionInfo().hostName);
	case Computer::NameSource::SessionMetaData: return propertyOrFallback(sessionInfo().metaData);
	case Computer::NameSource::UserFullName: return propertyOrFallback(userFullName());
	case Computer::NameSource::UserLoginName: return propertyOrFallback(userLoginName());
	default:
		break;
	}

	return propertyOrFallback({});
}



bool ComputerController::hasValidFramebuffer() const
{
	return vncConnection() && vncConnection()->hasValidFramebuffer();
}



QSize ComputerController::screenSize() const
{
	if (vncConnection())
	{
		return vncConnection()->image().size();
	}

	return {};
}



void ComputerController::setScaledFramebufferSize(QSize scaledFramebufferSize)
{
	m_scaledFramebufferSize = scaledFramebufferSize;

	if (vncConnection())
	{
		vncConnection()->setScaledSize(m_scaledFramebufferSize);
	}
}



QImage ComputerController::scaledFramebuffer() const
{
	if (vncConnection() && vncConnection()->isConnected())
	{
		return vncConnection()->scaledFramebuffer();
	}

	return {};
}



QImage ComputerController::framebuffer() const
{
	if (vncConnection() && vncConnection()->isConnected())
	{
		return vncConnection()->image();
	}

	return {};
}



void ComputerController::setAccessControlFailed(const QString& details)
{
	lock();
	m_accessControlDetails = details;
	m_state = State::AccessControlFailed;

	if (vncConnection())
	{
		vncConnection()->stop();
	}
	unlock();

	Q_EMIT accessControlDetailsChanged();
	Q_EMIT stateChanged();
}



void ComputerController::setServerVersion(VeyonCore::ApplicationVersion version)
{
	m_serverVersionQueryTimer.stop();

	m_serverVersion = version;

	const auto statePollingInterval = VeyonCore::config().computerStatePollingInterval();

	setQuality();

	if (m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_7 &&
		statePollingInterval <= 0)
	{
		m_statePollingTimer.stop();

		updateSessionInfo();
		updateScreens();
		setMinimumFramebufferUpdateInterval();
	}
	else
	{
		if (vncConnection())
		{
			vncConnection()->setRequiresManualUpdateRateControl(true);
		}

		m_statePollingTimer.start(statePollingInterval > 0 ? statePollingInterval :
															 VeyonCore::config().computerMonitoringUpdateInterval());
	}
}



void ComputerController::setUserInformation(const QString& userLoginName, const QString& userFullName)
{
	if (userLoginName != m_userLoginName ||
		userFullName != m_userFullName)
	{
		m_userLoginName = userLoginName;
		m_userFullName = userFullName;

		Q_EMIT userChanged();
	}
}



void ComputerController::setSessionInfo(const Veyon::Platform::SessionFunctions::SessionInfo& sessionInfo)
{
	if (sessionInfo != m_sessionInfo)
	{
		m_sessionInfo = sessionInfo;
		Q_EMIT sessionInfoChanged();
	}
}



void ComputerController::setScreens(const ScreenList& screens)
{
	if (screens != m_screens)
	{
		m_screens = screens;

		Q_EMIT screensChanged();
	}
}



void ComputerController::setActiveFeatures(const FeatureUidList& activeFeatures)
{
	if (activeFeatures != m_activeFeatures)
	{
		m_activeFeatures = activeFeatures;

		Q_EMIT activeFeaturesChanged();
	}
}



void ComputerController::sendFeatureMessage(const FeatureMessage& featureMessage)
{
	if (m_connection && m_connection->isConnected())
	{
		m_connection->sendFeatureMessage(featureMessage);
	}
}



bool ComputerController::isMessageQueueEmpty()
{
	if (vncConnection() && vncConnection()->isConnected())
	{
		return vncConnection()->isEventQueueEmpty();
	}

	return true;
}



void ComputerController::setUpdateMode(UpdateMode updateMode)
{
	m_updateMode = updateMode;

	setMinimumFramebufferUpdateInterval();
	setQuality();

	if (vncConnection())
	{
		vncConnection()->setSkipHostPing(m_updateMode == UpdateMode::Basic || m_updateMode == UpdateMode::FeatureControlOnly);
		// a live view paints every update at full size, so it must never catch one half decoded;
		// thumbnails are rescaled copies and do not justify a second framebuffer per computer
		vncConnection()->setPresentCompleteUpdates(m_updateMode == UpdateMode::Live);
	}
}



void ComputerController::setProperty(QUuid propertyId, const QVariant& data)
{
	if (propertyId.isNull() == false)
	{
		lock();
		m_properties[propertyId] = data;
		unlock();

		Q_EMIT propertyChanged(propertyId);
	}
}



QVariant ComputerController::queryProperty(QUuid propertyId)
{
	lock();
	const auto data = m_properties.value(propertyId);
	unlock();

	return data;
}



ComputerController::Pointer ComputerController::weakPointer()
{
	return Pointer(this, [](ComputerController*) {});
}



void ComputerController::ping()
{
	if (m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_7)
	{
		VeyonCore::builtinFeatures().monitoringMode().ping({weakPointer()});
	}
}



void ComputerController::setMinimumFramebufferUpdateInterval()
{
	auto updateInterval = -1;

	switch (m_updateMode)
	{
	case UpdateMode::Disabled:
		updateInterval = UpdateIntervalDisabled;
		break;

	case UpdateMode::Basic:
	case UpdateMode::Monitoring:
		updateInterval = VeyonCore::config().computerMonitoringUpdateInterval();
		break;

	case UpdateMode::Live:
		break;

	case UpdateMode::FeatureControlOnly:
		if (vncConnection())
		{
			vncConnection()->setSkipFramebufferUpdates(true);
		}
		break;
	}

	if (vncConnection())
	{
		vncConnection()->setFramebufferUpdateInterval(updateInterval);
	}

	if (m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_7)
	{
		VeyonCore::builtinFeatures().monitoringMode().setMinimumFramebufferUpdateInterval({weakPointer()}, updateInterval);
	}
}



void ComputerController::setQuality()
{
	auto quality = VncConnectionConfiguration::Quality::Highest;

	if (m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_8)
	{
		switch (m_updateMode)
		{
		case UpdateMode::Disabled:
		case UpdateMode::FeatureControlOnly:
			quality = VncConnectionConfiguration::Quality::Lowest;
			break;

		case UpdateMode::Basic:
		case UpdateMode::Monitoring:
			quality = VeyonCore::config().computerMonitoringImageQuality();
			break;

		case UpdateMode::Live:
			quality = VeyonCore::config().remoteAccessImageQuality();
			break;
		}
	}

	if (vncConnection())
	{
		vncConnection()->setQuality(quality);
	}
}



void ComputerController::resetWatchdog()
{
	if (state() == State::Connected || state() == State::AccessControlFailed)
	{
		m_pingTimer.start();
		m_connectionWatchdogTimer.start();
	}
}



void ComputerController::restartConnection()
{
	if (vncConnection())
	{
		vDebug();
		vncConnection()->restart();

		m_connectionWatchdogTimer.stop();
	}
}



void ComputerController::updateState()
{
	lock();

	if (vncConnection())
	{
		if (!(m_state == State::AccessControlFailed && vncConnection()->state() == VncConnection::State::Disconnected))
		{
			m_state = vncConnection()->state();
		}
	}
	else
	{
		m_state = State::Disconnected;
	}

	unlock();
}



void ComputerController::updateTransportState()
{
	lock();

	// state and error as one pair: the tooltip never combines a new state with the previous error
	const auto transport = vncConnection() ? vncConnection()->transportStateAndError()
										   : std::pair<TransportState, TlsError>{m_transportState, m_transportError};
	const auto changed = vncConnection() &&
		(m_transportState != transport.first || m_transportError != transport.second ||
		 m_verifiedHostName != vncConnection()->verifiedHostName());
	if (changed)
	{
		m_transportState = transport.first;
		m_transportError = transport.second;
		m_verifiedHostName = vncConnection()->verifiedHostName();
	}

	unlock();

	if (changed)
	{
		Q_EMIT transportStateChanged();
	}
}



void ComputerController::updateServerVersion()
{
	lock();

	if (vncConnection())
	{
		VeyonCore::builtinFeatures().monitoringMode().queryApplicationVersion({weakPointer()});
		m_serverVersionQueryTimer.start();
	}

	unlock();
}



void ComputerController::updateActiveFeatures()
{
	lock();

	if (vncConnection() && state() == State::Connected)
	{
		VeyonCore::builtinFeatures().monitoringMode().queryActiveFeatures({weakPointer()});
	}
	else
	{
		setActiveFeatures({});
	}

	unlock();
}



void ComputerController::updateUser()
{
	lock();

	if (vncConnection() && state() == State::Connected)
	{
		if (userLoginName().isEmpty())
		{
			VeyonCore::builtinFeatures().monitoringMode().queryUserInfo({weakPointer()});
		}
	}
	else
	{
		setUserInformation({}, {});
	}

	unlock();
}



void ComputerController::updateSessionInfo()
{
	lock();

	if (vncConnection() && state() == State::Connected &&
		m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_8)
	{
		VeyonCore::builtinFeatures().monitoringMode().querySessionInfo({weakPointer()});
	}
	else
	{
		setSessionInfo({});
	}

	unlock();
}



void ComputerController::updateScreens()
{
	lock();

	if (vncConnection() && state() == State::Connected &&
		m_serverVersion >= VeyonCore::ApplicationVersion::Version_4_7)
	{
		VeyonCore::builtinFeatures().monitoringMode().queryScreens({weakPointer()});
	}
	else
	{
		setScreens({});
	}

	unlock();
}



void ComputerController::handleFeatureMessage(const FeatureMessage& message)
{
	lock();
	VeyonCore::featureManager().handleFeatureMessage(weakPointer(), message);
	unlock();
}



QDebug operator<<(QDebug stream, ComputerController::Pointer computerController)
{
	if (computerController.isNull() == false)
	{
		stream << qUtf8Printable(computerController->computer().hostName());
	}
	return stream;
}



QDebug operator<<(QDebug stream, const ComputerControllerList& computerControllers)
{
	QStringList hostAddresses;
	hostAddresses.reserve(computerControllers.size());
	for (const auto& computerController : computerControllers)
	{
		if (computerController.isNull() == false)
		{
			hostAddresses.append(computerController->computer().hostName());
		}
	}

	stream << QStringLiteral("[%1]").arg(hostAddresses.join(QLatin1Char(','))).toUtf8().constData();

	return stream;
}



void ComputerControllerList::removeLocalHostInterfaces()
{
	for (auto it = begin(); it != end();)
	{
		if (HostAddress(HostAddress::parseHost((*it)->computer().hostName())).isLocalHost())
		{
			it = erase(it);
		}
		else
		{
			++it;
		}
	}
}
