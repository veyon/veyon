// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QSettings>
#include <QSignalSpy>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "AuthenticationCredentials.h"
#include "ComputerConnection.h"
#include "ConnectionLimiter.h"
#include "DemoConfiguration.h"
#include "DemoServer.h"
#include "DemoServerPinRequest.h"
#include "DemoTls.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"

#include <memory>

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
Q_DECLARE_METATYPE(DemoTls::ServerError)
Q_DECLARE_METATYPE(DemoTls::StartAction)
#endif

// Demo over TLS with an ephemeral key pinned through the Veyon connection (05-tls.md §8a, §10): the
// key and the transport decisions (DemoTls), the master's wait for the pin (DemoServerPinRequest)
// and the real DemoServer behind its TlsSniffingServer with real demo client connections
// (ComputerConnection with VncConnection and token authentication) on loopback.

IMPLEMENT_CONFIG_PROXY(DemoConfiguration)

namespace {

constexpr int Timeout = 30000;
// a class of 64 viewers starting at the same moment (05-tls.md §8)
constexpr int ViewerCount = 64;

// ServerInit for a 16x16 framebuffer, 32 bpp, depth 24, true colour, name "test"
QByteArray serverInitMessage()
{
	return QByteArray::fromHex("00100010"
							   "20180001"
							   "00ff00ff00ff"
							   "100800"
							   "000000"
							   "00000004") +
		QByteArrayLiteral("test");
}

} // namespace


// the VNC server the demo server reads the screen from: RFB 3.8 without authentication, then
// everything the demo server sends is ignored (no framebuffer updates)
class FakeVncServer : public QObject
{
	Q_OBJECT
public:
	FakeVncServer()
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				handleConnection(m_server.nextPendingConnection());
			}
		});
	}

	bool listen()
	{
		return m_server.listen(QHostAddress::LocalHost);
	}

	quint16 port() const
	{
		return m_server.serverPort();
	}

	// every (re)start of the demo server's stream is a new connection
	int connectionCount() const
	{
		return m_connectionCount;
	}

private:
	enum class State {
		Version,
		SecurityType,
		ClientInit,
		Running,
	};

	void handleConnection(QTcpSocket* socket)
	{
		++m_connectionCount;
		socket->setParent(this);
		auto state = std::make_shared<State>(State::Version);
		connect(socket, &QTcpSocket::readyRead, socket, [socket, state]() {
			while (true)
			{
				switch (*state)
				{
				case State::Version:
					if (socket->bytesAvailable() < 12)
					{
						return;
					}
					socket->read(12);
					// one security type: None
					socket->write(QByteArray::fromHex("0101"));
					*state = State::SecurityType;
					break;
				case State::SecurityType:
					if (socket->bytesAvailable() < 1)
					{
						return;
					}
					socket->read(1);
					socket->write(QByteArray::fromHex("00000000"));
					*state = State::ClientInit;
					break;
				case State::ClientInit:
					if (socket->bytesAvailable() < 1)
					{
						return;
					}
					socket->read(1);
					socket->write(serverInitMessage());
					*state = State::Running;
					break;
				case State::Running:
					if (handleClientMessage(socket) == false)
					{
						return;
					}
					break;
				}
			}
		});
		socket->write(QByteArrayLiteral("RFB 003.008\n"));
	}

	// answers every FramebufferUpdateRequest with a full 16x16 update (raw), ignores everything else
	static bool handleClientMessage(QTcpSocket* socket)
	{
		if (socket->bytesAvailable() < 1)
		{
			return false;
		}

		const auto messageType = quint8(socket->peek(1).at(0));
		qint64 size = 0;
		switch (messageType)
		{
		case 0: size = 20; break; // SetPixelFormat
		case 3: size = 10; break; // FramebufferUpdateRequest
		case 4: size = 8; break;  // KeyEvent
		case 5: size = 6; break;  // PointerEvent
		case 2:					  // SetEncodings
			if (socket->bytesAvailable() < 4)
			{
				return false;
			}
			size = 4 + 4 * qFromBigEndian<quint16>(socket->peek(4).constData() + 2);
			break;
		default:
			socket->readAll();
			return false;
		}

		if (socket->bytesAvailable() < size)
		{
			return false;
		}
		socket->read(size);

		if (messageType == 3)
		{
			socket->write(QByteArray::fromHex("00000001"		 // FramebufferUpdate, one rectangle
											  "0000000000100010" // 0,0 16x16
											  "00000000") +		 // raw
						  QByteArray(16 * 16 * 4, '\x40'));
		}

		return true;
	}

	QTcpServer m_server;
	int m_connectionCount = 0;
};



// Viewers that share one source address which is not loopback (sessions of a terminal server, computers
// behind NAT): the listener tests run on loopback, which the limiter of the demo listener exempts from
// its per-address limits. This gateway forwards connections to the demo server and applies a
// ConnectionLimiter with the demo listener's limits for one shared address in its place: refused
// connections are closed at once, a connection counts as authenticated with the first framebuffer update
// (everything the server sends before is smaller).
class SharedAddressGateway : public QObject
{
	Q_OBJECT
public:
	SharedAddressGateway(const ConnectionLimiter::Config& limits, quint16 demoServerPort) :
		m_limiter(limits),
		m_demoServerPort(demoServerPort)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				handleConnection(m_server.nextPendingConnection());
			}
		});
	}

	bool listen()
	{
		return m_server.listen(QHostAddress::LocalHost);
	}

	quint16 port() const
	{
		return m_server.serverPort();
	}

	int refusedCount() const
	{
		return m_refusedCount;
	}

private:
	static constexpr qint64 AuthenticatedByteCount = 1000;

	struct Link
	{
		qint64 bytesFromServer = 0;
		bool reported = false;
	};

	void handleConnection(QTcpSocket* client)
	{
		client->setParent(this);
		if (m_limiter.admit(m_sharedAddress) == false)
		{
			++m_refusedCount;
			client->abort();
			client->deleteLater();
			return;
		}

		auto upstream = new QTcpSocket(client);
		auto link = std::make_shared<Link>();
		connect(client, &QTcpSocket::readyRead, upstream, [client, upstream]() {
			upstream->write(client->readAll());
		});
		connect(upstream, &QTcpSocket::readyRead, client, [this, client, upstream, link]() {
			const auto data = upstream->readAll();
			link->bytesFromServer += data.size();
			if (link->reported == false && link->bytesFromServer >= AuthenticatedByteCount)
			{
				link->reported = true;
				m_limiter.authenticated(m_sharedAddress);
			}
			client->write(data);
		});
		const auto close = [this, client, link]() {
			if (link->reported == false)
			{
				link->reported = true;
				m_limiter.closed(m_sharedAddress, false);
			}
			client->abort();
			client->deleteLater();
		};
		connect(client, &QTcpSocket::disconnected, client, close);
		connect(upstream, &QTcpSocket::disconnected, client, close);
		upstream->connectToHost(QHostAddress::LocalHost, m_demoServerPort);
	}

	const QHostAddress m_sharedAddress{QStringLiteral("192.0.2.10")};
	ConnectionLimiter m_limiter;
	const quint16 m_demoServerPort;
	QTcpServer m_server;
	int m_refusedCount = 0;
};



// a plain demo client speaking RFB itself, for what VncConnection never sends
class RawDemoClient
{
public:
	explicit RawDemoClient(quint16 port)
	{
		m_socket.connectToHost(QHostAddress::LocalHost, port);
	}

	QTcpSocket& socket()
	{
		return m_socket;
	}

	// processes events while waiting, since the demo server's listener runs in this thread
	bool waitForBytes(qint64 size, int timeout = Timeout)
	{
		QElapsedTimer timer;
		timer.start();
		while (m_socket.bytesAvailable() < size)
		{
			if (timer.elapsed() > timeout || m_socket.state() == QAbstractSocket::UnconnectedState)
			{
				return m_socket.bytesAvailable() >= size;
			}
			QTest::qWait(10);
		}
		return true;
	}

	bool receiveMessage(VariantArrayMessage& message)
	{
		QElapsedTimer timer;
		timer.start();
		while (message.isReadyForReceive() == false)
		{
			if (timer.elapsed() > Timeout || m_socket.state() == QAbstractSocket::UnconnectedState)
			{
				return false;
			}
			QTest::qWait(10);
		}
		return message.receive();
	}

	// RFB 3.8 with Veyon token authentication up to the ServerInit message
	bool authenticate(const QByteArray& token)
	{
		if (waitForBytes(12) == false || m_socket.read(12) != QByteArrayLiteral("RFB 003.008\n"))
		{
			return false;
		}
		m_socket.write(QByteArrayLiteral("RFB 003.008\n"));

		// one security type: Veyon
		if (waitForBytes(2) == false)
		{
			return false;
		}
		m_socket.write(m_socket.read(2).right(1));

		VariantArrayMessage authTypes(&m_socket);
		if (receiveMessage(authTypes) == false)
		{
			return false;
		}
		VariantArrayMessage(&m_socket).write(int(RfbVeyonAuth::Token)).write(QString{}).send();

		VariantArrayMessage acknowledge(&m_socket);
		if (receiveMessage(acknowledge) == false)
		{
			return false;
		}
		VariantArrayMessage(&m_socket).write(token).send();

		// SecurityResult OK
		if (waitForBytes(4) == false || m_socket.read(4) != QByteArray(4, 0))
		{
			return false;
		}

		// ClientInit (shared), ServerInit with a 4-byte name
		m_socket.write(QByteArray(1, 1));
		return waitForBytes(24 + 4) && m_socket.read(24 + 4).size() == 28;
	}

private:
	QTcpSocket m_socket;
};



// records DemoServerPinRequest::startDemoClients()
struct ClientStartRecorder
{
	explicit ClientStartRecorder(DemoServerPinRequest& request)
	{
		QObject::connect(&request, &DemoServerPinRequest::startDemoClients, &request,
						 [this](const DemoServerPinRequest::DemoClientStarts& demoClientStarts, const QString& pin) {
			calls.append({demoClientStarts, pin});
		});
	}

	qsizetype count() const
	{
		return calls.size();
	}

	QList<QPair<DemoServerPinRequest::DemoClientStarts, QString>> calls;
};



class DemoTlsTest : public QObject
{
	Q_OBJECT
private:
	using Credentials = DemoTls::ServerCredentials;

	// QSKIP() must be called from the test function itself
	bool isTlsUnavailable() const
	{
		return VeyonCore::isTlsAvailable() == false || m_credentials.has_value() == false;
	}

	static TlsServerPolicy configuredPolicy(VeyonCore::TlsServerMode mode)
	{
		TlsServerPolicy policy;
		policy.mode = mode;
		return policy;
	}

	std::unique_ptr<DemoServer> startDemoServer(const TlsServerPolicy& policy) const
	{
		VncServerEndpoint vncServerEndpoint;
		vncServerEndpoint.port = m_vncServer.port();
		auto demoServer = std::make_unique<DemoServer>(vncServerEndpoint, Veyon::Crypto::SecureBuffer{},
													   Veyon::Crypto::SecureBuffer::fromByteArray(m_demoAccessToken),
													   *m_configuration, policy, 0, nullptr);
		if (demoServer->isListening() == false)
		{
			return nullptr;
		}
		return demoServer;
	}

	static void stopDemoServer(std::unique_ptr<DemoServer> demoServer)
	{
		// deletes itself once all connection threads have finished
		demoServer.release()->terminate();
	}

	// a demo client connection (token authentication) with the given TLS policy
	static ComputerConnection* startDemoClient(quint16 port, const TlsClientPolicy& policy)
	{
		auto connection = new ComputerConnection;
		auto vncConnection = connection->vncConnection();
		vncConnection->setHost(QStringLiteral("127.0.0.1"));
		vncConnection->setPort(port);
		vncConnection->setSkipHostPing(true);
		vncConnection->setTlsClientPolicy(policy);
		vncConnection->start();
		return connection;
	}

	static void stopDemoClient(ComputerConnection* connection)
	{
		connection->stopAndDeleteLater();
	}

	static TlsClientPolicy clientPolicy(const QString& pin)
	{
		return DemoTls::clientPolicy(pin, VeyonCore::TlsClientMode::Prefer).value_or(TlsClientPolicy{});
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("DemoTlsTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::LegacyCrypto) |
								   VeyonCore::InitializationFlag::AuthenticationCredentials);
		m_configuration = std::make_unique<DemoConfiguration>(&VeyonCore::config());

		// what the demo client worker does (DemoFeaturePlugin, StartDemoClient): every connection of
		// this process authenticates with the demo access token
		m_demoAccessToken = CryptoCore::generateChallenge();
		VeyonCore::authenticationCredentials().setToken(Veyon::Crypto::SecureBuffer::fromByteArray(m_demoAccessToken));

		QVERIFY(m_vncServer.listen());

		m_credentials = DemoTls::generateServerCredentials();
	}

	void cleanupTestCase()
	{
		// connection threads finish asynchronously
		QTest::qWait(500);
		m_configuration.reset();
		delete m_core;
		m_core = nullptr;
	}

	void generatedCredentials()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto now = QDateTime::currentDateTimeUtc();
		const auto credentials = DemoTls::generateServerCredentials(now);
		QVERIFY(credentials.has_value());

		const auto& chain = credentials->credentials.certificateChain();
		QCOMPARE(chain.size(), 1);
		const auto certificate = Veyon::Crypto::Certificate::fromDer(chain.first().toDer());
		QVERIFY(certificate.has_value());

		// the single SPKI pin definition (05-tls.md §5.1)
		QCOMPARE(credentials->pin, certificate->spkiFingerprint());
		QVERIFY(credentials->pin.startsWith(QLatin1String("sha256:")));
		QVERIFY(TlsClientPolicy::parseFingerprint(credentials->pin).has_value());

		QVERIFY(certificate->isSelfSigned());
		QCOMPARE(certificate->publicKey().algorithm(), Veyon::Crypto::KeyAlgorithm::EcP256);
		QCOMPARE(credentials->credentials.privateKey().algorithm(), QSsl::Ec);
		QVERIFY(qAbs(certificate->notBefore().secsTo(now) - 5 * 60) <= 2);
		QVERIFY(qAbs(now.secsTo(certificate->notAfter()) - 24 * 60 * 60) <= 2);

		// a new key for every demo
		const auto otherCredentials = DemoTls::generateServerCredentials(now);
		QVERIFY(otherCredentials.has_value());
		QVERIFY(otherCredentials->pin != credentials->pin);
	}

	void serverPolicy_data()
	{
		QTest::addColumn<VeyonCore::TlsServerMode>("configuredMode");
		QTest::addColumn<bool>("withKey");
		QTest::addColumn<bool>("pinnedClientsOnly");
		QTest::addColumn<bool>("starts");
		QTest::addColumn<VeyonCore::TlsServerMode>("mode");

		using Mode = VeyonCore::TlsServerMode;
		QTest::newRow("Optional, key") << Mode::Optional << true << false << true << Mode::Optional;
		QTest::newRow("Required, key") << Mode::Required << true << false << true << Mode::Required;
		QTest::newRow("Disabled, key") << Mode::Disabled << true << false << true << Mode::Optional;
		QTest::newRow("Optional, no key") << Mode::Optional << false << false << true << Mode::Disabled;
		QTest::newRow("Disabled, no key") << Mode::Disabled << false << false << true << Mode::Disabled;
		QTest::newRow("Required, no key") << Mode::Required << false << false << false << Mode::Required;
		// all demo clients get the pin (4.12 master, WebAPI): plain demo clients are refused
		QTest::newRow("Optional, key, pinned clients") << Mode::Optional << true << true << true << Mode::Required;
		QTest::newRow("Disabled, key, pinned clients") << Mode::Disabled << true << true << true << Mode::Required;
		QTest::newRow("Optional, no key, pinned clients") << Mode::Optional << false << true << true << Mode::Disabled;
		QTest::newRow("Required, no key, pinned clients") << Mode::Required << false << true << false << Mode::Required;
	}

	void serverPolicy()
	{
		QFETCH(VeyonCore::TlsServerMode, configuredMode);
		QFETCH(bool, withKey);
		QFETCH(bool, pinnedClientsOnly);
		QFETCH(bool, starts);
		QFETCH(VeyonCore::TlsServerMode, mode);

		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto configured = configuredPolicy(configuredMode);
		configured.sniffTimeoutMs = 123;
		const auto policy = DemoTls::serverPolicy(configured, withKey ? &*m_credentials : nullptr, pinnedClientsOnly);
		QCOMPARE(policy.has_value(), starts);
		if (starts)
		{
			QCOMPARE(policy->mode, mode);
			QCOMPARE(policy->hasCredentials(), withKey);
			QCOMPARE(policy->sniffTimeoutMs, 123);
		}
	}

	void startAction_data()
	{
		QTest::addColumn<TransportState>("transportState");
		QTest::addColumn<VeyonCore::TlsClientMode>("clientMode");
		QTest::addColumn<DemoTls::StartAction>("action");

		using Action = DemoTls::StartAction;
		using Mode = VeyonCore::TlsClientMode;
		QTest::newRow("verified") << TransportState::TlsVerified << Mode::Prefer << Action::RequestPin;
		QTest::newRow("unverified") << TransportState::TlsUnverified << Mode::Prefer << Action::RequestPin;
		QTest::newRow("ephemeral") << TransportState::TlsEphemeral << Mode::Prefer << Action::RequestPin;
		QTest::newRow("verified, Required") << TransportState::TlsVerified << Mode::Required << Action::RequestPin;
		QTest::newRow("plain") << TransportState::Plain << Mode::Prefer << Action::StartPlain;
		QTest::newRow("plain, Disabled") << TransportState::Plain << Mode::Disabled << Action::StartPlain;
		QTest::newRow("plain, Required") << TransportState::Plain << Mode::Required << Action::Refuse;
		QTest::newRow("unknown") << TransportState::Unknown << Mode::Prefer << Action::WaitForTransport;
		QTest::newRow("failed") << TransportState::Failed << Mode::Required << Action::WaitForTransport;
	}

	void startAction()
	{
		QFETCH(TransportState, transportState);
		QFETCH(VeyonCore::TlsClientMode, clientMode);
		QFETCH(DemoTls::StartAction, action);

		QCOMPARE(DemoTls::startAction(transportState, clientMode), action);
	}

	void clientPolicy()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto spkiSha256 = TlsClientPolicy::parseFingerprint(m_credentials->pin);
		QVERIFY(spkiSha256.has_value());

		// pin: TLS required, only this key, no name, no CA
		for (const auto mode : {VeyonCore::TlsClientMode::Disabled, VeyonCore::TlsClientMode::Prefer, VeyonCore::TlsClientMode::Required})
		{
			const auto policy = DemoTls::clientPolicy(m_credentials->pin, mode);
			QVERIFY(policy.has_value());
			QCOMPARE(policy->mode, VeyonCore::TlsClientMode::Required);
			QCOMPARE(policy->pins.size(), 1);
			QVERIFY(policy->pins.first().host.isEmpty());
			QCOMPARE(policy->pins.first().spkiSha256, *spkiSha256);
			QVERIFY(policy->caCertificates.isEmpty());
		}

		// no pin (4.11 master or demo server): plain unless TLS is required
		QCOMPARE(DemoTls::clientPolicy({}, VeyonCore::TlsClientMode::Prefer)->mode, VeyonCore::TlsClientMode::Disabled);
		QCOMPARE(DemoTls::clientPolicy({}, VeyonCore::TlsClientMode::Disabled)->mode, VeyonCore::TlsClientMode::Disabled);
		QVERIFY(DemoTls::clientPolicy({}, VeyonCore::TlsClientMode::Required).has_value() == false);

		// malformed pin: never connect
		QVERIFY(DemoTls::clientPolicy(QStringLiteral("sha256:1234"), VeyonCore::TlsClientMode::Prefer).has_value() == false);
		QVERIFY(DemoTls::clientPolicy(m_credentials->pin.mid(7), VeyonCore::TlsClientMode::Prefer).has_value() == false);
	}

	void pinRequestWithPin()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		ClientStartRecorder readySpy(request);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		request.setConnectionState(VncConnection::State::Connected, TransportState::Unknown);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(readySpy.count(), 0);

		// a late reply for an earlier demo start (review F3), or one without request id
		QVERIFY(request.requestId().isEmpty() == false);
		DemoServerPinRequest otherRequest(VeyonCore::TlsClientMode::Prefer);
		QVERIFY(otherRequest.requestId() != request.requestId());
		request.handleServerStatus(otherRequest.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		request.handleServerStatus({}, m_credentials->pin, DemoTls::ServerError::None);
		request.handleServerStatus(otherRequest.requestId(), {}, DemoTls::ServerError::ListenFailed);
		QCOMPARE(readySpy.count(), 0);
		QCOMPARE(failedSpy.count(), 0);

		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(readySpy.count(), 1);
		QCOMPARE(readySpy.calls.first().second, m_credentials->pin);
		QVERIFY(request.isReady());

		// further reports (the master repeats StartDemoServer) change nothing
		request.handleServerStatus(request.requestId(), {}, DemoTls::ServerError::ListenFailed);
		QCOMPARE(readySpy.count(), 1);
		QCOMPARE(failedSpy.count(), 0);
	}

	// further computers while waiting for the pin and after it (mode enforcement, review F2)
	void pinRequestCollectsDemoClientStarts()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto computerA = ComputerController::Pointer::create(Computer({}, QStringLiteral("a"), QStringLiteral("192.0.2.1")));
		const auto computerB = ComputerController::Pointer::create(Computer({}, QStringLiteral("b"), QStringLiteral("192.0.2.2")));
		const auto computerC = ComputerController::Pointer::create(Computer({}, QStringLiteral("c"), QStringLiteral("192.0.2.3")));
		const auto computerD = ComputerController::Pointer::create(Computer({}, QStringLiteral("d"), QStringLiteral("192.0.2.4")));
		const auto featureUid = Feature::Uid::createUuid();

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		ClientStartRecorder recorder(request);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);

		request.addDemoClientStarts({{featureUid, {}, {computerA, computerB}}});
		request.addDemoClientStarts({{featureUid, {}, {computerC}}});
		// stopped again before the pin arrived
		request.removeComputerControllers({computerB});
		QVERIFY(request.hasPendingDemoClientStarts());
		QCOMPARE(recorder.count(), 0);

		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 1);
		QCOMPARE(recorder.calls.at(0).second, m_credentials->pin);
		const auto& started = recorder.calls.at(0).first;
		QCOMPARE(started.size(), 2);
		QCOMPARE(started.at(0).computerControllers, ComputerControllerList({computerA}));
		QCOMPARE(started.at(1).computerControllers, ComputerControllerList({computerC}));
		QVERIFY(request.hasPendingDemoClientStarts() == false);

		// the pin is kept: a computer added later starts at once
		request.addDemoClientStarts({{featureUid, {}, {computerD}}});
		QCOMPARE(recorder.count(), 2);
		QCOMPARE(recorder.calls.at(1).second, m_credentials->pin);
		QCOMPARE(recorder.calls.at(1).first.constFirst().computerControllers, ComputerControllerList({computerD}));

		// all stopped before the pin arrived: nothing left to wait for
		DemoServerPinRequest stoppedRequest(VeyonCore::TlsClientMode::Prefer);
		stoppedRequest.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		stoppedRequest.addDemoClientStarts({{featureUid, {}, {computerA}}});
		stoppedRequest.removeComputerControllers({computerA});
		QVERIFY(stoppedRequest.hasPendingDemoClientStarts() == false);
	}

	// a plain demo (TLS disabled on purpose) starts without a warning, a refused one names the computer
	void pinRequestPlainOrRefused()
	{
		DemoServerPinRequest disabledRequest(VeyonCore::TlsClientMode::Disabled);
		ClientStartRecorder recorder(disabledRequest);
		disabledRequest.setConnectionState(VncConnection::State::Connected, TransportState::Plain);
		QVERIFY(disabledRequest.isReady());
		QCOMPARE(recorder.count(), 1);
		QVERIFY(recorder.calls.first().second.isEmpty());

		// TLS/ClientMode=Required: refused, "Demo not possible without TLS on <host>"
		DemoServerPinRequest requiredRequest(VeyonCore::TlsClientMode::Required);
		requiredRequest.setHostName(QStringLiteral("pc42"));
		QSignalSpy failedSpy(&requiredRequest, &DemoServerPinRequest::failed);
		requiredRequest.setConnectionState(VncConnection::State::Connected, TransportState::Plain);
		QCOMPARE(failedSpy.count(), 1);
		QVERIFY(failedSpy.first().first().toString().startsWith(QLatin1String("Demo not possible without TLS on pc42")));
	}

	// a demo server host without encrypted connections (Veyon 4.11, encryption disabled) fails the demo
	// at once instead of after the timeout (05-tls.md §8a.2)
	void pinRequestFailsForUnsupportedHost()
	{
		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		request.setHostName(QStringLiteral("pc42"));
		ClientStartRecorder recorder(request);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		// other failures may pass with the retries of the connection
		request.setConnectionState(VncConnection::State::TransportSecurityFailed, TransportState::Failed, 1,
								   TlsError::PinMismatch);
		QCOMPARE(failedSpy.count(), 0);

		request.setConnectionState(VncConnection::State::TransportSecurityFailed, TransportState::Failed, 2,
								   TlsError::TlsRequiredPeerPlain);
		QCOMPARE(failedSpy.count(), 1);
		QCOMPARE(failedSpy.first().first().toString(),
				 QStringLiteral("Demo not possible: pc42 does not support encrypted connections. Please update Veyon "
								"on that computer to 4.12."));
		QVERIFY(failedSpy.first().at(1).toBool());
		QCOMPARE(recorder.count(), 0);
		QVERIFY(request.isFailed());

		// once only
		request.setConnectionState(VncConnection::State::TransportSecurityFailed, TransportState::Failed, 3,
								   TlsError::TlsRequiredPeerPlain);
		QCOMPARE(failedSpy.count(), 1);
	}

	// a disconnected or reconnecting connection reports the transport of its last attempt (review F4)
	void pinRequestIgnoresStaleTransport()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		ClientStartRecorder recorder(request);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		// was plain, has just dropped
		request.setConnectionState(VncConnection::State::Disconnected, TransportState::Plain);
		request.setConnectionState(VncConnection::State::Connecting, TransportState::Plain);
		request.setConnectionState(VncConnection::State::HostOffline, TransportState::Plain);
		QCOMPARE(recorder.count(), 0);
		QCOMPARE(failedSpy.count(), 0);

		// TLS/ClientMode=Required: no refusal on a stale plain state either
		DemoServerPinRequest requiredRequest(VeyonCore::TlsClientMode::Required);
		QSignalSpy requiredFailedSpy(&requiredRequest, &DemoServerPinRequest::failed);
		requiredRequest.setConnectionState(VncConnection::State::Disconnected, TransportState::Plain);
		QCOMPARE(requiredFailedSpy.count(), 0);

		// reconnected with TLS: wait for the pin
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(recorder.count(), 0);
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 1);
		QCOMPARE(recorder.calls.first().second, m_credentials->pin);
	}

	// reconnected while the demo runs: the demo server may have been restarted with a new key (N1)
	void pinRequestRefreshesAfterReconnect()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto computer = ComputerController::Pointer::create(Computer({}, QStringLiteral("a"), QStringLiteral("192.0.2.1")));
		const auto featureUid = Feature::Uid::createUuid();
		const auto newCredentials = DemoTls::generateServerCredentials();
		QVERIFY(newCredentials.has_value());

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer, 300);
		ClientStartRecorder recorder(request);
		QSignalSpy statusRequestedSpy(&request, &DemoServerPinRequest::statusRequested);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		const auto firstRequestId = request.requestId();
		request.handleServerStatus(firstRequestId, m_credentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady());

		// staying connected asks for nothing
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(statusRequestedSpy.count(), 0);

		// reconnect: asked for again with a new request id, late joiners wait for the answer
		request.setConnectionState(VncConnection::State::Connecting, TransportState::TlsUnverified);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(statusRequestedSpy.count(), 1);
		const auto secondRequestId = statusRequestedSpy.first().first().toString();
		QCOMPARE(secondRequestId, request.requestId());
		QVERIFY(secondRequestId != firstRequestId);
		QVERIFY(request.isReady() == false);

		request.addDemoClientStarts({{featureUid, {}, {computer}}});
		QCOMPARE(recorder.count(), 1);

		// a late reply for the first request changes nothing
		request.handleServerStatus(firstRequestId, m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 1);

		request.handleServerStatus(secondRequestId, newCredentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady());
		QCOMPARE(recorder.count(), 2);
		QCOMPARE(recorder.calls.at(1).second, newCredentials->pin);
		QCOMPARE(request.pin(), newCredentials->pin);

		// no answer after another reconnect: the known pin stays in use
		request.setConnectionState(VncConnection::State::Disconnected, TransportState::TlsUnverified);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(statusRequestedSpy.count(), 2);
		QTRY_VERIFY_WITH_TIMEOUT(request.isReady(), 5000);
		QCOMPARE(request.pin(), newCredentials->pin);
		QCOMPARE(failedSpy.count(), 0);

		// reconnected without TLS: no answer can come, late joiners get the known pin at once (review D3)
		request.setConnectionState(VncConnection::State::Disconnected, TransportState::Unknown);
		request.setConnectionState(VncConnection::State::Connected, TransportState::Unknown);
		QCOMPARE(statusRequestedSpy.count(), 3);
		QVERIFY(request.isReady() == false);
		const auto startsBefore = recorder.count();
		request.addDemoClientStarts({{featureUid, {}, {computer}}});
		QCOMPARE(recorder.count(), startsBefore);
		request.setConnectionState(VncConnection::State::Connected, TransportState::Plain);
		QVERIFY(request.isReady());
		QCOMPARE(recorder.count(), startsBefore + 1);
		QCOMPARE(recorder.calls.last().second, newCredentials->pin);
		QCOMPARE(failedSpy.count(), 0);

		// a failed reconnect neither (review F8), whatever the reason: the demo keeps running
		request.setConnectionState(VncConnection::State::Disconnected, TransportState::Unknown);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		QCOMPARE(statusRequestedSpy.count(), 4);
		QVERIFY(request.isReady() == false);
		request.setConnectionState(VncConnection::State::TransportSecurityFailed, TransportState::Failed, 0,
								   TlsError::TlsRequiredPeerPlain);
		QVERIFY(request.isReady());
		QCOMPARE(request.pin(), newCredentials->pin);
		QCOMPARE(failedSpy.count(), 0);
	}

	// a reconnect is told by the connection serial, also if the state was read as Connected each time, and
	// one during a refresh asks the new connection (review D2); a new key reported unasked makes the
	// request ask again (review D1)
	void pinRequestNoticesEveryReconnectAndNewKey()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto newCredentials = DemoTls::generateServerCredentials();
		QVERIFY(newCredentials.has_value());

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer, 300);
		QSignalSpy statusRequestedSpy(&request, &DemoServerPinRequest::statusRequested);

		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 7);
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady());

		// the same connection asks for nothing
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 7);
		QCOMPARE(statusRequestedSpy.count(), 0);

		// Connected → Disconnected → Connected before the state was read again
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 8);
		QCOMPARE(statusRequestedSpy.count(), 1);
		const auto firstRefreshId = request.requestId();

		// another reconnect while refreshing: asked again with a new id and a new timeout
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 9);
		QCOMPARE(statusRequestedSpy.count(), 2);
		QVERIFY(request.requestId() != firstRefreshId);
		request.handleServerStatus(firstRefreshId, newCredentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady() == false);
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady());

		// the same key reported unasked changes nothing, a new one makes the request ask again
		request.handleServerStatus({}, m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(statusRequestedSpy.count(), 2);
		QVERIFY(request.isReady());
		request.handleServerStatus({}, newCredentials->pin, DemoTls::ServerError::None);
		QCOMPARE(statusRequestedSpy.count(), 3);
		QVERIFY(request.isReady() == false);
		// the unasked pin is never taken
		QCOMPARE(request.pin(), m_credentials->pin);
		request.handleServerStatus(request.requestId(), newCredentials->pin, DemoTls::ServerError::None);
		QCOMPARE(request.pin(), newCredentials->pin);

		// a reconnect read together with the stale Failed transport of an earlier attempt (review H3):
		// asked, not finished with the old pin, and the transport update that follows asks nothing more
		request.setConnectionState(VncConnection::State::Connected, TransportState::Failed, 10,
								   TlsError::HandshakeFailed);
		QCOMPARE(statusRequestedSpy.count(), 4);
		QVERIFY(request.isReady() == false);
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 10);
		QCOMPARE(statusRequestedSpy.count(), 4);
		QVERIFY(request.isReady() == false);
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QVERIFY(request.isReady());
		QCOMPARE(request.pin(), m_credentials->pin);
	}

	// running demo clients refuse the new key of a restarted demo server: they are started again with
	// the new pin, late joiners with the current one (WP12 follow-up)
	void pinRequestRestartsRunningClientsWithNewKey()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto newCredentials = DemoTls::generateServerCredentials();
		QVERIFY(newCredentials.has_value());

		const auto firstClients = Feature::Uid{QUuid::createUuid()};
		const auto lateClients = Feature::Uid{QUuid::createUuid()};

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer, 300);
		ClientStartRecorder recorder(request);

		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 1);
		request.addDemoClientStarts({{firstClients, {}, {}}});
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 1);
		request.addDemoClientStarts({{lateClients, {}, {}}});
		QCOMPARE(recorder.count(), 2);
		QCOMPARE(recorder.calls.last().first.size(), 1);
		QCOMPARE(recorder.calls.last().first.constFirst().featureUid, lateClients);
		QCOMPARE(recorder.calls.last().second, m_credentials->pin);

		// a reconnect with the same key starts nobody again
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 2);
		request.handleServerStatus(request.requestId(), m_credentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 3);
		QVERIFY(recorder.calls.last().first.isEmpty());

		// a new key: all running clients get the new pin
		request.handleServerStatus({}, newCredentials->pin, DemoTls::ServerError::None);
		request.handleServerStatus(request.requestId(), newCredentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 4);
		QCOMPARE(recorder.calls.last().second, newCredentials->pin);
		QCOMPARE(recorder.calls.last().first.size(), 2);
		QCOMPARE(recorder.calls.last().first.at(0).featureUid, firstClients);
		QCOMPARE(recorder.calls.last().first.at(1).featureUid, lateClients);

		// and only once
		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified, 3);
		request.handleServerStatus(request.requestId(), newCredentials->pin, DemoTls::ServerError::None);
		QCOMPARE(recorder.count(), 5);
		QVERIFY(recorder.calls.last().first.isEmpty());
	}

	void pinRequestPlain()
	{
		// 4.11 demo server host (plain connection): plain demo
		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		ClientStartRecorder readySpy(request);
		request.setConnectionState(VncConnection::State::Connected, TransportState::Plain);
		QCOMPARE(readySpy.count(), 1);
		QVERIFY(readySpy.calls.first().second.isEmpty());

		// TLS/ClientMode=Required: refused
		DemoServerPinRequest requiredRequest(VeyonCore::TlsClientMode::Required);
		ClientStartRecorder requiredReadySpy(requiredRequest);
		QSignalSpy requiredFailedSpy(&requiredRequest, &DemoServerPinRequest::failed);
		requiredRequest.setConnectionState(VncConnection::State::Connected, TransportState::Plain);
		QCOMPARE(requiredReadySpy.count(), 0);
		QCOMPARE(requiredFailedSpy.count(), 1);
	}

	void pinRequestServerErrors_data()
	{
		QTest::addColumn<QString>("pin");
		QTest::addColumn<DemoTls::ServerError>("error");

		// Required without key on the demo host refuses the demo (05-tls.md §8a.3)
		QTest::newRow("TLS required without key") << QString{} << DemoTls::ServerError::TlsRequiredWithoutKey;
		QTest::newRow("running without TLS") << QString{} << DemoTls::ServerError::RunningWithoutTls;
		QTest::newRow("key generation failed") << QString{} << DemoTls::ServerError::KeyGenerationFailed;
		QTest::newRow("listen failed") << QString{} << DemoTls::ServerError::ListenFailed;
		QTest::newRow("unknown error") << QString{} << DemoTls::ServerError(42);
		QTest::newRow("no pin") << QString{} << DemoTls::ServerError::None;
		QTest::newRow("malformed pin") << QStringLiteral("sha256:00") << DemoTls::ServerError::None;
	}

	void pinRequestServerErrors()
	{
		QFETCH(QString, pin);
		QFETCH(DemoTls::ServerError, error);

		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer);
		ClientStartRecorder readySpy(request);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsVerified);
		request.handleServerStatus(request.requestId(), pin, error);
		QCOMPARE(readySpy.count(), 0);
		QCOMPARE(failedSpy.count(), 1);
		QVERIFY(failedSpy.first().first().toString().isEmpty() == false);
		// only another master's demo server is left running
		QCOMPARE(failedSpy.first().at(1).toBool(), error != DemoTls::ServerError::RunningWithoutTls);
	}

	void pinTimeoutFailsStart()
	{
		DemoServerPinRequest request(VeyonCore::TlsClientMode::Prefer, 300);
		ClientStartRecorder readySpy(request);
		QSignalSpy failedSpy(&request, &DemoServerPinRequest::failed);

		request.setConnectionState(VncConnection::State::Connected, TransportState::TlsUnverified);
		// a plain reconnect after the pin was requested does not start a plain demo
		request.setConnectionState(VncConnection::State::Connected, TransportState::Plain);

		QVERIFY(failedSpy.wait(5000));
		QCOMPARE(failedSpy.count(), 1);
		QCOMPARE(readySpy.count(), 0);

		// no transport decision at all
		DemoServerPinRequest unreachableRequest(VeyonCore::TlsClientMode::Prefer, 300);
		QSignalSpy unreachableFailedSpy(&unreachableRequest, &DemoServerPinRequest::failed);
		unreachableRequest.setConnectionState(VncConnection::State::Connected, TransportState::Unknown);
		QVERIFY(unreachableFailedSpy.wait(5000));
	}

	void tlsDemoWithPin()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), &*m_credentials));
		QVERIFY(demoServer);

		auto client = startDemoClient(demoServer->serverPort(), clientPolicy(m_credentials->pin));
		QTRY_COMPARE_WITH_TIMEOUT(client->vncConnection()->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(client->vncConnection()->transportState(), TransportState::TlsVerified);

		stopDemoClient(client);
		stopDemoServer(std::move(demoServer));
	}

	void wrongPinRefused()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), &*m_credentials));
		QVERIFY(demoServer);

		// a fake demo server (or the pin of another demo)
		const auto otherCredentials = DemoTls::generateServerCredentials();
		QVERIFY(otherCredentials.has_value());

		auto client = startDemoClient(demoServer->serverPort(), clientPolicy(otherCredentials->pin));
		QTRY_COMPARE_WITH_TIMEOUT(client->vncConnection()->transportError(), TlsError::PinMismatch, Timeout);
		QTRY_COMPARE_WITH_TIMEOUT(client->vncConnection()->state(), VncConnection::State::TransportSecurityFailed, Timeout);
		QCOMPARE(client->vncConnection()->transportState(), TransportState::Failed);

		stopDemoClient(client);
		stopDemoServer(std::move(demoServer));
	}

	void plainClientInOptional()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), &*m_credentials));
		QVERIFY(demoServer);

		// a 4.11 demo client, or a 4.12 one started without a pin
		auto client = startDemoClient(demoServer->serverPort(), clientPolicy({}));
		QTRY_COMPARE_WITH_TIMEOUT(client->vncConnection()->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(client->vncConnection()->transportState(), TransportState::Plain);

		stopDemoClient(client);
		stopDemoServer(std::move(demoServer));
	}

	void plainClientRefusedInRequired()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Required), &*m_credentials));
		QVERIFY(demoServer);

		auto plainClient = startDemoClient(demoServer->serverPort(), clientPolicy({}));
		auto tlsClient = startDemoClient(demoServer->serverPort(), clientPolicy(m_credentials->pin));
		QTRY_COMPARE_WITH_TIMEOUT(tlsClient->vncConnection()->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(tlsClient->vncConnection()->transportState(), TransportState::TlsVerified);

		QTest::qWait(1000);
		QVERIFY(plainClient->vncConnection()->state() != VncConnection::State::Connected);

		stopDemoClient(plainClient);
		stopDemoClient(tlsClient);
		stopDemoServer(std::move(demoServer));
	}

	void plainDemoServer()
	{
		// no key requested (4.11 master or plain connection to the demo host): plain demo server
		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), nullptr));
		QVERIFY(demoServer);

		auto client = startDemoClient(demoServer->serverPort(), clientPolicy({}));
		QTRY_COMPARE_WITH_TIMEOUT(client->vncConnection()->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(client->vncConnection()->transportState(), TransportState::Plain);

		stopDemoClient(client);
		stopDemoServer(std::move(demoServer));
	}

	// the read buffer of a demo client is limited (review F5), but large enough for the largest client
	// message after authentication: SetEncodings with 65535 encodings
	void largeClientMessage()
	{
		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), nullptr));
		QVERIFY(demoServer);

		RawDemoClient client(demoServer->serverPort());
		QVERIFY(client.authenticate(m_demoAccessToken));

		constexpr int EncodingCount = 65535;
		QByteArray setEncodings = QByteArray::fromHex("0200ffff");
		setEncodings.append(QByteArray(EncodingCount * 4, 0));
		QVERIFY(setEncodings.size() > DemoServer::PreAuthReadBufferSize);
		QVERIFY(setEncodings.size() < DemoServer::ReadBufferSize);
		client.socket().write(setEncodings);
		// FramebufferUpdateRequest (full, 16x16): answered only if SetEncodings was consumed completely
		client.socket().write(QByteArray::fromHex("03000000000000100010"));

		// a framebuffer update queued by the demo server from the VNC server
		QVERIFY(client.waitForBytes(4));
		QCOMPARE(quint8(client.socket().peek(1).at(0)), quint8(0));

		stopDemoServer(std::move(demoServer));
	}

	// the listener's limiter configuration (05-tls.md §8): 64 viewers from one address that is not
	// loopback (a terminal server) start at once; the listener tests run on loopback, which the limiter
	// exempts from the per-address bucket, so the configuration is checked here directly
	void connectionLimitsAdmitAClassFromOneAddress()
	{
		qint64 now = 1000;
		ConnectionLimiter limiter(
			DemoServer::connectionLimits(), [&now]() { return now; }, [](const QHostAddress&) { return false; });
		const QHostAddress terminalServer(QStringLiteral("192.0.2.10"));

		for (int i = 0; i < ViewerCount; ++i)
		{
			QVERIFY2(limiter.admit(terminalServer), qPrintable(QStringLiteral("viewer %1").arg(i)));
		}
		QVERIFY(limiter.admit(terminalServer) == false);

		// one more per second, and no backoff after failed authentications (the token is the gate)
		limiter.closed(terminalServer, true);
		now += 1000;
		QVERIFY(limiter.admit(terminalServer));

		// at most 256 unauthenticated viewers in total
		for (int host = 1; host <= 4; ++host)
		{
			const QHostAddress other(QStringLiteral("198.51.100.%1").arg(host));
			for (int i = 0; i < ViewerCount; ++i)
			{
				(void)limiter.admit(other);
			}
		}
		QCOMPARE(limiter.preAuthCount(), DemoServer::ConnectionLimitPreAuthMax);
	}

	// a restart of the stream (late viewer, lagging viewer, restart of the VNC server) makes all viewers
	// reconnect at once, several times within a minute: none of them may be held back by the limits
	// of their shared address
	void connectionLimitsAdmitRestartsOfAClassFromOneAddress()
	{
		qint64 now = 1000;
		ConnectionLimiter limiter(
			DemoServer::connectionLimits(), [&now]() { return now; }, [](const QHostAddress&) { return false; });
		const QHostAddress terminalServer(QStringLiteral("192.0.2.10"));

		const auto restart = [&limiter, &terminalServer](int viewerCount) {
			int admitted = 0;
			for (int i = 0; i < viewerCount; ++i)
			{
				if (limiter.admit(terminalServer))
				{
					limiter.authenticated(terminalServer);
					++admitted;
				}
			}
			return admitted;
		};

		// restarts in quick succession
		QCOMPARE(restart(ViewerCount), ViewerCount);
		for (int i = 0; i < 6; ++i)
		{
			now += 2000;
			QCOMPARE(restart(ViewerCount), ViewerCount);
		}

		// Someone else at this address who connects as fast as possible gets what the bucket holds,
		// not more
		now += 60000;
		int churn = 0;
		for (int i = 0; i < 10000; ++i)
		{
			if (limiter.admit(terminalServer))
			{
				limiter.closed(terminalServer, true);
				++churn;
			}
		}
		QCOMPARE(churn, DemoServer::ConnectionLimitTrustedPerIpBurst);
		QVERIFY(limiter.admit(terminalServer) == false);

		// Even from the empty bucket all viewers of a restart are back long before the first messages
		// of the stream are discarded (10 s)
		now += 2000;
		QCOMPARE(restart(ViewerCount), ViewerCount);
		now += 8000;
		QCOMPARE(restart(DemoServer::ConnectionLimitPreAuthMax), DemoServer::ConnectionLimitPreAuthMax);

		// one address never holds all slots for unauthenticated connections
		now += 60000;
		for (int i = 0; i < 2 * DemoServer::ConnectionLimitPreAuthMax; ++i)
		{
			(void)limiter.admit(terminalServer);
		}
		QCOMPARE(limiter.preAuthCount(), DemoServer::ConnectionLimitPerIpPreAuthMax);

		// so that a viewer of another address still gets in; such an address keeps its own bucket
		const QHostAddress other(QStringLiteral("198.51.100.1"));
		int admittedOthers = 0;
		for (int i = 0; i < 2 * DemoServer::ConnectionLimitPerIpBurst; ++i)
		{
			if (limiter.admit(other))
			{
				++admittedOthers;
			}
		}
		QCOMPARE(admittedOthers, DemoServer::ConnectionLimitOtherAddressesReserve);
		QCOMPARE(limiter.preAuthCount(), DemoServer::ConnectionLimitPreAuthMax);
	}

	// Several hundred viewers behind one address: after a restart they all connect in the same second
	// and stay unauthenticated until the demo server has its connection to the VNC server again. Those
	// that find no slot retry a second later. All of them must be back well within the 10 s after which
	// the first messages of the stream are discarded, also for restarts that follow each other at once.
	void connectionLimitsAdmitRestartsOfHundredsOfViewersFromOneAddress_data()
	{
		QTest::addColumn<int>("viewerCount");

		QTest::newRow("250") << 250;
		QTest::newRow("400") << 400;
		QTest::newRow("supported maximum") << int(DemoServer::SupportedViewersPerAddress);
	}

	void connectionLimitsAdmitRestartsOfHundredsOfViewersFromOneAddress()
	{
		QFETCH(int, viewerCount);

		static constexpr int RetryInterval = 1000;
		static constexpr int MaximumRestartTime = 5000;

		qint64 now = 1000;
		ConnectionLimiter limiter(
			DemoServer::connectionLimits(), [&now]() { return now; }, [](const QHostAddress&) { return false; });
		const QHostAddress terminalServer(QStringLiteral("192.0.2.10"));

		// one viewer authenticated before
		QVERIFY(limiter.admit(terminalServer));
		limiter.authenticated(terminalServer);

		// returns the time until all viewers are authenticated
		const auto restart = [&]() {
			int waiting = viewerCount;
			int elapsed = 0;
			while (true)
			{
				int admitted = 0;
				for (int i = 0; i < waiting; ++i)
				{
					if (limiter.admit(terminalServer))
					{
						++admitted;
					}
				}
				// they authenticate together once the stream is there
				for (int i = 0; i < admitted; ++i)
				{
					limiter.authenticated(terminalServer);
				}
				waiting -= admitted;
				if (waiting == 0 || elapsed > 60000)
				{
					return elapsed;
				}
				now += RetryInterval;
				elapsed += RetryInterval;
			}
		};

		// each restart right after the previous one is complete, so from an empty bucket
		for (int i = 0; i < 5; ++i)
		{
			const auto restartTime = restart();
			QVERIFY2(restartTime <= MaximumRestartTime, qPrintable(QStringLiteral("restart %1 took %2 ms").arg(i).arg(restartTime)));
		}
		QCOMPARE(limiter.preAuthCount(), 0);
	}

	// the pre-auth timeout also applies once the socket was handed over to its connection thread
	void preAuthTimeoutAfterHandover()
	{
		const auto preAuthTimeout = VeyonCore::config().connectionLimitPreAuthTimeoutSeconds();
		VeyonCore::config().setConnectionLimitPreAuthTimeoutSeconds(1);
		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), nullptr));
		VeyonCore::config().setConnectionLimitPreAuthTimeoutSeconds(preAuthTimeout);
		QVERIFY(demoServer);

		// an authenticated client stays, a silent one is closed
		RawDemoClient authenticatedClient(demoServer->serverPort());
		QVERIFY(authenticatedClient.authenticate(m_demoAccessToken));
		RawDemoClient silentClient(demoServer->serverPort());
		// the banner comes from the connection thread
		QVERIFY(silentClient.waitForBytes(12));

		QTRY_COMPARE_WITH_TIMEOUT(silentClient.socket().state(), QAbstractSocket::UnconnectedState, 10000);
		QCOMPARE(authenticatedClient.socket().state(), QAbstractSocket::ConnectedState);

		stopDemoServer(std::move(demoServer));
	}

	void manyViewers()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), &*m_credentials));
		QVERIFY(demoServer);

		// all viewers of a class start at the same moment from the same address (limiter config §8)
		QList<ComputerConnection*> clients;
		clients.reserve(ViewerCount);
		for (int i = 0; i < ViewerCount; ++i)
		{
			clients.append(startDemoClient(demoServer->serverPort(), clientPolicy(m_credentials->pin)));
		}

		const auto connectedCount = [&clients]() {
			return std::count_if(clients.cbegin(), clients.cend(), [](ComputerConnection* client) {
				return client->vncConnection()->state() == VncConnection::State::Connected &&
					client->vncConnection()->transportState() == TransportState::TlsVerified;
			});
		};
		QTRY_COMPARE_WITH_TIMEOUT(connectedCount(), ViewerCount, Timeout * 2);

		for (auto client : std::as_const(clients))
		{
			stopDemoClient(client);
		}
		stopDemoServer(std::move(demoServer));
	}

	// A viewer that joins after the first messages of the stream were discarded makes the demo server
	// restart the stream, and all viewers reconnect. With all viewers behind one address every restart
	// must be over once they are back, also for the second late viewer within a short time (a rate
	// limit for their address lets the remaining viewers in one by one, each of them late again).
	void lateViewersBehindOneAddress()
	{
		static constexpr int SharedAddressViewerCount = 60;
		static constexpr int DiscardWaitTime = 12000;

		auto demoServer = startDemoServer(*DemoTls::serverPolicy(configuredPolicy(VeyonCore::TlsServerMode::Optional), nullptr));
		QVERIFY(demoServer);

		SharedAddressGateway gateway(DemoServer::connectionLimits(), demoServer->serverPort());
		QVERIFY(gateway.listen());

		QList<ComputerConnection*> clients;
		// also if a check fails: the server must not be destroyed with running connection threads
		const auto cleanup = qScopeGuard([&clients, &demoServer]() {
			for (auto client : std::as_const(clients))
			{
				stopDemoClient(client);
			}
			stopDemoServer(std::move(demoServer));
		});
		const auto connectedCount = [&clients]() {
			return int(std::count_if(clients.cbegin(), clients.cend(), [](ComputerConnection* client) {
				return client->vncConnection()->state() == VncConnection::State::Connected;
			}));
		};

		for (int i = 0; i < SharedAddressViewerCount; ++i)
		{
			clients.append(startDemoClient(gateway.port(), clientPolicy({})));
		}
		QTRY_COMPARE_WITH_TIMEOUT(connectedCount(), SharedAddressViewerCount, Timeout);
		const auto streamCount = m_vncServer.connectionCount();

		for (int lateViewer = 1; lateViewer <= 2; ++lateViewer)
		{
			// until the first messages of the stream are discarded
			QTest::qWait(DiscardWaitTime);
			QCOMPARE(m_vncServer.connectionCount(), streamCount + lateViewer - 1);
			QCOMPARE(connectedCount(), int(clients.size()));

			clients.append(startDemoClient(gateway.port(), clientPolicy({})));
			QTRY_COMPARE_WITH_TIMEOUT(m_vncServer.connectionCount(), streamCount + lateViewer, Timeout);
			QTRY_COMPARE_WITH_TIMEOUT(connectedCount(), int(clients.size()), Timeout);
		}

		// no further restart
		QTest::qWait(DiscardWaitTime);
		QCOMPARE(m_vncServer.connectionCount(), streamCount + 2);
		QCOMPARE(connectedCount(), int(clients.size()));
		QCOMPARE(gateway.refusedCount(), 0);
	}

private:
	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;
	std::unique_ptr<DemoConfiguration> m_configuration;
	QByteArray m_demoAccessToken;
	FakeVncServer m_vncServer;
	std::optional<Credentials> m_credentials;
};


QTEST_GUILESS_MAIN(DemoTlsTest)
#include "DemoTlsTest.moc"
