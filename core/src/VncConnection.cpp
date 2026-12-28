// SPDX-FileCopyrightText: 2008-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBitmap>
#include <QDeadlineTimer>
#include <QDir>
#include <QHostAddress>
#include <QMutexLocker>
#include <QPixmap>
#include <QRegularExpression>
#include <QTime>

#include "SocketDevice.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "VncClientProtocol.h"
#include "VncConnection.h"
#include "VncEvents.h"
#include "platform/NetworkFunctions.h"
#include "platform/Platform.h"

#include <cstdio>
#include <new>
#include <rfb/rfbclient.h>


rfbBool VncConnection::hookInitFrameBuffer(rfbClient* client)
{
	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	if (connection && connection->m_client == client)
	{
		return connection->initFrameBuffer();
	}

	return false;
}



void VncConnection::hookUpdateFB(rfbClient* client, int x, int y, int w, int h)
{
	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	if (connection)
	{
		if (connection->m_framebufferState != FramebufferState::Valid)
		{
			connection->m_initialFramebufferUpdateRegion += QRect(x, y, w, h);
		}

		if (connection->m_presentingCompleteUpdates)
		{
			// shown with the rest of this framebuffer update, see presentFramebufferUpdate()
			connection->m_updatedRects.append(QRect(x, y, w, h));
		}
		else
		{
			Q_EMIT connection->imageUpdated(x, y, w, h);
		}
	}
}



void VncConnection::hookFinishFrameBufferUpdate(rfbClient* client)
{
	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	if (connection)
	{
		connection->finishFrameBufferUpdate();
	}
}



rfbBool VncConnection::hookHandleCursorPos(rfbClient* client, int x, int y)
{
	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	if (connection)
	{
		Q_EMIT connection->cursorPosChanged(x, y);
	}

	return true;
}



void VncConnection::hookCursorShape(rfbClient* client, int xh, int yh, int w, int h, int bpp)
{
	if (bpp != 4)
	{
		vWarning() << QThread::currentThreadId() << "bytes per pixel != 4";
		return;
	}

	auto cursorShape = QImage(client->rcSource, w, h, w * 4, QImage::Format_RGB32).convertToFormat(QImage::Format_ARGB32);

	const auto* mask = client->rcMask;
	for (int y = 0; y < h; ++y)
	{
		auto* line = reinterpret_cast<QRgb*>(cursorShape.scanLine(y));
		for (int x = 0; x < w; ++x)
		{
			if (mask[y * w + x] == 0)
			{
				line[x] = qRgba(0, 0, 0, 0);
			}
		}
	}

	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	if (connection)
	{
		Q_EMIT connection->cursorShapeUpdated(cursorShape, xh, yh);
	}
}



void VncConnection::hookCutText(rfbClient* client, const char* text, int textlen)
{
	auto connection = static_cast<VncConnection*>(clientData(client, VncConnectionTag));
	const auto cutText = QString::fromUtf8(text, textlen);

	if (connection && cutText.isEmpty() == false)
	{
		Q_EMIT connection->gotCut(cutText);
	}
}



void VncConnection::rfbClientLogDebug(const char* format, ...)
{
	va_list args;
	va_start(args, format);

	static constexpr int MaxMessageLength = 256;
	std::array<char, MaxMessageLength> message{};

	std::vsnprintf(message.data(), message.size(), format, args); // Flawfinder: ignore
	message[MaxMessageLength - 1] = 0;

	va_end(args);

	vDebug() << QThread::currentThreadId() << message.data();
}



void VncConnection::rfbClientLogNone(const char* format, ...)
{
	Q_UNUSED(format);
}



void VncConnection::framebufferCleanup(void* framebuffer)
{
	delete[] static_cast<RfbPixel*>(framebuffer);
}



namespace {

// all connections, for stopAllAndWait(); never destroyed, as connections may outlive static objects
struct ConnectionRegistry
{
	QMutex mutex;
	QList<VncConnection*> connections;
};

ConnectionRegistry& connectionRegistry()
{
	static auto* registry = new ConnectionRegistry;
	return *registry;
}

} // namespace



VncConnection::VncConnection(QObject* parent) :
	QThread(parent),
	m_state(State::Disconnected),
	m_framebufferState(FramebufferState::Invalid),
	m_controlFlags(),
	m_client(nullptr),
	m_host(),
	m_port(-1),
	m_defaultPort(VeyonCore::config().veyonServerPort()),
	m_globalMutex(),
	m_eventQueueMutex(),
	m_updateIntervalSleeper(),
	m_framebufferUpdateInterval(0)
{
	{
		auto& registry = connectionRegistry();
		QMutexLocker locker(&registry.mutex);
		registry.connections.append(this);
	}

	m_transport.setStateChangedHandler([this]() { Q_EMIT transportStateChanged(); });

	// the pin of loopback connections is only as trustworthy as the file it comes from (05-tls.md §4.6a)
	m_ownCertificateFilePath = TlsHostCredentials::certificateFilePath(VeyonCore::config());
	static std::atomic_bool certificatePathWarned{false};
	if (QDir::cleanPath(m_ownCertificateFilePath) != QDir::cleanPath(TlsHostCredentials::defaultCertificateFilePath()) &&
		certificatePathWarned.exchange(true) == false)
	{
		vWarning() << "tls: TLS/HostCertificateFile" << m_ownCertificateFilePath
				   << "is not the default path; it must be writable by administrators only";
	}

	if (VeyonCore::config().useCustomVncConnectionSettings())
	{
		m_threadTerminationTimeout = VeyonCore::config().vncConnectionThreadTerminationTimeout();
		m_connectTimeout = VeyonCore::config().vncConnectionConnectTimeout();
		m_readTimeout = VeyonCore::config().vncConnectionReadTimeout();
		m_connectionRetryInterval = VeyonCore::config().vncConnectionRetryInterval();
		m_messageWaitTimeout = VeyonCore::config().vncConnectionMessageWaitTimeout();
		m_fastFramebufferUpdateInterval = VeyonCore::config().vncConnectionFastFramebufferUpdateInterval();
		m_initialFramebufferUpdateTimeout = VeyonCore::config().vncConnectionInitialFramebufferUpdateTimeout();
		m_framebufferUpdateTimeout = VeyonCore::config().vncConnectionFramebufferUpdateTimeout();
		m_socketKeepaliveIdleTime = VeyonCore::config().vncConnectionSocketKeepaliveIdleTime();
		m_socketKeepaliveInterval = VeyonCore::config().vncConnectionSocketKeepaliveInterval();
		m_socketKeepaliveCount = VeyonCore::config().vncConnectionSocketKeepaliveCount();
	}
}



VncConnection::~VncConnection()
{
	{
		auto& registry = connectionRegistry();
		QMutexLocker locker(&registry.mutex);
		registry.connections.removeAll(this);
	}

	if (isRunning())
	{
		vWarning() << "Waiting for VNC connection thread to finish.";
		wait(m_threadTerminationTimeout);
	}

	if (isRunning())
	{
		vWarning() << "Terminating hanging VNC connection thread!";

		terminate();
		wait();
	}
}



void VncConnection::stopAllAndWait(int timeout)
{
	// Connections of this thread only: nobody else deletes them meanwhile. The others stay valid
	// while the registry is locked, as their destructor starts with unregistering.
	QList<VncConnection*> connections;
	{
		auto& registry = connectionRegistry();
		QMutexLocker locker(&registry.mutex);
		for (auto connection : std::as_const(registry.connections))
		{
			if (connection->thread() == QThread::currentThread())
			{
				connections.append(connection);
			}
		}
	}

	for (auto connection : std::as_const(connections))
	{
		if (connection->isRunning())
		{
			connection->stop();
		}
	}

	// a thread inside a blocking call (connecting to a host that does not answer) may take longer
	const QDeadlineTimer deadline(timeout);
	int runningThreads = 0;
	for (auto connection : std::as_const(connections))
	{
		if (connection->isRunning() && connection->wait(deadline) == false)
		{
			++runningThreads;
		}
	}

	if (runningThreads > 0)
	{
		vWarning() << runningThreads << "VNC connection threads still running";
	}
}



void VncConnection::initLogging(bool debug)
{
	if (debug)
	{
		rfbClientLog = rfbClientLogDebug;
		rfbClientErr = rfbClientLogDebug;
	}
	else
	{
		rfbClientLog = rfbClientLogNone;
		rfbClientErr = rfbClientLogNone;
	}
}



QImage VncConnection::image()
{
	QReadLocker locker(&m_imgLock);
#ifdef Q_OS_MACOS
	// On macOS with Metal renderer, convert from RGB32 to ARGB32 for proper rendering.
	// RGB32 causes white/corrupted blocks with Metal backend, but ARGB32 works correctly.
	return m_image.convertToFormat(QImage::Format_ARGB32);
#else
	return m_image;
#endif
}



void VncConnection::restart()
{
	if (isRunning())
	{
		setControlFlag(ControlFlag::RestartConnection, true);
	}
	else
	{
		setControlFlag(ControlFlag::TerminateThread, false);
		start();
	}
}



void VncConnection::stop()
{
	setClientData(VncConnectionTag, nullptr);

	m_scaledFramebuffer = {};

	setControlFlag(ControlFlag::TerminateThread, true);

	m_updateIntervalSleeper.wakeAll();
}



void VncConnection::stopAndDeleteLater()
{
	if (isRunning())
	{
		setControlFlag(ControlFlag::DeleteAfterFinished, true);
		stop();
	}
	else
	{
		deleteLaterInOwnerThread();
	}
}



void VncConnection::setHost(const QString& host)
{
	QMutexLocker locker(&m_globalMutex);
	m_host = host;

	static const QRegularExpression ipv6MappedRX1{QStringLiteral("^::[fF]{4}:(\\d+.\\d+.\\d+.\\d+)$")};
	static const QRegularExpression ipv6MappedRX2{QStringLiteral("^::[fF]{4}:(\\d+.\\d+.\\d+.\\d+):(\\d+)$")};
	static const QRegularExpression ipv6MappedRX3{QStringLiteral("^\\[::[fF]{4}:(\\d+.\\d+.\\d+.\\d+)\\]:(\\d+)$")};
	static const QRegularExpression ipv6WithPortRX{QStringLiteral("^\\[([0-9a-fA-F:]+)\\]:(\\d+)$")};
	static const QRegularExpression ipv6IrregularWithPortRX{QStringLiteral("^([0-9a-fA-F:]+):(\\d{5})$"), QRegularExpression::InvertedGreedinessOption};
	static const QRegularExpression anyWithPortRX{QStringLiteral("^([^:]+):(\\d+)$")};

	QRegularExpressionMatch match;
	if (
		// if IPv6-mapped IPv4 address use plain IPv4 address as libvncclient cannot handle IPv6-mapped IPv4 addresses on Windows properly
		(match = ipv6MappedRX1.match(m_host)).hasMatch() ||
		(match = ipv6MappedRX2.match(m_host)).hasMatch() ||
		(match = ipv6MappedRX3.match(m_host)).hasMatch() ||
		// any other IPv6 address with port number
		(match = ipv6WithPortRX.match(m_host)).hasMatch() ||
		// irregular IPv6 address + port number specification where port number can be identified if > 9999
		(match = ipv6IrregularWithPortRX.match(m_host)).hasMatch() ||
		// any other notation with trailing port number
		(match = anyWithPortRX.match(m_host)).hasMatch())
	{
		const auto matchedHost = match.captured(1);
		if (matchedHost.isEmpty() == false)
		{
			m_host = matchedHost;
		}

		const auto port = match.captured(2).toInt();
		if (port > 0)
		{
			m_port = port;
		}
	}
}



void VncConnection::setPort(int port)
{
	if (port >= 0)
	{
		QMutexLocker locker(&m_globalMutex);
		m_port = port;
	}
}



void VncConnection::setQuality(VncConnectionConfiguration::Quality quality)
{
	// Quality lists its values best first
	const auto improves = quality < m_quality;

	m_quality = quality;

	// m_client belongs to the connection thread, which may free it at any time (disconnect,
	// failed reconnect): testing it here and then writing to it crashed the master/broker
	// (SIGSEGV in updateEncodingSettingsFromQuality() via setServerVersion()). The new encoding
	// settings are therefore applied by the connection thread, see applyQualityChange().
	setControlFlag(ControlFlag::UpdateQuality, true);

	// an incremental update only resends what changes, so whatever the server sent at the
	// lower quality (JPEG while monitoring) would otherwise stay on screen, in the remote
	// view, until that region changes
	if (improves && isControlFlagSet(ControlFlag::SkipFramebufferUpdates) == false)
	{
		enqueueEvent(new VncFullFramebufferUpdateRequestEvent);
	}
}



void VncConnection::applyQualityChange()
{
	// connection thread only
	if (m_client && isControlFlagSet(ControlFlag::UpdateQuality))
	{
		setControlFlag(ControlFlag::UpdateQuality, false);
		updateEncodingSettingsFromQuality();
		m_client->appData.useRemoteCursor = m_useRemoteCursor ? TRUE : FALSE;
		SetFormatAndEncodings(m_client);
	}
}



void VncConnection::setUseRemoteCursor(bool enabled)
{
	m_useRemoteCursor = enabled;

	// applied by the connection thread together with the other encoding settings, as m_client
	// belongs to it (see setQuality())
	setControlFlag(ControlFlag::UpdateQuality, true);
	m_updateIntervalSleeper.wakeAll();
}



void VncConnection::setDirectoryHostName(const QString& directoryHostName)
{
	QMutexLocker globalLock(&m_globalMutex);
	// never an IP literal or a wildcard (05-tls.md §5.1/§5.2)
	m_directoryHostName = TlsPeerVerifier::normalizedDirectoryHostName(directoryHostName);
	if (m_directoryHostName.isEmpty() && directoryHostName.isEmpty() == false)
	{
		vWarning() << "tls: ignoring invalid directory DNS name" << directoryHostName << "for" << m_host;
	}
}



void VncConnection::setAddressAuthoritative(bool authoritative)
{
	QMutexLocker globalLock(&m_globalMutex);
	m_addressIsAuthoritative = authoritative;
}



void VncConnection::setTlsClientPolicy(const TlsClientPolicy& policy)
{
	QMutexLocker globalLock(&m_globalMutex);
	m_tlsClientPolicy = policy;
}



void VncConnection::setServerReachable()
{
	setControlFlag(ControlFlag::ServerReachable, true);
}



void VncConnection::setScaledSize(QSize s)
{
	QMutexLocker globalLock(&m_globalMutex);

	if (m_scaledSize != s)
	{
		m_scaledSize = s;
		setControlFlag(ControlFlag::ScaledFramebufferNeedsUpdate, true);
	}
}



QImage VncConnection::scaledFramebuffer()
{
	rescaleFramebuffer();
	return m_scaledFramebuffer;
}



void VncConnection::setFramebufferUpdateInterval(int interval)
{
	m_framebufferUpdateInterval = interval;

	if (state() == State::Connected)
	{
		m_updateIntervalSleeper.wakeAll();
	}
}



void VncConnection::rescaleFramebuffer()
{
	if (hasValidFramebuffer() == false || m_scaledSize.isNull())
	{
		m_scaledFramebuffer = {};
		return;
	}

	if (isControlFlagSet(ControlFlag::ScaledFramebufferNeedsUpdate) == false)
	{
		return;
	}

	QReadLocker locker(&m_imgLock);

	if (m_image.isNull() || m_image.size().isValid() == false)
	{
		return;
	}

#ifdef Q_OS_MACOS
	// On macOS with Metal renderer, convert to ARGB32 before scaling
	auto imageToScale = m_image.convertToFormat(QImage::Format_ARGB32);
	m_scaledFramebuffer = imageToScale.scaled(m_scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
#else
	m_scaledFramebuffer = m_image.scaled(m_scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
#endif

	setControlFlag(ControlFlag::ScaledFramebufferNeedsUpdate, false);
}



// the only client data stored in the rfbClient: set once by the connection thread right after
// rfbGetClient(), never changed by other threads (they may run while the connection thread frees
// the client, e.g. inside a failing rfbInitClient())
static int s_connectionTag = 0;



void* VncConnection::clientData(rfbClient* client, int tag)
{
	if (client == nullptr)
	{
		return nullptr;
	}

	// the hooks run in the connection thread, so the connection outlives this call
	const auto connection = static_cast<VncConnection*>(rfbClientGetClientData(client, &s_connectionTag));
	if (connection == nullptr)
	{
		return nullptr;
	}

	QMutexLocker locker(&connection->m_clientDataMutex);
	return connection->m_clientData.value(tag, nullptr);
}



void VncConnection::setClientData(int tag, void* data)
{
	QMutexLocker locker(&m_clientDataMutex);

	if (data)
	{
		m_clientData[tag] = data;
	}
	else
	{
		m_clientData.remove(tag);
	}
}



void VncConnection::run()
{
	while (isControlFlagSet(ControlFlag::TerminateThread) == false)
	{
		QElapsedTimer connectionTimer;
		connectionTimer.start();

		establishConnection();
		handleConnection();
		closeConnection();

		const auto minimumConnectionTime = m_framebufferUpdateInterval > 0 ?
			int(m_framebufferUpdateInterval) :
			m_connectionRetryInterval;
		QThread::msleep(std::max<int>(0, minimumConnectionTime - connectionTimer.elapsed()));
	}

	if (isControlFlagSet(ControlFlag::DeleteAfterFinished))
	{
		deleteLaterInOwnerThread();
	}
}



void VncConnection::establishConnection()
{
	QMutex sleeperMutex;

	setState(State::Connecting);
	setControlFlag(ControlFlag::RestartConnection, false);

	m_framebufferState = FramebufferState::Invalid;

	while (isControlFlagSet(ControlFlag::TerminateThread) == false &&
		   state() != State::Connected) // try to connect as long as the server allows
	{
		m_globalMutex.lock();
		m_client = rfbGetClient(RfbBitsPerSample, RfbSamplesPerPixel, RfbBytesPerPixel);
		m_client->MallocFrameBuffer = hookInitFrameBuffer;
		m_client->canHandleNewFBSize = true;
		m_client->GotFrameBufferUpdate = hookUpdateFB;
		m_client->FinishedFrameBufferUpdate = hookFinishFrameBufferUpdate;
		m_client->HandleCursorPos = hookHandleCursorPos;
		m_client->GotCursorShape = hookCursorShape;
		m_client->GotXCutText = hookCutText;
		m_client->connectTimeout = m_connectTimeout / 1000;
		m_client->readTimeout = m_readTimeout / 1000;
		rfbClientSetClientData(m_client, &s_connectionTag, this);
		m_transport.setParameters(transportParameters());
		m_transport.install(m_client);
		m_globalMutex.unlock();

		setClientData(VncConnectionTag, this);

		Q_EMIT connectionPrepared();

		m_globalMutex.lock();

		if (m_port < 0) // use default port?
		{
			m_client->serverPort = m_defaultPort;
		}
		else
		{
			m_client->serverPort = m_port;
		}

		free(m_client->serverHost);
		m_client->serverHost = strdup(m_host.toUtf8().constData());

		m_globalMutex.unlock();

		setControlFlag(ControlFlag::ServerReachable, false);
		m_framebufferSizeRejected = false;

		const auto clientInitialized = rfbInitClient(m_client, nullptr, nullptr);
		if (clientInitialized == FALSE)
		{
			// rfbInitClient() calls rfbClientCleanup() when failed
			m_client = nullptr;
			m_transport.close();
		}

		// do not continue/sleep when already requested to stop
		if (isControlFlagSet(ControlFlag::TerminateThread))
		{
			return;
		}

		if (clientInitialized)
		{
			m_fullFramebufferUpdateTimer.restart();
			m_incrementalFramebufferUpdateTimer.restart();

			VeyonCore::platform().networkFunctions().configureSocketKeepalive(static_cast<Veyon::Platform::NetworkFunctions::Socket>(m_client->sock), true,
																			  m_socketKeepaliveIdleTime, m_socketKeepaliveInterval, m_socketKeepaliveCount);

			setState(State::Connected);

#ifdef Q_OS_MACOS
			// request the initial full framebuffer update immediately to avoid white/unrefreshed blocks
			requestFrameufferUpdate(FramebufferUpdateType::Full);
#endif
		}
		else
		{
			if (m_transport.error() != TlsError::None)
			{
				setState(State::TransportSecurityFailed);
			}
			else if (m_framebufferSizeRejected)
			{
				setState(State::ConnectionFailed);
			}
			// guess reason why connection failed
			else if (isControlFlagSet(ControlFlag::ServerReachable) == false)
			{
				if (isControlFlagSet(ControlFlag::SkipHostPing))
				{
					setState(State::HostOffline);
				}
				else
				{
					const auto pingResult = VeyonCore::platform().networkFunctions().ping(m_host);
					switch (pingResult)
					{
					case Veyon::Platform::NetworkFunctions::PingResult::ReplyReceived:
						setState(State::ServerNotRunning);
						break;
					case Veyon::Platform::NetworkFunctions::PingResult::NameResolutionFailed:
						setState(State::HostNameResolutionFailed);
						break;
					default:
						setState(State::HostOffline);
					}
				}
			}
			else if (m_framebufferState == FramebufferState::Invalid)
			{
				setState(State::AuthenticationFailed);
			}
			else
			{
				// failed for an unknown reason
				setState(State::ConnectionFailed);
			}

			// wait a bit until next connect
			sleeperMutex.lock();
			if (m_framebufferUpdateInterval > 0)
			{
				m_updateIntervalSleeper.wait(&sleeperMutex, m_framebufferUpdateInterval);
			}
			else
			{
				// default: retry every second
				m_updateIntervalSleeper.wait(&sleeperMutex, m_connectionRetryInterval);
			}
			sleeperMutex.unlock();
		}
	}
}



void VncConnection::handleConnection()
{
	QMutex sleeperMutex;
	QElapsedTimer loopTimer;

	while (state() == State::Connected &&
		   isControlFlagSet(ControlFlag::TerminateThread) == false &&
		   isControlFlagSet(ControlFlag::RestartConnection) == false)
	{
		loopTimer.start();

		const auto waitTimeout = isControlFlagSet(ControlFlag::SkipFramebufferUpdates) ?
			m_messageWaitTimeout / 10 :
			(m_framebufferUpdateInterval > 0 ? m_messageWaitTimeout * 100 : m_messageWaitTimeout);

		const int i = WaitForMessage(m_client, waitTimeout);

		if (isControlFlagSet(ControlFlag::TerminateThread) || i < 0)
		{
			break;
		}
		else if (i)
		{
			// handle all available messages
			bool handledOkay = true;
			do
			{
				handledOkay &= HandleRFBServerMessage(m_client);
			} while (handledOkay && WaitForMessage(m_client, 0));

			if (handledOkay == false)
			{
				break;
			}
		}
		else if (m_fullFramebufferUpdateTimer.elapsed() >= fullFramebufferUpdateTimeout())
		{
			requestFrameufferUpdate(FramebufferUpdateType::Full);
			m_fullFramebufferUpdateTimer.restart();
		}
		else if (m_incrementalFramebufferUpdateTimer.elapsed() > incrementalFramebufferUpdateTimeout())
		{
			requestFrameufferUpdate(FramebufferUpdateType::Incremental);
			m_incrementalFramebufferUpdateTimer.restart();
		}

		const auto throttlingDuration = MinimumFramebufferUpdateInterval - loopTimer.elapsed();
		if (throttlingDuration > 0)
		{
			sleeperMutex.lock();
			m_throttleSleeper.wait(&sleeperMutex, throttlingDuration);
			sleeperMutex.unlock();
		}

		const auto remainingUpdateInterval = m_framebufferUpdateInterval - loopTimer.elapsed();

		// compat with Veyon Server < 4.7
		if (remainingUpdateInterval > 0 &&
			isControlFlagSet(ControlFlag::RequiresManualUpdateRateControl) &&
			isControlFlagSet(ControlFlag::TerminateThread) == false)
		{
			sleeperMutex.lock();
			m_updateIntervalSleeper.wait(&sleeperMutex, remainingUpdateInterval);
			sleeperMutex.unlock();
		}

		applyQualityChange();

		sendEvents();

		updatePresentationMode();
	}
}



void VncConnection::closeConnection()
{
	if (m_client)
	{
		rfbClientCleanup(m_client);
		m_client = nullptr;
	}

	m_transport.close();

	// first, so that enqueueEvent() queues nothing after the discard
	setState(State::Disconnected);

	// events belong to the connection they were queued for: a message (e.g. with credentials) must
	// never go out on the next connection, which may have a weaker transport (05-tls.md §7);
	// ComputerController re-sends what a new connection needs (active features, mode)
	discardEvents();
}



void VncConnection::setState(State state)
{
	static std::atomic<quint64> lastConnectionSerial{0};

	if (state == State::Connected && m_state != State::Connected)
	{
		m_connectionSerial = ++lastConnectionSerial;
	}

	if (m_state.exchange(state) != state)
	{
		Q_EMIT stateChanged();
	}
}



VncClientTransport::Parameters VncConnection::transportParameters()
{
	VncClientTransport::Parameters parameters;
	if (m_tlsClientPolicy.has_value())
	{
		parameters.policy = *m_tlsClientPolicy;
		parameters.verifyLoopbackByOwnCertificate = false;
		// a per-connection policy with pins (the demo pin) identifies its peer by them
		parameters.acceptEphemeralHostKey = parameters.policy.pins.isEmpty();
	}
	else
	{
		parameters.policy = m_configuredTlsClientPolicy;
		// read for every connect, so that a new certificate (enrollment) takes effect without restart
		if (VncClientTransport::isLoopbackTarget(m_host))
		{
			parameters.ownCertificateSpkiSha256 = TlsHostCredentials::leafSpkiSha256(m_ownCertificateFilePath);
			parameters.localServerTlsEnabled = TlsHostCredentials::isLocalServerTlsEnabled(VeyonCore::config());
			parameters.localServerTlsDisabled = VeyonCore::config().tlsServerMode() == VeyonCore::TlsServerMode::Disabled;
		}
	}
	parameters.directoryHostName = m_directoryHostName;
	parameters.addressIsAuthoritative = m_addressIsAuthoritative;

	return parameters;
}



void VncConnection::setControlFlag(VncConnection::ControlFlag flag, bool on)
{
	if (on)
	{
		m_controlFlags |= static_cast<int>(flag);
	}
	else
	{
		m_controlFlags &= ~static_cast<int>(flag);
	}
}



bool VncConnection::isControlFlagSet(VncConnection::ControlFlag flag)
{
	return m_controlFlags & static_cast<int>(flag);
}



bool VncConnection::isFramebufferSizeSupported(int width, int height)
{
	// a server denying access announces an empty framebuffer before it sends the reason
	return width >= 0 && height >= 0 &&
		width <= VncClientProtocol::MaximumFramebufferDimension &&
		height <= VncClientProtocol::MaximumFramebufferDimension &&
		qint64(width) * height <= MaximumFramebufferPixels;
}



bool VncConnection::initFrameBuffer()
{
	if (m_client->format.bitsPerPixel != RfbBitsPerSample * RfbBytesPerPixel)
	{
		vCritical() << "Bits per pixel does not match" << m_client->format.bitsPerPixel;
		return false;
	}

	// the size comes from the server (ServerInit and every later size change)
	if (isFramebufferSizeSupported(m_client->width, m_client->height) == false)
	{
		vCritical() << "unsupported framebuffer size" << m_client->width << m_client->height << "of host" << host();
		m_framebufferSizeRejected = true;
		return false;
	}

	const auto pixelCount = static_cast<size_t>(m_client->width) * static_cast<size_t>(m_client->height);

	// value-initialized, i.e. black
	auto pixels = new (std::nothrow) RfbPixel[pixelCount]();
	if (pixels == nullptr)
	{
		vCritical() << "could not allocate a framebuffer of" << m_client->width << m_client->height << "for host" << host();
		m_framebufferSizeRejected = true;
		return false;
	}

	m_client->frameBuffer = reinterpret_cast<uint8_t*>(pixels);

	// initialize framebuffer image which just wraps the allocated memory and ensures cleanup after last
	// image copy using the framebuffer gets destroyed
	m_framebuffer = QImage(m_client->frameBuffer, m_client->width, m_client->height, QImage::Format_RGB32,
						   framebufferCleanup, m_client->frameBuffer);
	m_updatedRects.clear();
	m_completeUpdatesUnavailable = false;
	setPresentedImage(isControlFlagSet(ControlFlag::PresentCompleteUpdates));

	// set up pixel format according to QImage
	m_client->format.redShift = 16;
	m_client->format.greenShift = 8;
	m_client->format.blueShift = 0;
	m_client->format.redMax = 0xff;
	m_client->format.greenMax = 0xff;
	m_client->format.blueMax = 0xff;

	// the current settings are applied right here; the flag is cleared before they are read, so that a
	// change made meanwhile is applied afterwards
	setControlFlag(ControlFlag::UpdateQuality, false);
	m_client->appData.useRemoteCursor = m_useRemoteCursor ? TRUE : FALSE;
	m_client->appData.useBGR233 = false;
	updateEncodingSettingsFromQuality();

	m_framebufferState = FramebufferState::Initialized;
	m_initialFramebufferUpdateRegion = {};
	m_initialFramebufferUpdateTimer.restart();

	Q_EMIT framebufferSizeChanged(m_client->width, m_client->height);

	return true;
}



void VncConnection::requestFrameufferUpdate(FramebufferUpdateType updateType)
{
	if (isControlFlagSet(ControlFlag::SkipFramebufferUpdates) == false)
	{
		switch (updateType)
		{
		case FramebufferUpdateType::Incremental:
			SendIncrementalFramebufferUpdateRequest(m_client);
			break;
		case FramebufferUpdateType::Full:
			SendFramebufferUpdateRequest(m_client, 0, 0, m_client->width, m_client->height, false);
			break;
		}
	}
}



void VncConnection::finishFrameBufferUpdate()
{
	presentFramebufferUpdate();
	updatePresentationMode();

	m_incrementalFramebufferUpdateTimer.restart();
	m_fullFramebufferUpdateTimer.restart();

	if (m_framebufferState != FramebufferState::Valid)
	{
		// the first framebuffer updates may contain pseudo-encodings only (e.g. cursor shape or
		// position) or parts of the framebuffer, so it would still be black (zero-initialized) in
		// parts - only treat it as valid once it has been received completely (or after the initial
		// update timeout, for servers not sending a complete one)
		const QRegion framebufferRegion(0, 0, m_client->width, m_client->height);
		if (framebufferRegion.subtracted(m_initialFramebufferUpdateRegion).isEmpty() ||
			(m_initialFramebufferUpdateRegion.isEmpty() == false &&
			 m_initialFramebufferUpdateTimer.elapsed() > m_initialFramebufferUpdateTimeout))
		{
			m_framebufferState = FramebufferState::Valid;
			m_initialFramebufferUpdateRegion = {};
		}
	}
	setControlFlag(ControlFlag::ScaledFramebufferNeedsUpdate, true);

	Q_EMIT framebufferUpdateComplete();
}



void VncConnection::presentFramebufferUpdate()
{
	if (m_updatedRects.isEmpty())
	{
		return;
	}

	const auto bounds = m_framebuffer.rect();
	const auto* source = m_framebuffer.constBits();
	const auto sourceStride = m_framebuffer.bytesPerLine();

	m_imgLock.lockForWrite();

	// a reader still holding the previous image keeps it intact: bits() detaches from it
	auto* target = m_image.bits();
	const auto targetStride = m_image.bytesPerLine();

	if (target)
	{
		for (const auto& updatedRect : std::as_const(m_updatedRects))
		{
			const auto rect = updatedRect.intersected(bounds);
			const auto rowBytes = static_cast<size_t>(rect.width()) * RfbBytesPerPixel;
			for (int y = rect.top(); y <= rect.bottom(); ++y)
			{
				memcpy(target + y * targetStride + rect.left() * RfbBytesPerPixel,
					   source + y * sourceStride + rect.left() * RfbBytesPerPixel, rowBytes);
			}
		}
	}

	m_imgLock.unlock();

	if (target == nullptr)
	{
		// no memory to detach from the image a reader holds: show the buffer LibVNCClient decodes into
		m_completeUpdatesUnavailable = true;
		setPresentedImage(false);
	}

	for (const auto& rect : std::as_const(m_updatedRects))
	{
		Q_EMIT imageUpdated(rect.x(), rect.y(), rect.width(), rect.height());
	}

	m_updatedRects.clear();
}



void VncConnection::updatePresentationMode()
{
	const auto requested = isControlFlagSet(ControlFlag::PresentCompleteUpdates);
	if (requested == m_presentingCompleteUpdates || m_framebuffer.isNull() ||
		(requested && m_completeUpdatesUnavailable))
	{
		return;
	}

	// called between framebuffer updates only, so the buffer holds a complete one
	setPresentedImage(requested);
}



void VncConnection::setPresentedImage(bool completeUpdates)
{
	// the copy of a large framebuffer can fail; then the buffer itself is shown, as without complete
	// updates, until the framebuffer is set up again
	auto image = completeUpdates ? m_framebuffer.copy() : m_framebuffer;
	if (completeUpdates && image.isNull() && m_framebuffer.isNull() == false)
	{
		vWarning() << "no memory for a second framebuffer of host" << host();
		m_completeUpdatesUnavailable = true;
		completeUpdates = false;
		image = m_framebuffer;
	}

	m_presentingCompleteUpdates = completeUpdates;

	m_imgLock.lockForWrite();
	m_image = image;
	m_imgLock.unlock();
}



int VncConnection::fullFramebufferUpdateTimeout() const
{
	return m_framebufferState == FramebufferState::Valid ?
		m_framebufferUpdateTimeout :
		std::max(int(m_framebufferUpdateInterval), m_initialFramebufferUpdateTimeout);
}



int VncConnection::incrementalFramebufferUpdateTimeout() const
{
	return std::max(MinimumFramebufferUpdateInterval,
					m_framebufferState == FramebufferState::Valid ?
						int(m_framebufferUpdateInterval) :
						std::min(int(m_framebufferUpdateInterval), m_initialFramebufferUpdateTimeout));
}



void VncConnection::updateEncodingSettingsFromQuality()
{
	m_client->appData.encodingsString = m_quality == VncConnectionConfiguration::Quality::Highest ?
		"zrle ultra copyrect hextile zlib corre rre raw" :
		"tight zywrle zrle ultra";

	m_client->appData.compressLevel =
		m_quality == VncConnectionConfiguration::Quality::Highest ? 1 : 9;

	m_client->appData.qualityLevel = [this] {
		switch (m_quality)
		{
		case VncConnectionConfiguration::Quality::Highest: return 9;
		case VncConnectionConfiguration::Quality::High: return 7;
		case VncConnectionConfiguration::Quality::Medium: return 5;
		case VncConnectionConfiguration::Quality::Low: return 3;
		case VncConnectionConfiguration::Quality::Lowest: return 0;
		}
		return 5;
	}();

	m_client->appData.enableJPEG = m_quality != VncConnectionConfiguration::Quality::Highest;
}



void VncConnection::sendEvents()
{
	m_eventQueueMutex.lock();

	while (m_eventQueue.isEmpty() == false)
	{
		auto event = m_eventQueue.dequeue();

		// credentials are checked again here, in the connection thread, against the transport the
		// event would actually go out on (05-tls.md §7): the sender checked an earlier state; counted
		// before the queue is seen empty
		const auto dropCredentials = event->carriesCredentials() && m_transport.allowsCredentialArguments() == false;
		if (dropCredentials)
		{
			++m_droppedCredentialEventCount;
		}

		// unlock the queue mutex during the runtime of ClientEvent::fire()
		m_eventQueueMutex.unlock();

		if (dropCredentials)
		{
			vWarning() << "dropping message with credentials for" << QString::fromUtf8(m_client->serverHost)
					   << "- not allowed on transport" << m_transport.state();
		}
		else if (isControlFlagSet(ControlFlag::TerminateThread) == false)
		{
			event->fire(m_client);
		}

		delete event;

		// and lock it again
		m_eventQueueMutex.lock();
	}

	m_eventQueueMutex.unlock();
}



void VncConnection::deleteLaterInOwnerThread()
{
	// delete the connection in the thread it has been created in (e.g. the main thread in Veyon Master or
	// the worker thread of the WebAPI controller) - the main thread is not guaranteed to run an event loop
	// (e.g. it is blocked in StartServiceCtrlDispatcher() in veyon-service on Windows) so posting deletion
	// to it would leak the connection including its framebuffer
	deleteLater();
}



void VncConnection::enqueueEvent(VncEvent* event)
{
	{
		// checked under the queue lock: closeConnection() sets the state before discarding the queue
		QMutexLocker lock(&m_eventQueueMutex);
		if (state() != State::Connected)
		{
			lock.unlock();
			delete event;
			return;
		}
		m_eventQueue.enqueue(event);
	}

	m_updateIntervalSleeper.wakeAll();
}



void VncConnection::discardEvents()
{
	QMutexLocker lock(&m_eventQueueMutex);
	qDeleteAll(m_eventQueue);
	m_eventQueue.clear();
}



bool VncConnection::isEventQueueEmpty()
{
	QMutexLocker lock(&m_eventQueueMutex);
	return m_eventQueue.isEmpty();
}



void VncConnection::mouseEvent(int x, int y, int buttonMask)
{
	enqueueEvent(new VncPointerEvent(x, y, buttonMask));
}



void VncConnection::keyEvent(KeyCode key, bool pressed)
{
	enqueueEvent(new VncKeyEvent(key, pressed));
}



void VncConnection::clientCut(const QString& text)
{
	enqueueEvent(new VncClientCutEvent(text));
}



qint64 VncConnection::libvncClientDispatcher(char* buffer, const qint64 bytes,
											 SocketDevice::SocketOperation operation, void* user)
{
	auto client = static_cast<rfbClient*>(user);
	switch (operation)
	{
	case SocketDevice::SocketOpRead:
		return ReadFromRFBServer(client, buffer, static_cast<unsigned int>(bytes)) ? bytes : 0;

	case SocketDevice::SocketOpWrite:
		return WriteToRFBServer(client, buffer, static_cast<unsigned int>(bytes)) ? bytes : 0;
	}

	return 0;
}
