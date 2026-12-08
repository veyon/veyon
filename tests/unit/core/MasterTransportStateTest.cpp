// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QtTest>

#include "LocalServerWatch.h"
#include "TransportStateInfo.h"
#include "pki/TlsError.h"

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
Q_DECLARE_METATYPE(TlsError)
Q_DECLARE_METATYPE(TransportStateInfo::Icon)
#endif

// Presentation of the connection security in the master (09-ui.md §7, 05-tls.md §5.4, §11): which
// icon and which texts a transport state and error code map to, and the counts of the status bar.
class MasterTransportStateTest : public QObject
{
	Q_OBJECT
private:
	using Icon = TransportStateInfo::Icon;

	static TlsClientPolicy policy(VeyonCore::TlsCredentialPolicy credentialPolicy, bool trustAnchor)
	{
		TlsClientPolicy result;
		result.credentialPolicy = credentialPolicy;
		result.hasIgnoredPinEntries = trustAnchor;
		return result;
	}

private Q_SLOTS:
	void iconMapping_data()
	{
		QTest::addColumn<TransportState>("state");
		QTest::addColumn<TlsError>("error");
		QTest::addColumn<bool>("ownServerLoopback");
		QTest::addColumn<Icon>("icon");

		QTest::newRow("unknown") << TransportState::Unknown << TlsError::None << false << Icon::None;
		QTest::newRow("verified") << TransportState::TlsVerified << TlsError::None << false << Icon::Verified;
		QTest::newRow("unverified") << TransportState::TlsUnverified << TlsError::None << false << Icon::Unverified;
		QTest::newRow("plain") << TransportState::Plain << TlsError::None << false << Icon::Plain;
		QTest::newRow("plain loopback") << TransportState::Plain << TlsError::None << true << Icon::None;
		QTest::newRow("verified loopback") << TransportState::TlsVerified << TlsError::None << true << Icon::Verified;
		QTest::newRow("ephemeral") << TransportState::TlsEphemeral << TlsError::None << false << Icon::Unverified;
		QTest::newRow("ephemeral loopback") << TransportState::TlsEphemeral << TlsError::None << true << Icon::None;
		QTest::newRow("failed without code") << TransportState::Failed << TlsError::None << false << Icon::Failed;
		QTest::newRow("tls-required-peer-plain") << TransportState::Failed << TlsError::TlsRequiredPeerPlain << false << Icon::Failed;
		QTest::newRow("credentials-refused") << TransportState::Failed << TlsError::CredentialsRefused << false << Icon::Failed;

		for (const auto error : {TlsError::Expired, TlsError::NotYetValid, TlsError::ClockSkew, TlsError::NameMismatch,
								 TlsError::UntrustedCa, TlsError::Revoked, TlsError::PinMismatch, TlsError::HandshakeFailed,
								 TlsError::DowngradeSuspected, TlsError::LocalServerWithoutTls})
		{
			QTest::newRow(qPrintable(tlsErrorCode(error))) << TransportState::Failed << error << false << Icon::Problem;
		}
	}

	void iconMapping()
	{
		QFETCH(TransportState, state);
		QFETCH(TlsError, error);
		QFETCH(bool, ownServerLoopback);
		QFETCH(Icon, icon);

		QCOMPARE(TransportStateInfo::icon(state, error, ownServerLoopback), icon);
	}

	void iconResources()
	{
		QVERIFY(TransportStateInfo::iconResource(Icon::None).isEmpty());

		for (const auto icon : {Icon::Verified, Icon::Unverified, Icon::Plain, Icon::Failed, Icon::Problem})
		{
			const auto light = TransportStateInfo::iconResource(icon);
			const auto dark = TransportStateInfo::iconResource(icon, true);
			QVERIFY2(QFile::exists(light), qPrintable(light));
			QVERIFY2(QFile::exists(dark), qPrintable(dark));
			QVERIFY(light != dark);
			QVERIFY(dark.contains(QLatin1String("-dark")));
		}
	}

	void toolTips()
	{
		QVERIFY(TransportStateInfo::toolTip(TransportState::Unknown, TlsError::None).isEmpty());
		QCOMPARE(TransportStateInfo::toolTip(TransportState::TlsVerified, TlsError::None),
				 QStringLiteral("Connection: encrypted, identity verified"));
		QCOMPARE(TransportStateInfo::toolTip(TransportState::TlsUnverified, TlsError::None),
				 QStringLiteral("Connection: encrypted, identity not verified"));
		QCOMPARE(TransportStateInfo::toolTip(TransportState::TlsEphemeral, TlsError::None),
				 QStringLiteral("Connection: encrypted with a temporary key, identity not verifiable"));
		QCOMPARE(TransportStateInfo::toolTip(TransportState::Plain, TlsError::None),
				 QStringLiteral("Connection: unencrypted"));

		// failed: the error text and the code, for every error
		for (const auto error : {TlsError::Expired, TlsError::NotYetValid, TlsError::ClockSkew, TlsError::NameMismatch,
								 TlsError::UntrustedCa, TlsError::Revoked, TlsError::PinMismatch, TlsError::HandshakeFailed,
								 TlsError::TlsRequiredPeerPlain, TlsError::DowngradeSuspected, TlsError::CredentialsRefused,
								 TlsError::LocalServerWithoutTls})
		{
			const auto text = TransportStateInfo::toolTip(TransportState::Failed, error);
			QVERIFY2(text.contains(tlsErrorMessage(error)), qPrintable(text));
			QVERIFY2(text.contains(QStringLiteral("(%1)").arg(tlsErrorCode(error))), qPrintable(text));
		}
		QVERIFY(TransportStateInfo::toolTip(TransportState::Failed, TlsError::Expired)
					.contains(QLatin1String("certificate expired")));
		// the workaround for computers without encrypted connections
		QVERIFY(TransportStateInfo::toolTip(TransportState::Failed, TlsError::TlsRequiredPeerPlain)
					.contains(QLatin1String("TLS/ClientMode \"Disabled\"")));
		QVERIFY(TransportStateInfo::toolTip(TransportState::Failed, TlsError::PinMismatch).contains(QLatin1String("ClientMode")) == false);
	}

	void tlsBackendProblem()
	{
		QVERIFY(TransportStateInfo::tlsBackendProblem().contains(QLatin1String("can't connect to any computer")));
	}

	void failureTexts()
	{
		QCOMPARE(TransportStateInfo::failureText(TlsError::CredentialsRefused),
				 QStringLiteral("Password not sent: identity of this computer not verified"));
		QCOMPARE(TransportStateInfo::failureText(TlsError::TlsRequiredPeerPlain),
				 QStringLiteral("No encrypted connection – update Veyon on this computer to 4.12"));
		QVERIFY(TransportStateInfo::isSecurityFailure(TlsError::CredentialsRefused) == false);

		// identity failures give no details, the code is only in the tooltip
		for (const auto error : {TlsError::Expired, TlsError::NotYetValid, TlsError::ClockSkew, TlsError::NameMismatch,
								 TlsError::UntrustedCa, TlsError::Revoked, TlsError::PinMismatch, TlsError::HandshakeFailed,
								 TlsError::DowngradeSuspected, TlsError::LocalServerWithoutTls})
		{
			QVERIFY(TransportStateInfo::isSecurityFailure(error));
			const auto text = TransportStateInfo::failureText(error);
			QCOMPARE(text, QStringLiteral("Security problem – please contact your administrator"));
			QVERIFY(text.contains(tlsErrorCode(error)) == false);
		}
	}

	void localServerProblem()
	{
		using State = VncConnection::State;
		for (const auto state : {State::None, State::Disconnected, State::Connecting, State::Connected})
		{
			QVERIFY(TransportStateInfo::localServerProblem(state, TlsError::None).isEmpty());
		}

		for (const auto state : {State::HostOffline, State::ServerNotRunning, State::ConnectionFailed})
		{
			QVERIFY(TransportStateInfo::localServerProblem(state, TlsError::None).contains(QLatin1String("not running")));
		}
		QVERIFY(TransportStateInfo::localServerProblem(State::AccessControlFailed, TlsError::None)
					.contains(QLatin1String("access control")));
		QVERIFY(TransportStateInfo::localServerProblem(State::AuthenticationFailed, TlsError::None)
					.contains(QLatin1String("authentication")));
		const auto tlsProblem = TransportStateInfo::localServerProblem(State::TransportSecurityFailed, TlsError::LocalServerWithoutTls);
		QVERIFY2(tlsProblem.contains(QLatin1String("local-server-without-tls")), qPrintable(tlsProblem));
	}

	// the master warns about its local Veyon Server only if it still fails after the grace period, and
	// takes the warning back once connected (review B4)
	void localServerWatch()
	{
		using State = VncConnection::State;
		static constexpr int GracePeriod = 100;

		LocalServerWatch::Status status{State::Connecting, TlsError::None};
		LocalServerWatch watch([&status]() { return status; }, GracePeriod);
		QSignalSpy requestedSpy(&watch, &LocalServerWatch::warningRequested);
		QSignalSpy obsoleteSpy(&watch, &LocalServerWatch::warningObsolete);

		// connecting is no problem
		watch.check();
		QVERIFY(watch.isWaiting() == false);

		// the server starts a moment after the master: no warning
		status.state = State::ServerNotRunning;
		watch.check();
		QVERIFY(watch.isWaiting());
		status.state = State::Connected;
		watch.check();
		QVERIFY(watch.isWaiting() == false);
		QTest::qWait(2 * GracePeriod);
		QCOMPARE(requestedSpy.count(), 0);
		QCOMPARE(obsoleteSpy.count(), 0);

		// retrying when the period ends: checked again later, the latest failure is reported
		status.state = State::ServerNotRunning;
		watch.check();
		status.state = State::Connecting;
		QTest::qWait(GracePeriod + GracePeriod / 2);
		QCOMPARE(requestedSpy.count(), 0);
		QVERIFY(watch.isWaiting());
		status.state = State::AccessControlFailed;
		QTRY_COMPARE_WITH_TIMEOUT(requestedSpy.count(), 1, 10 * GracePeriod);
		QVERIFY(requestedSpy.constFirst().constFirst().toString().contains(QLatin1String("access control")));

		// shown: no further request while it is shown, closed once connected
		watch.setWarningShown(true);
		watch.check();
		QVERIFY(watch.isWaiting() == false);
		status.state = State::Connected;
		watch.check();
		QCOMPARE(obsoleteSpy.count(), 1);
		QCOMPARE(requestedSpy.count(), 1);
	}

	void shownState()
	{
		using State = VncConnection::State;
		// the transport of a closed connection is not shown (no lock on an offline tile)
		for (const auto transport : {TransportState::TlsVerified, TransportState::TlsUnverified, TransportState::Plain,
									 TransportState::TlsEphemeral})
		{
			QCOMPARE(TransportStateInfo::shownState(transport, State::Connected), transport);
			for (const auto state : {State::Disconnected, State::Connecting, State::HostOffline, State::ServerNotRunning})
			{
				QCOMPARE(TransportStateInfo::shownState(transport, state), TransportState::Unknown);
			}
		}
		// a failure stays visible
		QCOMPARE(TransportStateInfo::shownState(TransportState::Failed, State::TransportSecurityFailed), TransportState::Failed);
		QCOMPARE(TransportStateInfo::shownState(TransportState::Failed, State::Connecting), TransportState::Failed);
	}

	void summary()
	{
		using Entry = TransportStateInfo::Entry;
		const QList<Entry> entries{{TransportState::TlsVerified, false},
								   {TransportState::TlsVerified, false},
								   {TransportState::Unknown, false}, // offline
								   {TransportState::Plain, true},	 // own computer
								   {TransportState::TlsUnverified, false},
								   {TransportState::TlsEphemeral, false},
								   {TransportState::TlsEphemeral, true}, // own computer without its host key
								   {TransportState::Failed, false}};

		// default: no trust anchor, Auto: unverified connections get the logon password; the
		// failed one is not connected and so refuses nothing
		auto summary = TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Auto, false));
		QCOMPARE(summary.withoutVerifiedIdentity, 3);
		QCOMPARE(summary.refusingPasswords, 0);

		// a trust anchor: all connected ones refuse
		summary = TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Auto, true));
		QCOMPARE(summary.withoutVerifiedIdentity, 3);
		QCOMPARE(summary.refusingPasswords, 2);

		summary = TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Never, false));
		QCOMPARE(summary.refusingPasswords, 2);

		summary = TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Always, true));
		QCOMPARE(summary.withoutVerifiedIdentity, 3);
		QCOMPARE(summary.refusingPasswords, 0);

		// key file authentication: no logon password is ever sent, so none is refused
		summary = TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Never, true), false);
		QCOMPARE(summary.withoutVerifiedIdentity, 3);
		QCOMPARE(summary.refusingPasswords, 0);

		// computers without encryption support (failed with tls-required-peer-plain) are counted extra
		const QList<Entry> unsupported{{TransportState::Failed, false, TlsError::TlsRequiredPeerPlain},
									   {TransportState::Failed, false, TlsError::PinMismatch},
									   {TransportState::TlsUnverified, false, TlsError::None}};
		summary = TransportStateInfo::summarize(unsupported, policy(VeyonCore::TlsCredentialPolicy::Auto, false));
		QCOMPARE(summary.withoutVerifiedIdentity, 3);
		QCOMPARE(summary.withoutEncryptionSupport, 1);
		QCOMPARE(TransportStateInfo::summarize(entries, policy(VeyonCore::TlsCredentialPolicy::Auto, false)).withoutEncryptionSupport, 0);

		// all verified (or not known): nothing to show
		summary = TransportStateInfo::summarize({{TransportState::TlsVerified, false}, {TransportState::Unknown, false}},
												policy(VeyonCore::TlsCredentialPolicy::Never, true));
		QCOMPARE(summary.withoutVerifiedIdentity, 0);
		QCOMPARE(summary.refusingPasswords, 0);
		QVERIFY(TransportStateInfo::summaryText(summary).isEmpty());
		QVERIFY(TransportStateInfo::summarize({}, {}).withoutVerifiedIdentity == 0);
	}

	void summaryText()
	{
		QCOMPARE(TransportStateInfo::summaryText({3, 0}), QStringLiteral("3 computer(s) without verified identity"));
		QCOMPARE(TransportStateInfo::summaryText({3, 2}),
				 QStringLiteral("3 computer(s) without verified identity, 2 refuse logon passwords"));
		QCOMPARE(TransportStateInfo::summaryText({3, 0, 1}),
				 QStringLiteral("3 computer(s) without verified identity, 1 without encryption support"));
		QCOMPARE(TransportStateInfo::summaryText({3, 2, 1}),
				 QStringLiteral("3 computer(s) without verified identity, 2 refuse logon passwords, 1 without encryption "
								"support"));
		QVERIFY(TransportStateInfo::summaryText({0, 0}).isEmpty());
	}
};

QTEST_GUILESS_MAIN(MasterTransportStateTest)

#include "MasterTransportStateTest.moc"
