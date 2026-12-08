// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QDir>
#include <QSettings>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include "AuthenticationProxy.h"
#include "ComputerConnection.h"
#include "CryptoCore.h"
#include "TestNetworkProxy.h"
#include "TestVeyonServer.h"
#include "TlsSniffingServer.h"
#include "TlsTestHostCredentials.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"
#include "VncEvents.h"
#include "platform/Platform.h"
#include "platform/SessionFunctions.h"

#include <memory>

// Credential rule (05-tls.md §6) and key file authentication bound to the server identity (§6b)
// end to end: a real master connection (ComputerConnection with VncConnection and its TLS
// transport) against scripted rogue servers and the real server authentication
// (ServerAuthenticationManager behind TlsSniffingServer) on loopback.

using AuthType = RfbVeyonAuth::Type;

namespace {

const auto RfbBanner = QByteArrayLiteral("RFB 003.008\n");
// client version (12 bytes) and chosen security type (1 byte)
constexpr qsizetype RfbHandshakeSize = 13;
constexpr int Timeout = 15000;

constexpr auto Username = "teacher";
constexpr auto Password = "Password-4e8a";
constexpr auto KeyName = "teacher";
constexpr auto CredentialMarker = "CredentialMarker-5b0e";
constexpr auto OtherMarker = "OtherMarker-c7d2";

QList<QVariantList> parseMessages(const QByteArray& data)
{
	auto dataCopy = data;
	QBuffer buffer(&dataCopy);
	buffer.open(QBuffer::ReadOnly);

	QList<QVariantList> messages;
	while (buffer.atEnd() == false)
	{
		VariantArrayMessage message(&buffer);
		if (message.receive() == false)
		{
			break;
		}
		QVariantList values;
		for (auto value = message.read(); value.isValid(); value = message.read())
		{
			values.append(value);
		}
		messages.append(values);
	}
	return messages;
}


// reports its destruction
class TrackedEvent : public VncEvent
{
public:
	explicit TrackedEvent(bool* deleted) :
		m_deleted(deleted)
	{
	}

	~TrackedEvent() override
	{
		*m_deleted = true;
	}

	void fire(rfbClient* client) override
	{
		Q_UNUSED(client)
	}

private:
	bool* const m_deleted;
};


class TestAuthenticationProxy : public AuthenticationProxy
{
public:
	TestAuthenticationProxy(AuthType authType, const AuthenticationCredentials& credentials) :
		m_authType(authType)
	{
		setCredentials(credentials);
	}

	AuthType initCredentials() override
	{
		return m_authType;
	}

private:
	const AuthType m_authType;
};


// a rogue listener speaking the Veyon authentication like a server up to what the master sends
// after the authentication type: the public key of its own RSA key (Logon) or a challenge (key file)
class RogueServer : public QObject
{
	Q_OBJECT
public:
	RogueServer(const QList<int>& authTypes, const CryptoCore::PublicKey& publicKey, const QByteArray& challenge) :
		m_authTypes(authTypes),
		m_publicKeyPem(publicKey.toPEM()),
		m_challenge(challenge)
	{
	}

	bool listenPlain()
	{
		m_tcpServer = std::make_unique<QTcpServer>();
		connect(m_tcpServer.get(), &QTcpServer::newConnection, this, [this]() {
			while (m_tcpServer->hasPendingConnections())
			{
				handleConnection(m_tcpServer->nextPendingConnection());
			}
		});
		return m_tcpServer->listen(QHostAddress::LocalHost);
	}

	bool listenTls(const TlsServerPolicy& policy)
	{
		m_tlsServer = std::make_unique<TlsSniffingServer>(policy, TestVeyonServer::connectionLimits(), TestVeyonServer::PreAuthTimeout);
		connect(m_tlsServer.get(), &QTcpServer::newConnection, this, [this]() {
			while (m_tlsServer->hasPendingConnections())
			{
				auto socket = m_tlsServer->nextPendingConnection();
				m_tlsServer->reportAuthenticationResult(socket, true);
				handleConnection(socket);
			}
		});
		return m_tlsServer->listen(QHostAddress::LocalHost);
	}

	quint16 port() const
	{
		return m_tcpServer ? m_tcpServer->serverPort() : m_tlsServer->serverPort();
	}

	// authentication messages the master sent on all connections
	QList<QVariantList> messages() const
	{
		QList<QVariantList> messages;
		for (const auto& received : m_received)
		{
			messages += parseMessages(received.mid(RfbHandshakeSize));
		}
		return messages;
	}

	int connectionCount() const
	{
		return m_received.size();
	}

private:
	void handleConnection(QTcpSocket* socket)
	{
		socket->setParent(this);
		const auto index = m_received.size();
		m_received.append(QByteArray{});
		auto stage = std::make_shared<int>(0);
		socket->write(RfbBanner);
		connect(socket, &QTcpSocket::readyRead, this, [this, socket, index, stage]() {
			m_received[index] += socket->readAll();
			const auto& received = m_received[index];
			if (*stage == 0 && received.size() >= RfbHandshakeSize - 1)
			{
				// security types: one, Veyon
				socket->write(QByteArray::fromHex("01") + QByteArray(1, rfbSecTypeVeyon));
				*stage = 1;
			}
			if (*stage == 1 && received.size() >= RfbHandshakeSize)
			{
				VariantArrayMessage message(socket);
				message.write(int(m_authTypes.size()));
				for (const auto authType : std::as_const(m_authTypes))
				{
					message.write(authType);
				}
				(void)message.send();
				*stage = 2;
			}
			if (*stage == 2 && parseMessages(received.mid(RfbHandshakeSize)).isEmpty() == false)
			{
				const auto authType = parseMessages(received.mid(RfbHandshakeSize)).constFirst().value(0).toInt();
				(void)VariantArrayMessage(socket).send();
				if (authType == AuthType::Logon)
				{
					(void)VariantArrayMessage(socket).write(m_publicKeyPem).send();
				}
				else
				{
					(void)VariantArrayMessage(socket).write(m_challenge).send();
				}
				*stage = 3;
			}
		});
	}

	const QList<int> m_authTypes;
	const QString m_publicKeyPem;
	const QByteArray m_challenge;
	std::unique_ptr<QTcpServer> m_tcpServer;
	std::unique_ptr<TlsSniffingServer> m_tlsServer;
	QList<QByteArray> m_received;
};


// a rogue server B with a valid certificate of its own that relays a master's connection to the
// target A: terminates the master's TLS connection and opens one to A
class TlsRelay : public QObject
{
	Q_OBJECT
public:
	TlsRelay(const TlsServerPolicy& policy, quint16 targetPort) :
		m_server(policy, TestVeyonServer::connectionLimits(), TestVeyonServer::PreAuthTimeout),
		m_targetPort(targetPort)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				auto master = m_server.nextPendingConnection();
				m_server.reportAuthenticationResult(master, true);
				master->setParent(this);
				relay(master);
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

	int relayedConnectionCount() const
	{
		return m_relayedConnectionCount;
	}

private:
	void relay(QTcpSocket* master)
	{
		auto target = new QSslSocket(this);
		auto pending = std::make_shared<QByteArray>();
		auto configuration = target->sslConfiguration();
		configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
		target->setSslConfiguration(configuration);
		connect(target, &QSslSocket::encrypted, this, [this, target, pending]() {
			++m_relayedConnectionCount;
			target->write(*pending);
			pending->clear();
		});
		connect(master, &QTcpSocket::readyRead, this, [master, target, pending]() {
			if (target->isEncrypted())
			{
				target->write(master->readAll());
			}
			else
			{
				*pending += master->readAll();
			}
		});
		connect(target, &QSslSocket::readyRead, this, [master, target]() { master->write(target->readAll()); });
		connect(target, &QSslSocket::disconnected, master, &QTcpSocket::disconnectFromHost);
		connect(master, &QTcpSocket::disconnected, target, &QSslSocket::disconnectFromHost);
		target->connectToHostEncrypted(QStringLiteral("127.0.0.1"), m_targetPort);
	}

	TlsSniffingServer m_server;
	const quint16 m_targetPort;
	int m_relayedConnectionCount = 0;
};


// forwards TCP connections unchanged, the n-th one to the n-th upstream port (the last one for
// all further connections); can cut a connection like an attacker resetting it
class SwitchingProxy : public QObject
{
	Q_OBJECT
public:
	explicit SwitchingProxy(const QList<quint16>& upstreamPorts) :
		m_upstreamPorts(upstreamPorts)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				auto client = m_server.nextPendingConnection();
				client->setParent(this);
				auto upstream = new QTcpSocket(this);
				const auto index = std::min<qsizetype>(m_connections.size(), m_upstreamPorts.size() - 1);
				m_connections.append(qMakePair(client, upstream));
				connect(client, &QTcpSocket::readyRead, upstream, [client, upstream]() { upstream->write(client->readAll()); });
				connect(upstream, &QTcpSocket::readyRead, client, [client, upstream]() { client->write(upstream->readAll()); });
				connect(upstream, &QTcpSocket::disconnected, client, &QTcpSocket::disconnectFromHost);
				connect(client, &QTcpSocket::disconnected, upstream, &QTcpSocket::disconnectFromHost);
				upstream->connectToHost(QHostAddress::LocalHost, m_upstreamPorts.at(index));
				// the client may send before the upstream connection is established
				connect(upstream, &QTcpSocket::connected, client, [client, upstream]() { upstream->write(client->readAll()); });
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

	int connectionCount() const
	{
		return m_connections.size();
	}

	void reset(int index)
	{
		m_connections[index].first->abort();
		m_connections[index].second->abort();
	}

private:
	QTcpServer m_server;
	const QList<quint16> m_upstreamPorts;
	QList<QPair<QTcpSocket*, QTcpSocket*>> m_connections;
};

} // namespace



namespace {

struct PlainClientResult
{
	QVariantList offeredAuthTypes;
	bool closedByServer = false;
};

// a plain client (like a 4.11 master) from the given address that chooses chosenAuthType
PlainClientResult runPlainClient(const QHostAddress& address, quint16 port, AuthType chosenAuthType)
{
	PlainClientResult result;
	std::unique_ptr<QThread> thread(QThread::create([&]() {
		QTcpSocket client;
		client.setProxy(QNetworkProxy::NoProxy);
		client.connectToHost(address, port);
		if (client.waitForConnected(Timeout) == false)
		{
			return;
		}
		const auto read = [&client](qsizetype size) {
			QByteArray data;
			for (int i = 0; i < 100 && data.size() < size; ++i)
			{
				if (client.bytesAvailable() == 0)
				{
					client.waitForReadyRead(100);
				}
				data += client.read(size - data.size());
			}
			return data;
		};
		// the sniffing server sends the banner after its sniff timeout
		if (read(RfbBanner.size()) != RfbBanner)
		{
			return;
		}
		client.write(RfbBanner);
		if (read(2) != QByteArray("\x01\x28", 2))
		{
			return;
		}
		client.write(QByteArray(1, rfbSecTypeVeyon));
		QByteArray received;
		for (int i = 0; i < 100 && parseMessages(received).isEmpty(); ++i)
		{
			client.waitForReadyRead(100);
			received += client.readAll();
		}
		result.offeredAuthTypes = parseMessages(received).value(0);

		(void)VariantArrayMessage(&client).write(int(chosenAuthType)).write(QString::fromLatin1(Username)).send();
		client.flush();
		for (int i = 0; i < 50 && client.state() == QAbstractSocket::ConnectedState; ++i)
		{
			client.waitForReadyRead(100);
			(void)client.readAll();
		}
		result.closedByServer = client.state() != QAbstractSocket::ConnectedState;
	}));
	thread->start();
	while (thread->isFinished() == false)
	{
		QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
	}
	thread->wait();
	return result;
}

} // namespace



class VeyonAuthenticationTlsTest : public QObject
{
	Q_OBJECT
private:
	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;
	CryptoCore::PrivateKey m_masterKey;
	CryptoCore::PrivateKey m_rogueLogonKey;

	QDateTime m_now;
	Veyon::Crypto::PrivateKey m_caKey;
	Veyon::Crypto::Certificate m_caCertificate;
	// target A and rogue B, both with certificates of the configured CA for 127.0.0.1
	std::optional<TlsHostCredentials> m_credentialsA;
	std::optional<TlsHostCredentials> m_credentialsB;

	enum class TrustAnchor {
		None,
		Ca,
		PinOfOtherHost,
	};

	TlsClientPolicy policy(VeyonCore::TlsClientMode mode, TrustAnchor trustAnchor,
						   VeyonCore::TlsCredentialPolicy credentialPolicy = VeyonCore::TlsCredentialPolicy::Auto) const
	{
		TlsClientPolicy policy;
		policy.mode = mode;
		policy.credentialPolicy = credentialPolicy;
		switch (trustAnchor)
		{
		case TrustAnchor::None:
			break;
		case TrustAnchor::Ca:
			policy.caCertificates = {m_caCertificate};
			break;
		case TrustAnchor::PinOfOtherHost:
			policy.pins = {TlsPin{QStringLiteral("192.0.2.1"), spkiSha256(*m_credentialsB)}};
			break;
		}
		return policy;
	}

	// a plain-only server (like 4.11): the master falls back to plain (PlainFallback)
	static TlsServerPolicy plainServerPolicy()
	{
		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Disabled, nullptr);
		policy.sniffTimeoutMs = 100;
		return policy;
	}

	static void sendMarkerMessage(ComputerConnection* connection, const char* marker, bool carriesCredentials)
	{
		FeatureMessage message{Feature::Uid(QStringLiteral("2f0bd5a1-1b62-4d41-9d1c-6f2d0f0e6c11"))};
		message.addArgument(0, QByteArray(marker));
		if (carriesCredentials)
		{
			message.setCarriesCredentials();
		}
		connection->sendFeatureMessage(message);
	}

	TlsServerPolicy serverPolicy(const TlsHostCredentials& credentials) const
	{
		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional, &credentials);
		policy.sniffTimeoutMs = 100;
		return policy;
	}

	AuthenticationCredentials keyFileCredentials() const
	{
		AuthenticationCredentials credentials;
		credentials.setPrivateKey(m_masterKey);
		credentials.setAuthenticationKeyName(QString::fromLatin1(KeyName));
		return credentials;
	}

	AuthenticationCredentials logonCredentials() const
	{
		AuthenticationCredentials credentials;
		credentials.setLogonUsername(QString::fromLatin1(Username));
		credentials.setLogonPassword(AuthenticationCredentials::Password(QByteArray(Password)));
		return credentials;
	}

	static QByteArray spkiSha256(const TlsHostCredentials& credentials)
	{
		return TlsPeerVerifier::spkiSha256(credentials.certificateChain().constFirst());
	}

	// a master connection with the given authentication type and credentials; deletes itself after
	// stopAndDeleteLater()
	static ComputerConnection* startMaster(quint16 port, const TlsClientPolicy& policy, TestAuthenticationProxy* proxy)
	{
		auto connection = new ComputerConnection;
		connection->setAuthenticationProxy(proxy);
		auto vncConnection = connection->vncConnection();
		vncConnection->setHost(QStringLiteral("127.0.0.1"));
		vncConnection->setPort(port);
		vncConnection->setSkipHostPing(true);
		vncConnection->setTlsClientPolicy(policy);
		vncConnection->start();
		return connection;
	}

	static void stopMaster(ComputerConnection* connection)
	{
		connection->stopAndDeleteLater();
		QTest::qWait(100);
	}

	void requireTls()
	{
		if (VeyonCore::isTlsAvailable() == false || m_credentialsA.has_value() == false || m_credentialsB.has_value() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("AuthenticationTlsTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::LegacyCrypto) |
								   VeyonCore::InitializationFlag::AuthenticationCredentials);

		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
		VeyonCore::config().setPublicKeyBaseDir(m_temporaryDirectory.filePath(QStringLiteral("keys")));

		m_masterKey = CryptoCore::KeyGenerator().createRSA(CryptoCore::RsaKeySize);
		QVERIFY(m_masterKey.canSign());
		m_rogueLogonKey = CryptoCore::KeyGenerator().createRSA(CryptoCore::RsaKeySize);
		QVERIFY(m_rogueLogonKey.canDecrypt());

		const auto publicKeyDirectory = m_temporaryDirectory.filePath(QStringLiteral("keys/%1").arg(QLatin1String(KeyName)));
		QVERIFY(QDir().mkpath(publicKeyDirectory));
		QVERIFY(m_masterKey.toPublicKey().toPEMFile(publicKeyDirectory + QStringLiteral("/key")));

		m_now = QDateTime::currentDateTimeUtc();
		m_caKey = TlsTestHostCredentials::generateKey();
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Veyon Test CA"), m_now);
		const auto keyA = TlsTestHostCredentials::generateKey();
		const auto keyB = TlsTestHostCredentials::generateKey();
		// SANs pc01.school.example and 127.0.0.1
		const auto certificateA = TlsTestHostCredentials::createCertificate(keyA, m_now, -60, 86400, &m_caKey,
																			m_caCertificate.subjectCommonName());
		const auto certificateB = TlsTestHostCredentials::createCertificate(keyB, m_now, -60, 86400, &m_caKey,
																			m_caCertificate.subjectCommonName());
		m_credentialsA = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(keyA, {certificateA}), m_now);
		m_credentialsB = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(keyB, {certificateB}), m_now);
	}

	void cleanupTestCase()
	{
		delete m_core;
		m_core = nullptr;
	}

	// ----- credential rule (05-tls.md §6, report regression test 2)

	void logonCredentialRule_data()
	{
		QTest::addColumn<bool>("tlsServer");
		QTest::addColumn<int>("trustAnchor");
		QTest::addColumn<VeyonCore::TlsCredentialPolicy>("credentialPolicy");
		QTest::addColumn<bool>("passwordSent");

		using Policy = VeyonCore::TlsCredentialPolicy;
		const auto none = int(TrustAnchor::None);
		const auto ca = int(TrustAnchor::Ca);
		const auto otherPin = int(TrustAnchor::PinOfOtherHost);

		// 4.11 servers (plain) keep working until a trust anchor is configured (03 §4.5)
		QTest::newRow("plain, auto, no trust anchor") << false << none << Policy::Auto << true;
		QTest::newRow("plain, auto, CA") << false << ca << Policy::Auto << false;
		QTest::newRow("plain, auto, pin of another host") << false << otherPin << Policy::Auto << false;
		QTest::newRow("plain, never") << false << none << Policy::Never << false;
		QTest::newRow("plain, always, CA") << false << ca << Policy::Always << true;
		QTest::newRow("TLS unverified, auto") << true << none << Policy::Auto << true;
		QTest::newRow("TLS unverified, never") << true << none << Policy::Never << false;
		QTest::newRow("TLS unverified, always") << true << none << Policy::Always << true;
		QTest::newRow("TLS verified, never") << true << ca << Policy::Never << true;
	}

	// a rogue listener with its own RSA key in the Logon exchange gets the password only if the rule allows it
	void logonCredentialRule()
	{
		QFETCH(bool, tlsServer);
		QFETCH(int, trustAnchor);
		QFETCH(VeyonCore::TlsCredentialPolicy, credentialPolicy);
		QFETCH(bool, passwordSent);
		requireTls();

		RogueServer server({AuthType::Logon}, m_rogueLogonKey.toPublicKey(), {});
		QVERIFY(tlsServer ? server.listenTls(serverPolicy(*m_credentialsB)) : server.listenPlain());

		auto connection = startMaster(server.port(),
									  policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor(trustAnchor), credentialPolicy),
									  new TestAuthenticationProxy(AuthType::Logon, logonCredentials()));
		auto vncConnection = connection->vncConnection();

		if (passwordSent)
		{
			QTRY_VERIFY_WITH_TIMEOUT(server.messages().size() >= 2, Timeout);
			const auto messages = server.messages();
			QCOMPARE(messages[0], (QVariantList{int(AuthType::Logon), QString::fromLatin1(Username)}));
			CryptoCore::SecureArray decryptedPassword;
			QVERIFY(m_rogueLogonKey.decrypt(messages[1].value(0).toByteArray(), &decryptedPassword, CryptoCore::DefaultEncryptionAlgorithm));
			QCOMPARE(decryptedPassword.toByteArray(), QByteArray(Password));
		}
		else
		{
			QTRY_COMPARE_WITH_TIMEOUT(vncConnection->transportError(), TlsError::CredentialsRefused, Timeout);
			QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::TransportSecurityFailed, Timeout);
			QTest::qWait(200);
			// not even the chosen authentication type was sent
			QVERIFY(server.connectionCount() >= 1);
			QCOMPARE(server.messages(), QList<QVariantList>{});
		}

		stopMaster(connection);
	}

	// ----- KeyFileBound (05-tls.md §6b)

	// 4.12 master and server over TLS: only the bound variant is offered and used
	void keyFileBound()
	{
		requireTls();
		TestVeyonServer server(serverPolicy(*m_credentialsA));
		QVERIFY(server.listen());

		auto proxy = new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials());
		auto connection = startMaster(server.port(), policy(VeyonCore::TlsClientMode::Required, TrustAnchor::Ca), proxy);
		auto vncConnection = connection->vncConnection();

		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(vncConnection->transportState(), TransportState::TlsVerified);
		QCOMPARE(proxy->authenticationTypes(), QList<AuthType>{AuthType::KeyFileBound});
		QVERIFY(server.secureTransport(0));
		QCOMPARE(server.client(0).authType(), AuthType::KeyFileBound);
		QCOMPARE(server.client(0).authState(), VncServerClient::AuthState::Successful);

		stopMaster(connection);
	}

	// master, rogue B with a valid certificate, target A: B relays A's challenge to the master, but
	// the master's signature covers B's certificate and A verifies against its own
	void keyFileBoundRelayFails()
	{
		requireTls();
		TestVeyonServer target(serverPolicy(*m_credentialsA));
		QVERIFY(target.listen());
		TlsRelay relay(serverPolicy(*m_credentialsB), target.port());
		QVERIFY(relay.listen());

		auto connection = startMaster(relay.port(), policy(VeyonCore::TlsClientMode::Required, TrustAnchor::Ca),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));
		auto vncConnection = connection->vncConnection();

		QTRY_VERIFY_WITH_TIMEOUT(target.connectionCount() >= 1 &&
									 target.client(0).authState() == VncServerClient::AuthState::Failed,
								 Timeout);
		QVERIFY(relay.relayedConnectionCount() >= 1);
		QVERIFY(target.secureTransport(0));
		QCOMPARE(target.client(0).authType(), AuthType::KeyFileBound);
		// the master verified B's certificate, so it did sign
		QCOMPARE(vncConnection->transportState(), TransportState::TlsVerified);
		QVERIFY(vncConnection->state() != VncConnection::State::Connected);

		stopMaster(connection);
	}

	// a TLS server offering the unbound KeyFile could relay the challenge of another server: refused
	void keyFileRefusedOnTls()
	{
		requireTls();
		RogueServer server({AuthType::KeyFile}, m_rogueLogonKey.toPublicKey(), CryptoCore::generateChallenge());
		QVERIFY(server.listenTls(serverPolicy(*m_credentialsB)));

		auto connection = startMaster(server.port(), policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor::Ca),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));
		auto vncConnection = connection->vncConnection();

		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->transportError(), TlsError::DowngradeSuspected, Timeout);
		QTest::qWait(200);
		QVERIFY(server.connectionCount() >= 1);
		QCOMPARE(server.messages(), QList<QVariantList>{});

		stopMaster(connection);
	}

	// the master chooses KeyFileBound whenever offered and signs the certificate it saw
	void keyFileBoundSignature()
	{
		requireTls();
		const auto challenge = CryptoCore::generateChallenge();
		RogueServer server({AuthType::KeyFile, AuthType::KeyFileBound}, m_rogueLogonKey.toPublicKey(), challenge);
		QVERIFY(server.listenTls(serverPolicy(*m_credentialsB)));

		auto connection = startMaster(server.port(), policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor::None),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));

		QTRY_VERIFY_WITH_TIMEOUT(server.messages().size() >= 2, Timeout);
		const auto messages = server.messages();
		QCOMPARE(messages[0].value(0).toInt(), int(AuthType::KeyFileBound));
		QCOMPARE(messages[1].value(0).toString(), QString::fromLatin1(KeyName));
		const auto signature = messages[1].value(1).toByteArray();
		auto publicKey = m_masterKey.toPublicKey();
		QVERIFY(publicKey.verifyMessage(CryptoCore::boundKeyAuthenticationMessage(challenge, spkiSha256(*m_credentialsB)),
										signature, CryptoCore::DefaultSignatureAlgorithm));
		QVERIFY(publicKey.verifyMessage(CryptoCore::boundKeyAuthenticationMessage(challenge, spkiSha256(*m_credentialsA)),
										signature, CryptoCore::DefaultSignatureAlgorithm) == false);
		QVERIFY(publicKey.verifyMessage(challenge, signature, CryptoCore::DefaultSignatureAlgorithm) == false);

		stopMaster(connection);
	}

	// a client choosing the unbound KeyFile on a TLS connection is rejected by the server
	void serverRejectsKeyFileOnTls()
	{
		requireTls();
		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
		TestVeyonServer server(serverPolicy(*m_credentialsA));
		QVERIFY(server.listen());

		// a blocking client in a worker thread while the server runs in this one
		QVariantList offeredAuthTypes;
		bool closedByServer = false;
		const auto port = server.port();
		std::unique_ptr<QThread> thread(QThread::create([&]() {
			QSslSocket client;
			auto configuration = client.sslConfiguration();
			configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
			client.setSslConfiguration(configuration);
			client.connectToHostEncrypted(QStringLiteral("127.0.0.1"), port);
			if (client.waitForEncrypted(Timeout) == false)
			{
				return;
			}

			const auto read = [&client](qsizetype size) {
				QByteArray data;
				for (int i = 0; i < 100 && data.size() < size; ++i)
				{
					if (client.bytesAvailable() == 0)
					{
						client.waitForReadyRead(100);
					}
					data += client.read(size - data.size());
				}
				return data;
			};

			if (read(RfbBanner.size()) != RfbBanner)
			{
				return;
			}
			client.write(RfbBanner);
			if (read(2) != QByteArray("\x01\x28", 2))
			{
				return;
			}
			client.write(QByteArray(1, rfbSecTypeVeyon));

			QByteArray received;
			for (int i = 0; i < 100 && parseMessages(received).isEmpty(); ++i)
			{
				client.waitForReadyRead(100);
				received += client.readAll();
			}
			offeredAuthTypes = parseMessages(received).value(0);

			VariantArrayMessage reply(&client);
			(void)reply.write(int(AuthType::KeyFile)).write(QString::fromLatin1(Username)).send();
			client.flush();
			for (int i = 0; i < 100 && client.state() == QAbstractSocket::ConnectedState; ++i)
			{
				client.waitForReadyRead(100);
				(void)client.readAll();
			}
			closedByServer = client.state() != QAbstractSocket::ConnectedState;
		}));
		thread->start();
		while (thread->isFinished() == false)
		{
			QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
		}
		thread->wait();

		QCOMPARE(offeredAuthTypes, (QVariantList{1, int(AuthType::KeyFileBound)}));
		QVERIFY(closedByServer);
		QCOMPARE(server.connectionCount(), 1);
		QVERIFY(server.secureTransport(0));
		QVERIFY(server.client(0).authState() != VncServerClient::AuthState::Successful);
		QVERIFY(server.client(0).authType() != AuthType::KeyFile);
	}

	// messages with credentials (UserLogin) are checked again right before sending, against the
	// transport they actually go out on (05-tls.md §7)
	void credentialMessageAtSendTime_data()
	{
		QTest::addColumn<bool>("tlsServer");
		QTest::addColumn<int>("clientMode");
		QTest::addColumn<int>("trustAnchor");
		QTest::addColumn<VeyonCore::TlsCredentialPolicy>("credentialPolicy");
		QTest::addColumn<TransportState>("transportState");
		QTest::addColumn<bool>("sent");

		using Policy = VeyonCore::TlsCredentialPolicy;
		const auto prefer = int(VeyonCore::TlsClientMode::Prefer);
		QTest::newRow("PlainFallback") << false << prefer << int(TrustAnchor::None) << Policy::Always
									   << TransportState::PlainFallback << false;
		QTest::newRow("Plain") << true << int(VeyonCore::TlsClientMode::Disabled) << int(TrustAnchor::None) << Policy::Always
							   << TransportState::Plain << false;
		QTest::newRow("TlsUnverified, never") << true << prefer << int(TrustAnchor::None) << Policy::Never
											  << TransportState::TlsUnverified << false;
		QTest::newRow("TlsUnverified, auto") << true << prefer << int(TrustAnchor::None) << Policy::Auto
											 << TransportState::TlsUnverified << true;
		QTest::newRow("TlsVerified") << true << prefer << int(TrustAnchor::Ca) << Policy::Never
									 << TransportState::TlsVerified << true;
	}

	void credentialMessageAtSendTime()
	{
		QFETCH(bool, tlsServer);
		QFETCH(int, clientMode);
		QFETCH(int, trustAnchor);
		QFETCH(VeyonCore::TlsCredentialPolicy, credentialPolicy);
		QFETCH(TransportState, transportState);
		QFETCH(bool, sent);
		requireTls();

		TestVeyonServer server(tlsServer ? serverPolicy(*m_credentialsA) : plainServerPolicy());
		QVERIFY(server.listen());

		auto connection = startMaster(server.port(),
									  policy(VeyonCore::TlsClientMode(clientMode), TrustAnchor(trustAnchor), credentialPolicy),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));
		auto vncConnection = connection->vncConnection();
		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(vncConnection->transportState(), transportState);

		// sent in this order, so the credential message is handled when the other one arrives
		sendMarkerMessage(connection, CredentialMarker, true);
		sendMarkerMessage(connection, OtherMarker, false);

		// a plain-only server sees the master's TLS attempt first
		QTRY_VERIFY_WITH_TIMEOUT(server.receivedOnAllConnections().contains(OtherMarker), Timeout);
		QCOMPARE(server.receivedOnAllConnections().contains(CredentialMarker), sent);
		// reported (veyon-cli feature start)
		QCOMPARE(vncConnection->droppedCredentialEventCount(), sent ? 0 : 1);

		stopMaster(connection);
	}

	// a message with credentials queued for a TLS connection is not sent on the next connection,
	// which an attacker forced to plain by resetting the first one
	void queuedCredentialMessageNotSentAfterReconnect()
	{
		requireTls();
		TestVeyonServer tlsServer(serverPolicy(*m_credentialsA));
		QVERIFY(tlsServer.listen());
		TestVeyonServer plainServer(plainServerPolicy());
		QVERIFY(plainServer.listen());
		SwitchingProxy proxy({tlsServer.port(), plainServer.port()});
		QVERIFY(proxy.listen());

		auto connection = startMaster(proxy.port(),
									  policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor::None, VeyonCore::TlsCredentialPolicy::Always),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));
		auto vncConnection = connection->vncConnection();
		// the connection thread then waits for server messages long enough to keep events queued
		vncConnection->setFramebufferUpdateInterval(1000);
		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(vncConnection->transportState(), TransportState::TlsUnverified);

		sendMarkerMessage(connection, CredentialMarker, true);
		sendMarkerMessage(connection, OtherMarker, false);
		QVERIFY(vncConnection->isEventQueueEmpty() == false);

		proxy.reset(0);

		QTRY_VERIFY_WITH_TIMEOUT(plainServer.connectionCount() >= 1 &&
									 vncConnection->state() == VncConnection::State::Connected &&
									 vncConnection->transportState() == TransportState::PlainFallback,
								 Timeout);
		QTest::qWait(500);
		QVERIFY(vncConnection->isEventQueueEmpty());
		QVERIFY(tlsServer.receivedOnAllConnections().contains(CredentialMarker) == false);
		QVERIFY(plainServer.receivedOnAllConnections().contains(CredentialMarker) == false);
		// queued events of the old connection are discarded altogether
		QVERIFY(plainServer.receivedOnAllConnections().contains(OtherMarker) == false);

		stopMaster(connection);
	}

	// downgrade guard after a TlsVerified connection (05-tls.md §6b): an attacker resets the verified
	// connection and answers the reconnect in plain RFB; the connection object gets no credentials
	void downgradeGuardAfterTlsVerified_data()
	{
		QTest::addColumn<int>("authType");
		QTest::newRow("key file") << int(AuthType::KeyFile);
		QTest::newRow("logon") << int(AuthType::Logon);
	}

	void downgradeGuardAfterTlsVerified()
	{
		QFETCH(int, authType);
		requireTls();

		TestVeyonServer tlsServer(serverPolicy(*m_credentialsA));
		QVERIFY(tlsServer.listen());
		RogueServer plainServer({AuthType::KeyFile, AuthType::Logon}, m_rogueLogonKey.toPublicKey(),
								CryptoCore::generateChallenge());
		QVERIFY(plainServer.listenPlain());

		// Always: the credential rule alone would let the credentials go to the plain server, as it does
		// for a connection object without a verified history
		const auto masterPolicy = policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor::Ca, VeyonCore::TlsCredentialPolicy::Always);
		const auto credentials = authType == AuthType::Logon ? logonCredentials() : keyFileCredentials();
		auto connection = startMaster(plainServer.port(), masterPolicy, new TestAuthenticationProxy(AuthType(authType), credentials));
		QTRY_VERIFY_WITH_TIMEOUT(plainServer.messages().size() >= 2, Timeout);
		stopMaster(connection);
		const auto messageCount = plainServer.messages().size();

		// TLS first, plain after the reset
		SwitchingProxy proxy({tlsServer.port(), plainServer.port()});
		QVERIFY(proxy.listen());
		connection = startMaster(proxy.port(), masterPolicy, new TestAuthenticationProxy(AuthType(authType), credentials));
		auto vncConnection = connection->vncConnection();
		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->transportState(), TransportState::TlsVerified, Timeout);

		proxy.reset(0);

		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->transportError(), TlsError::DowngradeSuspected, Timeout);
		QTest::qWait(200);
		QCOMPARE(plainServer.messages().size(), messageCount);

		stopMaster(connection);
	}

	// an event for a connection that is not established is neither queued for a later one nor leaked
	void eventNotQueuedWhileDisconnected()
	{
		auto connection = new ComputerConnection;
		auto vncConnection = connection->vncConnection();
		QCOMPARE(vncConnection->state(), VncConnection::State::Disconnected);

		bool deleted = false;
		vncConnection->enqueueEvent(new TrackedEvent(&deleted));
		QVERIFY(deleted);
		QVERIFY(vncConnection->isEventQueueEmpty());

		stopMaster(connection);
	}

	// 4.12 master and 4.11 server (plain): the unbound KeyFile, in every credential rule mode (review D-1)
	void keyFileOnPlainServer_data()
	{
		QTest::addColumn<VeyonCore::TlsCredentialPolicy>("credentialPolicy");
		QTest::newRow("never") << VeyonCore::TlsCredentialPolicy::Never;
		QTest::newRow("auto") << VeyonCore::TlsCredentialPolicy::Auto;
	}

	void keyFileOnPlainServer()
	{
		QFETCH(VeyonCore::TlsCredentialPolicy, credentialPolicy);
		requireTls();

		const auto challenge = CryptoCore::generateChallenge();
		RogueServer server({AuthType::KeyFile}, m_rogueLogonKey.toPublicKey(), challenge);
		QVERIFY(server.listenPlain());

		auto connection = startMaster(server.port(),
									  policy(VeyonCore::TlsClientMode::Prefer, TrustAnchor::Ca, credentialPolicy),
									  new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials()));
		auto vncConnection = connection->vncConnection();

		QTRY_VERIFY_WITH_TIMEOUT(server.messages().size() >= 2, Timeout);
		QCOMPARE(vncConnection->transportState(), TransportState::PlainFallback);
		const auto messages = server.messages();
		QCOMPARE(messages[0].value(0).toInt(), int(AuthType::KeyFile));
		QVERIFY(m_masterKey.toPublicKey().verifyMessage(challenge, messages[1].value(1).toByteArray(),
														CryptoCore::DefaultSignatureAlgorithm));

		stopMaster(connection);
	}

	// ----- the own computer (05-tls.md §4, WP7 details): loopback target with the configured policy

	void ownComputer_data()
	{
		QTest::addColumn<int>("authType");
		QTest::addColumn<bool>("ownCertificate");
		QTest::addColumn<VeyonCore::TlsServerMode>("serverMode");
		QTest::addColumn<VeyonCore::TlsClientMode>("clientMode");
		QTest::addColumn<int>("errorValue");

		using Mode = VeyonCore::TlsServerMode;
		const auto prefer = VeyonCore::TlsClientMode::Prefer;
		const auto disabled = VeyonCore::TlsClientMode::Disabled;
		const auto keyFile = int(AuthType::KeyFile);
		const auto logon = int(AuthType::Logon);
		const auto ownServer = int(TlsError::LocalServerWithoutTls);
		const auto sent = int(TlsError::None);

		// a local user squats on the own port, but the own server speaks TLS with the own certificate
		QTest::newRow("squatter, key file") << keyFile << true << Mode::Optional << prefer << ownServer;
		QTest::newRow("squatter, logon") << logon << true << Mode::Optional << prefer << ownServer;
		QTest::newRow("squatter, logon, server mode required") << logon << true << Mode::Required << prefer << ownServer;
		// plain is legitimate: Logon despite the trust anchor (the server side exempts loopback as well)
		QTest::newRow("no own certificate, logon") << logon << false << Mode::Optional << prefer << sent;
		QTest::newRow("no own certificate, key file") << keyFile << false << Mode::Optional << prefer << sent;
		QTest::newRow("server without TLS, logon") << logon << true << Mode::Disabled << prefer << sent;
		// a master without TLS can only reach its own server in plain: no guard, but Logon only where
		// plain is legitimate
		QTest::newRow("client mode disabled, key file") << keyFile << true << Mode::Optional << disabled << sent;
		QTest::newRow("client mode disabled, logon") << logon << true << Mode::Optional << disabled
													 << int(TlsError::CredentialsRefused);
		QTest::newRow("client mode disabled, no own certificate, logon") << logon << false << Mode::Optional << disabled
																		 << sent;
	}

	void ownComputer()
	{
		QFETCH(int, authType);
		QFETCH(bool, ownCertificate);
		QFETCH(VeyonCore::TlsServerMode, serverMode);
		QFETCH(VeyonCore::TlsClientMode, clientMode);
		QFETCH(int, errorValue);
		const auto error = TlsError(errorValue);
		requireTls();

		// the guard needs to know that the own server got the host key, which is unsure e.g. on
		// Linux in a Wayland or tty session without Yama (covered by VncClientTransportTest)
		if (ownCertificate && serverMode == VeyonCore::TlsServerMode::Optional &&
			VeyonCore::platform().sessionFunctions().isServerTlsHostKeyPossiblyWithheld())
		{
			QSKIP("the host key may be withheld from servers of this session");
		}

		const auto certificateFile = m_temporaryDirectory.filePath(QStringLiteral("host-cert.pem"));
		QFile::remove(certificateFile);
		if (ownCertificate)
		{
			QFile file(certificateFile);
			QVERIFY(file.open(QFile::WriteOnly));
			file.write(m_credentialsA->certificateChain().constFirst().toPem());
		}
		VeyonCore::config().setTlsHostCertificateFile(certificateFile);
		VeyonCore::config().setTlsServerMode(serverMode);
		VeyonCore::config().setTlsClientMode(clientMode);
		// a trust anchor: Logon is refused on plain connections to other computers
		VeyonCore::config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		const auto restoreConfiguration = qScopeGuard([]() {
			VeyonCore::config().setTlsHostCertificateFile({});
			VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Optional);
			VeyonCore::config().setTlsClientMode(VeyonCore::TlsClientMode::Prefer);
			VeyonCore::config().setTlsCaCertificate({});
		});

		const auto challenge = CryptoCore::generateChallenge();
		RogueServer server({AuthType::KeyFile, AuthType::Logon}, m_rogueLogonKey.toPublicKey(), challenge);
		QVERIFY(server.listenPlain());

		// the configured policy, so the own certificate decides (no per-connection policy)
		auto connection = new ComputerConnection;
		connection->setAuthenticationProxy(new TestAuthenticationProxy(
			AuthType(authType), authType == AuthType::Logon ? logonCredentials() : keyFileCredentials()));
		auto vncConnection = connection->vncConnection();
		vncConnection->setHost(QStringLiteral("127.0.0.1"));
		vncConnection->setPort(server.port());
		vncConnection->setSkipHostPing(true);
		vncConnection->start();

		if (error == TlsError::None)
		{
			QTRY_VERIFY_WITH_TIMEOUT(server.messages().size() >= 2, Timeout);
			QCOMPARE(server.messages().constFirst().value(0).toInt(), authType);
		}
		else
		{
			QTRY_COMPARE_WITH_TIMEOUT(vncConnection->transportError(), error, Timeout);
			QTest::qWait(200);
			QCOMPARE(server.messages(), QList<QVariantList>{});
		}

		stopMaster(connection);
	}

	// Logon on plain connections with a trust anchor: offered to loopback peers only (they verify
	// credentials through LocalCredentialsVerifier), and a client choosing it anyway is rejected
	void logonOfferedOnPlainConnections_data()
	{
		QTest::addColumn<bool>("loopback");
		QTest::addColumn<bool>("logonOffered");
		QTest::newRow("loopback") << true << true;
		QTest::newRow("other address") << false << false;
	}

	void logonOfferedOnPlainConnections()
	{
		QFETCH(bool, loopback);
		QFETCH(bool, logonOffered);
		requireTls();

		const auto address = loopback ? QHostAddress(QHostAddress::LocalHost) : TestNetworkProxy::nonLoopbackAddress();
		if (address.isNull())
		{
			QSKIP("no non-loopback address on this computer");
		}

		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::LogonAuthentication);
		VeyonCore::config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		const auto restoreConfiguration = qScopeGuard([]() {
			VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
			VeyonCore::config().setTlsCaCertificate({});
		});

		TestVeyonServer server(serverPolicy(*m_credentialsA));
		QVERIFY(server.listen(address));

		const auto result = runPlainClient(address, server.port(), AuthType::Logon);
		QCOMPARE(result.offeredAuthTypes.value(0).toInt(), logonOffered ? 1 : 0);
		QCOMPARE(result.offeredAuthTypes.contains(int(AuthType::Logon)), logonOffered);
		QCOMPARE(server.connectionCount(), 1);
		QVERIFY(server.secureTransport(0) == false);
		if (logonOffered == false)
		{
			// chosen although not offered
			QVERIFY(result.closedByServer);
			QVERIFY(server.client(0).authType() != AuthType::Logon);
			QVERIFY(server.client(0).authState() != VncServerClient::AuthState::Successful);
		}
	}

	// the loopback determination covers IPv4-mapped peers (dual-stack listener)
	void ipv4MappedLoopbackPeer()
	{
		QVERIFY(QHostAddress(QStringLiteral("::ffff:127.0.0.1")).isLoopback());
		QVERIFY(QHostAddress(QStringLiteral("::ffff:192.0.2.1")).isLoopback() == false);
		requireTls();

		// a dual-stack listener sees IPv4 peers as IPv4-mapped addresses (where the OS has dual-stack sockets)
		QTcpServer dualStackServer;
		if (dualStackServer.listen(QHostAddress::Any))
		{
			QTcpSocket client;
			client.connectToHost(QHostAddress::LocalHost, dualStackServer.serverPort());
			QVERIFY(dualStackServer.waitForNewConnection(Timeout));
			const auto peerAddress = dualStackServer.nextPendingConnection()->peerAddress();
			QVERIFY2(peerAddress.isLoopback(), qPrintable(peerAddress.toString()));
		}

		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::LogonAuthentication);
		VeyonCore::config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		const auto restoreConfiguration = qScopeGuard([]() {
			VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
			VeyonCore::config().setTlsCaCertificate({});
		});

		TestVeyonServer server(serverPolicy(*m_credentialsA));
		if (server.listen(QHostAddress::Any) == false)
		{
			QSKIP("no dual-stack listener");
		}

		const auto result = runPlainClient(QHostAddress(QHostAddress::LocalHost), server.port(), AuthType::Logon);
		QCOMPARE(server.connectionCount(), 1);
		QVERIFY(result.offeredAuthTypes.contains(int(AuthType::Logon)));
	}

	// a master without TLS (like 4.11) against a 4.12 server: KeyFile on the plain connection
	void plainMasterKeyFile()
	{
		requireTls();
		TestVeyonServer server(serverPolicy(*m_credentialsA));
		QVERIFY(server.listen());

		auto proxy = new TestAuthenticationProxy(AuthType::KeyFile, keyFileCredentials());
		auto connection = startMaster(server.port(), policy(VeyonCore::TlsClientMode::Disabled, TrustAnchor::None), proxy);
		auto vncConnection = connection->vncConnection();

		QTRY_COMPARE_WITH_TIMEOUT(vncConnection->state(), VncConnection::State::Connected, Timeout);
		QCOMPARE(vncConnection->transportState(), TransportState::Plain);
		QCOMPARE(proxy->authenticationTypes(), QList<AuthType>{AuthType::KeyFile});
		QVERIFY(server.secureTransport(0) == false);
		QCOMPARE(server.client(0).authType(), AuthType::KeyFile);
		QCOMPARE(server.client(0).authState(), VncServerClient::AuthState::Successful);

		stopMaster(connection);
	}
};


QTEST_GUILESS_MAIN(VeyonAuthenticationTlsTest)
#include "VeyonAuthenticationTlsTest.moc"
