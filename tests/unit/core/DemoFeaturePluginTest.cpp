// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QBuffer>
#include <QMessageBox>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "Certificate.h"
#include "CryptoCore.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "FeatureWorkerManager.h"
#include "MessageContext.h"
#include "VeyonConfiguration.h"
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

	void sendStartDemoServer(VeyonWorkerInterface& worker, quint16 demoServerPort, bool certificateRequested) const
	{
		FeatureMessage message{m_demoServerFeatureUid, Command::StartDemoServer};
		message.addArgument(Argument::DemoAccessToken, CryptoCore::generateChallenge())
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

	enum class WorkerState {
		DemoServer,
		DemoClient,
	};

	// the demo plugin's worker state (demo server, refused demo client) lasts for the process: tests that
	// need it unused are run in processes of their own (see CMakeLists.txt) and skipped otherwise
	void requireFreshWorker(WorkerState state)
	{
		if (m_usedWorkerStates.contains(state))
		{
			QSKIP("needs a demo plugin with unused worker state - run this test function on its own");
		}
		m_usedWorkerStates.insert(state);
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

	void startDemoClient(const QString& pin)
	{
		TestWorker worker;
		FeatureMessage message{m_demoClientWindowFeatureUid, Command::StartDemoClient};
		message.addArgument(Argument::DemoAccessToken, CryptoCore::generateChallenge())
			.addArgument(Argument::DemoServerHost, QStringLiteral("127.0.0.1"))
			.addArgument(Argument::DemoServerPort, unusedPort());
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

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("DemoFeaturePluginTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::Plugins) |
								   VeyonCore::InitializationFlag::Managers | VeyonCore::InitializationFlag::Features |
								   VeyonCore::InitializationFlag::LegacyCrypto |
								   VeyonCore::InitializationFlag::AuthenticationCredentials);

		m_demoServerFeatureUid = featureUid(QStringLiteral("DemoServer"));
		QVERIFY(m_demoServerFeatureUid.isNull() == false);
		m_demoClientWindowFeatureUid = featureUid(QStringLiteral("WindowDemo"));
		QVERIFY(m_demoClientWindowFeatureUid.isNull() == false);
	}

	void cleanupTestCase()
	{
		delete m_core;
		m_core = nullptr;
	}

	// a garbled TLS/ClientMode fails closed as Required (05-tls.md §8a.4, review F1): no plain demo
	void demoClientWithInvalidClientMode()
	{
		requireFreshWorker(WorkerState::DemoClient);

		VeyonCore::config().setValue(QStringLiteral("ClientMode"), QStringLiteral("Requierd"), QStringLiteral("TLS"));
		startDemoClient({});
		VeyonCore::config().setTlsClientMode(VeyonCore::TlsClientMode::Prefer);

		const auto messageBox = visibleMessageBox();
		QVERIFY(messageBox);
		QVERIFY2(messageBox->text().contains(QLatin1String("encrypted connections are required")), qPrintable(messageBox->text()));
		QVERIFY(hasDemoWindow() == false);
		messageBox->close();
	}

	void workerReportsOnlyThePin()
	{
		requireFreshWorker(WorkerState::DemoServer);

		if (VeyonCore::isTlsAvailable() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto demoServerPort = unusedPort();
		QVERIFY(demoServerPort > 0);

		TestWorker worker;
		sendStartDemoServer(worker, demoServerPort, true);

		QCOMPARE(worker.replies.size(), 1);
		const auto& reply = worker.replies.constFirst();
		QCOMPARE(reply.featureUid(), m_demoServerFeatureUid);
		QCOMPARE(reply.command<Command>(), Command::ReportDemoServerStatus);
		// nothing but the pin: no key material in any form
		QCOMPARE(reply.arguments().keys(), QStringList{argumentKey(Argument::DemoServerCertificatePin)});
		const auto pin = reply.argument(Argument::DemoServerCertificatePin).toString();
		QVERIFY(TlsClientPolicy::parseFingerprint(pin).has_value());

		// the pin is the one of the key the demo server listens with
		QCOMPARE(presentedPin(demoServerPort), pin);

		// the master repeats StartDemoServer: same demo server, same pin
		sendStartDemoServer(worker, demoServerPort, true);
		QCOMPARE(worker.replies.size(), 2);
		QCOMPARE(worker.replies.at(1).arguments(), reply.arguments());

		// a request over a plain connection (or from a 4.11 master) gets no reply
		sendStartDemoServer(worker, demoServerPort, false);
		QCOMPARE(worker.replies.size(), 2);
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
			.addArgument(Argument::VncServerPassword, QByteArrayLiteral("VncPasswordMarker"))
			.addArgument(Argument::DemoAccessToken, QByteArrayLiteral("TokenMarker"));
		VeyonCore::featureManager().handleFeatureMessageFromWorker(server, status);

		QCOMPARE(server.replies.size(), 1);
		QCOMPARE(server.replyDevices.constFirst(), &master);
		const auto& reply = server.replies.constFirst();
		QCOMPARE(reply.featureUid(), m_demoServerFeatureUid);
		QCOMPARE(reply.command<Command>(), Command::ReportDemoServerStatus);
		QCOMPARE(reply.arguments().keys(), QStringList{argumentKey(Argument::DemoServerCertificatePin)});
		QCOMPARE(reply.argument(Argument::DemoServerCertificatePin).toString(), pin);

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

private:
	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;
	Feature::Uid m_demoServerFeatureUid;
	Feature::Uid m_demoClientWindowFeatureUid;
	QSet<WorkerState> m_usedWorkerStates;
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
