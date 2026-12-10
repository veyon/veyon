// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QMessageBox>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <QtTest>

#include "AuthenticationCredentials.h"
#include "Certificate.h"
#include "ComputerController.h"
#include "CryptoCore.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "FeatureWorkerManager.h"
#include "LegacyKeyTestHelpers.h"
#include "Logger.h"
#include "MessageContext.h"
#include "TestVeyonServer.h"
#include "TlsTestHostCredentials.h"
#include "VeyonConfiguration.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"
#include "pki/TlsClientPolicy.h"

#include <memory>

// The ephemeral demo server key and its pin with the real demo plugin of the build tree
// (05-tls.md §8a.1, §8a.8): the demo server worker generates the key, keeps it in its listener and
// reports nothing but the pin, the server passes nothing but the pin (or an error) on to the masters
// that asked for it.

namespace {

// DemoFeaturePlugin::Argument
enum class Argument {
	DemoAccessToken,
	VncServerPort,
	VncServerPassword,
	DemoServerHost,
	DemoServerPort,
	Viewport,
	ViewportX,
	ViewportY,
	ViewportWidth,
	ViewportHeight,
	VncServerPortOffset,
	VncServerLocalSocketPath,
	DemoServerCertificatePin,
	DemoServerCertificateRequested,
	DemoServerError,
	DemoServerRequestId,
	DemoServerPinnedClientsOnly,
};

// DemoTls::ServerError
enum class ServerError {
	None,
	KeyGenerationFailed,
	TlsRequiredWithoutKey,
	ListenFailed,
	RunningWithoutTls,
};

// DemoFeaturePlugin::FeatureCommand
enum class Command {
	StartDemoServer,
	StopDemoServer,
	StartDemoClient,
	StopDemoClient,
	ReportDemoServerStatus,
};

QString argumentKey(Argument argument)
{
	return QString::number(static_cast<int>(argument));
}

constexpr int Timeout = 15000;
constexpr auto KeyName = "teacher";

// the feature messages in what a master sent, skipping RFB client messages in between
QList<FeatureMessage> parseFeatureMessages(const QByteArray& data)
{
	QList<FeatureMessage> messages;
	for (qsizetype i = 0; i < data.size(); ++i)
	{
		if (quint8(data.at(i)) != FeatureMessage::RfbMessageType)
		{
			continue;
		}
		QBuffer buffer;
		buffer.setData(data.mid(i + 1));
		buffer.open(QIODevice::ReadOnly);
		FeatureMessage message;
		if (message.isReadyForReceive(&buffer) && message.receive(&buffer) && message.featureUid().isNull() == false)
		{
			messages.append(message);
			i += buffer.pos();
		}
	}
	return messages;
}

// collects the log output while it exists
class LogCapture
{
public:
	LogCapture()
	{
		s_messages = &m_messages;
		m_previousHandler = qInstallMessageHandler(capture);
	}

	~LogCapture()
	{
		qInstallMessageHandler(m_previousHandler);
		s_messages = nullptr;
	}

	QString text() const
	{
		return m_messages.join(QLatin1Char('\n'));
	}

	void clear()
	{
		m_messages.clear();
	}

private:
	static void capture(QtMsgType type, const QMessageLogContext& context, const QString& message)
	{
		Q_UNUSED(type)
		Q_UNUSED(context)
		if (s_messages)
		{
			s_messages->append(message);
		}
	}

	static inline QStringList* s_messages = nullptr;
	QStringList m_messages;
	QtMessageHandler m_previousHandler = nullptr;
};

quint16 unusedPort()
{
	QTcpServer server;
	if (server.listen(QHostAddress::LocalHost) == false)
	{
		return 0;
	}
	return server.serverPort();
}

} // namespace


class TestWorker : public VeyonWorkerInterface
{
public:
	bool sendFeatureMessageReply(const FeatureMessage& reply) override
	{
		replies.append(reply);
		return true;
	}

	QList<FeatureMessage> replies;
};


// a server that records replies and never starts workers: its FeatureWorkerManager has no thread
// affinity, so that every attempt to start a worker is refused (thread check)
class TestServer : public VeyonServerInterface
{
	Q_OBJECT
public:
	TestServer() :
		VeyonServerInterface(nullptr),
		m_featureWorkerManager(std::make_unique<FeatureWorkerManager>(*this))
	{
		m_featureWorkerManager->moveToThread(nullptr);
	}

	FeatureWorkerManager& featureWorkerManager() override
	{
		return *m_featureWorkerManager;
	}

	bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override
	{
		replyDevices.append(context.ioDevice());
		replies.append(reply);
		return true;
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

	QList<QIODevice*> replyDevices;
	QList<FeatureMessage> replies;

private:
	std::unique_ptr<FeatureWorkerManager> m_featureWorkerManager;
};



// the master: the local session is the demo server host when sharing the own screen
class TestMaster : public VeyonMasterInterface
{
	Q_OBJECT
public:
	TestMaster(const ComputerController::Pointer& localSessionController, const ComputerControllerList& computerControllers) :
		VeyonMasterInterface(nullptr),
		m_localSessionController(localSessionController),
		m_computerControllers(computerControllers)
	{
	}

	QWidget* mainWindow() override
	{
		return nullptr;
	}

	Configuration::Object* userConfigurationObject() override
	{
		return nullptr;
	}

	void reloadSubFeatures() override
	{
	}

	ComputerController& localSessionControlInterface() override
	{
		return *m_localSessionController;
	}

	const ComputerControllerList& allComputerControllers() const override
	{
		return m_computerControllers;
	}

	ComputerControllerList selectedComputerControllers() const override
	{
		return {};
	}

	ComputerControllerList filteredComputerControllers() const override
	{
		return m_computerControllers;
	}

	void resetMode(Feature::Uid modeFeatureUid) override
	{
		resetModes.append(modeFeatureUid);
	}

	QList<Feature::Uid> resetModes;

private:
	const ComputerController::Pointer m_localSessionController;
	const ComputerControllerList m_computerControllers;
};



class DemoFeaturePluginTest : public QObject
{
	Q_OBJECT
private:
	static Feature::Uid featureUid(const QString& name)
	{
		for (const auto& feature : VeyonCore::featureManager().features())
		{
			if (feature.name() == name)
			{
				return feature.uid();
			}
		}
		return {};
	}

	void sendStartDemoServer(VeyonWorkerInterface& worker, quint16 demoServerPort, bool certificateRequested,
							 const QString& requestId = QStringLiteral("request-1")) const
	{
		FeatureMessage message{m_demoServerFeatureUid, Command::StartDemoServer};
		message.addArgument(Argument::DemoServerRequestId, requestId)
			.addArgument(Argument::DemoAccessToken, CryptoCore::generateChallenge())
			// no VNC server: the listener works without it
			.addArgument(Argument::VncServerPort, unusedPort())
			.addArgument(Argument::DemoServerPort, demoServerPort)
			.addArgument(Argument::DemoServerCertificateRequested, certificateRequested);
		VeyonCore::featureManager().handleFeatureMessage(worker, message);
	}

	// SPKI pin of the certificate the demo server presents
	static QString presentedPin(quint16 port)
	{
		QSslSocket socket;
		socket.setPeerVerifyMode(QSslSocket::VerifyNone);
		// the demo server runs in this thread: wait in the event loop
		QSignalSpy encryptedSpy(&socket, &QSslSocket::encrypted);
		socket.connectToHostEncrypted(QStringLiteral("127.0.0.1"), port);
		if (encryptedSpy.wait(10000) == false)
		{
			return {};
		}
		const auto certificate = Veyon::Crypto::Certificate::fromDer(socket.peerCertificate().toDer());
		socket.abort();
		return certificate.has_value() ? certificate->spkiFingerprint() : QString{};
	}

	// QSKIP() must be called from the test function itself
	bool isTlsUnavailable() const
	{
		return VeyonCore::isTlsAvailable() == false || m_hostCredentials.has_value() == false;
	}

	TlsServerPolicy serverPolicy() const
	{
		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional, &*m_hostCredentials);
		policy.sniffTimeoutMs = 100;
		return policy;
	}

	// a master connection over TLS (no trust anchor: TlsUnverified)
	static ComputerController::Pointer startComputerController(const QString& name, quint16 port)
	{
		const auto computerController = ComputerController::Pointer::create(
			Computer(DirectoryObject::Uid::createUuid(), name, QStringLiteral("127.0.0.1")), port);
		TlsClientPolicy policy;
		policy.mode = VeyonCore::TlsClientMode::Prefer;
		computerController->setTlsClientPolicy(policy);
		computerController->start({}, ComputerController::UpdateMode::FeatureControlOnly);
		return computerController;
	}

	QList<FeatureMessage> receivedFeatureMessages(const TestVeyonServer& server, Command command) const
	{
		QList<FeatureMessage> messages;
		const auto received = parseFeatureMessages(server.receivedOnAllConnections());
		for (const auto& message : received)
		{
			if ((message.featureUid() == m_demoServerFeatureUid || message.featureUid() == m_demoClientWindowFeatureUid ||
				 message.featureUid() == m_demoClientFullScreenFeatureUid) &&
				message.command<Command>() == command)
			{
				messages.append(message);
			}
		}
		return messages;
	}

	enum class WorkerState {
		DemoServer,
		DemoClient,
	};

	// the demo plugin's worker state (demo server, refused demo client) lasts for the process: tests that
	// need it unused are run in processes of their own (see CMakeLists.txt) and skipped otherwise
	bool claimFreshWorker(WorkerState state)
	{
		if (m_usedWorkerStates.contains(state))
		{
			return false;
		}
		m_usedWorkerStates.append(state);
		return true;
	}

	static QMessageBox* visibleMessageBox()
	{
		const auto widgets = QApplication::topLevelWidgets();
		for (auto widget : widgets)
		{
			if (auto messageBox = qobject_cast<QMessageBox*>(widget); messageBox && messageBox->isVisible())
			{
				return messageBox;
			}
		}
		return nullptr;
	}

	static bool hasDemoWindow()
	{
		const auto widgets = QApplication::topLevelWidgets();
		return std::any_of(widgets.cbegin(), widgets.cend(), [](const QWidget* widget) {
			return qobject_cast<const QMessageBox*>(widget) == nullptr && widget->windowTitle() == QLatin1String("Veyon Demo");
		});
	}

	static QWidget* demoWindow()
	{
		const auto widgets = QApplication::topLevelWidgets();
		for (auto widget : widgets)
		{
			if (qobject_cast<const QMessageBox*>(widget) == nullptr && widget->windowTitle() == QLatin1String("Veyon Demo"))
			{
				return widget;
			}
		}
		return nullptr;
	}

	void startDemoClient(const QString& pin, int port = 0)
	{
		TestWorker worker;
		FeatureMessage message{m_demoClientWindowFeatureUid, Command::StartDemoClient};
		message.addArgument(Argument::DemoAccessToken, CryptoCore::generateChallenge())
			.addArgument(Argument::DemoServerHost, QStringLiteral("127.0.0.1"))
			.addArgument(Argument::DemoServerPort, port > 0 ? port : unusedPort());
		if (pin.isEmpty() == false)
		{
			message.addArgument(Argument::DemoServerCertificatePin, pin);
		}
		VeyonCore::featureManager().handleFeatureMessage(worker, message);
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		qputenv(Logger::logLevelEnvironmentVariable(), "debug");

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("DemoFeaturePluginTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::Plugins) |
								   VeyonCore::InitializationFlag::Managers | VeyonCore::InitializationFlag::Features |
								   VeyonCore::InitializationFlag::LegacyCrypto |
								   VeyonCore::InitializationFlag::AuthenticationCredentials);

		m_demoServerFeatureUid = featureUid(QStringLiteral("DemoServer"));
		QVERIFY(m_demoServerFeatureUid.isNull() == false);
		m_demoClientWindowFeatureUid = featureUid(QStringLiteral("WindowDemo"));
		QVERIFY(m_demoClientWindowFeatureUid.isNull() == false);
		m_demoClientFullScreenFeatureUid = featureUid(QStringLiteral("FullScreenDemo"));
		QVERIFY(m_demoClientFullScreenFeatureUid.isNull() == false);

		// key file authentication of the master (global credentials) against TestVeyonServer
		VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
		VeyonCore::config().setPublicKeyBaseDir(m_temporaryDirectory.filePath(QStringLiteral("keys")));
		auto masterKey = LegacyKeyTestHelpers::generateKey();
		QVERIFY(masterKey.isNull() == false);
		const auto publicKeyDirectory = m_temporaryDirectory.filePath(QStringLiteral("keys/%1").arg(QLatin1String(KeyName)));
		QVERIFY(QDir().mkpath(publicKeyDirectory));
		QVERIFY(LegacyKeyTestHelpers::writePublicKeyFile(masterKey, publicKeyDirectory + QStringLiteral("/key")));
		VeyonCore::authenticationCredentials().setPrivateKey(std::move(masterKey));
		VeyonCore::authenticationCredentials().setAuthenticationKeyName(QString::fromLatin1(KeyName));

		const auto now = QDateTime::currentDateTimeUtc();
		const auto hostKey = TlsTestHostCredentials::generateKey();
		const auto hostCertificate = TlsTestHostCredentials::createCertificate(hostKey, now);
		m_hostCredentials = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(hostKey, {hostCertificate}), now);
	}

	void cleanupTestCase()
	{
		delete m_core;
		m_core = nullptr;
	}

	// a garbled TLS/ClientMode fails closed as Required (05-tls.md §8a.4, review F1): no plain demo
	void demoClientWithInvalidClientMode()
	{
		if (claimFreshWorker(WorkerState::DemoClient) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		VeyonCore::config().setValue(QStringLiteral("ClientMode"), QStringLiteral("Requierd"), QStringLiteral("TLS"));
		startDemoClient({});
		VeyonCore::config().setTlsClientMode(VeyonCore::TlsClientMode::Prefer);

		const auto messageBox = visibleMessageBox();
		QVERIFY(messageBox);
		QVERIFY2(messageBox->text().contains(QLatin1String("Demo not possible without TLS on")), qPrintable(messageBox->text()));
		QVERIFY(hasDemoWindow() == false);
		messageBox->close();
	}

	// a malformed pin is refused with its own message (review F7)
	void demoClientWithMalformedPin()
	{
		if (claimFreshWorker(WorkerState::DemoClient) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		startDemoClient(QStringLiteral("sha256:1234"));

		const auto messageBox = visibleMessageBox();
		QVERIFY(messageBox);
		QVERIFY2(messageBox->text().contains(QLatin1String("identity of the demo server")), qPrintable(messageBox->text()));
		QVERIFY(hasDemoWindow() == false);
		messageBox->close();
	}

	// a running demo client is replaced only by a valid, different pin of the same demo server, never
	// by a start without pin (no way back to plain; reviews P3, P6)
	void demoClientReplacedOnlyForNewPin()
	{
		if (claimFreshWorker(WorkerState::DemoClient) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		const auto port = unusedPort();
		const auto pinA = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('a')));
		const auto pinB = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('b')));

		// plain client (started before the pin was known)
		startDemoClient({}, port);
		const QPointer<QWidget> plainWindow = demoWindow();
		QVERIFY(plainWindow);

		// the pin replaces it
		startDemoClient(pinA, port);
		QTRY_VERIFY_WITH_TIMEOUT(plainWindow.isNull(), Timeout);
		const QPointer<QWidget> windowA = demoWindow();
		QVERIFY(windowA);

		// same pin, no pin, malformed pin, another port: unchanged
		startDemoClient(pinA, port);
		startDemoClient({}, port);
		startDemoClient(QStringLiteral("sha256:1234"), port);
		startDemoClient(pinB, port + 1);
		QTest::qWait(200);
		QCOMPARE(demoWindow(), windowA.data());
		QVERIFY(visibleMessageBox() == nullptr);

		// a new key of the same demo server
		startDemoClient(pinB, port);
		QTRY_VERIFY_WITH_TIMEOUT(windowA.isNull(), Timeout);
		QVERIFY(demoWindow());
	}

	void workerReportsOnlyThePin()
	{
		if (claimFreshWorker(WorkerState::DemoServer) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		if (VeyonCore::isTlsAvailable() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto demoServerPort = unusedPort();
		QVERIFY(demoServerPort > 0);

		TestWorker worker;
		sendStartDemoServer(worker, demoServerPort, true);

		QCOMPARE(worker.replies.size(), 1);
		// a copy: further replies are appended
		const FeatureMessage reply{worker.replies.constFirst()};
		QCOMPARE(reply.featureUid(), m_demoServerFeatureUid);
		QCOMPARE(reply.command<Command>(), Command::ReportDemoServerStatus);
		// nothing but the pin and the request id: no key material in any form
		QCOMPARE(reply.arguments().keys(), QStringList({argumentKey(Argument::DemoServerCertificatePin), argumentKey(Argument::DemoServerRequestId)}));
		QCOMPARE(reply.argument(Argument::DemoServerRequestId).toString(), QStringLiteral("request-1"));
		const auto pin = reply.argument(Argument::DemoServerCertificatePin).toString();
		QVERIFY(TlsClientPolicy::parseFingerprint(pin).has_value());

		// the pin is the one of the key the demo server listens with
		QCOMPARE(presentedPin(demoServerPort), pin);

		// the master repeats StartDemoServer: same demo server, same pin
		sendStartDemoServer(worker, demoServerPort, true);
		QCOMPARE(worker.replies.size(), 2);

		// the master does not ask for the status (any more, or a 4.11 master): no reply
		sendStartDemoServer(worker, demoServerPort, true, {});
		QCOMPARE(worker.replies.size(), 2);

		// stopped: a StartDemoServer queued behind StopDemoServer gets no new key and no reply (review F3)
		TestWorker stoppedWorker;
		FeatureMessage stop{m_demoServerFeatureUid, Command::StopDemoServer};
		VeyonCore::featureManager().handleFeatureMessage(stoppedWorker, stop);
		sendStartDemoServer(stoppedWorker, demoServerPort, true, QStringLiteral("request-2"));
		QVERIFY(stoppedWorker.replies.isEmpty());
		QCOMPARE(worker.replies.at(1).arguments(), reply.arguments());

		// a request over a plain connection (or from a 4.11 master) gets no reply
		sendStartDemoServer(worker, demoServerPort, false);
		QCOMPARE(worker.replies.size(), 2);
	}

	// a worker started by a repeated StartDemoServer (the previous one crashed or was killed) reports
	// its new key unasked, without request id, so that the master asks again (review D1)
	void workerReportsNewKeyUnasked()
	{
		if (claimFreshWorker(WorkerState::DemoServer) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		if (VeyonCore::isTlsAvailable() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto demoServerPort = unusedPort();
		QVERIFY(demoServerPort > 0);

		TestWorker worker;
		sendStartDemoServer(worker, demoServerPort, true, {});

		QCOMPARE(worker.replies.size(), 1);
		const FeatureMessage reply{worker.replies.constFirst()};
		QCOMPARE(reply.command<Command>(), Command::ReportDemoServerStatus);
		QCOMPARE(reply.arguments().keys(), QStringList({argumentKey(Argument::DemoServerCertificatePin)}));
		const auto pin = reply.argument(Argument::DemoServerCertificatePin).toString();
		QVERIFY(TlsClientPolicy::parseFingerprint(pin).has_value());
		QCOMPARE(presentedPin(demoServerPort), pin);

		// the same worker repeated without request id: nothing new to report
		sendStartDemoServer(worker, demoServerPort, true, {});
		QCOMPARE(worker.replies.size(), 1);
	}

	void serverPassesOnOnlyPinOrError()
	{
		TestServer server;

		QBuffer master;
		QVERIFY(master.open(QIODevice::ReadWrite));
		auto closedMaster = std::make_unique<QBuffer>();
		QVERIFY(closedMaster->open(QIODevice::ReadWrite));

		FeatureMessage startDemoServer{m_demoServerFeatureUid, Command::StartDemoServer};
		startDemoServer.addArgument(Argument::DemoAccessToken, CryptoCore::generateChallenge());
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&master}, startDemoServer);
		// repeated by the master's control timer: answered once
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&master}, startDemoServer);
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{closedMaster.get()}, startDemoServer);
		closedMaster.reset();

		const auto pin = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('a')));

		// a worker message with more than the pin: only the pin is passed on
		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerCertificatePin, pin)
			.addArgument(Argument::DemoServerRequestId, QStringLiteral("request-1"))
			.addArgument(Argument::VncServerPassword, QByteArrayLiteral("VncPasswordMarker"))
			.addArgument(Argument::DemoAccessToken, QByteArrayLiteral("TokenMarker"));
		VeyonCore::featureManager().handleFeatureMessageFromWorker(server, status);

		QCOMPARE(server.replies.size(), 1);
		QCOMPARE(server.replyDevices.constFirst(), &master);
		const auto& reply = server.replies.constFirst();
		QCOMPARE(reply.featureUid(), m_demoServerFeatureUid);
		QCOMPARE(reply.command<Command>(), Command::ReportDemoServerStatus);
		QCOMPARE(reply.arguments().keys(), QStringList({argumentKey(Argument::DemoServerCertificatePin), argumentKey(Argument::DemoServerRequestId)}));
		QCOMPARE(reply.argument(Argument::DemoServerCertificatePin).toString(), pin);
		QCOMPARE(reply.argument(Argument::DemoServerRequestId).toString(), QStringLiteral("request-1"));

		// nobody asked again
		VeyonCore::featureManager().handleFeatureMessageFromWorker(server, status);
		QCOMPARE(server.replies.size(), 1);

		// errors reach the master as well
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&master}, startDemoServer);
		FeatureMessage error{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		error.addArgument(Argument::DemoServerError, 2);
		VeyonCore::featureManager().handleFeatureMessageFromWorker(server, error);
		QCOMPARE(server.replies.size(), 2);
		QCOMPARE(server.replies.at(1).arguments().keys(), QStringList{argumentKey(Argument::DemoServerError)});
		QCOMPARE(server.replies.at(1).argument(Argument::DemoServerError).toInt(), 2);
	}

	// the master's side with real connections (05-tls.md §8a.2): demo clients start only with the pin
	// reported by the demo server host, also when the demo is started for further computers while
	// waiting (mode enforcement, review F2) and afterwards
	void masterStartsDemoClientsWithPin()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		TestVeyonServer demoServerHost(serverPolicy());
		TestVeyonServer computers(serverPolicy());
		QVERIFY(demoServerHost.listen());
		QVERIFY(computers.listen());

		const auto localSession = startComputerController(QStringLiteral("local"), demoServerHost.port());
		const auto computerA = startComputerController(QStringLiteral("a"), computers.port());
		const auto computerB = startComputerController(QStringLiteral("b"), computers.port());
		const auto computerC = startComputerController(QStringLiteral("c"), computers.port());
		const ComputerControllerList all{computerA, computerB, computerC};
		for (const auto& computerController : ComputerControllerList{localSession, computerA, computerB, computerC})
		{
			QTRY_VERIFY_WITH_TIMEOUT(computerController->state() == ComputerController::State::Connected &&
										 computerController->transportState() == TransportState::TlsUnverified,
									 Timeout);
		}

		TestMaster master(localSession, all);
		const auto& feature = VeyonCore::featureManager().feature(featureUid(QStringLiteral("ShareOwnScreenWindow")));
		QVERIFY(feature.isValid());

		VeyonCore::featureManager().startFeature(master, feature, {computerA});
		// e.g. mode enforcement for a computer whose features changed meanwhile
		VeyonCore::featureManager().startFeature(master, feature, {computerB});

		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).isEmpty() == false, Timeout);
		const auto requestId = receivedFeatureMessages(demoServerHost, Command::StartDemoServer)
								   .constFirst()
								   .argument(Argument::DemoServerRequestId)
								   .toString();
		QVERIFY(requestId.isEmpty() == false);
		QTest::qWait(500);
		QVERIFY(receivedFeatureMessages(computers, Command::StartDemoClient).isEmpty());

		const auto pin = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('b')));
		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerCertificatePin, pin).addArgument(Argument::DemoServerRequestId, requestId);

		// only the demo server host reports the pin
		QVERIFY(status.sendAsRfbMessage(computers.socket(0)));
		// a late reply for another demo start (review F3)
		FeatureMessage staleStatus{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		staleStatus.addArgument(Argument::DemoServerCertificatePin, QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('c'))))
			.addArgument(Argument::DemoServerRequestId, QUuid::createUuid().toString(QUuid::WithoutBraces));
		QVERIFY(staleStatus.sendAsRfbMessage(demoServerHost.socket(0)));
		QTest::qWait(500);
		QVERIFY(receivedFeatureMessages(computers, Command::StartDemoClient).isEmpty());

		QVERIFY(status.sendAsRfbMessage(demoServerHost.socket(0)));
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 2, Timeout);

		// the pin is kept while the demo server runs: a computer added later starts at once
		VeyonCore::featureManager().startFeature(master, feature, {computerC});
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 3, Timeout);

		// the status is no longer asked for by the repeated StartDemoServer
		const auto startCount = receivedFeatureMessages(demoServerHost, Command::StartDemoServer).size();
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).size() > startCount, Timeout);
		QVERIFY(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).constLast().hasArgument(Argument::DemoServerRequestId) == false);

		for (const auto& message : receivedFeatureMessages(computers, Command::StartDemoClient))
		{
			QCOMPARE(message.argument(Argument::DemoServerCertificatePin).toString(), pin);
		}

		// the demo server host reconnects (e.g. its server and demo server worker were restarted): the
		// status is asked for again, and the new pin is used for computers added later (N1)
		const auto connectionCount = demoServerHost.connectionCount();
		localSession->vncConnection()->restart();
		QTRY_VERIFY_WITH_TIMEOUT(demoServerHost.connectionCount() > connectionCount &&
									 localSession->state() == ComputerController::State::Connected,
								 Timeout);
		QString newRequestId;
		QTRY_VERIFY_WITH_TIMEOUT(
			[&]() {
			const auto messages = parseFeatureMessages(demoServerHost.received(demoServerHost.connectionCount() - 1));
			for (const auto& message : messages)
			{
				if (message.featureUid() == m_demoServerFeatureUid && message.command<Command>() == Command::StartDemoServer &&
					message.hasArgument(Argument::DemoServerRequestId))
				{
					newRequestId = message.argument(Argument::DemoServerRequestId).toString();
					return true;
				}
			}
			return false;
		}(),
			Timeout);
		QVERIFY(newRequestId != requestId);

		const auto newPin = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('e')));
		FeatureMessage newStatus{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		newStatus.addArgument(Argument::DemoServerCertificatePin, newPin).addArgument(Argument::DemoServerRequestId, newRequestId);
		QVERIFY(newStatus.sendAsRfbMessage(demoServerHost.socket(demoServerHost.connectionCount() - 1)));

		// the running demo clients refuse the new key: they get the new pin
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 6, Timeout);
		const auto countPin = [&](const QString& expectedPin) {
			const auto messages = receivedFeatureMessages(computers, Command::StartDemoClient);
			return std::count_if(messages.cbegin(), messages.cend(), [&](const FeatureMessage& message) {
				return message.argument(Argument::DemoServerCertificatePin).toString() == expectedPin;
			});
		};
		QCOMPARE(countPin(pin), 3);
		QCOMPARE(countPin(newPin), 3);

		const auto computerD = startComputerController(QStringLiteral("d"), computers.port());
		QTRY_VERIFY_WITH_TIMEOUT(computerD->state() == ComputerController::State::Connected, Timeout);
		VeyonCore::featureManager().startFeature(master, feature, {computerD});
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 7, Timeout);
		QCOMPARE(countPin(newPin), 4);

		auto stopped = all;
		stopped.append(computerD);
		VeyonCore::featureManager().stopFeature(master, feature, stopped);
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).isEmpty() == false, Timeout);
		computerD->stop();

		for (const auto& computerController : ComputerControllerList{localSession, computerA, computerB, computerC})
		{
			computerController->stop();
		}
		QTest::qWait(100);
	}

	// a failed start stops the demo server and resets the master's mode, so that the next click on the
	// demo button starts it again (review F6)
	// a demo started through controlFeature() by a caller with its own event loop (WebAPI worker
	// thread): the demo clients are started with the demo server's pin, which also makes the demo
	// server refuse plain demo clients (05-tls.md §8a.2/§8a.3, D-5)
	void webApiDemoStartsClientsWithPin()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		TestVeyonServer demoServerHost(serverPolicy());
		TestVeyonServer computers(serverPolicy());
		QVERIFY(demoServerHost.listen());
		QVERIFY(computers.listen());

		const auto demoServerController = startComputerController(QStringLiteral("demo-server"), demoServerHost.port());
		const auto computerA = startComputerController(QStringLiteral("a"), computers.port());
		const auto computerB = startComputerController(QStringLiteral("b"), computers.port());
		for (const auto& computerController : ComputerControllerList{demoServerController, computerA, computerB})
		{
			QTRY_VERIFY_WITH_TIMEOUT(computerController->state() == ComputerController::State::Connected &&
										 computerController->transportState() == TransportState::TlsUnverified,
									 Timeout);
		}

		QThread callerThread;
		callerThread.setObjectName(QStringLiteral("WebAPI caller"));
		callerThread.start();
		auto caller = new QObject;
		caller->moveToThread(&callerThread);
		// also when a check fails
		const auto stopCaller = qScopeGuard([&]() {
			QMetaObject::invokeMethod(caller, &QObject::deleteLater);
			callerThread.quit();
			callerThread.wait();
			for (const auto& computerController : ComputerControllerList{demoServerController, computerA, computerB})
			{
				computerController->stop();
			}
		});
		// checks outside the lambda: QVERIFY() only returns from the lambda
		const auto runInCaller = [caller](const std::function<bool()>& functor) {
			auto result = false;
			QMetaObject::invokeMethod(caller, [&]() { result = functor(); }, Qt::BlockingQueuedConnection);
			return result;
		};

		// controlFeature() takes the argument names (FeatureProviderInterface::argToString())
		const auto demoAccessToken = CryptoCore::generateChallenge();
		const auto demoServerPort = unusedPort();
		// a request id chosen by the caller is ignored (review P5)
		const QVariantMap demoServerArguments{{QStringLiteral("demoAccessToken"), demoAccessToken},
											  {QStringLiteral("demoServerPort"), demoServerPort},
											  {QStringLiteral("demoServerRequestId"), QStringLiteral("caller-chosen")}};
		const QVariantMap demoClientArguments{{QStringLiteral("demoAccessToken"), demoAccessToken},
											  {QStringLiteral("demoServerHost"), QStringLiteral("127.0.0.1")},
											  {QStringLiteral("demoServerPort"), demoServerPort}};

		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Start,
															  demoServerArguments, {demoServerController}) &&
				VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Start,
														   demoClientArguments, {computerA});
		}));

		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).isEmpty() == false, Timeout);
		const FeatureMessage startDemoServer{receivedFeatureMessages(demoServerHost, Command::StartDemoServer).constFirst()};
		const auto requestId = startDemoServer.argument(Argument::DemoServerRequestId).toString();
		QVERIFY(requestId.isEmpty() == false);
		QVERIFY(requestId != QLatin1String("caller-chosen"));
		QVERIFY(startDemoServer.argument(Argument::DemoServerPinnedClientsOnly).toBool());

		// the demo clients wait for the pin
		QTest::qWait(500);
		QVERIFY(receivedFeatureMessages(computers, Command::StartDemoClient).isEmpty());

		const auto pin = QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('a')));
		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerCertificatePin, pin).addArgument(Argument::DemoServerRequestId, requestId);
		QVERIFY(status.sendAsRfbMessage(demoServerHost.socket(0)));
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 1, Timeout);

		// computers added later start at once with the pin
		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Start,
															  demoClientArguments, {computerB});
		}));
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 2, Timeout);
		for (const auto& message : receivedFeatureMessages(computers, Command::StartDemoClient))
		{
			QCOMPARE(message.argument(Argument::DemoServerCertificatePin).toString(), pin);
		}

		// demo clients of another demo server are started as requested
		auto otherDemoClientArguments = demoClientArguments;
		otherDemoClientArguments[QStringLiteral("demoServerPort")] = demoServerPort + 1;
		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Start,
															  otherDemoClientArguments, {computerB});
		}));
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 3, Timeout);
		const auto withoutPin = [&]() {
			const auto messages = receivedFeatureMessages(computers, Command::StartDemoClient);
			return std::count_if(messages.cbegin(), messages.cend(), [](const FeatureMessage& message) {
				return message.hasArgument(Argument::DemoServerCertificatePin) == false;
			});
		};
		QCOMPARE(withoutPin(), 1);

		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Stop,
															  {}, {demoServerController});
		}));
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).isEmpty() == false, Timeout);

		// stopped: demo clients are started as requested again
		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Start,
															  demoClientArguments, {computerA});
		}));
		QTRY_COMPARE_WITH_TIMEOUT(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 4, Timeout);
		QCOMPARE(withoutPin(), 2);

		// stopped while demo clients wait for the pin: a late status starts none of them (review P2)
		const auto startCount = receivedFeatureMessages(demoServerHost, Command::StartDemoServer).size();
		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Start,
															  demoServerArguments, {demoServerController}) &&
				VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Start,
														   demoClientArguments, {computerB});
		}));
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).size() > startCount, Timeout);
		const FeatureMessage restart{receivedFeatureMessages(demoServerHost, Command::StartDemoServer).at(startCount)};
		const auto restartRequestId = restart.argument(Argument::DemoServerRequestId).toString();
		QVERIFY(restartRequestId.isEmpty() == false && restartRequestId != requestId);
		const auto stopCount = receivedFeatureMessages(demoServerHost, Command::StopDemoServer).size();
		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Stop,
															  {}, {demoServerController});
		}));
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).size() > stopCount, Timeout);
		FeatureMessage lateStatus{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		lateStatus.addArgument(Argument::DemoServerCertificatePin, pin).addArgument(Argument::DemoServerRequestId, restartRequestId);
		QVERIFY(lateStatus.sendAsRfbMessage(demoServerHost.socket(0)));
		QTest::qWait(500);
		QCOMPARE(receivedFeatureMessages(computers, Command::StartDemoClient).size(), 4);

		QVERIFY(runInCaller([&]() {
			return VeyonCore::featureManager().controlFeature(m_demoClientWindowFeatureUid, FeatureProviderInterface::Operation::Stop,
															  {}, {computerA, computerB});
		}));
	}

	// veyon-cli starts demo server and demo clients in processes of their own: no pin request, the
	// demo server keeps accepting plain demo clients
	void cliDemoHasNoPinRequest()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}
		if (QThread::currentThread()->loopLevel() > 0)
		{
			QSKIP("test function runs inside an event loop");
		}

		TestVeyonServer demoServerHost(serverPolicy());
		QVERIFY(demoServerHost.listen());
		const auto demoServerController = startComputerController(QStringLiteral("demo-server"), demoServerHost.port());
		QTRY_VERIFY_WITH_TIMEOUT(demoServerController->state() == ComputerController::State::Connected, Timeout);

		QVERIFY(VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Start,
														   {{QStringLiteral("demoServerPort"), unusedPort()}},
														   {demoServerController}));
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).isEmpty() == false, Timeout);
		const FeatureMessage startDemoServer{receivedFeatureMessages(demoServerHost, Command::StartDemoServer).constFirst()};
		QVERIFY(startDemoServer.hasArgument(Argument::DemoServerRequestId) == false);
		QVERIFY(startDemoServer.hasArgument(Argument::DemoServerPinnedClientsOnly) == false);

		VeyonCore::featureManager().controlFeature(m_demoServerFeatureUid, FeatureProviderInterface::Operation::Stop,
												   {}, {demoServerController});
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).isEmpty() == false, Timeout);
		demoServerController->stop();
	}

	void masterFailedStart_data()
	{
		QTest::addColumn<int>("error");
		QTest::addColumn<bool>("stopsDemoServer");

		QTest::newRow("listen failed") << int(ServerError::ListenFailed) << true;
		// another master's demo runs on that computer without TLS: it is not stopped
		QTest::newRow("running without TLS") << int(ServerError::RunningWithoutTls) << false;
	}

	void masterFailedStart()
	{
		QFETCH(int, error);
		QFETCH(bool, stopsDemoServer);
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		TestVeyonServer demoServerHost(serverPolicy());
		TestVeyonServer computers(serverPolicy());
		QVERIFY(demoServerHost.listen());
		QVERIFY(computers.listen());

		const auto localSession = startComputerController(QStringLiteral("local"), demoServerHost.port());
		const auto computerA = startComputerController(QStringLiteral("a"), computers.port());
		for (const auto& computerController : ComputerControllerList{localSession, computerA})
		{
			QTRY_VERIFY_WITH_TIMEOUT(computerController->state() == ComputerController::State::Connected &&
										 computerController->transportState() == TransportState::TlsUnverified,
									 Timeout);
		}

		TestMaster master(localSession, {computerA});
		const auto& feature = VeyonCore::featureManager().feature(featureUid(QStringLiteral("ShareOwnScreenFullScreen")));
		QVERIFY(feature.isValid());

		VeyonCore::featureManager().startFeature(master, feature, {computerA});
		QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StartDemoServer).isEmpty() == false, Timeout);
		const auto requestId = receivedFeatureMessages(demoServerHost, Command::StartDemoServer)
								   .constFirst()
								   .argument(Argument::DemoServerRequestId)
								   .toString();

		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerError, error).addArgument(Argument::DemoServerRequestId, requestId);
		QVERIFY(status.sendAsRfbMessage(demoServerHost.socket(0)));

		QTRY_COMPARE_WITH_TIMEOUT(master.resetModes, QList<Feature::Uid>{feature.uid()}, Timeout);
		QVERIFY(computerA->designatedModeFeature() != feature.uid());
		auto messageBox = visibleMessageBox();
		QVERIFY(messageBox);
		messageBox->close();

		if (stopsDemoServer)
		{
			QTRY_VERIFY_WITH_TIMEOUT(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).isEmpty() == false, Timeout);
		}
		else
		{
			QTest::qWait(1500);
			QVERIFY(receivedFeatureMessages(demoServerHost, Command::StopDemoServer).isEmpty());
		}
		QVERIFY(receivedFeatureMessages(computers, Command::StartDemoClient).isEmpty());

		for (const auto& computerController : ComputerControllerList{localSession, computerA})
		{
			computerController->stop();
		}
		QTest::qWait(100);
	}

	// a demo server host without encrypted connections (Veyon 4.11, ServerMode=Disabled): the demo fails at
	// once with the reason, no demo client is started
	void masterFailsForUnsupportedHost()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto plainPolicy = serverPolicy();
		plainPolicy.mode = VeyonCore::TlsServerMode::Disabled;
		TestVeyonServer demoServerHost(plainPolicy);
		TestVeyonServer computers(serverPolicy());
		QVERIFY(demoServerHost.listen());
		QVERIFY(computers.listen());

		const auto localSession = startComputerController(QStringLiteral("local"), demoServerHost.port());
		const auto computerA = startComputerController(QStringLiteral("a"), computers.port());
		QTRY_VERIFY_WITH_TIMEOUT(localSession->transportState() == TransportState::Failed &&
									 localSession->transportError() == TlsError::TlsRequiredPeerPlain,
								 Timeout);
		QTRY_VERIFY_WITH_TIMEOUT(computerA->state() == ComputerController::State::Connected, Timeout);

		TestMaster master(localSession, {computerA});
		const auto& feature = VeyonCore::featureManager().feature(featureUid(QStringLiteral("ShareOwnScreenFullScreen")));
		QVERIFY(feature.isValid());

		QElapsedTimer timer;
		timer.start();
		VeyonCore::featureManager().startFeature(master, feature, {computerA});
		QTRY_VERIFY_WITH_TIMEOUT(visibleMessageBox() != nullptr, Timeout);
		// not after the timeout of the pin request (10 s)
		QVERIFY(timer.elapsed() < 5000);
		auto messageBox = visibleMessageBox();
		QVERIFY2(messageBox->text().contains(QLatin1String("does not support encrypted connections")),
				 qPrintable(messageBox->text()));
		messageBox->close();
		QTRY_COMPARE_WITH_TIMEOUT(master.resetModes, QList<Feature::Uid>{feature.uid()}, Timeout);
		QTest::qWait(200);
		QVERIFY(receivedFeatureMessages(computers, Command::StartDemoClient).isEmpty());

		for (const auto& computerController : ComputerControllerList{localSession, computerA})
		{
			computerController->stop();
		}
		QTest::qWait(100);
	}

	// the server decides about the key from its own transport and overwrites what a master sends
	// (05-tls.md §8a.1)
	void serverDecidesKeyRequest()
	{
		if (isTlsUnavailable())
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		TestServer server;
		LogCapture log;

		// plain connection, the master asks for a key anyway
		QBuffer plainMaster;
		QVERIFY(plainMaster.open(QIODevice::ReadWrite));
		FeatureMessage startDemoServer{m_demoServerFeatureUid, Command::StartDemoServer};
		startDemoServer.addArgument(Argument::DemoServerCertificateRequested, true);
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&plainMaster}, startDemoServer);
		QVERIFY2(log.text().contains(QLatin1String("demo server key requested: false")), qPrintable(log.text()));

		// TLS connection, the master says no
		TlsSniffingServer tlsServer(serverPolicy(), TestVeyonServer::connectionLimits(), TestVeyonServer::PreAuthTimeout);
		QVERIFY(tlsServer.listen(QHostAddress::LocalHost));
		QSslSocket tlsMaster;
		tlsMaster.setPeerVerifyMode(QSslSocket::VerifyNone);
		tlsMaster.connectToHostEncrypted(QStringLiteral("127.0.0.1"), tlsServer.serverPort());
		QTRY_VERIFY_WITH_TIMEOUT(tlsServer.hasPendingConnections(), Timeout);
		const auto serverSocket = tlsServer.nextPendingConnection();
		QVERIFY(VeyonCore::isSecureTransport(serverSocket));

		log.clear();
		startDemoServer.addArgument(Argument::DemoServerCertificateRequested, false);
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{serverSocket}, startDemoServer);
		QVERIFY2(log.text().contains(QLatin1String("demo server key requested: true")), qPrintable(log.text()));
	}

	// a status sent by a master is not passed to the demo server worker
	void serverIgnoresStatusFromMaster()
	{
		TestServer server;
		LogCapture log;
		QBuffer master;
		QVERIFY(master.open(QIODevice::ReadWrite));

		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerCertificatePin, QStringLiteral("sha256:%1").arg(QString(64, QLatin1Char('d'))));
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&master}, status);
		// the test server refuses to start workers, which is logged for every message to a worker
		QVERIFY2(log.text().contains(QLatin1String("could not start managed system worker")) == false, qPrintable(log.text()));

		FeatureMessage startDemoServer{m_demoServerFeatureUid, Command::StartDemoServer};
		VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{&master}, startDemoServer);
		QVERIFY2(log.text().contains(QLatin1String("could not start managed system worker")), qPrintable(log.text()));
	}

	// at most 64 masters wait for the status of one demo server, the oldest is dropped
	void serverCapsStatusReceivers()
	{
		TestServer server;
		std::vector<std::unique_ptr<QBuffer>> masters;
		FeatureMessage startDemoServer{m_demoServerFeatureUid, Command::StartDemoServer};
		for (int i = 0; i < 65; ++i)
		{
			masters.push_back(std::make_unique<QBuffer>());
			QVERIFY(masters.back()->open(QIODevice::ReadWrite));
			VeyonCore::featureManager().handleFeatureMessage(server, MessageContext{masters.back().get()}, startDemoServer);
		}

		FeatureMessage status{m_demoServerFeatureUid, Command::ReportDemoServerStatus};
		status.addArgument(Argument::DemoServerError, int(ServerError::ListenFailed));
		VeyonCore::featureManager().handleFeatureMessageFromWorker(server, status);

		QCOMPARE(server.replies.size(), 64);
		QVERIFY(server.replyDevices.contains(masters.front().get()) == false);
		for (size_t i = 1; i < masters.size(); ++i)
		{
			QVERIFY(server.replyDevices.contains(masters[i].get()));
		}
	}

	// what the demo server worker reports when it does not start (05-tls.md §8a.3)
	void workerErrors()
	{
		if (claimFreshWorker(WorkerState::DemoServer) == false)
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}

		const auto replyError = [](const TestWorker& worker) {
			return worker.replies.isEmpty() ? -1 : worker.replies.constLast().argument(Argument::DemoServerError).toInt();
		};

		// TLS/ServerMode=Required and no key requested (plain connection)
		TestWorker worker;
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Required);
		sendStartDemoServer(worker, unusedPort(), false);
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Optional);
		QCOMPARE(worker.replies.size(), 1);
		QCOMPARE(replyError(worker), int(ServerError::TlsRequiredWithoutKey));
		QVERIFY(worker.replies.constLast().hasArgument(Argument::DemoServerCertificatePin) == false);

		// the port is taken
		QTcpServer portUser;
		QVERIFY(portUser.listen(QHostAddress::Any));
		sendStartDemoServer(worker, portUser.serverPort(), true);
		QCOMPARE(worker.replies.size(), 2);
		QCOMPARE(replyError(worker), int(ServerError::ListenFailed));
		QVERIFY(worker.replies.constLast().hasArgument(Argument::DemoServerCertificatePin) == false);

		// started without a key (plain request): nobody waits for a pin
		const auto demoServerPort = unusedPort();
		sendStartDemoServer(worker, demoServerPort, false);
		QCOMPARE(worker.replies.size(), 2);

		// then asked for a key over TLS: the running demo server has none
		sendStartDemoServer(worker, demoServerPort, true);
		QCOMPARE(worker.replies.size(), 3);
		QCOMPARE(replyError(worker), int(ServerError::RunningWithoutTls));
		QVERIFY(worker.replies.constLast().hasArgument(Argument::DemoServerCertificatePin) == false);
	}

private:
	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;
	Feature::Uid m_demoServerFeatureUid;
	Feature::Uid m_demoClientWindowFeatureUid;
	Feature::Uid m_demoClientFullScreenFeatureUid;
	QList<WorkerState> m_usedWorkerStates;
	std::optional<TlsHostCredentials> m_hostCredentials;
};


int main(int argc, char** argv)
{
	// the demo plugin needs a GUI application; keep a platform chosen by the caller (MinGW Qt has no
	// offscreen plugin)
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	DemoFeaturePluginTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "DemoFeaturePluginTest.moc"
