// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QDir>
#include <QSettings>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "AuthenticationProxy.h"
#include "ComputerConnection.h"
#include "CryptoCore.h"
#include "ServerAuthenticationManager.h"
#include "TlsSniffingServer.h"
#include "TlsTestHostCredentials.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"
#include "VncServerClient.h"
#include "VncServerProtocol.h"

#include <memory>
#include <vector>

// Credential rule (05-tls.md §6) and key file authentication bound to the server identity (§6b)
// end to end: a real master connection (ComputerConnection with VncConnection and its TLS
// transport) against scripted rogue servers and the real server authentication
// (ServerAuthenticationManager behind TlsSniffingServer) on loopback.

using AuthType = RfbVeyonAuth::Type;

namespace {

const auto RfbBanner = QByteArrayLiteral("RFB 003.008\n");
// client version (12 bytes) and chosen security type (1 byte)
constexpr qsizetype RfbHandshakeSize = 13;
constexpr int PreAuthTimeout = 30000;
constexpr int Timeout = 15000;

constexpr auto Username = "teacher";
constexpr auto Password = "Password-4e8a";
constexpr auto KeyName = "teacher";

ConnectionLimiter::Config connectionLimits()
{
	return ConnectionLimiter::Config{64, 64, 1, 0};
}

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


// VeyonServerProtocol without access control
class TestServerProtocol : public VncServerProtocol
{
public:
	TestServerProtocol(QTcpSocket* socket, VncServerClient* client, ServerAuthenticationManager& authenticationManager) :
		VncServerProtocol(socket, client),
		m_authenticationManager(authenticationManager)
	{
	}

	QVector<RfbVeyonAuth::Type> supportedAuthTypes() const override
	{
		return m_authenticationManager.supportedAuthTypes(VeyonCore::isSecureTransport(socket()));
	}

	void processAuthenticationMessage(VariantArrayMessage& message) override
	{
		m_authenticationManager.processAuthenticationMessage(client(), message);
	}

	void performAccessControl() override
	{
		client()->setAccessControlState(VncServerClient::AccessControlState::Successful);
	}

private:
	ServerAuthenticationManager& m_authenticationManager;
};


// a Veyon 4.12 session server: TLS optional, real authentication, no access control, empty framebuffer
class TestVeyonServer : public QObject
{
	Q_OBJECT
public:
	explicit TestVeyonServer(const TlsServerPolicy& policy) :
		m_server(policy, connectionLimits(), PreAuthTimeout),
		m_authenticationManager(this)
	{
		connect(&m_server, &QTcpServer::newConnection, this, [this]() {
			while (m_server.hasPendingConnections())
			{
				auto socket = m_server.nextPendingConnection();
				m_server.reportAuthenticationResult(socket, true);
				socket->setParent(this);

				auto connection = std::make_unique<Connection>();
				connection->secureTransport = VeyonCore::isSecureTransport(socket);
				connection->protocol = std::make_unique<TestServerProtocol>(socket, &connection->client, m_authenticationManager);
				connection->protocol->setServerInitMessage(serverInitMessage());
				auto protocol = connection->protocol.get();
				connect(socket, &QTcpSocket::readyRead, this, [protocol]() {
					while (protocol->read())
					{
					}
				});
				protocol->start();
				m_connections.push_back(std::move(connection));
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
		return int(m_connections.size());
	}

	bool secureTransport(int index) const
	{
		return m_connections.at(size_t(index))->secureTransport;
	}

	const VncServerClient& client(int index) const
	{
		return m_connections.at(size_t(index))->client;
	}

private:
	struct Connection
	{
		VncServerClient client;
		std::unique_ptr<TestServerProtocol> protocol;
		bool secureTransport = false;
	};

	TlsSniffingServer m_server;
	ServerAuthenticationManager m_authenticationManager;
	std::vector<std::unique_ptr<Connection>> m_connections;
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
		m_tlsServer = std::make_unique<TlsSniffingServer>(policy, connectionLimits(), PreAuthTimeout);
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
		m_server(policy, connectionLimits(), PreAuthTimeout),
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
