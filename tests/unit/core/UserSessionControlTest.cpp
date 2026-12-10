// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QMutex>
#include <QSettings>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "AuthenticationCredentials.h"
#include "AuthenticationProxy.h"
#include "ComputerController.h"
#include "FeatureCommands.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "LegacyKeyTestHelpers.h"
#include "Logger.h"
#include "MessageContext.h"
#include "PluginManager.h"
#include "TestVeyonServer.h"
#include "TlsTestHostCredentials.h"
#include "VeyonConfiguration.h"
#include "VeyonServerInterface.h"

#include <atomic>
#include <thread>

// UserLogin sends the password as a plain (redacted) argument (05-tls.md §7): the master sends it
// only to computers the credential rule allows on an encrypted connection, the server rejects it
// without TLS, and the password never reaches the log. The rule itself is tested with all transport
// states in VncClientTransportTest::credentialRule().
class UserSessionControlTest : public QObject
{
	Q_OBJECT
private:
	// UserSessionControlPlugin::Argument
	enum class UserLoginArgument {
		Username,
		Password,
	};

	static constexpr auto UsernameMarker = "UsernameMarker-6d1f";
	static constexpr auto PasswordMarker = "PasswordMarker-a93c";
	static constexpr auto KeyName = "teacher";
	static constexpr int Timeout = 15000;

	static inline QStringList* s_logMessages = nullptr;
	// messages also come from connection threads
	static inline QMutex s_logMutex;

	// handles nothing itself; the UserLogin path must not need any of it
	class TestServer : public VeyonServerInterface
	{
	public:
		TestServer() :
			VeyonServerInterface(nullptr)
		{
		}

		FeatureWorkerManager& featureWorkerManager() override
		{
			qFatal("featureWorkerManager() not available in this test");
		}

		bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override
		{
			Q_UNUSED(context)
			Q_UNUSED(reply)
			return false;
		}

		int vncServerBasePort() const override
		{
			return 0;
		}

		QString vncServerLocalSocketPath() const override
		{
			return {};
		}

		void setMinimumFramebufferUpdateInterval(const MessageContext& context, int interval) override
		{
			Q_UNUSED(context)
			Q_UNUSED(interval)
		}

		const VncServerClient* vncServerClient(const MessageContext& context) const override
		{
			Q_UNUSED(context)
			return nullptr;
		}
	};

	QTemporaryDir m_configurationDirectory;
	VeyonCore* m_core = nullptr;
	QStringList m_logMessages;
	QtMessageHandler m_previousMessageHandler = nullptr;

	QDateTime m_now;
	Veyon::Crypto::PrivateKey m_caKey;
	Veyon::Crypto::Certificate m_caCertificate;
	// CA-issued, SANs pc01.school.example and 127.0.0.1
	std::optional<TlsHostCredentials> m_hostCredentials;

	static void captureMessage(QtMsgType type, const QMessageLogContext& context, const QString& message)
	{
		Q_UNUSED(type)
		Q_UNUSED(context)
		QMutexLocker locker(&s_logMutex);
		s_logMessages->append(message);
	}

	void clearLog()
	{
		QMutexLocker locker(&s_logMutex);
		m_logMessages.clear();
	}

	static Feature::Uid userLoginUid()
	{
		for (const auto& feature : VeyonCore::featureManager().features())
		{
			if (feature.name() == QLatin1String("UserLogin"))
			{
				return feature.uid();
			}
		}
		return {};
	}

	static FeatureProviderInterface* userSessionControlPlugin()
	{
		for (auto pluginObject : VeyonCore::pluginManager().pluginObjects())
		{
			auto featureProvider = qobject_cast<FeatureProviderInterface*>(pluginObject);
			if (featureProvider && featureProvider->featureList().contains(VeyonCore::featureManager().feature(userLoginUid())))
			{
				return featureProvider;
			}
		}
		return nullptr;
	}

	TlsServerPolicy serverPolicy(VeyonCore::TlsServerMode mode) const
	{
		auto policy = TlsTestHostCredentials::policy(mode, mode == VeyonCore::TlsServerMode::Disabled ? nullptr : &*m_hostCredentials);
		policy.sniffTimeoutMs = 100;
		return policy;
	}

	void requireTls()
	{
		if (VeyonCore::isTlsAvailable() == false || m_hostCredentials.has_value() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}
	}

	void setCaConfigured(bool configured)
	{
		VeyonCore::config().setTlsCaCertificate(configured ? QString::fromLatin1(m_caCertificate.toPem()) : QString{});
	}

	static bool startUserLogin(const ComputerController::Pointer& computerController)
	{
		return VeyonCore::featureManager().controlFeature(userLoginUid(), FeatureProviderInterface::Operation::Start,
														  {{QStringLiteral("username"), QString::fromLatin1(UsernameMarker)},
														   {QStringLiteral("password"), QByteArray(PasswordMarker)}},
														  {computerController});
	}

	static Feature featureByName(const QString& name)
	{
		for (const auto& feature : VeyonCore::featureManager().features())
		{
			if (feature.name() == name)
			{
				return feature;
			}
		}
		return Feature{Feature::Uid{}};
	}

	QString log() const
	{
		QMutexLocker locker(&s_logMutex);
		return m_logMessages.join(QLatin1Char('\n'));
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_configurationDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_configurationDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_configurationDirectory.filePath(QStringLiteral("user")));
		qputenv(Logger::logLevelEnvironmentVariable(), "debug");

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("UserSessionControlTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::Plugins) |
								   VeyonCore::InitializationFlag::Managers | VeyonCore::InitializationFlag::Features |
								   VeyonCore::InitializationFlag::LegacyCrypto |
								   VeyonCore::InitializationFlag::AuthenticationCredentials);
		QVERIFY(userLoginUid().isNull() == false);
		QVERIFY(userSessionControlPlugin());

		// key file authentication of the master (global credentials) against TestVeyonServer
		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
		VeyonCore::config().setPublicKeyBaseDir(m_configurationDirectory.filePath(QStringLiteral("keys")));
		auto masterKey = LegacyKeyTestHelpers::generateKey();
		QVERIFY(masterKey.isNull() == false);
		const auto publicKeyDirectory = m_configurationDirectory.filePath(QStringLiteral("keys/%1").arg(QLatin1String(KeyName)));
		QVERIFY(QDir().mkpath(publicKeyDirectory));
		QVERIFY(LegacyKeyTestHelpers::writePublicKeyFile(masterKey, publicKeyDirectory + QStringLiteral("/key")));
		// also as file, for veyon-cli's initAuthentication()
		VeyonCore::config().setPrivateKeyBaseDir(m_configurationDirectory.filePath(QStringLiteral("private")));
		const auto privateKeyDirectory = m_configurationDirectory.filePath(QStringLiteral("private/%1").arg(QLatin1String(KeyName)));
		QVERIFY(QDir().mkpath(privateKeyDirectory));
		QVERIFY(LegacyKeyTestHelpers::writePrivateKeyFile(masterKey, privateKeyDirectory + QStringLiteral("/key")));
		VeyonCore::authenticationCredentials().setPrivateKey(std::move(masterKey));
		VeyonCore::authenticationCredentials().setAuthenticationKeyName(QString::fromLatin1(KeyName));

		m_now = QDateTime::currentDateTimeUtc();
		m_caKey = TlsTestHostCredentials::generateKey();
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Veyon Test CA"), m_now);
		const auto hostKey = TlsTestHostCredentials::generateKey();
		const auto hostCertificate = TlsTestHostCredentials::createCertificate(hostKey, m_now, -60, 86400, &m_caKey,
																			   m_caCertificate.subjectCommonName());
		m_hostCredentials = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(hostKey, {hostCertificate}), m_now);

		s_logMessages = &m_logMessages;
		m_previousMessageHandler = qInstallMessageHandler(captureMessage);
	}

	void cleanupTestCase()
	{
		qInstallMessageHandler(m_previousMessageHandler);
		s_logMessages = nullptr;
		delete m_core;
		m_core = nullptr;
	}

	void init()
	{
		clearLog();
	}

	// only a refused credential-bearing feature is an error for controlFeature() callers (veyon-cli,
	// WebAPI): a feature a plugin does not handle, e.g. Stop of a feature without stop, is not
	void controlFeatureResult()
	{
		Computer computer;
		computer.setHostAddress(QStringLiteral("192.0.2.1"));
		const auto computerController = ComputerController::Pointer::create(computer);

		// UserLogin refused (no connection, so no TLS)
		QVERIFY(startUserLogin(computerController) == false);
		QVERIFY(computerController->credentialRefusalReason().isEmpty() == false);

		// stopping it sends no credentials, so the refusal reason of the connection doesn't count (review R7)
		QVERIFY(VeyonCore::featureManager().controlFeature(userLoginUid(), FeatureProviderInterface::Operation::Stop, {},
														   {computerController}));

		// unknown features and operations nobody handles
		QVERIFY(VeyonCore::featureManager().controlFeature(Feature::Uid::createUuid(), FeatureProviderInterface::Operation::Stop,
														   {}, {computerController}));
		const auto textMessage = featureByName(QStringLiteral("TextMessage"));
		if (textMessage.isValid())
		{
			QVERIFY(VeyonCore::featureManager().controlFeature(textMessage.uid(), FeatureProviderInterface::Operation::Stop, {},
															   {computerController}));
		}
	}

	// veyon-cli feature start/stop: exit code for UserLogin refused, UserLogin allowed and a feature's Stop
	void cliFeatureCommands()
	{
		requireTls();
		if (featureByName(QStringLiteral("TextMessage")).isValid() == false)
		{
			QSKIP("TextMessage plugin not available");
		}

		TestVeyonServer server(serverPolicy(VeyonCore::TlsServerMode::Optional));
		QVERIFY(server.listen());

		// 127.0.0.1 is this computer: verified by the pin of the own certificate if there is one, plain otherwise
		const auto certificateFile = m_configurationDirectory.filePath(QStringLiteral("host-cert.pem"));
		{
			QFile file(certificateFile);
			QVERIFY(file.open(QFile::WriteOnly));
			file.write(m_hostCredentials->certificateChain().constFirst().toPem());
		}
		const auto previousPort = VeyonCore::config().veyonServerPort();
		VeyonCore::config().setVeyonServerPort(server.port());
		VeyonCore::config().setTlsHostCertificateFile(certificateFile);
		const auto restoreConfiguration = qScopeGuard([previousPort]() {
			VeyonCore::config().setVeyonServerPort(previousPort);
			VeyonCore::config().setTlsHostCertificateFile({});
		});

		FeatureCommands commands;
		const QStringList userLogin{QStringLiteral("127.0.0.1"), userLoginUid().toString(),
									QStringLiteral("{\"username\":\"%1\",\"password\":\"%2\"}")
										.arg(QLatin1String(UsernameMarker), QLatin1String(PasswordMarker))};

		// TLS verified by the own certificate: sent
		QCOMPARE(commands.handle_start(userLogin), CommandLinePluginInterface::Successful);
		QTRY_VERIFY_WITH_TIMEOUT(server.receivedOnAllConnections().contains(PasswordMarker), Timeout);

		// a feature without stop: success as before
		QCOMPARE(commands.handle_stop({QStringLiteral("127.0.0.1"), QStringLiteral("TextMessage")}),
				 CommandLinePluginInterface::Successful);

		// without own certificate the own computer's server can't have a host key of its own: another key
		// is refused, the command fails
		VeyonCore::config().setTlsHostCertificateFile(m_configurationDirectory.filePath(QStringLiteral("missing.pem")));
		QCOMPARE(commands.handle_start(userLogin), CommandLinePluginInterface::Failed);

		// a computer without encrypted connections: fails at once with the reason, not after the connect
		// timeout (30 s)
		TestVeyonServer plainServer(serverPolicy(VeyonCore::TlsServerMode::Disabled));
		QVERIFY(plainServer.listen());
		VeyonCore::config().setVeyonServerPort(plainServer.port());
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(commands.handle_start(userLogin), CommandLinePluginInterface::Failed);
		QVERIFY(timer.elapsed() < 10000);
		QVERIFY(plainServer.receivedOnAllConnections().contains(PasswordMarker) == false);
	}

	// computers without an established TLS connection (here: none at all) get no password
	void masterRefusesWithoutTls()
	{
		Computer computer;
		computer.setDisplayName(QStringLiteral("pc01"));
		computer.setHostAddress(QStringLiteral("192.0.2.1"));
		const auto computerController = ComputerController::Pointer::create(computer);
		QCOMPARE(computerController->transportState(), TransportState::Unknown);

		// reported to the caller (veyon-cli, WebAPI) with the reason
		QVERIFY(startUserLogin(computerController) == false);
		QVERIFY(computerController->credentialRefusalReason().startsWith(
			QLatin1String("credentials not sent: server identity not verified")));

		QVERIFY2(log().contains(QLatin1String("not sending user login to")), qPrintable(log()));
		QVERIFY2(log().contains(QLatin1String("pc01")), qPrintable(log()));
		QVERIFY2(log().contains(QLatin1String(PasswordMarker)) == false, qPrintable(log()));
	}

	// a 4.11 master or a plain connection: rejected before anything is done with the arguments
	void serverRejectsWithoutTls()
	{
		TestServer server;
		FeatureMessage message{userLoginUid()};
		message.addArgument(UserLoginArgument::Username, QString::fromLatin1(UsernameMarker))
			.addArgument(UserLoginArgument::Password, QByteArray(PasswordMarker));

		QBuffer buffer;
		buffer.open(QBuffer::ReadWrite);
		QTcpSocket plainSocket;

		for (const auto& context : {MessageContext{}, MessageContext{&buffer}, MessageContext{&plainSocket}})
		{
			clearLog();
			QVERIFY(context.isSecureTransport() == false);
			// directly: other plugins need a FeatureWorkerManager for every message
			QVERIFY(userSessionControlPlugin()->handleFeatureMessage(server, context, message));
			QVERIFY2(log().contains(QLatin1String("rejecting user login received over a connection without TLS")), qPrintable(log()));
			QVERIFY2(log().contains(QLatin1String(PasswordMarker)) == false, qPrintable(log()));
		}
	}
	// the plugin's gate with real connections: the password goes out only where the credential rule
	// allows credential arguments
	void masterGate_data()
	{
		QTest::addColumn<VeyonCore::TlsServerMode>("serverMode");
		QTest::addColumn<bool>("caWhileConnecting");
		QTest::addColumn<bool>("caWhenSending");
		QTest::addColumn<TransportState>("transportState");
		QTest::addColumn<bool>("sent");

		using Mode = VeyonCore::TlsServerMode;
		QTest::newRow("TlsVerified") << Mode::Optional << true << true << TransportState::TlsVerified << true;
		// a server without host key: never credential arguments
		QTest::newRow("TlsEphemeral, no anchor") << Mode::Optional << false << false << TransportState::TlsEphemeral << false;
		// a CA configured after the connection was established unverified
		QTest::newRow("TlsUnverified, CA") << Mode::Optional << false << true << TransportState::TlsUnverified << false;
		QTest::newRow("TlsUnverified, no anchor") << Mode::Optional << false << false << TransportState::TlsUnverified << true;
	}

	void masterGate()
	{
		QFETCH(VeyonCore::TlsServerMode, serverMode);
		QFETCH(bool, caWhileConnecting);
		QFETCH(bool, caWhenSending);
		QFETCH(TransportState, transportState);
		QFETCH(bool, sent);
		requireTls();

		auto policy = serverPolicy(serverMode);
		if (transportState == TransportState::TlsEphemeral)
		{
			policy.certificateChain.clear();
			policy.privateKey = {};
			QVERIFY(policy.useEphemeralHostKeyIfMissing());
		}
		TestVeyonServer server(policy);
		QVERIFY(server.listen());

		setCaConfigured(caWhileConnecting);
		Computer computer(DirectoryObject::Uid::createUuid(), QStringLiteral("pc01"), QStringLiteral("127.0.0.1"));
		const auto computerController = ComputerController::Pointer::create(computer, server.port());
		computerController->start({}, ComputerController::UpdateMode::FeatureControlOnly);
		// 127.0.0.1 is verified by this computer's own host certificate, which the test has none of,
		// so the target is handled like a remote one through the configured trust anchors
		computerController->vncConnection()->setTlsClientPolicy(TlsClientPolicy::fromConfiguration());
		computerController->vncConnection()->restart();
		QTRY_VERIFY_WITH_TIMEOUT(computerController->state() == ComputerController::State::Connected &&
									 computerController->transportState() == transportState,
								 Timeout);

		setCaConfigured(caWhenSending);
		clearLog();
		QCOMPARE(startUserLogin(computerController), sent);
		QCOMPARE(computerController->credentialRefusalReason().isEmpty(), sent);
		// the master disables the action for computers the rule refuses, with the reason as tooltip
		QCOMPARE(VeyonCore::featureManager().unavailableReason(userLoginUid(), {computerController}).isEmpty(), sent);
		if (transportState == TransportState::TlsEphemeral)
		{
			// nothing to verify there (review H8)
			QCOMPARE(VeyonCore::featureManager().unavailableReason(userLoginUid(), {computerController}),
					 QStringLiteral("Computer has no host key (temporary key)"));
		}
		QVERIFY(VeyonCore::featureManager().unavailableReason(userLoginUid(), {}).isEmpty());
		QVERIFY(VeyonCore::featureManager().unavailableReason(featureByName(QStringLiteral("UserLogoff")).uid(), {computerController}).isEmpty());

		if (sent)
		{
			QTRY_VERIFY_WITH_TIMEOUT(server.receivedOnAllConnections().contains(PasswordMarker), Timeout);
		}
		else
		{
			QVERIFY2(log().contains(QLatin1String("not sending user login to \"pc01\"")), qPrintable(log()));
			QTest::qWait(500);
			QVERIFY(server.receivedOnAllConnections().contains(PasswordMarker) == false);
		}
		QVERIFY2(log().contains(QLatin1String(PasswordMarker)) == false, qPrintable(log()));

		// no stale badge or verified name after a restart, e.g. while the host is offline
		QSignalSpy transportStateChanged(computerController.data(), &ComputerController::transportStateChanged);
		computerController->stop();
		QCOMPARE(computerController->transportState(), TransportState::Unknown);
		QCOMPARE(computerController->transportError(), TlsError::None);
		QVERIFY(computerController->verifiedHostName().isEmpty());
		// not connected: the transport is not known, the action is not available
		QVERIFY(VeyonCore::featureManager().unavailableReason(userLoginUid(), {computerController}).isEmpty() == false);
		QCOMPARE(transportStateChanged.count(), 1);
		setCaConfigured(false);
		QTest::qWait(100);
	}

	// a computer without encrypted connections (Veyon 4.11, encryption disabled): the reason says so
	// instead of "not connected" (review F10)
	void unavailableReasonForUnsupportedHost()
	{
		requireTls();
		TestVeyonServer server(serverPolicy(VeyonCore::TlsServerMode::Disabled));
		QVERIFY(server.listen());

		Computer computer(DirectoryObject::Uid::createUuid(), QStringLiteral("pc01"), QStringLiteral("127.0.0.1"));
		const auto computerController = ComputerController::Pointer::create(computer, server.port());
		TlsClientPolicy policy;
		policy.mode = VeyonCore::TlsClientMode::Prefer;
		computerController->setTlsClientPolicy(policy);
		computerController->start({}, ComputerController::UpdateMode::FeatureControlOnly);
		QTRY_VERIFY_WITH_TIMEOUT(computerController->transportState() == TransportState::Failed &&
									 computerController->transportError() == TlsError::TlsRequiredPeerPlain,
								 Timeout);
		QCOMPARE(VeyonCore::featureManager().unavailableReason(userLoginUid(), {computerController}),
				 QStringLiteral("Computer does not support encrypted connections"));
		computerController->stop();
		QTest::qWait(100);
	}

	// a wait for the authentication methods (WebAPI) ends with the transport failure, not after the
	// timeout (review H2)
	void authenticationProxyWokenByTransportFailure()
	{
		requireTls();
		TestVeyonServer server(serverPolicy(VeyonCore::TlsServerMode::Disabled));
		QVERIFY(server.listen());

		class Proxy : public AuthenticationProxy
		{
		public:
			RfbVeyonAuth::Type initCredentials() override
			{
				return RfbVeyonAuth::Invalid;
			}
		};

		Computer computer(DirectoryObject::Uid::createUuid(), QStringLiteral("pc01"), QStringLiteral("127.0.0.1"));
		const auto computerController = ComputerController::Pointer::create(computer, server.port());
		TlsClientPolicy policy;
		policy.mode = VeyonCore::TlsClientMode::Prefer;
		computerController->setTlsClientPolicy(policy);
		// owned by the connection
		const auto proxy = new Proxy;
		computerController->start({}, ComputerController::UpdateMode::Basic, proxy);
		// waits outside the main thread like the WebAPI, the connection is started through its event loop
		std::atomic_bool waitEnded{false};
		std::atomic_bool methodsAvailable{true};
		std::thread waiter([&]() {
			methodsAvailable = proxy->waitForAuthenticationMethods(60000);
			waitEnded = true;
		});
		const auto joinWaiter = qScopeGuard([&waiter]() { waiter.join(); });
		QTRY_VERIFY_WITH_TIMEOUT(waitEnded, 30000);
		QVERIFY(methodsAvailable == false);
		QCOMPARE(proxy->transportFailure(), TlsError::TlsRequiredPeerPlain);
		QVERIFY(proxy->protocolErrorOccurred() == false);
		computerController->stop();
		QTest::qWait(100);
	}

	// over TLS the server takes the password and prepares the logon (LogonHelper: skipped while a
	// user is logged on, otherwise it fails here without the service connection)
	void serverAcceptsOverTls()
	{
		requireTls();
		TlsSniffingServer tlsServer(serverPolicy(VeyonCore::TlsServerMode::Required), TestVeyonServer::connectionLimits(),
									TestVeyonServer::PreAuthTimeout);
		QVERIFY(tlsServer.listen(QHostAddress::LocalHost));

		QSslSocket client;
		auto configuration = client.sslConfiguration();
		configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
		client.setSslConfiguration(configuration);
		client.connectToHostEncrypted(QStringLiteral("127.0.0.1"), tlsServer.serverPort());
		QTRY_VERIFY_WITH_TIMEOUT(tlsServer.hasPendingConnections(), Timeout);
		auto socket = tlsServer.nextPendingConnection();
		QVERIFY(socket);
		socket->setParent(this);
		QVERIFY(VeyonCore::isSecureTransport(socket));

		TestServer server;
		FeatureMessage message{userLoginUid()};
		message.addArgument(UserLoginArgument::Username, QString::fromLatin1(UsernameMarker))
			.addArgument(UserLoginArgument::Password, QByteArray(PasswordMarker));

		clearLog();
		QVERIFY(userSessionControlPlugin()->handleFeatureMessage(server, MessageContext{socket}, message));
		QVERIFY2(log().contains(QLatin1String("rejecting user login")) == false, qPrintable(log()));
		// reached the platform's logon (which can't log on anyone in tests): Linux/Windows report an
		// active user or the missing service, macOS doesn't support user logon at all
		QVERIFY2(log().contains(QLatin1String("Skipping user logon as a user is already logged on")) ||
					 log().contains(QLatin1String("no connection to service")) ||
					 log().contains(QLatin1String("user logon is not supported")),
				 qPrintable(log()));
		QVERIFY2(log().contains(QLatin1String(PasswordMarker)) == false, qPrintable(log()));
		delete socket;
	}
};


int main(int argc, char** argv)
{
	// plugins may create widgets; keep a platform chosen by the caller (MinGW Qt has no offscreen plugin)
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	UserSessionControlTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "UserSessionControlTest.moc"
