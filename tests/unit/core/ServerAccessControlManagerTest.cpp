// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QtTest>

#include "AccessControlProvider.h"
#include "DesktopAccessDialog.h"
#include "FeatureWorkerManager.h"
#include "ServerAccessControlManager.h"
#include "VeyonServerInterface.h"

#include <cstdlib>
#include <memory>


class NullServer : public VeyonServerInterface
{
public:
	NullServer() :
		VeyonServerInterface(nullptr)
	{
	}

	FeatureWorkerManager& featureWorkerManager() override
	{
		std::abort();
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



// access decisions per user: allowed, denied, directory unavailable, allowed only while another
// user is connected (like AccessControlRule::Condition::AccessFromAlreadyConnectedUser), or to be
// confirmed by the logged-on user
class ScriptedAccessControlProvider : public AccessControlProvider
{
public:
	enum class Decision {
		Allow,
		Deny,
		DirectoryUnavailable,
		AllowIfConnected,
		Confirm,
	};

	ScriptedAccessControlProvider() :
		AccessControlProvider(nullptr, nullptr, QJsonArray{})
	{
	}

	CheckResult checkAccess(const QString& accessingUser, const QString& accessingComputer,
							const QStringList& connectedUsers) override
	{
		Q_UNUSED(accessingComputer)
		++checks[accessingUser];

		switch (decisions.value(accessingUser, Decision::Deny))
		{
		case Decision::Allow:
			return {Access::Allow};
		case Decision::DirectoryUnavailable:
			return {Access::Deny, Reason::DirectoryUnavailable};
		case Decision::AllowIfConnected:
			if (connectedUsers.contains(requiredConnectedUser))
			{
				return {Access::Allow};
			}
			break;
		case Decision::Confirm:
			return {Access::ToBeConfirmed};
		case Decision::Deny:
			break;
		}

		return {Access::Deny, Reason::NoAccessControlRuleMatched};
	}

	QMap<QString, Decision> decisions;
	QString requiredConnectedUser;
	QMap<QString, int> checks;
};



// desktop access dialog without worker process: the test answers in place of the user
class ScriptedDesktopAccessDialog : public DesktopAccessDialog
{
public:
	bool isBusy(FeatureWorkerManager* featureWorkerManager) const override
	{
		Q_UNUSED(featureWorkerManager)
		return m_open;
	}

	void exec(FeatureWorkerManager* featureWorkerManager, const QString& user, const QString& host) override
	{
		Q_UNUSED(featureWorkerManager)
		Q_UNUSED(user)
		Q_UNUSED(host)
		m_open = true;
		++requests;
	}

	Choice choice() const override
	{
		return m_answer;
	}

	// ChoiceNone: the dialog timed out
	void answer(Choice choice)
	{
		m_answer = choice;
		m_open = false;
		Q_EMIT finished();
	}

	int requests = 0;

private:
	bool m_open = false;
	Choice m_answer = ChoiceNone;
};



// grace period and re-check wiring of the session server (04-directory-broker.md §2, WP9 review P1,
// re-review N2)
class ServerAccessControlManagerTest : public QObject
{
	Q_OBJECT
private:
	using Decision = ScriptedAccessControlProvider::Decision;

	qint64 m_now = 100000;
	NullServer m_server;

	std::unique_ptr<VncServerClient> client(const QString& username, RfbVeyonAuth::Type authType = RfbVeyonAuth::KeyFile)
	{
		auto vncServerClient = std::make_unique<VncServerClient>();
		vncServerClient->setUsername(username);
		vncServerClient->setHostAddress(QStringLiteral("10.0.0.1"));
		vncServerClient->setAuthType(authType);
		vncServerClient->setProtocolState(VncServerProtocol::State::AccessControl);
		return vncServerClient;
	}

	static bool isClosed(const std::unique_ptr<VncServerClient>& client)
	{
		return client->protocolState() == VncServerProtocol::State::Close;
	}

private Q_SLOTS:
	void init()
	{
		m_now = 100000;
	}

	// every authentication type of a user (not Token) goes through access control
	void accessControlPerAuthType_data()
	{
		QTest::addColumn<RfbVeyonAuth::Type>("authType");
		QTest::addColumn<bool>("checked");

		QTest::newRow("key file") << RfbVeyonAuth::KeyFile << true;
		QTest::newRow("key file bound") << RfbVeyonAuth::KeyFileBound << true;
		QTest::newRow("logon") << RfbVeyonAuth::Logon << true;
		QTest::newRow("invalid") << RfbVeyonAuth::Invalid << false;
	}

	void accessControlPerAuthType()
	{
		QFETCH(RfbVeyonAuth::Type, authType);
		QFETCH(bool, checked);

		FeatureWorkerManager featureWorkerManager(m_server);
		DesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });

		provider.decisions = {{QStringLiteral("teacher"), Decision::Allow}};
		auto teacher = client(QStringLiteral("teacher"), authType);
		manager.addClient(teacher.get());
		QCOMPARE(provider.checks.value(QStringLiteral("teacher")), checked ? 1 : 0);
		QCOMPARE(teacher->accessControlState(), checked ? VncServerClient::AccessControlState::Successful : VncServerClient::AccessControlState::Failed);
		manager.removeClient(teacher.get());
	}

	// only the departure of an authorised client triggers re-checks
	void recheckOnAuthorisedDeparture()
	{
		FeatureWorkerManager featureWorkerManager(m_server);
		DesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });

		provider.decisions = {{QStringLiteral("teacher"), Decision::Allow}, {QStringLiteral("other"), Decision::Allow}};
		auto teacher = client(QStringLiteral("teacher"));
		auto other = client(QStringLiteral("other"));
		auto stranger = client(QStringLiteral("stranger"));
		manager.addClient(teacher.get());
		manager.addClient(other.get());
		manager.addClient(stranger.get());
		QCOMPARE(stranger->accessControlState(), VncServerClient::AccessControlState::Failed);
		QCOMPARE(provider.checks.value(QStringLiteral("teacher")), 1);

		// a never authorised connection leaving does not re-check the others
		manager.removeClient(stranger.get());
		QCOMPARE(provider.checks.value(QStringLiteral("teacher")), 1);

		manager.removeClient(other.get());
		QCOMPARE(provider.checks.value(QStringLiteral("teacher")), 2);
		QVERIFY(isClosed(teacher) == false);
	}

	// already authorised connections keep access during a directory outage, are re-checked
	// periodically and closed after the grace period; new connections are denied
	void gracePeriodWiring()
	{
		FeatureWorkerManager featureWorkerManager(m_server);
		DesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });
		manager.setGraceRecheckInterval(20);

		provider.decisions = {{QStringLiteral("teacher"), Decision::Allow}, {QStringLiteral("leaving"), Decision::Allow}};
		auto teacher = client(QStringLiteral("teacher"));
		auto leaving = client(QStringLiteral("leaving"));
		manager.addClient(teacher.get());
		manager.addClient(leaving.get());

		provider.decisions[QStringLiteral("teacher")] = Decision::DirectoryUnavailable;
		manager.removeClient(leaving.get());
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Successful);
		QVERIFY(isClosed(teacher) == false);
		QVERIFY(manager.isGraceRecheckActive());

		// a new connection is denied
		auto newcomer = client(QStringLiteral("teacher"));
		manager.addClient(newcomer.get());
		QCOMPARE(newcomer->accessControlState(), VncServerClient::AccessControlState::Failed);
		manager.removeClient(newcomer.get());

		// periodic re-checks while in grace
		const auto checks = provider.checks.value(QStringLiteral("teacher"));
		QTRY_VERIFY(provider.checks.value(QStringLiteral("teacher")) > checks + 1);
		QVERIFY(isClosed(teacher) == false);

		// the directory is back: the grace state ends
		provider.decisions[QStringLiteral("teacher")] = Decision::Allow;
		QTRY_VERIFY(manager.isGraceRecheckActive() == false);
		QVERIFY(isClosed(teacher) == false);

		// outage again, now longer than the grace period
		provider.decisions[QStringLiteral("teacher")] = Decision::DirectoryUnavailable;
		auto second = client(QStringLiteral("second"));
		provider.decisions[QStringLiteral("second")] = Decision::Allow;
		manager.addClient(second.get());
		manager.removeClient(second.get());
		QVERIFY(isClosed(teacher) == false);
		m_now += AccessControlGracePeriod::GracePeriod;
		QTRY_VERIFY(isClosed(teacher));
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Failed);
	}

	// re-review N2: a client closed by the grace period expiry was the reason for the access of
	// another client, which has to be re-checked then
	void closedClientTriggersRecheck()
	{
		FeatureWorkerManager featureWorkerManager(m_server);
		DesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });
		manager.setGraceRecheckInterval(20);

		provider.requiredConnectedUser = QStringLiteral("teacher");
		provider.decisions = {{QStringLiteral("teacher"), Decision::Allow},
							  {QStringLiteral("assistant"), Decision::AllowIfConnected},
							  {QStringLiteral("leaving"), Decision::Allow}};
		auto teacher = client(QStringLiteral("teacher"));
		auto assistant = client(QStringLiteral("assistant"));
		auto leaving = client(QStringLiteral("leaving"));
		manager.addClient(teacher.get());
		manager.addClient(assistant.get());
		manager.addClient(leaving.get());
		QCOMPARE(assistant->accessControlState(), VncServerClient::AccessControlState::Successful);

		provider.decisions[QStringLiteral("teacher")] = Decision::DirectoryUnavailable;
		manager.removeClient(leaving.get());
		QVERIFY(isClosed(teacher) == false);
		QVERIFY(isClosed(assistant) == false);

		QSignalSpy teacherCloseRequestSpy(teacher.get(), &VncServerClient::closeRequested);
		QSignalSpy assistantCloseRequestSpy(assistant.get(), &VncServerClient::closeRequested);
		m_now += AccessControlGracePeriod::GracePeriod;
		QTRY_VERIFY(isClosed(teacher));
		QVERIFY(isClosed(assistant));
		// both connections are closed actively
		QCOMPARE(teacherCloseRequestSpy.count(), 1);
		QCOMPARE(assistantCloseRequestSpy.count(), 1);
		QCOMPARE(assistant->accessControlState(), VncServerClient::AccessControlState::Failed);
	}

	// a connection that was confirmed by the user is asked again when the conditions change (another
	// authorised connection ends); without a new confirmation it must not stay open
	void deniedConfirmationClosesEstablishedConnection_data()
	{
		QTest::addColumn<DesktopAccessDialog::Choice>("secondAnswer");
		QTest::addColumn<bool>("closed");

		QTest::newRow("yes") << DesktopAccessDialog::ChoiceYes << false;
		QTest::newRow("no") << DesktopAccessDialog::ChoiceNo << true;
		QTest::newRow("never") << DesktopAccessDialog::ChoiceNever << true;
		QTest::newRow("timeout") << DesktopAccessDialog::ChoiceNone << true;
	}

	void deniedConfirmationClosesEstablishedConnection()
	{
		QFETCH(DesktopAccessDialog::Choice, secondAnswer);
		QFETCH(bool, closed);

		FeatureWorkerManager featureWorkerManager(m_server);
		ScriptedDesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });

		provider.decisions = {{QStringLiteral("teacher"), Decision::Confirm}, {QStringLiteral("other"), Decision::Allow}};
		auto teacher = client(QStringLiteral("teacher"));
		manager.addClient(teacher.get());
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Pending);
		QCOMPARE(desktopAccessDialog.requests, 1);

		desktopAccessDialog.answer(DesktopAccessDialog::ChoiceYes);
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Successful);
		QVERIFY(isClosed(teacher) == false);
		// the session is set up and running
		teacher->setProtocolState(VncServerProtocol::State::Running);

		auto other = client(QStringLiteral("other"));
		manager.addClient(other.get());
		manager.removeClient(other.get());

		// asked again; the answer is still open
		QCOMPARE(desktopAccessDialog.requests, 2);
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Pending);
		QVERIFY(isClosed(teacher) == false);

		// the owner of the connection is asked to close it: a peer that stays silent would keep it
		QSignalSpy closeRequestSpy(teacher.get(), &VncServerClient::closeRequested);
		desktopAccessDialog.answer(secondAnswer);
		QCOMPARE(isClosed(teacher), closed);
		QCOMPARE(closeRequestSpy.count(), closed ? 1 : 0);
		QCOMPARE(teacher->accessControlState(), closed ? VncServerClient::AccessControlState::Failed : VncServerClient::AccessControlState::Successful);

		manager.removeClient(teacher.get());
	}

	// a new connection reports the denial to its peer itself (VncServerProtocol), so its protocol
	// state is left alone
	void deniedConfirmationOfNewConnection()
	{
		FeatureWorkerManager featureWorkerManager(m_server);
		ScriptedDesktopAccessDialog desktopAccessDialog;
		ScriptedAccessControlProvider provider;
		ServerAccessControlManager manager(featureWorkerManager, desktopAccessDialog, provider, nullptr,
										   [this]() { return m_now; });

		provider.decisions = {{QStringLiteral("teacher"), Decision::Confirm}};
		auto teacher = client(QStringLiteral("teacher"));
		manager.addClient(teacher.get());
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Pending);

		QSignalSpy closeRequestSpy(teacher.get(), &VncServerClient::closeRequested);
		desktopAccessDialog.answer(DesktopAccessDialog::ChoiceNo);
		QCOMPARE(teacher->accessControlState(), VncServerClient::AccessControlState::Failed);
		QCOMPARE(teacher->protocolState(), VncServerProtocol::State::AccessControl);
		QCOMPARE(closeRequestSpy.count(), 0);

		manager.removeClient(teacher.get());
	}
};


QTEST_GUILESS_MAIN(ServerAccessControlManagerTest)
#include "ServerAccessControlManagerTest.moc"
