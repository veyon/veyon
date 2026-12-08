// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Computer.h"
#include "ComputerConnection.h"
#include "Feature.h"
#include "Lockable.h"
#include "VeyonCore.h"
#include "platform/SessionFunctions.h"

class VEYON_CORE_EXPORT ComputerController : public QObject, public Lockable
{
	Q_OBJECT
public:
	enum class UpdateMode {
		Disabled,
		Basic,
		Monitoring,
		Live,
		FeatureControlOnly,
	};

	using Pointer = QSharedPointer<ComputerController>;

	using State = VncConnection::State;

	struct ScreenProperties
	{
		int index;
		QString name;
		QRect geometry;
		bool operator==(const ScreenProperties& other) const
		{
			return other.index == index &&
				other.name == name &&
				other.geometry == geometry;
		}
	};
	using ScreenList = QList<ScreenProperties>;

	explicit ComputerController(const Computer& computer, int port = -1, QObject* parent = nullptr);
	~ComputerController() override;

	ComputerConnection* connection() const
	{
		return m_connection;
	}

	VncConnection* vncConnection() const
	{
		return m_connection ? m_connection->vncConnection() : nullptr;
	}

	void start(QSize scaledFramebufferSize = {}, UpdateMode updateMode = UpdateMode::Monitoring, AuthenticationProxy* authenticationProxy = nullptr);
	void stop();

	// see VncConnection::setTlsClientPolicy(); takes effect with the next start()
	void setTlsClientPolicy(const TlsClientPolicy& policy)
	{
		m_tlsClientPolicy = policy;
	}

	const Computer& computer() const
	{
		return m_computer;
	}

	QString computerName() const;

	// the name for the computer tile and its tooltip: computerName(), but for a host found by scanning
	// the name its certificate proved (05-tls.md §5.7); features keep using computerName()
	QString tileName() const;

	Computer::NameSource computerNameSource() const
	{
		return m_computerNameSource;
	}

	State state() const
	{
		return m_state;
	}

	// VncConnection::connectionSerial() of the current connection, 0 without one
	quint64 connectionSerial() const
	{
		const auto connection = vncConnection();
		return connection ? connection->connectionSerial() : 0;
	}

	// transport of the current or last connection attempt (05-tls.md §4.7); a failed connection
	// with a transport error has the state TransportSecurityFailed
	TransportState transportState() const
	{
		return m_transportState;
	}

	TlsError transportError() const
	{
		return m_transportError;
	}

	// why credential arguments (UserLogin, 05-tls.md §7) are not sent to this computer under the
	// current transport and configuration; empty if they are allowed
	QString credentialRefusalReason() const;

	// a connection to this computer's own server without identity where that is legitimate (plain, e.g.
	// without own host certificate, or the ephemeral key of a server without its host key): no warning
	// (05-tls.md §4.6a)
	bool isOwnServerLoopbackTransport() const;

	// TlsVerified with a non-authoritative address: the name the certificate proved (05-tls.md §5.7)
	const QString& verifiedHostName() const
	{
		return m_verifiedHostName;
	}

	bool hasValidFramebuffer() const;

	QSize screenSize() const;

	const QSize& scaledFramebufferSize() const
	{
		return m_scaledFramebufferSize;
	}

	void setScaledFramebufferSize(QSize size);

	QImage scaledFramebuffer() const;

	QImage framebuffer() const;

	const QString& accessControlDetails() const
	{
		return m_accessControlDetails;
	}

	void setAccessControlFailed(const QString& details);

	VeyonCore::ApplicationVersion serverVersion() const
	{
		return m_serverVersion;
	}

	void setServerVersion(VeyonCore::ApplicationVersion version);

	const QString& userLoginName() const
	{
		return m_userLoginName;
	}

	const QString& userFullName() const
	{
		return m_userFullName;
	}

	void setUserInformation(const QString& userLoginName, const QString& userFullName);

	const Veyon::Platform::SessionFunctions::SessionInfo& sessionInfo() const
	{
		return m_sessionInfo;
	}

	void setSessionInfo(const Veyon::Platform::SessionFunctions::SessionInfo& sessionInfo);

	const ScreenList& screens() const
	{
		return m_screens;
	}

	void setScreens(const ScreenList& screens);

	const FeatureUidList& activeFeatures() const
	{
		return m_activeFeatures;
	}

	void setActiveFeatures(const FeatureUidList& activeFeatures);

	Feature::Uid designatedModeFeature() const
	{
		return m_designatedModeFeature;
	}

	void setDesignatedModeFeature(Feature::Uid designatedModeFeature)
	{
		m_designatedModeFeature = designatedModeFeature;
	}

	void sendFeatureMessage(const FeatureMessage& featureMessage);
	bool isMessageQueueEmpty();

	void setUpdateMode(UpdateMode updateMode);
	UpdateMode updateMode() const
	{
		return m_updateMode;
	}

	void setProperty(QUuid propertyId, const QVariant& data);

	QVariant queryProperty(QUuid propertyId);

	Pointer weakPointer();

	template<typename T>
	void executeIfConnected(const T& functor)
	{
		connect(this, &ComputerController::stateChanged, this, [this, functor]() {
			if (state() == State::Connected)
			{
				functor();
			}
		});
	}

private:
	void ping();
	void setMinimumFramebufferUpdateInterval();
	void setQuality();
	void resetWatchdog();
	void restartConnection();

	void updateState();
	void updateTransportState();
	void updateServerVersion();
	void updateActiveFeatures();
	void updateUser();
	void updateSessionInfo();
	void updateScreens();

	void handleFeatureMessage(const FeatureMessage& message);

	static constexpr int ConnectionWatchdogPingDelay = 10000;
#ifdef Q_OS_MACOS
	// allow multiple missed ping replies before forcing a reconnect to avoid false positives under load
	static constexpr int ConnectionWatchdogTimeout = ConnectionWatchdogPingDelay * 6;
#else
	static constexpr int ConnectionWatchdogTimeout = ConnectionWatchdogPingDelay * 2;
#endif
	static constexpr int ServerVersionQueryTimeout = 5000;
	static constexpr int UpdateIntervalDisabled = 5000;

	const Computer m_computer;
	const int m_port;

	UpdateMode m_updateMode{UpdateMode::Disabled};
	Computer::NameSource m_computerNameSource{Computer::NameSource::Default};

	State m_state{State::Disconnected};
	std::optional<TlsClientPolicy> m_tlsClientPolicy;
	TransportState m_transportState{TransportState::Unknown};
	TlsError m_transportError{TlsError::None};
	QString m_verifiedHostName;
	QString m_userLoginName{};
	QString m_userFullName{};
	Veyon::Platform::SessionFunctions::SessionInfo m_sessionInfo{};
	ScreenList m_screens;
	FeatureUidList m_activeFeatures;
	Feature::Uid m_designatedModeFeature;

	QSize m_scaledFramebufferSize{};
	int m_timestamp{0};

	ComputerConnection* m_connection{nullptr};
	QTimer m_pingTimer{this};
	QTimer m_connectionWatchdogTimer{this};

	VeyonCore::ApplicationVersion m_serverVersion{VeyonCore::ApplicationVersion::Unknown};
	QTimer m_serverVersionQueryTimer{this};

	QString m_accessControlDetails{};
	QTimer m_statePollingTimer{this};

	QMap<QUuid, QVariant> m_properties;

Q_SIGNALS:
	void accessControlDetailsChanged();
	void framebufferSizeChanged();
	void framebufferUpdated();
	void userChanged();
	void sessionInfoChanged();
	void screensChanged();
	void stateChanged();
	void transportStateChanged();
	void activeFeaturesChanged();
	void propertyChanged(QUuid propertyId);
};

class VEYON_CORE_EXPORT ComputerControllerList : public QList<ComputerController::Pointer>
{
public:
	using QList::QList;

	// removes all interfaces that refer to the local computer (i.e. the master itself)
	void removeLocalHostInterfaces();
};

VEYON_CORE_EXPORT QDebug operator<<(QDebug stream, ComputerController::Pointer computerController);
VEYON_CORE_EXPORT QDebug operator<<(QDebug stream, const ComputerControllerList& computerControllers);

Q_DECLARE_METATYPE(ComputerController::Pointer)
