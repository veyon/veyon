// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QBuffer>
#include <QSettings>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "ComputerController.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "Logger.h"
#include "MessageContext.h"
#include "PluginManager.h"
#include "VeyonServerInterface.h"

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

	static inline QStringList* s_logMessages = nullptr;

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

	static void captureMessage(QtMsgType type, const QMessageLogContext& context, const QString& message)
	{
		Q_UNUSED(type)
		Q_UNUSED(context)
		s_logMessages->append(message);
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

	QString log() const
	{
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
		m_logMessages.clear();
	}

	// computers without an established TLS connection (here: none at all) get no password
	void masterRefusesWithoutTls()
	{
		Computer computer;
		computer.setDisplayName(QStringLiteral("pc01"));
		computer.setHostAddress(QStringLiteral("192.0.2.1"));
		const auto computerController = ComputerController::Pointer::create(computer);
		QCOMPARE(computerController->transportState(), TransportState::Unknown);

		VeyonCore::featureManager().controlFeature(userLoginUid(), FeatureProviderInterface::Operation::Start,
												   {{QStringLiteral("username"), QString::fromLatin1(UsernameMarker)},
													{QStringLiteral("password"), QByteArray(PasswordMarker)}},
												   {computerController});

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
			m_logMessages.clear();
			QVERIFY(context.isSecureTransport() == false);
			// directly: other plugins need a FeatureWorkerManager for every message
			QVERIFY(userSessionControlPlugin()->handleFeatureMessage(server, context, message));
			QVERIFY2(log().contains(QLatin1String("rejecting user login received over a connection without TLS")), qPrintable(log()));
			QVERIFY2(log().contains(QLatin1String(PasswordMarker)) == false, qPrintable(log()));
		}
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
