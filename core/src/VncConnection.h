// SPDX-FileCopyrightText: 2008-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QQueue>
#include <QReadWriteLock>
#include <QRegion>
#include <QThread>
#include <QTimer>
#include <QWaitCondition>

#include "SocketDevice.h"
#include "VeyonCore.h"
#include "VncClientTransport.h"
#include "VncConnectionConfiguration.h"

using rfbClient = struct _rfbClient;

class VncEvent;

class VEYON_CORE_EXPORT VncConnection : public QThread
{
	Q_OBJECT
public:
	using KeyCode = unsigned int;

	enum class FramebufferState {
		Invalid,
		Initialized,
		Valid
	};

	enum class FramebufferUpdateType {
		Full,
		Incremental
	};

	enum class State {
		None,
		Disconnected,
		Connecting,
		HostOffline,
		HostNameResolutionFailed,
		ServerNotRunning,
		AuthenticationFailed,
		AccessControlFailed,
		ConnectionFailed,
		TransportSecurityFailed, // TLS transport failed, see transportError()
		Connected
	};
	Q_ENUM(State)

	explicit VncConnection(QObject* parent = nullptr);

	static void initLogging(bool debug);

	static constexpr int ShutdownTimeout = 3000;

	// Stops the threads of all connections that belong to the calling thread and waits for them
	// (at most timeout ms in total). For the end of the program: a connection that is released with
	// stopAndDeleteLater() is deleted by the event loop, which does not run any more then, so its
	// thread would still use the objects of VeyonCore while they are destroyed.
	static void stopAllAndWait(int timeout = ShutdownTimeout);

	QImage image();

	void restart();
	void stop();
	void stopAndDeleteLater();

	void setHost(const QString& host);
	void setPort(int port);

	State state() const
	{
		return m_state;
	}

	bool isConnected() const
	{
		return state() == State::Connected && isRunning();
	}

	// unique for every established connection of any VncConnection (0: never connected), so that a
	// reconnect is noticed even if the state is read only after it (Connected → … → Connected)
	quint64 connectionSerial() const
	{
		return m_connectionSerial;
	}

	const QString& host() const
	{
		return m_host;
	}

	// IP targets: the host name the directory associates with the address (TLS verification,
	// 05-tls.md §5.1/§5.2)
	void setDirectoryHostName(const QString& directoryHostName);

	// false if the host's address does not identify it (05-tls.md §5.7)
	void setAddressAuthoritative(bool authoritative);

	// see VncClientTransport::verifiedName()
	QString verifiedHostName() const
	{
		return m_transport.verifiedName();
	}

	// overrides TlsClientPolicy::fromConfiguration() for this connection, also for loopback targets
	// (e.g. the demo client's pin, 05-tls.md §8a.4); takes effect with the next connect
	void setTlsClientPolicy(const TlsClientPolicy& policy);

	// of the current or last connection attempt; also readable from the authentication hook
	TransportState transportState() const
	{
		return m_transport.state();
	}

	TlsError transportError() const
	{
		return m_transport.error();
	}

	// see VncClientTransport::stateAndError()
	std::pair<TransportState, TlsError> transportStateAndError() const
	{
		return m_transport.stateAndError();
	}

	// see VncClientTransport::isDowngradeSuspected(); for the authentication hook
	bool isDowngradeSuspected() const
	{
		return m_transport.isDowngradeSuspected();
	}

	// see VncClientTransport::downgradeError()
	TlsError downgradeError() const
	{
		return m_transport.downgradeError();
	}

	// see VncClientTransport::allowsLogonCredentials(); for the authentication hook
	bool allowsLogonCredentials() const
	{
		return m_transport.allowsLogonCredentials();
	}

	// see VncClientTransport::peerSpkiSha256(); for the authentication hook
	QByteArray peerSpkiSha256() const
	{
		return m_transport.peerSpkiSha256();
	}

	// a transport security failure found by the authentication hook (connection thread only)
	void setTransportError(TlsError error)
	{
		m_transport.reportFailure(error);
	}

	void setQuality(VncConnectionConfiguration::Quality quality);

	void setUseRemoteCursor(bool enabled);

	void setServerReachable();

	// takes ownership; events are only queued while connected (deleted otherwise) and belong to that connection
	void enqueueEvent(VncEvent* event);
	bool isEventQueueEmpty();

	// messages with credentials dropped right before sending since the transport did not allow them
	// (05-tls.md §7), counted over the lifetime of this object
	int droppedCredentialEventCount() const
	{
		return m_droppedCredentialEventCount;
	}

	/** \brief Returns whether framebuffer data is valid, i.e. at least one full FB update received */
	bool hasValidFramebuffer() const
	{
		return m_framebufferState == FramebufferState::Valid;
	}

	void setScaledSize(QSize s);

	QImage scaledFramebuffer();

	void setFramebufferUpdateInterval(int interval);

	void setSkipFramebufferUpdates(bool on)
	{
		setControlFlag(ControlFlag::SkipFramebufferUpdates, on);
	}

	void setSkipHostPing(bool on)
	{
		setControlFlag(ControlFlag::SkipHostPing, on);
	}

	void setRequiresManualUpdateRateControl(bool on)
	{
		setControlFlag(ControlFlag::RequiresManualUpdateRateControl, on);
	}

	/** \brief Decode into a buffer of the connection's own and hand out complete updates only
	 *
	 * Without it, image() wraps the buffer LibVNCClient decodes into, so a reader painting or
	 * encoding it at full size can catch an update half written. With it, each connection keeps a
	 * second framebuffer. Takes effect between two framebuffer updates. */
	void setPresentCompleteUpdates(bool on)
	{
		setControlFlag(ControlFlag::PresentCompleteUpdates, on);
	}

	void rescaleFramebuffer();

	static constexpr int VncConnectionTag = 0x590123;

	// tagged data for the libvncclient hooks of this connection; setClientData() may be called from
	// any thread (the data is kept here, not in the rfbClient, which only the connection thread uses)
	static void* clientData(rfbClient* client, int tag);
	void setClientData(int tag, void* data);

	static qint64 libvncClientDispatcher(char* buffer, const qint64 bytes,
										 SocketDevice::SocketOperation operation, void* user);

	void mouseEvent(int x, int y, int buttonMask);
	void keyEvent(KeyCode key, bool pressed);
	void clientCut(const QString& text);

Q_SIGNALS:
	void connectionPrepared();
	void imageUpdated(int x, int y, int w, int h);
	void framebufferUpdateComplete();
	void framebufferSizeChanged(int w, int h);
	void cursorPosChanged(int x, int y);
	void cursorShapeUpdated(const QImage& cursorShape, int xh, int yh);
	void gotCut(const QString& text);
	void stateChanged();
	void transportStateChanged();

protected:
	void run() override;

private:
	// RFB parameters
	using RfbPixel = uint32_t;
	static constexpr int RfbBitsPerSample = 8;
	static constexpr int RfbSamplesPerPixel = 3;
	static constexpr int RfbBytesPerPixel = sizeof(RfbPixel);
	// 512 MiB per framebuffer, e.g. 16384x8192
	static constexpr qint64 MaximumFramebufferPixels = 128 * 1024 * 1024;

	enum class ControlFlag {
		ScaledFramebufferNeedsUpdate = 0x01,
		ServerReachable = 0x02,
		TerminateThread = 0x04,
		RestartConnection = 0x08,
		DeleteAfterFinished = 0x10,
		SkipHostPing = 0x20,
		RequiresManualUpdateRateControl = 0x40,
		SkipFramebufferUpdates = 0x80,
		PresentCompleteUpdates = 0x100,
		UpdateQuality = 0x200,
	};

	~VncConnection() override;

	void establishConnection();
	void handleConnection();
	void closeConnection();

	void setState(State state);

	// with m_globalMutex held
	VncClientTransport::Parameters transportParameters();

	void setControlFlag(ControlFlag flag, bool on);
	bool isControlFlagSet(ControlFlag flag);

	static bool isFramebufferSizeSupported(int width, int height);
	bool initFrameBuffer();
	void requestFrameufferUpdate(FramebufferUpdateType updateType);
	void finishFrameBufferUpdate();
	void presentFramebufferUpdate();
	void setPresentedImage(bool completeUpdates);
	void updatePresentationMode();

	int fullFramebufferUpdateTimeout() const;
	int incrementalFramebufferUpdateTimeout() const;

	void updateEncodingSettingsFromQuality();
	void applyQualityChange();

	void sendEvents();
	void discardEvents();

	void deleteLaterInOwnerThread();

	// hooks for LibVNCClient
	static int8_t hookInitFrameBuffer(rfbClient* client);
	static void hookUpdateFB(rfbClient* client, int x, int y, int w, int h);
	static void hookFinishFrameBufferUpdate(rfbClient* client);
	static int8_t hookHandleCursorPos(rfbClient* client, int x, int y);
	static void hookCursorShape(rfbClient* client, int xh, int yh, int w, int h, int bpp);
	static void hookCutText(rfbClient* client, const char* text, int textlen);
	static void rfbClientLogDebug(const char* format, ...);
	static void rfbClientLogNone(const char* format, ...);
	static void framebufferCleanup(void* framebuffer);

	// intervals and timeouts
	int m_threadTerminationTimeout{VncConnectionConfiguration::DefaultThreadTerminationTimeout};
	int m_connectTimeout{VncConnectionConfiguration::DefaultConnectTimeout};
	int m_readTimeout{VncConnectionConfiguration::DefaultReadTimeout};
	int m_connectionRetryInterval{VncConnectionConfiguration::DefaultConnectionRetryInterval};
	int m_messageWaitTimeout{VncConnectionConfiguration::DefaultMessageWaitTimeout};
	int m_fastFramebufferUpdateInterval{VncConnectionConfiguration::DefaultFastFramebufferUpdateInterval};
	int m_initialFramebufferUpdateTimeout{VncConnectionConfiguration::DefaultInitialFramebufferUpdateTimeout};
	int m_framebufferUpdateTimeout{VncConnectionConfiguration::DefaultFramebufferUpdateTimeout};
	int m_socketKeepaliveIdleTime{VncConnectionConfiguration::DefaultSocketKeepaliveIdleTime};
	int m_socketKeepaliveInterval{VncConnectionConfiguration::DefaultSocketKeepaliveInterval};
	int m_socketKeepaliveCount{VncConnectionConfiguration::DefaultSocketKeepaliveCount};
	static constexpr int MinimumFramebufferUpdateInterval = 10;

	// states and flags
	std::atomic<State> m_state;
	std::atomic<quint64> m_connectionSerial{0};
	std::atomic<FramebufferState> m_framebufferState;
	// connection thread only
	bool m_framebufferSizeRejected{false};
	// the copy for complete updates could not be allocated for the current framebuffer
	bool m_completeUpdatesUnavailable{false};
	QAtomicInt m_controlFlags;

	// connection parameters and data
	rfbClient* m_client;
	std::atomic<VncConnectionConfiguration::Quality> m_quality{VncConnectionConfiguration::Quality::Highest};
	QString m_host;
	int m_port;
	int m_defaultPort{-1};
	std::atomic_bool m_useRemoteCursor{false};
	QString m_directoryHostName;
	bool m_addressIsAuthoritative{true};
	std::optional<TlsClientPolicy> m_tlsClientPolicy;
	// from the configuration, read in the main thread
	TlsClientPolicy m_configuredTlsClientPolicy{TlsClientPolicy::fromConfiguration()};
	QString m_ownCertificateFilePath;
	VncClientTransport m_transport;

	// thread and timing control
	QMutex m_globalMutex;
	QMutex m_clientDataMutex;
	QHash<int, void*> m_clientData;
	QMutex m_eventQueueMutex;
	QWaitCondition m_throttleSleeper;
	QWaitCondition m_updateIntervalSleeper;
	QAtomicInt m_framebufferUpdateInterval;
	QElapsedTimer m_fullFramebufferUpdateTimer{};
	QElapsedTimer m_incrementalFramebufferUpdateTimer{};

	// queue for RFB and custom events
	QQueue<VncEvent*> m_eventQueue;
	std::atomic<int> m_droppedCredentialEventCount{0};

	// framebuffer data and thread synchronization objects
	QImage m_framebuffer{};					 // LibVNCClient's buffer, written by the connection thread only
	QList<QRect> m_updatedRects{};			 // decoded since the last presented update, when presenting
	bool m_presentingCompleteUpdates{false}; // connection thread only
	QImage m_image{};						 // m_framebuffer itself, or a copy that receives complete updates only
	QImage m_scaledFramebuffer{};
	QSize m_scaledSize{};
	QReadWriteLock m_imgLock{};

	// parts of the framebuffer received since it has been initialized, connection thread only
	QRegion m_initialFramebufferUpdateRegion{};
	QElapsedTimer m_initialFramebufferUpdateTimer{};
};
