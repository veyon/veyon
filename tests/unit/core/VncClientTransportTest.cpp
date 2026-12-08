// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QLocalServer>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include "ComputerConnection.h"
#include "TestNetworkProxy.h"
#include "TlsSniffingServer.h"
#include "TlsTestHostCredentials.h"
#include "VariantArrayMessage.h"
#include "VeyonCore.h"
#include "VncClientTransport.h"
#include "VncConnection.h"
#include "pki/TlsEphemeralCredentials.h"

#include <functional>
#include <memory>
#include <rfb/rfbclient.h>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {

const auto RfbBanner = QByteArrayLiteral("RFB 003.008\n");
// milliseconds; long enough for the slow (fragmenting) cases
constexpr int PreAuthTimeout = 30000;

// rfbClient with the transport installed, used in a worker thread
struct Client
{
	explicit Client(const VncClientTransport::Parameters& parameters, int connectTimeout = 10, int readTimeout = 10)
	{
		client = rfbGetClient(8, 3, 4);
		client->connectTimeout = connectTimeout;
		client->readTimeout = readTimeout;
		transport.setParameters(parameters);
		transport.install(client);
	}

	~Client()
	{
		if (client)
		{
			rfbClientCleanup(client);
		}
		transport.close();
	}

	bool connect(const QString& host, quint16 port)
	{
		return ConnectToRFBServer(client, host.toUtf8().constData(), port);
	}

	QByteArray read(int size)
	{
		QByteArray data(size, 0);
		return ReadFromRFBServer(client, data.data(), static_cast<unsigned int>(size)) ? data : QByteArray{};
	}

	rfbClient* client = nullptr;
	VncClientTransport transport;
};


// TCP or TLS listener that records what each connection receives; the server side acts per
// connection through a handler (banner, RFB handshake, silence, …)
class TestServer : public QObject
{
	Q_OBJECT
public:
	using ConnectionHandler = std::function<void(QTcpSocket* socket)>;

	// plain RFB server like Veyon 4.11 (banner immediately or after a delay), or a server that says nothing
	bool listenPlain(const QHostAddress& address, const ConnectionHandler& handler)
	{
		m_handler = handler;
		m_tcpServer = std::make_unique<QTcpServer>();
		connect(m_tcpServer.get(), &QTcpServer::newConnection, this, [this]() {
			while (m_tcpServer->hasPendingConnections())
			{
				handleConnection(m_tcpServer->nextPendingConnection());
			}
		});
		return m_tcpServer->listen(address);
	}

	// Veyon 4.12 session server listener (05-tls.md §1)
	bool listenTls(const QHostAddress& address, const TlsServerPolicy& policy, const ConnectionHandler& handler)
	{
		m_handler = handler;
		m_tlsServer = std::make_unique<TlsSniffingServer>(policy, ConnectionLimiter::Config{64, 64, 1, 0}, PreAuthTimeout);
		connect(m_tlsServer.get(), &QTcpServer::newConnection, this, [this]() {
			while (m_tlsServer->hasPendingConnections())
			{
				auto socket = m_tlsServer->nextPendingConnection();
				m_tlsServer->reportAuthenticationResult(socket, true);
				m_secureTransport.append(VeyonCore::isSecureTransport(socket));
				handleConnection(socket);
			}
		});
		return m_tlsServer->listen(address);
	}

	quint16 port() const
	{
		return m_tcpServer ? m_tcpServer->serverPort() : m_tlsServer->serverPort();
	}

	// TCP connections accepted (plain) or handed over by the sniffing server (TLS)
	int connectionCount() const
	{
		return m_received.size();
	}

	QByteArray received(int index) const
	{
		return m_received.value(index);
	}

	QList<bool> secureTransport() const
	{
		return m_secureTransport;
	}

private:
	void handleConnection(QTcpSocket* socket)
	{
		socket->setParent(this);
		const auto index = m_received.size();
		m_received.append(QByteArray{});
		// the handler's slots run first and may peek at what arrived
		if (m_handler)
		{
			m_handler(socket);
		}
		connect(socket, &QTcpSocket::readyRead, this, [this, socket, index]() {
			m_received[index] += socket->readAll();
		});
	}

	ConnectionHandler m_handler;
	std::unique_ptr<QTcpServer> m_tcpServer;
	std::unique_ptr<TlsSniffingServer> m_tlsServer;
	QList<QByteArray> m_received;
	QList<bool> m_secureTransport;
};


void sendBanner(QTcpSocket* socket)
{
	socket->write(RfbBanner);
}


// server side of a minimal RFB 3.8 session without authentication: banner, security type None,
// ServerInit for a 16x16 framebuffer; everything after that is ignored
void runMinimalRfbServer(QTcpSocket* socket)
{
	auto stage = std::make_shared<int>(0);
	auto buffer = std::make_shared<QByteArray>();
	socket->write(RfbBanner);
	QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, stage, buffer]() {
		*buffer += socket->peek(socket->bytesAvailable());
		if (*stage == 0 && buffer->size() >= 12)
		{
			// client version, then security types: one, None
			socket->write(QByteArray::fromHex("0101"));
			*stage = 1;
		}
		if (*stage == 1 && buffer->size() >= 13)
		{
			// security type chosen, SecurityResult OK
			socket->write(QByteArray(4, 0));
			*stage = 2;
		}
		if (*stage == 2 && buffer->size() >= 14)
		{
			// ClientInit, then ServerInit: 16x16, 32 bpp, depth 24, little endian, true colour
			QByteArray serverInit = QByteArray::fromHex("00100010"
														"20180001"
														"00ff00ff00ff"
														"100800"
														"000000");
			const QByteArray name("test");
			serverInit += QByteArray::fromHex("00000004") + name;
			socket->write(serverInit);
			*stage = 3;
		}
	});
}


// forwards a TLS connection, but passes the server's bytes on in small pieces at a fixed rate, so
// that TLS records arrive in parts (TCP-level fragmentation)
class FragmentingProxy : public QObject
{
	Q_OBJECT
public:
	FragmentingProxy(quint16 upstreamPort, int piecesPerArrival, int interval) :
		m_upstreamPort(upstreamPort)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this, piecesPerArrival, interval]() {
			auto client = m_server.nextPendingConnection();
			client->setParent(this);
			auto upstream = new QTcpSocket(this);
			auto pieces = std::make_shared<QList<QByteArray>>();
			auto timer = new QTimer(client);
			timer->setInterval(interval);
			upstream->connectToHost(QHostAddress::LocalHost, m_upstreamPort);
			connect(client, &QTcpSocket::readyRead, upstream, [client, upstream]() { upstream->write(client->readAll()); });
			connect(upstream, &QTcpSocket::readyRead, client, [upstream, pieces, piecesPerArrival, timer]() {
				const auto data = upstream->readAll();
				const auto pieceSize = std::max<qsizetype>(1, (data.size() + piecesPerArrival - 1) / piecesPerArrival);
				for (qsizetype offset = 0; offset < data.size(); offset += pieceSize)
				{
					pieces->append(data.mid(offset, pieceSize));
				}
				timer->start();
			});
			connect(timer, &QTimer::timeout, client, [client, pieces, timer]() {
				if (pieces->isEmpty())
				{
					timer->stop();
					return;
				}
				client->write(pieces->takeFirst());
				client->flush();
			});
		});
		(void)m_server.listen(QHostAddress::LocalHost);
	}

	quint16 port() const
	{
		return m_server.serverPort();
	}

private:
	QTcpServer m_server;
	const quint16 m_upstreamPort;
};


#ifdef Q_OS_UNIX
// descriptors of /dev/null until the next free one is at least minimum; closed on destruction
class HighFileDescriptors
{
public:
	explicit HighFileDescriptors(int minimum)
	{
		rlimit limit{};
		if (getrlimit(RLIMIT_NOFILE, &limit) != 0)
		{
			return;
		}
		if (limit.rlim_cur < rlim_t(minimum + 64) && limit.rlim_max >= rlim_t(minimum + 64))
		{
			m_previousLimit = limit;
			limit.rlim_cur = rlim_t(minimum + 64);
			if (setrlimit(RLIMIT_NOFILE, &limit) != 0)
			{
				return;
			}
		}
		while (true)
		{
			const auto descriptor = ::open("/dev/null", O_RDONLY);
			if (descriptor < 0)
			{
				return;
			}
			m_descriptors.append(descriptor);
			if (descriptor >= minimum - 1)
			{
				m_ok = true;
				return;
			}
		}
	}

	~HighFileDescriptors()
	{
		for (const auto descriptor : std::as_const(m_descriptors))
		{
			::close(descriptor);
		}
		if (m_previousLimit.has_value())
		{
			setrlimit(RLIMIT_NOFILE, &*m_previousLimit);
		}
	}

	bool isOk() const
	{
		return m_ok;
	}

private:
	QList<int> m_descriptors;
	std::optional<rlimit> m_previousLimit;
	bool m_ok = false;
};
#endif


#ifdef Q_OS_LINUX
int openFileDescriptorCount()
{
	return int(QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot).size());
}
#endif

}


// Master-side TLS transport through the libvncclient socket hooks (05-tls.md §4) against real
// sockets: transport decision (§4.6), verification (§5), loopback pin (§4.6a), timeouts and an
// RFB session through rfbInitClient()
class VncClientTransportTest : public QObject
{
	Q_OBJECT
private:
	struct Result
	{
		bool connected = false;
		TransportState state = TransportState::Unknown;
		TlsError error = TlsError::None;
		QByteArray banner;
		qint64 elapsed = 0;
	};

	QDateTime m_now;
	Veyon::Crypto::PrivateKey m_caKey;
	Veyon::Crypto::PrivateKey m_hostKey;
	Veyon::Crypto::Certificate m_caCertificate;
	Veyon::Crypto::Certificate m_hostCertificate;
	std::optional<TlsHostCredentials> m_credentials;
	// CA-issued, DNS SAN pc02.school.example only (no IP SAN)
	Veyon::Crypto::Certificate m_dnsOnlyCertificate;
	std::optional<TlsHostCredentials> m_dnsOnlyCredentials;

	// runs the blocking client in a worker thread while the servers run in this one
	static void runInThread(const std::function<void()>& function)
	{
		std::unique_ptr<QThread> thread(QThread::create(function));
		thread->start();
		while (thread->isFinished() == false)
		{
			QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
		}
		thread->wait();
		QTest::qWait(20);
	}

	static Result connectClient(const VncClientTransport::Parameters& parameters, const QString& host, quint16 port,
								bool readBanner = true, int connectTimeout = 10)
	{
		Result result;
		runInThread([&]() {
			QElapsedTimer timer;
			timer.start();
			Client client(parameters, connectTimeout);
			result.connected = client.connect(host, port);
			result.elapsed = timer.elapsed();
			result.state = client.transport.state();
			result.error = client.transport.error();
			if (result.connected && readBanner)
			{
				result.banner = client.read(int(RfbBanner.size()));
			}
		});
		return result;
	}

	static VncClientTransport::Parameters parameters(const TlsClientPolicy& policy)
	{
		VncClientTransport::Parameters parameters;
		parameters.policy = policy;
		// 127.0.0.1 is the test target for all remote-like cases
		parameters.verifyLoopbackByOwnCertificate = false;
		return parameters;
	}

	static TlsClientPolicy policy(VeyonCore::TlsClientMode mode)
	{
		TlsClientPolicy policy;
		policy.mode = mode;
		return policy;
	}

	TlsClientPolicy caPolicy(VeyonCore::TlsClientMode mode) const
	{
		auto result = policy(mode);
		result.caCertificates = {m_caCertificate};
		return result;
	}

	TlsServerPolicy serverPolicy(const TlsHostCredentials* credentials = nullptr) const
	{
		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional,
													 credentials ? credentials : &*m_credentials);
		policy.sniffTimeoutMs = 100;
		return policy;
	}

	bool listenTls(TestServer& server, const TestServer::ConnectionHandler& handler = sendBanner,
				   const QHostAddress& address = QHostAddress(QHostAddress::LocalHost))
	{
		return server.listenTls(address, serverPolicy(), handler);
	}

	void requireTls()
	{
		if (VeyonCore::isTlsAvailable() == false || m_credentials.has_value() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}
	}

private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Master, QStringLiteral("VncClientTransportTest"),
					  VeyonCore::minimalInitialization());

		m_now = QDateTime::currentDateTimeUtc();
		m_caKey = TlsTestHostCredentials::generateKey();
		m_hostKey = TlsTestHostCredentials::generateKey();
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Veyon Test CA"), m_now);
		// SANs pc01.school.example and 127.0.0.1
		m_hostCertificate = TlsTestHostCredentials::createCertificate(m_hostKey, m_now, -60, 86400, &m_caKey,
																	  m_caCertificate.subjectCommonName());
		m_credentials = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(m_hostKey, {m_hostCertificate}), m_now);

		PkiTestCertificates::Specification dnsOnlySpecification;
		dnsOnlySpecification.commonName = QStringLiteral("pc02.school.example");
		dnsOnlySpecification.subjectAltNames = QStringLiteral("DNS:pc02.school.example");
		dnsOnlySpecification.serialNumber = 2;
		m_dnsOnlyCertificate = PkiTestCertificates::create(m_hostKey, dnsOnlySpecification, m_caKey,
														   m_caCertificate.subjectCommonName(), m_now);
		m_dnsOnlyCredentials = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(m_hostKey, {m_dnsOnlyCertificate}),
															   m_now);
	}

	void loopbackTargets()
	{
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("127.0.0.1")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("::1")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("[::1]")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("LocalHost.")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("127.0.0.2")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("::ffff:127.0.0.1")));
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("localhost.example")) == false);
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("127.0.0.1.evil")) == false);
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("evil.localhost")) == false);
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("::2")) == false);
		QVERIFY(VncClientTransport::isLoopbackTarget(QStringLiteral("192.0.2.1")) == false);
	}

	// credential rule (05-tls.md §6, §7) for every transport state; report regression test 1 for
	// UserLogin (allowsCredentialArguments())
	void credentialRule_data()
	{
		QTest::addColumn<TransportState>("state");
		QTest::addColumn<int>("trustAnchor"); // 0: none, 1: CA, 2: pins
		QTest::addColumn<VeyonCore::TlsCredentialPolicy>("credentialPolicy");
		QTest::addColumn<bool>("logonAllowed");
		QTest::addColumn<bool>("argumentsAllowed");

		using Policy = VeyonCore::TlsCredentialPolicy;
		const QList<TransportState> unencryptedStates{TransportState::Plain, TransportState::Failed, TransportState::Unknown};
		for (const auto state : unencryptedStates)
		{
			const auto name = QByteArray(QMetaEnum::fromType<TransportState>().valueToKey(int(state)));
			// Logon keeps its RSA exchange, so it works over plain connections until a trust anchor exists
			QTest::newRow(QByteArray(name + ", auto, no anchor").constData()) << state << 0 << Policy::Auto << true << false;
			QTest::newRow(QByteArray(name + ", auto, CA").constData()) << state << 1 << Policy::Auto << false << false;
			QTest::newRow(QByteArray(name + ", auto, pins").constData()) << state << 2 << Policy::Auto << false << false;
			QTest::newRow(QByteArray(name + ", never").constData()) << state << 0 << Policy::Never << false << false;
			QTest::newRow(QByteArray(name + ", always").constData()) << state << 1 << Policy::Always << true << false;
		}

		QTest::newRow("TlsUnverified, auto, no anchor") << TransportState::TlsUnverified << 0 << Policy::Auto << true << true;
		QTest::newRow("TlsUnverified, auto, CA") << TransportState::TlsUnverified << 1 << Policy::Auto << false << false;
		QTest::newRow("TlsUnverified, auto, pins") << TransportState::TlsUnverified << 2 << Policy::Auto << false << false;
		QTest::newRow("TlsUnverified, never") << TransportState::TlsUnverified << 0 << Policy::Never << false << false;
		QTest::newRow("TlsUnverified, always") << TransportState::TlsUnverified << 1 << Policy::Always << true << true;
		QTest::newRow("TlsEphemeral, auto, no anchor") << TransportState::TlsEphemeral << 0 << Policy::Auto << true << false;
		QTest::newRow("TlsEphemeral, auto, CA") << TransportState::TlsEphemeral << 1 << Policy::Auto << false << false;
		QTest::newRow("TlsEphemeral, always") << TransportState::TlsEphemeral << 1 << Policy::Always << true << false;
		QTest::newRow("TlsVerified, auto, CA") << TransportState::TlsVerified << 1 << Policy::Auto << true << true;
		QTest::newRow("TlsVerified, never") << TransportState::TlsVerified << 2 << Policy::Never << true << true;
	}

	void credentialRule()
	{
		QFETCH(TransportState, state);
		QFETCH(int, trustAnchor);
		QFETCH(VeyonCore::TlsCredentialPolicy, credentialPolicy);
		QFETCH(bool, logonAllowed);
		QFETCH(bool, argumentsAllowed);

		auto policy = trustAnchor == 1 ? caPolicy(VeyonCore::TlsClientMode::Prefer) : this->policy(VeyonCore::TlsClientMode::Prefer);
		if (trustAnchor == 2)
		{
			policy.pins = {TlsPin{QStringLiteral("192.0.2.1"), m_hostCertificate.spkiSha256()}};
		}
		policy.credentialPolicy = credentialPolicy;

		QCOMPARE(VncClientTransport::allowsLogonCredentials(state, policy), logonAllowed);
		QCOMPARE(VncClientTransport::allowsCredentialArguments(state, policy), argumentsAllowed);
	}

	void nonTlsPeerErrors()
	{
		QVERIFY(VncClientTransport::isNonTlsPeerError(
			QStringLiteral("Error during SSL handshake: error:0A00010B:SSL routines::wrong version number")));
		QVERIFY(VncClientTransport::isNonTlsPeerError(
					QStringLiteral("Error during SSL handshake: error:0A000410:SSL routines::sslv3 alert handshake failure")) == false);
		QVERIFY(VncClientTransport::isNonTlsPeerError(QStringLiteral("The remote host closed the connection")) == false);
		QVERIFY(VncClientTransport::isNonTlsPeerError(QStringLiteral("Network operation timed out")) == false);
	}

	void tlsVerifiedByCa()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		const auto result = connectClient(parameters(caPolicy(VeyonCore::TlsClientMode::Required)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::TlsVerified);
		QCOMPARE(result.error, TlsError::None);
		QCOMPARE(result.banner, RfbBanner);
		QCOMPARE(server.secureTransport(), QList<bool>{true});
	}

	void tlsVerifiedByPin()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		auto policy = this->policy(VeyonCore::TlsClientMode::Required);
		policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), m_hostCertificate.spkiSha256()}};
		const auto result = connectClient(parameters(policy), QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);
		QCOMPARE(result.banner, RfbBanner);
	}

	void tlsUnverified()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::TlsUnverified);
		QCOMPARE(result.banner, RfbBanner);
	}

	// Required accepts verified peers only (05-tls.md §4.6)
	void requiredWithoutTrustAnchor()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Required)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.state, TransportState::Failed);
		QCOMPARE(result.error, TlsError::UntrustedCa);
	}

	void pinMismatch()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		auto policy = this->policy(VeyonCore::TlsClientMode::Prefer);
		policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), QByteArray(32, 'x')}};
		const auto result = connectClient(parameters(policy), QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.state, TransportState::Failed);
		QCOMPARE(result.error, TlsError::PinMismatch);
	}

	void caNameMismatch()
	{
		requireTls();
		QVERIFY(m_dnsOnlyCredentials.has_value());
		TestServer server;
		QVERIFY(server.listenTls(QHostAddress::LocalHost, serverPolicy(&*m_dnsOnlyCredentials), sendBanner));

		// no IP SAN for the IP target and no directory host name
		const auto result = connectClient(parameters(caPolicy(VeyonCore::TlsClientMode::Prefer)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.error, TlsError::NameMismatch);
	}

	// only the directory's declared DNS name binds an IP target to a certificate name or a pin host
	void directoryHostName()
	{
		requireTls();
		QVERIFY(m_dnsOnlyCredentials.has_value());
		TestServer server;
		// DNS SAN pc02.school.example only
		QVERIFY(server.listenTls(QHostAddress::LocalHost, serverPolicy(&*m_dnsOnlyCredentials), sendBanner));

		auto parameters = this->parameters(caPolicy(VeyonCore::TlsClientMode::Required));
		parameters.directoryHostName = QStringLiteral("pc02.school.example");
		auto result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);

		parameters.directoryHostName = QStringLiteral("pc03.school.example");
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.error, TlsError::NameMismatch);

		// a host-bound pin applies to the IP target through the directory name only
		auto pinPolicy = policy(VeyonCore::TlsClientMode::Required);
		pinPolicy.pins = {TlsPin{QStringLiteral("pc02.school.example"), m_dnsOnlyCertificate.spkiSha256()}};
		parameters = this->parameters(pinPolicy);
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.error, TlsError::PinMismatch);

		parameters.directoryHostName = QStringLiteral("pc02.school.example");
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);
	}

	// 05-tls.md §5.7: the certificate identifies a host found by scanning, not its address
	void nonAuthoritativeAddress()
	{
		requireTls();
		QVERIFY(m_dnsOnlyCredentials.has_value());
		TestServer server;
		QVERIFY(server.listenTls(QHostAddress::LocalHost, serverPolicy(&*m_dnsOnlyCredentials), sendBanner));

		auto parameters = this->parameters(caPolicy(VeyonCore::TlsClientMode::Required));
		parameters.addressIsAuthoritative = false;
		QString verifiedName;
		TransportState state = TransportState::Unknown;
		const auto port = server.port();
		runInThread([&]() {
			Client client(parameters);
			if (client.connect(QStringLiteral("127.0.0.1"), port))
			{
				verifiedName = client.transport.verifiedName();
			}
			state = client.transport.state();
		});
		QCOMPARE(state, TransportState::TlsVerified);
		QCOMPARE(verifiedName, QStringLiteral("pc02.school.example"));

		// pins bound to the certificate's name: a pin of another name doesn't apply
		auto pinPolicy = policy(VeyonCore::TlsClientMode::Required);
		pinPolicy.pins = {TlsPin{QStringLiteral("pc01.school.example"), m_dnsOnlyCertificate.spkiSha256()}};
		parameters = this->parameters(pinPolicy);
		parameters.addressIsAuthoritative = false;
		auto result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.error, TlsError::PinMismatch);

		pinPolicy.pins = {TlsPin{QStringLiteral("pc02.school.example"), m_dnsOnlyCertificate.spkiSha256()}};
		parameters.policy = pinPolicy;
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);
	}

	// a reconnect from one verified peer to another (e.g. an address reassigned to another computer)
	// reports the new name
	void verifiedNameChangesOnReconnect()
	{
		requireTls();
		QVERIFY(m_dnsOnlyCredentials.has_value());

		PkiTestCertificates::Specification specification;
		specification.commonName = QStringLiteral("pc07.school.example");
		specification.subjectAltNames = QStringLiteral("DNS:pc07.school.example");
		specification.serialNumber = 7;
		const auto otherCertificate = PkiTestCertificates::create(m_hostKey, specification, m_caKey,
																  m_caCertificate.subjectCommonName(), m_now);
		const auto otherCredentials =
			TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(m_hostKey, {otherCertificate}), m_now);
		QVERIFY(otherCredentials.has_value());

		TestServer firstServer;
		QVERIFY(firstServer.listenTls(QHostAddress::LocalHost, serverPolicy(&*m_dnsOnlyCredentials), sendBanner));
		TestServer secondServer;
		QVERIFY(secondServer.listenTls(QHostAddress::LocalHost, serverPolicy(&*otherCredentials), sendBanner));

		auto parameters = this->parameters(caPolicy(VeyonCore::TlsClientMode::Required));
		parameters.addressIsAuthoritative = false;
		const QList<quint16> ports{firstServer.port(), secondServer.port()};
		QStringList names;
		QList<int> notifications;
		runInThread([&]() {
			VncClientTransport transport;
			transport.setParameters(parameters);
			int notificationCount = 0;
			transport.setStateChangedHandler([&notificationCount]() { ++notificationCount; });
			for (const auto port : ports)
			{
				const auto countBefore = notificationCount;
				auto client = rfbGetClient(8, 3, 4);
				transport.install(client);
				if (ConnectToRFBServer(client, "127.0.0.1", port))
				{
					names.append(transport.verifiedName());
				}
				notifications.append(notificationCount - countBefore);
				rfbClientCleanup(client);
				transport.close();
			}
		});

		QCOMPARE(names, (QStringList{QStringLiteral("pc02.school.example"), QStringLiteral("pc07.school.example")}));
		// TlsVerified both times: the name change alone is reported
		QVERIFY(notifications.value(1) > 0);
	}

	void plainPeer_data()
	{
		QTest::addColumn<int>("bannerDelay");
		// (a) banner possibly already there when the client looks, (b) banner after the ClientHello
		QTest::newRow("immediate banner") << 0;
		QTest::newRow("delayed banner") << 300;
	}

	// a plain-only peer (Veyon 4.11, ServerMode=Disabled) never gets a plain connection with TLS enabled
	void plainPeer()
	{
		QFETCH(int, bannerDelay);
		requireTls();

		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, [bannerDelay](QTcpSocket* socket) {
			if (bannerDelay > 0)
			{
				QTimer::singleShot(bannerDelay, socket, [socket]() { sendBanner(socket); });
			}
			else
			{
				sendBanner(socket);
			}
		}));

		// Prefer and Required: one connection, nothing of libvncclient forwarded
		int connectionCount = 0;
		for (const auto& clientPolicy : {policy(VeyonCore::TlsClientMode::Prefer), caPolicy(VeyonCore::TlsClientMode::Required)})
		{
			const auto result = connectClient(parameters(clientPolicy), QStringLiteral("127.0.0.1"), server.port());
			QVERIFY(result.connected == false);
			QCOMPARE(result.state, TransportState::Failed);
			QCOMPARE(result.error, TlsError::TlsRequiredPeerPlain);
			QCOMPARE(server.connectionCount(), ++connectionCount);
			QVERIFY(server.received(connectionCount - 1).contains("RFB ") == false);
			if (bannerDelay > 0)
			{
				// (b): the ClientHello was sent and failed on the banner
				QVERIFY(server.received(connectionCount - 1).startsWith(char(0x16)));
			}
		}

		// a pinned target is expected to speak TLS
		auto pinned = policy(VeyonCore::TlsClientMode::Prefer);
		pinned.pins = {TlsPin{QStringLiteral("127.0.0.1"), m_hostCertificate.spkiSha256()}};
		const auto result = connectClient(parameters(pinned), QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::Failed);
		QCOMPARE(result.error, TlsError::DowngradeSuspected);
		QCOMPARE(server.connectionCount(), connectionCount + 1);
	}

	// connections to computers never use a system or application proxy (05-tls.md §4)
	void noProxy()
	{
		requireTls();
		const auto address = TestNetworkProxy::nonLoopbackAddress();
		if (address.isNull())
		{
			QSKIP("no non-loopback address on this computer");
		}

		TestServer tlsServer;
		QVERIFY(listenTls(tlsServer, sendBanner, address));

		const TestNetworkProxy::DeadApplicationProxy deadProxy;

		auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)), address.toString(), tlsServer.port());
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::TlsUnverified);
		QCOMPARE(result.banner, RfbBanner);
		QCOMPARE(tlsServer.secureTransport(), QList<bool>{true});
	}

	// more data than the TLS socket buffers (ReadBufferSize, e.g. a large framebuffer update) arrives
	// completely: reading on resumes what the full buffer paused
	void moreThanReadBuffer()
	{
		requireTls();
		const auto payloadSize = int(3 * VncClientTransport::ReadBufferSize + 12345);
		QByteArray payload(payloadSize, Qt::Uninitialized);
		for (int i = 0; i < payloadSize; ++i)
		{
			payload[i] = char(i * 7 + i / 4096);
		}

		TestServer server;
		QVERIFY(listenTls(server, [&payload](QTcpSocket* socket) { socket->write(RfbBanner + payload); }));

		QByteArray received;
		bool connected = false;
		const auto port = server.port();
		runInThread([&]() {
			Client client(parameters(policy(VeyonCore::TlsClientMode::Prefer)));
			connected = client.connect(QStringLiteral("127.0.0.1"), port);
			if (connected == false || client.read(int(RfbBanner.size())) != RfbBanner)
			{
				return;
			}
			static constexpr int ChunkSize = 65536;
			while (received.size() < payloadSize)
			{
				const auto chunk = client.read(std::min<int>(ChunkSize, payloadSize - int(received.size())));
				if (chunk.isEmpty())
				{
					break;
				}
				received += chunk;
			}
		});

		QVERIFY(connected);
		QCOMPARE(received.size(), payload.size());
		QVERIFY(received == payload);
	}

	// a 4.12 master whose ClientHello is delayed (scheduling, network): the real sniffing server must not
	// take it for a plain client within TlsServerPolicy::MinimumSniffTimeout, even with a smaller
	// configured sniff timeout
	void silentClientStillGetsTls()
	{
		requireTls();
		TestServer server;
		auto policy = serverPolicy();
		policy.sniffTimeoutMs = 10;
		QVERIFY(server.listenTls(QHostAddress::LocalHost, policy, sendBanner));

		QByteArray receivedWhileSilent;
		bool encrypted = false;
		QByteArray banner;
		const auto port = server.port();
		runInThread([&]() {
			QSslSocket socket;
			auto configuration = socket.sslConfiguration();
			configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
			socket.setSslConfiguration(configuration);
			socket.connectToHost(QHostAddress(QHostAddress::LocalHost), port);
			if (socket.waitForConnected(5000) == false)
			{
				return;
			}
			QElapsedTimer silence;
			silence.start();
			static constexpr int Silence = TlsServerPolicy::MinimumSniffTimeout - 50;
			while (silence.elapsed() < Silence)
			{
				(void)socket.waitForReadyRead(int(Silence - silence.elapsed()));
			}
			receivedWhileSilent = socket.readAll();
			if (socket.state() != QAbstractSocket::ConnectedState)
			{
				return;
			}
			socket.startClientEncryption();
			encrypted = socket.waitForEncrypted(5000);
			while (encrypted && banner.size() < RfbBanner.size() && socket.waitForReadyRead(5000))
			{
				banner += socket.readAll();
			}
		});

		QCOMPARE(receivedWhileSilent, QByteArray{});
		QVERIFY(encrypted);
		QCOMPARE(banner, RfbBanner);
		QCOMPARE(server.secureTransport(), QList<bool>{true});
	}

	// a send() while more than ReadBufferSize arrives fills the read buffer; the read paused by the full
	// buffer resumes through a queued call, which the connection thread (no event loop) has to process
	// itself, or the rest stays undecrypted until the read timeout
	void moreThanReadBufferAroundSend()
	{
		requireTls();
		const auto payloadSize = int(VncClientTransport::ReadBufferSize * 3 / 2);
		QByteArray payload(payloadSize, Qt::Uninitialized);
		for (int i = 0; i < payloadSize; ++i)
		{
			payload[i] = char(i * 13 + i / 1000);
		}

		TestServer server;
		QVERIFY(listenTls(server, [&payload](QTcpSocket* socket) { socket->write(RfbBanner + payload); }));

		QByteArray received;
		bool sent = false;
		qint64 elapsed = 0;
		const auto port = server.port();
		runInThread([&]() {
			// read timeout 5 s: a stall shows as a much longer read
			Client client(parameters(policy(VeyonCore::TlsClientMode::Prefer)), 10, 5);
			if (client.connect(QStringLiteral("127.0.0.1"), port) == false || client.read(int(RfbBanner.size())) != RfbBanner)
			{
				return;
			}
			// everything has arrived at this computer before the client writes
			QThread::msleep(500);
			// long enough for the write to wait, which reads meanwhile
			const QByteArray message(int(VncClientTransport::ReadBufferSize * 4), 'm');
			sent = WriteToRFBServer(client.client, message.constData(), int(message.size()));

			QElapsedTimer timer;
			timer.start();
			static constexpr int ChunkSize = 65536;
			while (received.size() < payloadSize)
			{
				const auto chunk = client.read(std::min<int>(ChunkSize, payloadSize - int(received.size())));
				if (chunk.isEmpty())
				{
					break;
				}
				received += chunk;
			}
			elapsed = timer.elapsed();
		});

		QVERIFY(sent);
		QCOMPARE(received.size(), payload.size());
		QVERIFY(received == payload);
		QVERIFY2(elapsed < 3000, QByteArray::number(elapsed).constData());
	}

	// plain connections use poll(): a descriptor beyond FD_SETSIZE works (select() aborts or corrupts
	// memory with it)
	void plainSocketAboveFdSetSize()
	{
#ifdef Q_OS_UNIX
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, runMinimalRfbServer));

		const HighFileDescriptors highFileDescriptors(FD_SETSIZE + 16);
		if (highFileDescriptors.isOk() == false)
		{
			QSKIP("can't open enough file descriptors");
		}

		bool initialized = false;
		int socket = -1;
		int waitResult = -1;
		QByteArray desktopName;
		const auto port = server.port();
		runInThread([&]() {
			auto client = rfbGetClient(8, 3, 4);
			VncClientTransport transport;
			transport.setParameters(parameters(policy(VeyonCore::TlsClientMode::Disabled)));
			transport.install(client);
			free(client->serverHost);
			client->serverHost = strdup("127.0.0.1");
			client->serverPort = port;
			initialized = rfbInitClient(client, nullptr, nullptr);
			if (initialized)
			{
				socket = client->sock;
				desktopName = client->desktopName;
				// nothing more from the server: times out
				waitResult = WaitForMessage(client, 100000);
				rfbClientCleanup(client);
			}
			transport.close();
		});

		QVERIFY(initialized);
		QVERIFY2(socket >= FD_SETSIZE, QByteArray::number(socket).constData());
		QCOMPARE(desktopName, QByteArray("test"));
		QCOMPARE(waitResult, 0);
#else
		QSKIP("select() on Windows has no descriptor limit, libvncclient's functions are used");
#endif
	}

	// a peer that stops reading must not block the connection thread for ever: sending gives up after
	// the read timeout, like on TLS connections
	void plainSendToPeerThatStopsReading()
	{
		// not TestServer, which reads everything: this one takes the handshake (it only peeks), then reads
		// nothing more, so that the client's send buffer fills up
		QTcpServer server;
		QVERIFY(server.listen(QHostAddress::LocalHost));
		connect(&server, &QTcpServer::newConnection, &server, [&server]() {
			auto socket = server.nextPendingConnection();
			socket->setReadBufferSize(256);
			runMinimalRfbServer(socket);
		});

		bool initialized = false;
		bool sent = true;
		qint64 elapsed = -1;
		const auto port = server.serverPort();
		runInThread([&]() {
			auto client = rfbGetClient(8, 3, 4);
			VncClientTransport transport;
			transport.setParameters(parameters(policy(VeyonCore::TlsClientMode::Disabled)));
			transport.install(client);
			free(client->serverHost);
			client->serverHost = strdup("127.0.0.1");
			client->serverPort = port;
			client->readTimeout = 1;
			initialized = rfbInitClient(client, nullptr, nullptr);
			if (initialized)
			{
				// far more than socket buffers hold, in chunks: Winsock takes a whole send() of any size as
				// long as its send buffer isn't full yet, only a later one has to wait; the time is that of
				// the last (failing) call
				const QByteArray data(1024 * 1024, 'x');
				QElapsedTimer timer;
				for (int i = 0; i < 256 && sent; ++i)
				{
					timer.start();
					sent = WriteToRFBServer(client, data.constData(), int(data.size()));
				}
				elapsed = timer.elapsed();
				rfbClientCleanup(client);
			}
			transport.close();
		});

		QVERIFY(initialized);
		QVERIFY(sent == false);
		QVERIFY2(elapsed >= 900 && elapsed < 10000, QByteArray::number(elapsed).constData());
	}

	// the plain connect waits for writability: a server that says nothing is connected at once
	void plainConnectToSilentPeer()
	{
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, [](QTcpSocket*) {}));

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)), QStringLiteral("127.0.0.1"),
										  server.port(), false, 10);
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::Plain);
		QVERIFY2(result.elapsed < 2000, QByteArray::number(result.elapsed).constData());
	}

	void plainConnectRefused()
	{
		QTcpServer closedServer;
		QVERIFY(closedServer.listen(QHostAddress::LocalHost));
		const auto port = closedServer.serverPort();
		closedServer.close();

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)), QStringLiteral("127.0.0.1"),
										  port, false, 10);
		QVERIFY(result.connected == false);
		QCOMPARE(result.state, TransportState::Unknown);
		// on Windows a refused loopback connect is only reported after retries (about 2 s)
		QVERIFY2(result.elapsed < 5000, QByteArray::number(result.elapsed).constData());
	}

	// a host string never opens a UNIX socket, and an empty host is no implicit "localhost"
	void plainConnectRefusesPathsAndEmptyHost()
	{
#ifdef Q_OS_WIN
		QSKIP("libvncclient's functions are used on Windows");
#else
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		QLocalServer localServer;
		const auto socketPath = directory.filePath(QStringLiteral("vnc"));
		QVERIFY(localServer.listen(socketPath));

		auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)), socketPath, 0, false, 10);
		QVERIFY(result.connected == false);
		QVERIFY(localServer.waitForNewConnection(100) == false);

		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));
		result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)), QString{}, server.port(), false, 10);
		QVERIFY(result.connected == false);
#endif
	}

	void disabledIsPlain()
	{
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::Plain);
		QCOMPARE(result.banner, RfbBanner);
		QCOMPARE(server.connectionCount(), 1);
		// no ClientHello
		QTRY_COMPARE(server.received(0), QByteArray{});
	}

	// a handshake failure fails the connection, with one TCP connection only
	void handshakeFailure()
	{
		requireTls();
		TestServer server;
		// fatal handshake_failure alert in answer to the ClientHello
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, [](QTcpSocket* socket) {
			QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket]() {
				socket->write(QByteArray::fromHex("15030300020228"));
				socket->disconnectFromHost();
			});
		}));

		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)),
										  QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.error, TlsError::HandshakeFailed);
		QCOMPARE(server.connectionCount(), 1);
	}

	void loopbackOwnCertificatePin()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		VncClientTransport::Parameters parameters;
		// a CA that did not issue the certificate and a foreign pin: the own certificate pin replaces them
		parameters.policy = policy(VeyonCore::TlsClientMode::Required);
		parameters.policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), QByteArray(32, 'x')}};
		parameters.ownCertificateSpkiSha256 = m_hostCertificate.spkiSha256();

		auto result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);
		QCOMPARE(result.banner, RfbBanner);

		result = connectClient(parameters, QStringLiteral("localhost"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);

		// a different own certificate (e.g. replaced meanwhile)
		parameters.ownCertificateSpkiSha256 = QByteArray(32, 'y');
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.error, TlsError::PinMismatch);
	}

	void loopbackWithoutOwnCertificate()
	{
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));

		VncClientTransport::Parameters parameters;
		parameters.policy = policy(VeyonCore::TlsClientMode::Prefer);
		parameters.localServerTlsDisabled = true;

		// Prefer with the own server's TLS disabled: plain without warning state
		auto result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected);
		QCOMPARE(result.state, TransportState::Plain);
		QCOMPARE(result.banner, RfbBanner);
		QCOMPARE(server.connectionCount(), 1);

		// Required: loopback needs the pin as well, not even a TCP connection is made
		parameters.policy.mode = VeyonCore::TlsClientMode::Required;
		result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.error, TlsError::PinMismatch);
		QCOMPARE(server.connectionCount(), 1);

		// otherwise the own server is expected to answer with its ephemeral key: a plain answer is refused
		if (VeyonCore::isTlsAvailable())
		{
			parameters.policy.mode = VeyonCore::TlsClientMode::Prefer;
			parameters.localServerTlsDisabled = false;
			result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
			QVERIFY(result.connected == false);
			QCOMPARE(result.error, TlsError::TlsRequiredPeerPlain);
			QCOMPARE(server.connectionCount(), 2);
		}
	}

	// a server without host key answers with an ephemeral key (TlsEphemeralCredentials): accepted where
	// no identity is expected, never with Required or for a pinned target
	void ephemeralHostKey()
	{
		requireTls();
		const auto ephemeral = TlsEphemeralCredentials::generateHostKey();
		QVERIFY(ephemeral.has_value());
		TestServer server;
		QVERIFY(server.listenTls(QHostAddress(QHostAddress::LocalHost), serverPolicy(&ephemeral->credentials), sendBanner));
		const auto target = QStringLiteral("127.0.0.1");
		const auto port = server.port();
		TestServer persistentServer;
		QVERIFY(listenTls(persistentServer));

		const auto expect = [&](const VncClientTransport::Parameters& parameters, TransportState state, TlsError error) {
			const auto result = connectClient(parameters, target, port);
			QCOMPARE(result.state, state);
			QCOMPARE(result.error, error);
			QCOMPARE(result.connected, state != TransportState::Failed);
			if (result.connected)
			{
				QCOMPARE(result.banner, RfbBanner);
			}
		};

		// no trust anchor, a CA, a pin of another host: today's keyless host stays reachable
		expect(parameters(policy(VeyonCore::TlsClientMode::Prefer)), TransportState::TlsEphemeral, TlsError::None);
		expect(parameters(caPolicy(VeyonCore::TlsClientMode::Prefer)), TransportState::TlsEphemeral, TlsError::None);
		auto otherHostPin = policy(VeyonCore::TlsClientMode::Prefer);
		otherHostPin.pins = {TlsPin{QStringLiteral("192.0.2.1"), m_hostCertificate.spkiSha256()}};
		expect(parameters(otherHostPin), TransportState::TlsEphemeral, TlsError::None);

		// the target is pinned: like any other wrong key
		auto targetPin = policy(VeyonCore::TlsClientMode::Prefer);
		targetPin.pins = {TlsPin{target, m_hostCertificate.spkiSha256()}};
		expect(parameters(targetPin), TransportState::Failed, TlsError::PinMismatch);

		// Required: never
		expect(parameters(caPolicy(VeyonCore::TlsClientMode::Required)), TransportState::Failed, TlsError::UntrustedCa);

		// per-connection policies (demo pin) don't accept it: an ordinary unverified or untrusted peer
		auto noEphemeral = parameters(policy(VeyonCore::TlsClientMode::Prefer));
		noEphemeral.acceptEphemeralHostKey = false;
		expect(noEphemeral, TransportState::TlsUnverified, TlsError::None);
		noEphemeral.policy = caPolicy(VeyonCore::TlsClientMode::Prefer);
		expect(noEphemeral, TransportState::Failed, TlsError::UntrustedCa);

		// credentials: the logon rule as for unverified peers, never credential arguments
		const auto prefer = policy(VeyonCore::TlsClientMode::Prefer);
		QVERIFY(VncClientTransport::isEncrypted(TransportState::TlsEphemeral));
		QVERIFY(VncClientTransport::allowsLogonCredentials(TransportState::TlsEphemeral, prefer));
		QVERIFY(VncClientTransport::allowsLogonCredentials(TransportState::TlsEphemeral,
														   caPolicy(VeyonCore::TlsClientMode::Prefer)) == false);
		QVERIFY(VncClientTransport::allowsCredentialArguments(TransportState::TlsUnverified, prefer));
		QVERIFY(VncClientTransport::allowsCredentialArguments(TransportState::TlsEphemeral, prefer) == false);

		// this computer's server, whose host key may be withheld: accepted besides the own certificate
		// pin, and the Logon password goes to it even with a CA
		VncClientTransport::Parameters own;
		own.policy = caPolicy(VeyonCore::TlsClientMode::Prefer);
		own.ownCertificateSpkiSha256 = m_hostCertificate.spkiSha256();
		expect(own, TransportState::TlsEphemeral, TlsError::None);
		bool allowsLogon = false;
		runInThread([&]() {
			Client client(own);
			if (client.connect(target, port))
			{
				allowsLogon = client.transport.allowsLogonCredentials() && client.transport.allowsCredentialArguments() == false &&
					client.transport.peerSpkiSha256().isEmpty() == false;
			}
		});
		QVERIFY(allowsLogon);

		// no own certificate: the same, but any other key is not this computer's server
		own.ownCertificateSpkiSha256.reset();
		expect(own, TransportState::TlsEphemeral, TlsError::None);
		const auto otherKey = connectClient(own, target, persistentServer.port());
		QCOMPARE(otherKey.state, TransportState::Failed);
		QCOMPARE(otherKey.error, TlsError::PinMismatch);

		// the own server is expected to have its host key
		own.ownCertificateSpkiSha256 = m_hostCertificate.spkiSha256();
		own.localServerTlsEnabled = true;
		expect(own, TransportState::Failed, TlsError::LocalServerWithoutTls);

		// Required: the own certificate only
		own.localServerTlsEnabled = false;
		own.policy.mode = VeyonCore::TlsClientMode::Required;
		expect(own, TransportState::Failed, TlsError::PinMismatch);

		// a scanned address (05-tls.md §5.7): the certificate has no names, so isTargetPinned() alone
		// keeps it out once host pins or a CA exist
		auto scanned = parameters(caPolicy(VeyonCore::TlsClientMode::Prefer));
		scanned.addressIsAuthoritative = false;
		expect(scanned, TransportState::Failed, TlsError::UntrustedCa);
		scanned.policy = otherHostPin;
		expect(scanned, TransportState::Failed, TlsError::PinMismatch);
		scanned.policy = policy(VeyonCore::TlsClientMode::Prefer);
		expect(scanned, TransportState::TlsEphemeral, TlsError::None);
	}

	// a host verified before is not replaced by an ephemeral key on reconnect (e.g. an attacker who
	// resets the connection and answers the reconnect), while a new transport accepts it
	void ephemeralHostKeyAfterVerified()
	{
		requireTls();
		QVERIFY(m_dnsOnlyCredentials.has_value());
		const auto ephemeral = TlsEphemeralCredentials::generateHostKey();
		QVERIFY(ephemeral.has_value());
		TestServer verifiedServer;
		QVERIFY(verifiedServer.listenTls(QHostAddress::LocalHost, serverPolicy(&*m_dnsOnlyCredentials), sendBanner));
		TestServer ephemeralServer;
		QVERIFY(ephemeralServer.listenTls(QHostAddress::LocalHost, serverPolicy(&ephemeral->credentials), sendBanner));
		TestServer plainServer;
		QVERIFY(plainServer.listenPlain(QHostAddress::LocalHost, sendBanner));

		auto parameters = this->parameters(caPolicy(VeyonCore::TlsClientMode::Prefer));
		parameters.directoryHostName = QStringLiteral("pc02.school.example");

		const auto connectInSequence = [&](const QList<quint16>& ports) {
			QList<QPair<TransportState, TlsError>> results;
			runInThread([&]() {
				VncClientTransport transport;
				transport.setParameters(parameters);
				for (const auto port : ports)
				{
					auto client = rfbGetClient(8, 3, 4);
					transport.install(client);
					ConnectToRFBServer(client, "127.0.0.1", port);
					results.append({transport.state(), transport.error()});
					rfbClientCleanup(client);
					transport.close();
				}
			});
			return results;
		};

		QCOMPARE(connectInSequence({ephemeralServer.port()}),
				 (QList<QPair<TransportState, TlsError>>{{TransportState::TlsEphemeral, TlsError::None}}));
		QCOMPARE(connectInSequence({verifiedServer.port(), ephemeralServer.port(), plainServer.port()}),
				 (QList<QPair<TransportState, TlsError>>{{TransportState::TlsVerified, TlsError::None},
														 {TransportState::Failed, TlsError::UntrustedCa},
														 {TransportState::Failed, TlsError::DowngradeSuspected}}));
	}

	void ipv6()
	{
		requireTls();
		TestServer server;
		if (listenTls(server, sendBanner, QHostAddress(QHostAddress::LocalHostIPv6)) == false)
		{
			QSKIP("IPv6 loopback not available");
		}

		auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)), QStringLiteral("::1"),
									server.port());
		QCOMPARE(result.state, TransportState::TlsUnverified);
		QCOMPARE(result.banner, RfbBanner);

		auto policy = this->policy(VeyonCore::TlsClientMode::Required);
		policy.pins = {TlsPin{QStringLiteral("::1"), m_hostCertificate.spkiSha256()}};
		result = connectClient(parameters(policy), QStringLiteral("[::1]"), server.port());
		QCOMPARE(result.state, TransportState::TlsVerified);
		QCOMPARE(result.banner, RfbBanner);
	}

	void handshakeTimeout()
	{
		requireTls();
		// accepts and never answers (neither banner nor ServerHello)
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, {}));

		auto parameters = this->parameters(policy(VeyonCore::TlsClientMode::Prefer));
		parameters.handshakeTimeout = 500;
		const auto result = connectClient(parameters, QStringLiteral("127.0.0.1"), server.port());
		QVERIFY(result.connected == false);
		QCOMPARE(result.error, TlsError::HandshakeFailed);
		QVERIFY(result.elapsed >= 450);
		QVERIFY(result.elapsed < 5000);
		// no plain fallback after a timeout
		QCOMPARE(server.connectionCount(), 1);
	}

	void connectTimeout()
	{
		requireTls();
		// TEST-NET-1 is not routed: either a timeout after connectTimeout or an immediate error
		const auto result = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)),
										  QStringLiteral("192.0.2.1"), 11100, false, 1);
		QVERIFY(result.connected == false);
		QCOMPARE(result.state, TransportState::Unknown);
		// not a TLS failure: VncConnection reports the host as offline/unreachable
		QCOMPARE(result.error, TlsError::None);
		QVERIFY(result.elapsed < 5000);
	}

	void receiveWaitsForData()
	{
		requireTls();
		TestServer server;
		// banner in two parts, both later
		QVERIFY(listenTls(server, [](QTcpSocket* socket) {
			QTimer::singleShot(300, socket, [socket]() { socket->write(RfbBanner.left(5)); });
			QTimer::singleShot(600, socket, [socket]() {
				socket->write(RfbBanner.mid(5));
				QTimer::singleShot(100, socket, [socket]() { socket->disconnectFromHost(); });
			});
		}));

		bool connected = false;
		int waitResultBeforeData = -1;
		int waitResultWithData = -1;
		QByteArray banner;
		bool readAfterClose = true;
		const auto port = server.port();
		runInThread([&]() {
			Client client(parameters(caPolicy(VeyonCore::TlsClientMode::Required)));
			connected = client.connect(QStringLiteral("127.0.0.1"), port);
			if (connected)
			{
				// nothing buffered yet: wait() times out
				waitResultBeforeData = WaitForMessage(client.client, 50000);
				QThread::msleep(100);
				waitResultWithData = WaitForMessage(client.client, 1000000);
				banner = client.read(int(RfbBanner.size()));
				readAfterClose = client.read(1).isEmpty() == false;
			}
		});

		QVERIFY(connected);
		QCOMPARE(waitResultBeforeData, 0);
		QCOMPARE(waitResultWithData, 1);
		QCOMPARE(banner, RfbBanner);
		QVERIFY(readAfterClose == false);
	}

	// a failed connection with a transport error is a state of its own (ComputerController shows it)
	void vncConnectionTransportFailure()
	{
		requireTls();
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));

		auto connection = new VncConnection;
		QCOMPARE(connection->transportState(), TransportState::Unknown);
		QSignalSpy transportStateSpy(connection, &VncConnection::transportStateChanged);
		connection->setHost(QStringLiteral("127.0.0.1"));
		connection->setPort(server.port());
		connection->setSkipHostPing(true);
		connection->setTlsClientPolicy(caPolicy(VeyonCore::TlsClientMode::Required));
		connection->start();

		QTRY_COMPARE_WITH_TIMEOUT(connection->state(), VncConnection::State::TransportSecurityFailed, 10000);
		QCOMPARE(connection->transportState(), TransportState::Failed);
		QCOMPARE(connection->transportError(), TlsError::TlsRequiredPeerPlain);
		QVERIFY(transportStateSpy.isEmpty() == false);

		connection->stopAndDeleteLater();
	}

	// a peer rejected on encrypted() that sends application data right away: none of it is read
	void rejectedOnEncryptedDeliversNothing()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server));

		// pins only: VerifyNone, the decision is made on encrypted()
		auto policy = this->policy(VeyonCore::TlsClientMode::Required);
		policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), QByteArray(32, 'x')}};
		const auto port = server.port();
		bool connected = true;
		QByteArray data;
		int buffered = -1;
		TlsError error = TlsError::None;
		runInThread([&]() {
			Client client(parameters(policy));
			connected = client.connect(QStringLiteral("127.0.0.1"), port);
			error = client.transport.error();
			QThread::msleep(200);
			data = client.read(int(RfbBanner.size()));
			buffered = int(client.client->buffered);
		});

		QVERIFY(connected == false);
		QCOMPARE(error, TlsError::PinMismatch);
		QVERIFY(data.isEmpty());
		QCOMPARE(buffered, 0);
	}

	void readTimeoutWithSilentPeer()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server, {}));

		const auto port = server.port();
		bool connected = false;
		QByteArray data;
		qint64 elapsed = 0;
		runInThread([&]() {
			Client client(parameters(policy(VeyonCore::TlsClientMode::Prefer)), 10, 1);
			connected = client.connect(QStringLiteral("127.0.0.1"), port);
			QElapsedTimer timer;
			timer.start();
			data = client.read(int(RfbBanner.size()));
			elapsed = timer.elapsed();
		});

		QVERIFY(connected);
		QVERIFY(data.isEmpty());
		// readTimeout 1 s: 10 waits of 100 ms
		QVERIFY2(elapsed >= 800 && elapsed < 4000, QByteArray::number(elapsed).constData());
	}

	// one RFB message in several TLS writes with gaps, each TLS record arriving in pieces: wait() must
	// only report plaintext, otherwise every piece costs one of libvncclient's readTimeout retries
	void fragmentedMessages_data()
	{
		QTest::addColumn<int>("size");
		QTest::newRow("small") << 4000;
		QTest::newRow("large") << 64 * 1024;
	}

	void fragmentedMessages()
	{
		QFETCH(int, size);
		requireTls();

		QByteArray message(size, 0);
		for (auto& byte : message)
		{
			byte = char(QRandomGenerator::global()->bounded(256));
		}

		TestServer server;
		QVERIFY(listenTls(server, [message](QTcpSocket* socket) {
			const auto partSize = message.size() / 3 + 1;
			for (int part = 0; part < 3; ++part)
			{
				QTimer::singleShot(100 + part * 300, socket, [socket, message, part, partSize]() {
					socket->write(message.mid(part * partSize, partSize));
				});
			}
		}));
		FragmentingProxy proxy(server.port(), 12, 15);

		const auto port = proxy.port();
		bool connected = false;
		QByteArray received;
		runInThread([&]() {
			// 30 retries; a wait() returning for each piece would use up more than that
			Client client(parameters(policy(VeyonCore::TlsClientMode::Prefer)), 10, 3);
			connected = client.connect(QStringLiteral("127.0.0.1"), port);
			if (connected)
			{
				received = client.read(size);
			}
		});

		QVERIFY(connected);
		QCOMPARE(received.size(), message.size());
		QVERIFY(received == message);
	}

#ifdef Q_OS_LINUX
	void noFileDescriptorLeak()
	{
		requireTls();
		TestServer tlsServer;
		QVERIFY(listenTls(tlsServer));
		TestServer plainServer;
		QVERIFY(plainServer.listenPlain(QHostAddress::LocalHost, sendBanner));

		const auto tlsPort = tlsServer.port();
		const auto plainPort = plainServer.port();
		const auto connectBoth = [this, tlsPort, plainPort]() {
			const auto tlsResult = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)),
												 QStringLiteral("127.0.0.1"), tlsPort);
			const auto plainResult = connectClient(parameters(policy(VeyonCore::TlsClientMode::Disabled)),
												   QStringLiteral("127.0.0.1"), plainPort);
			const auto refusedResult = connectClient(parameters(policy(VeyonCore::TlsClientMode::Prefer)),
													 QStringLiteral("127.0.0.1"), plainPort);
			return tlsResult.state == TransportState::TlsUnverified && plainResult.state == TransportState::Plain &&
				refusedResult.error == TlsError::TlsRequiredPeerPlain;
		};

		// warm-up (thread pools, caches)
		QVERIFY(connectBoth());
		QTest::qWait(100);
		const auto before = openFileDescriptorCount();
		for (int i = 0; i < 10; ++i)
		{
			QVERIFY(connectBoth());
		}
		QTest::qWait(200);
		// the server side closes its sockets with deleteLater() at the latest with its destruction
		QVERIFY2(openFileDescriptorCount() <= before + 2, QByteArray::number(openFileDescriptorCount() - before).constData());
	}
#endif

	// downgrade guard (05-tls.md §6b): a pinned host that answers in plain RFB gets no credentials; with
	// TLS enabled the connection fails with the downgrade error, with ClientMode=Disabled it is plain,
	// but suspected
	void downgradeSuspected()
	{
		requireTls();
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));
		const auto port = server.port();

		const auto suspected = [port](const VncClientTransport::Parameters& parameters) {
			bool result = false;
			runInThread([&]() {
				Client client(parameters);
				if (client.connect(QStringLiteral("127.0.0.1"), port))
				{
					result = client.transport.isDowngradeSuspected();
				}
				else
				{
					const auto error = client.transport.error();
					result = error == TlsError::DowngradeSuspected || error == TlsError::LocalServerWithoutTls;
				}
			});
			return result;
		};

		const auto pin = m_hostCertificate.spkiSha256();
		auto policy = this->policy(VeyonCore::TlsClientMode::Prefer);

		policy.pins = {TlsPin{QStringLiteral("192.0.2.1"), pin}};
		QVERIFY(suspected(parameters(policy)) == false);

		policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), pin}};
		QVERIFY(suspected(parameters(policy)));

		// pinned by the directory's DNS name of the IP target
		policy.pins = {TlsPin{QStringLiteral("pc01.school.example"), pin}};
		auto pinnedByName = parameters(policy);
		QVERIFY(suspected(pinnedByName) == false);
		pinnedByName.directoryHostName = QStringLiteral("pc01.school.example");
		QVERIFY(suspected(pinnedByName));

		// an address as directory name never pins another address
		policy.pins = {TlsPin{QStringLiteral("192.0.2.5"), pin}};
		auto addressAsName = parameters(policy);
		addressAsName.directoryHostName = QStringLiteral("192.0.2.5");
		QVERIFY(suspected(addressAsName) == false);

		// also with TLS disabled on the master: the host is expected to speak TLS
		policy.mode = VeyonCore::TlsClientMode::Disabled;
		policy.pins = {TlsPin{QStringLiteral("127.0.0.1"), pin}};
		QVERIFY(suspected(parameters(policy)));

		// bare pins (demo, loopback) say nothing about the host
		policy.pins = {TlsPin{{}, pin}};
		QVERIFY(suspected(parameters(policy)) == false);

		// non-authoritative address: any host pin or a CA means TLS is expected (05-tls.md §5.7)
		policy.mode = VeyonCore::TlsClientMode::Prefer;
		auto scanned = parameters(policy);
		scanned.addressIsAuthoritative = false;
		QVERIFY(suspected(scanned) == false);
		scanned.policy.pins = {TlsPin{QStringLiteral("pc09.school.example"), pin}};
		QVERIFY(suspected(scanned));
		scanned.policy = caPolicy(VeyonCore::TlsClientMode::Prefer);
		QVERIFY(suspected(scanned));

		// this computer's server speaks TLS with the own certificate: a plain answer on the own port is
		// not that server (05-tls.md §4, WP7 details)
		VncClientTransport::Parameters ownComputer;
		ownComputer.policy = this->policy(VeyonCore::TlsClientMode::Prefer);
		ownComputer.ownCertificateSpkiSha256 = pin;
		ownComputer.localServerTlsEnabled = true;
		QVERIFY(suspected(ownComputer));
		// the own server may lack its host key (ephemeral key expected, a plain answer is a peer without
		// TLS) …
		ownComputer.localServerTlsEnabled = false;
		QVERIFY(suspected(ownComputer) == false);
		// … or has no certificate
		ownComputer.localServerTlsEnabled = true;
		ownComputer.ownCertificateSpkiSha256.reset();
		QVERIFY(suspected(ownComputer) == false);
		// a master without TLS could never reach its own server otherwise
		ownComputer.ownCertificateSpkiSha256 = pin;
		ownComputer.policy.mode = VeyonCore::TlsClientMode::Disabled;
		QVERIFY(suspected(ownComputer) == false);
	}

	// the Logon rule exempts the own computer where plain is legitimate, mirroring the server side
	void ownComputerLogonExemption()
	{
		requireTls();
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, sendBanner));
		const auto port = server.port();

		const auto allowsLogon = [port](const VncClientTransport::Parameters& parameters, const QString& host) {
			bool result = false;
			runInThread([&]() {
				Client client(parameters);
				if (client.connect(host, port))
				{
					result = client.transport.allowsLogonCredentials();
				}
			});
			return result;
		};

		// a trust anchor: the rule refuses Logon on plain connections
		auto parameters = this->parameters(caPolicy(VeyonCore::TlsClientMode::Prefer));
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")) == false);

		// the own server with ServerMode=Disabled
		parameters.verifyLoopbackByOwnCertificate = true;
		parameters.localServerTlsDisabled = true;
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")));
		QVERIFY(allowsLogon(parameters, QStringLiteral("localhost")));

		// not for a squatter on the port of an own server with TLS
		parameters.localServerTlsDisabled = false;
		parameters.ownCertificateSpkiSha256 = m_hostCertificate.spkiSha256();
		parameters.localServerTlsEnabled = true;
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")) == false);

		// ClientMode=Disabled: no guard, but Logon only where plain is legitimate
		parameters.policy.mode = VeyonCore::TlsClientMode::Disabled;
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")) == false);
		parameters.localServerTlsEnabled = false;
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")));
		parameters.localServerTlsEnabled = true;
		parameters.ownCertificateSpkiSha256.reset();
		QVERIFY(allowsLogon(parameters, QStringLiteral("127.0.0.1")));
	}

	void downgradeGuard_data()
	{
		QTest::addColumn<int>("authType");
		QTest::addColumn<bool>("addressIsAuthoritative");
		QTest::newRow("key file") << int(RfbVeyonAuth::KeyFile) << true;
		QTest::newRow("logon") << int(RfbVeyonAuth::Logon) << true;
		QTest::newRow("key file, scanned address") << int(RfbVeyonAuth::KeyFile) << false;
		QTest::newRow("logon, scanned address") << int(RfbVeyonAuth::Logon) << false;
	}

	void downgradeGuard()
	{
		QFETCH(int, authType);
		QFETCH(bool, addressIsAuthoritative);
		requireTls();

		// plain Veyon server up to the offered authentication types
		TestServer server;
		QVERIFY(server.listenPlain(QHostAddress::LocalHost, [](QTcpSocket* socket) {
			socket->write(RfbBanner);
			auto stage = std::make_shared<int>(0);
			auto received = std::make_shared<qsizetype>(0);
			QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, stage, received]() {
				*received += socket->bytesAvailable();
				if (*stage == 0 && *received >= 12)
				{
					// security types: one, Veyon
					socket->write(QByteArray::fromHex("01") + QByteArray(1, rfbSecTypeVeyon));
					*stage = 1;
				}
				else if (*stage == 1 && *received >= 13)
				{
					VariantArrayMessage(socket).write(2).write(int(RfbVeyonAuth::KeyFile)).write(int(RfbVeyonAuth::Logon)).send();
					*stage = 2;
				}
			});
		}));

		// with TLS enabled the plain peer is refused before any authentication (plainPeer()), so the guard
		// of the authentication only matters with ClientMode=Disabled
		auto policy = this->policy(VeyonCore::TlsClientMode::Disabled);
		// a scanned address is pinned by certificate name only
		policy.pins = {TlsPin{addressIsAuthoritative ? QStringLiteral("127.0.0.1") : QStringLiteral("pc09.school.example"),
							  m_hostCertificate.spkiSha256()}};

		auto connection = new ComputerConnection;
		connection->setVeyonAuthType(RfbVeyonAuth::Type(authType));
		auto vncConnection = connection->vncConnection();
		vncConnection->setHost(QStringLiteral("127.0.0.1"));
		vncConnection->setPort(server.port());
		vncConnection->setSkipHostPing(true);
		vncConnection->setTlsClientPolicy(policy);
		vncConnection->setAddressAuthoritative(addressIsAuthoritative);
		vncConnection->start();

		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::TransportSecurityFailed, 10000);
		QCOMPARE(vncConnection->transportError(), TlsError::DowngradeSuspected);
		QTest::qWait(200);
		// client version and security type, but no authentication reply
		QCOMPARE(server.received(0).size(), 13);

		connection->stopAndDeleteLater();
	}

	// a complete RFB session setup through libvncclient over TLS: the transport is really used
	void rfbInitClientOverTls()
	{
		requireTls();
		TestServer server;
		QVERIFY(listenTls(server, runMinimalRfbServer));

		bool initialized = false;
		TransportState state = TransportState::Unknown;
		int width = 0;
		QByteArray desktopName;
		const auto port = server.port();
		runInThread([&]() {
			auto client = rfbGetClient(8, 3, 4);
			VncClientTransport transport;
			transport.setParameters(parameters(caPolicy(VeyonCore::TlsClientMode::Required)));
			transport.install(client);
			free(client->serverHost);
			client->serverHost = strdup("127.0.0.1");
			client->serverPort = port;
			initialized = rfbInitClient(client, nullptr, nullptr);
			state = transport.state();
			if (initialized)
			{
				width = client->width;
				desktopName = client->desktopName;
				rfbClientCleanup(client);
			}
			transport.close();
		});

		QVERIFY(initialized);
		QCOMPARE(state, TransportState::TlsVerified);
		QCOMPARE(width, 16);
		QCOMPARE(desktopName, QByteArray("test"));
		QCOMPARE(server.secureTransport(), QList<bool>{true});
		// client version, security type, ClientInit and more, all received through TLS
		QVERIFY(server.received(0).startsWith(RfbBanner));
	}
};


QTEST_GUILESS_MAIN(VncClientTransportTest)
#include "VncClientTransportTest.moc"
