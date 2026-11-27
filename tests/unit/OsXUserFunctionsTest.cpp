// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QtTest>

#include "OsXCoreNative.h"
#include "OsXUserFunctions.h"
#include "OsXUserNative.h"
#include "VeyonCore.h"

#include <cerrno>
#include <termios.h>
#include <unistd.h>

// Every failed password verification against an existing account counts against its password policy
// (failedLoginCount, possibly lockout). The automatic tests therefore never verify a password of an existing
// account: they use names without a user record, input that is rejected before OpenDirectory is asked, or the
// lookup-only functions. The success path only runs by hand with the password on stdin
// (VEYON_TEST_AUTH_PASSWORD_ON_STDIN=1, see authenticateCurrentUserWithPasswordFromStdin), a single wrong
// password for the current user only with VEYON_TEST_AUTH_WRONG_PASSWORD=1 (see
// failedAuthenticationTakesMinimumDuration).
class OsXUserFunctionsTest : public QObject
{
	Q_OBJECT
private:
	static QString run(const QString& program, const QStringList& arguments, int* exitCode = nullptr)
	{
		QProcess process;
		process.start(program, arguments);
		process.waitForFinished(10000);
		if (exitCode)
		{
			*exitCode = process.exitCode();
		}
		return QString::fromUtf8(process.readAllStandardOutput());
	}

	static QStringList sorted(QStringList list)
	{
		list.removeDuplicates();
		list.sort();
		return list;
	}

	static QStringList lines(const QString& output)
	{
		return output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
	}

	static QStringList idGroupNames(const QString& user)
	{
		return sorted(run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-Gn"), user}).split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts));
	}

	static QStringList dsclGroups(const QString& node)
	{
		return sorted(lines(run(QStringLiteral("/usr/bin/dscl"), {node, QStringLiteral("-list"), QStringLiteral("/Groups")})));
	}

	static CryptoCore::SecureArray secure(const QByteArray& data)
	{
		return CryptoCore::SecureArray(data);
	}

	static QString loginName()
	{
		return run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-un")}).trimmed();
	}

	static QString scutilGet(const char* key)
	{
		return run(QStringLiteral("/usr/sbin/scutil"), {QStringLiteral("--get"), QString::fromLatin1(key)}).trimmed();
	}

	static constexpr auto NoSuchUser = "io-veyon-test-no-such-user";

	// failed authentications take OsXUserNative::FailedAuthenticationDelay in production, too long for
	// the many rejected requests of this test
	static constexpr int TestFailedAuthenticationDelay = 50;
	static constexpr int MeasuredFailedAuthenticationDelay = 700;

	OsXUserFunctions m_functions;

private Q_SLOTS:
	void initTestCase()
	{
		QCOMPARE(OsXUserNative::failedAuthenticationDelay(), OsXUserNative::FailedAuthenticationDelay);
		QCOMPARE(OsXUserNative::FailedAuthenticationDelay, 250);
		QVERIFY(OsXUserNative::AuthenticationClock::is_steady);
	}

	void init()
	{
		OsXUserNative::setFailedAuthenticationDelay(TestFailedAuthenticationDelay);
	}

	void cleanupTestCase()
	{
		OsXUserNative::setFailedAuthenticationDelay(OsXUserNative::FailedAuthenticationDelay);
	}

	void loginNameMatchesId()
	{
		const auto expected = loginName();
		QVERIFY(expected.isEmpty() == false);
		QCOMPARE(m_functions.queryCurrentUserProperty(PlatformUserFunctions::UserProperty::LoginName), expected);
	}

	void loginNameIgnoresUserEnvironmentVariable()
	{
		const auto saved = qgetenv("USER");
		qputenv("USER", "root");
		const auto name = m_functions.queryCurrentUserProperty(PlatformUserFunctions::UserProperty::LoginName);
		qputenv("USER", saved);
		QCOMPARE(name, loginName());
	}

	void fullNameMatchesId()
	{
		const auto expected = run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-F")}).trimmed();
		QCOMPARE(m_functions.queryCurrentUserProperty(PlatformUserFunctions::UserProperty::FullName), expected);
		QCOMPARE(m_functions.queryCurrentUserProperty(PlatformUserFunctions::UserProperty::None), QString());
	}

	void ignoredGroups()
	{
		for (const auto* group : {"staff", "admin", "wheel", "everyone", "localaccounts", "com.apple.access_ssh"})
		{
			QVERIFY2(OsXUserFunctions::isIgnoredGroup(QString::fromLatin1(group)) == false, group);
		}
		for (const auto* group : {"", "_www", "_spotlight", "daemon", "kmem", "tty", "nobody", "nogroup"})
		{
			QVERIFY2(OsXUserFunctions::isIgnoredGroup(QString::fromLatin1(group)), group);
		}
	}

	void localUserGroupsMatchDsclLocalNode()
	{
		auto expected = dsclGroups(QStringLiteral("."));
		expected.removeIf(OsXUserFunctions::isIgnoredGroup);
		QVERIFY(expected.contains(QStringLiteral("staff")));

		const auto groups = m_functions.userGroups(false);
		QCOMPARE(groups.size(), sorted(groups).size()); // no duplicates
		QCOMPARE(sorted(groups), expected);
	}

	void domainUserGroupsMatchDsclSearchPolicy()
	{
		// local + bound directories; this Mac is not bound, so the result equals the local one here
		auto expected = dsclGroups(QStringLiteral("/Search"));
		expected.removeIf(OsXUserFunctions::isIgnoredGroup);

		const auto groups = m_functions.userGroups(true);
		QCOMPARE(groups.size(), sorted(groups).size());
		QCOMPARE(sorted(groups), expected);
	}

	void groupsOfUserMatchId_data()
	{
		QTest::addColumn<QString>("user");
		QTest::newRow("current user") << loginName();
		QTest::newRow("root") << QStringLiteral("root");
	}

	void groupsOfUserMatchId()
	{
		QFETCH(QString, user);
		const auto expected = idGroupNames(user);
		QVERIFY(expected.size() > 1);

		auto expectedLocal = expected;
		const auto localGroups = dsclGroups(QStringLiteral("."));
		expectedLocal.removeIf([&](const QString& group) { return localGroups.contains(group) == false; });

		QCOMPARE(sorted(m_functions.groupsOfUser(user, true)), expected);
		QCOMPARE(sorted(m_functions.groupsOfUser(user, false)), expectedLocal);

		// like authenticate(): no domain prefix is accepted, not even an empty one or the name of this computer,
		// since access control treats such a name as a different user
		const auto localHostName = scutilGet("LocalHostName");
		QVERIFY(localHostName.isEmpty() == false);
		for (const auto queryDomainGroups : {true, false})
		{
			QCOMPARE(m_functions.groupsOfUser(QStringLiteral("\\") + user, queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(localHostName + QStringLiteral("\\") + user, queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(localHostName.toUpper() + QStringLiteral("\\") + user, queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(localHostName + QStringLiteral(".local\\") + user, queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(QStringLiteral("SOMEDOMAIN\\") + user, queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(user + QStringLiteral("\\"), queryDomainGroups), QStringList());
			QCOMPARE(m_functions.groupsOfUser(QStringLiteral("\\\\") + user, queryDomainGroups), QStringList());
		}
	}

	void groupMembershipBufferGrows_data()
	{
		QTest::addColumn<int>("initialSize");
		QTest::newRow("1") << 1;
		QTest::newRow("2") << 2;
		QTest::newRow("3") << 3;
		QTest::newRow("default") << 64;
	}

	void groupMembershipBufferGrows()
	{
		QFETCH(int, initialSize);
		const auto expected = idGroupNames(loginName());
		QVERIFY(expected.size() > 3); // the small buffers really have to grow
		QCOMPARE(sorted(OsXUserFunctions::groupMembershipsOf(loginName().toUtf8(), size_t(initialSize))), expected);
	}

	void groupsOfUserRequireAccountName()
	{
		// the system also finds an account by a differently cased name or by its full name; access control
		// treats those as different users, so they must not get the groups of the account
		const auto user = loginName();
		QStringList variants{QStringLiteral("ROOT"), QStringLiteral("Root"), user.toUpper(),
							 run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-F")}).trimmed()};
		variants.removeAll(user);
		variants.removeAll(QString());
		for (const auto& variant : std::as_const(variants))
		{
			QCOMPARE(m_functions.groupsOfUser(variant, true), QStringList());
			QCOMPARE(m_functions.groupsOfUser(variant, false), QStringList());
			QCOMPARE(OsXUserFunctions::groupMembershipsOf(variant.toUtf8(), 64), QStringList());
		}
		QVERIFY(OsXUserFunctions::groupMembershipsOf(user.toUtf8(), 64).isEmpty() == false);
	}

	void groupsOfUnknownUserAreEmpty()
	{
		QCOMPARE(m_functions.groupsOfUser(QString::fromLatin1(NoSuchUser), false), QStringList());
		QCOMPARE(m_functions.groupsOfUser(QString(), true), QStringList());
	}

	void groupSecurityIdentifierMatchesDscl_data()
	{
		QTest::addColumn<QString>("group");
		QTest::newRow("staff") << QStringLiteral("staff");
		QTest::newRow("admin") << QStringLiteral("admin");
		QTest::newRow("wheel") << QStringLiteral("wheel");
	}

	void groupSecurityIdentifierMatchesDscl()
	{
		QFETCH(QString, group);
		const auto output = run(QStringLiteral("/usr/bin/dscl"), {QStringLiteral("."), QStringLiteral("-read"), QStringLiteral("/Groups/") + group, QStringLiteral("PrimaryGroupID")});
		const auto match = QRegularExpression(QStringLiteral("PrimaryGroupID: (\\d+)")).match(output);
		QVERIFY(match.hasMatch());
		QCOMPARE(m_functions.userGroupSecurityIdentifier(group), match.captured(1));
	}

	void groupSecurityIdentifierOfUnknownGroupIsEmpty()
	{
		QCOMPARE(m_functions.userGroupSecurityIdentifier(QStringLiteral("io-veyon-test-no-such-group")), QString());
	}

	void localHostNamesMatchScutilAndHostname()
	{
		const auto names = OsXUserFunctions::localHostNames();
		const auto localHostName = scutilGet("LocalHostName");
		const auto computerName = scutilGet("ComputerName");
		const auto shortHostName = run(QStringLiteral("/bin/hostname"), {QStringLiteral("-s")}).trimmed();
		QVERIFY(localHostName.isEmpty() == false && computerName.isEmpty() == false && shortHostName.isEmpty() == false);
		QVERIFY2(names.contains(localHostName), qPrintable(names.join(QLatin1Char('|'))));
		QVERIFY(names.contains(localHostName + QStringLiteral(".local")));
		QVERIFY(names.contains(computerName));
		QVERIFY(names.contains(shortHostName));
	}

	void canonicalUserNameLookup()
	{
		// lookup only, no password is verified
		const auto user = loginName();
		QVERIFY(OsXUserNative::isCanonicalUserName(user));
		QVERIFY(OsXUserNative::isCanonicalUserName(QStringLiteral("root")));
		QVERIFY(OsXUserNative::isCanonicalUserName(user.toUpper()) == false);
		QVERIFY(OsXUserNative::isCanonicalUserName(QStringLiteral("ROOT")) == false);
		const auto fullName = run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-F")}).trimmed();
		QVERIFY(fullName != user);
		QVERIFY(OsXUserNative::isCanonicalUserName(fullName) == false);
		QVERIFY(OsXUserNative::isCanonicalUserName(QString::fromLatin1(NoSuchUser)) == false);
		QVERIFY(OsXUserNative::isCanonicalUserName(QString()) == false);

		// other record names (e.g. the Apple ID alias) resolve to the record but are not its short name
		const auto recordNames = run(QStringLiteral("/usr/bin/dscl"), {QStringLiteral("."), QStringLiteral("-read"), QStringLiteral("/Users/") + user, QStringLiteral("RecordName")})
									 .section(QLatin1Char(':'), 1)
									 .split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
		QVERIFY(recordNames.contains(user));
		for (const auto& alias : recordNames)
		{
			if (alias != user)
			{
				QVERIFY2(OsXUserNative::isCanonicalUserName(alias) == false, qPrintable(alias));
			}
		}
	}

	void serviceAccessDecision()
	{
		QVERIFY(OsXUserNative::isServiceAccessAllowed(ENOENT, 0));
		QVERIFY(OsXUserNative::isServiceAccessAllowed(0, 1));
		QVERIFY(OsXUserNative::isServiceAccessAllowed(0, 0) == false);
		QVERIFY(OsXUserNative::isServiceAccessAllowed(EIO, 1) == false);
		QVERIFY(OsXUserNative::isServiceAccessAllowed(EINVAL, 1) == false);
	}

	void serviceAccessOfCurrentUserMatchesDscl_data()
	{
		QTest::addColumn<QString>("service");
		QTest::newRow("loginwindow") << QStringLiteral("loginwindow");
		QTest::newRow("ssh") << QStringLiteral("ssh");
		QTest::newRow("screensharing") << QStringLiteral("screensharing");
		QTest::newRow("io-veyon-no-such-service") << QStringLiteral("io-veyon-no-such-service");
	}

	void serviceAccessOfCurrentUserMatchesDscl()
	{
		QFETCH(QString, service);
		const auto user = loginName();
		const auto group = QStringLiteral("com.apple.access_") + service;

		int all = -1;
		run(QStringLiteral("/usr/bin/dscl"), {QStringLiteral("."), QStringLiteral("-read"), QStringLiteral("/Groups/com.apple.access_all_services")}, &all);
		QVERIFY2(all != 0, "com.apple.access_all_services exists, expected values below do not cover it");

		int exists = -1;
		run(QStringLiteral("/usr/bin/dscl"), {QStringLiteral("."), QStringLiteral("-read"), QStringLiteral("/Groups/") + group}, &exists);

		int isMember = -1;
		const auto result = OsXUserNative::checkServiceMembership(user, service.toUtf8().constData(), &isMember);
		if (exists != 0)
		{
			QCOMPARE(result, ENOENT);
			QVERIFY(OsXUserNative::isServiceAccessAllowed(result, isMember));
		}
		else
		{
			const auto member = run(QStringLiteral("/usr/bin/dsmemberutil"),
									{QStringLiteral("checkmembership"), QStringLiteral("-U"), user, QStringLiteral("-G"), group})
									.trimmed();
			QCOMPARE(result, 0);
			QCOMPARE(isMember, member == QStringLiteral("user is a member of the group") ? 1 : 0);
			QCOMPARE(OsXUserNative::isServiceAccessAllowed(result, isMember), isMember == 1);
		}
	}

	void deadline()
	{
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(OsXUserNative::runWithDeadline(200, []() { ::usleep(2000 * 1000); return true; }), false);
		QVERIFY(timer.elapsed() < 1500);

		QCOMPARE(OsXUserNative::runWithDeadline(5000, []() { return true; }), true);
		QCOMPARE(OsXUserNative::runWithDeadline(5000, []() { return false; }), false);
	}

	void anyUserLoggedOnMatchesConsoleOwner()
	{
		// independent source: owner of /dev/console is root while loginwindow shows the login screen
		const auto consoleOwner = run(QStringLiteral("/usr/bin/stat"), {QStringLiteral("-f"), QStringLiteral("%Su"), QStringLiteral("/dev/console")}).trimmed();
		QVERIFY(consoleOwner.isEmpty() == false);
		const bool expected = consoleOwner != QStringLiteral("root");
		QCOMPARE(m_functions.isAnyUserLoggedOn(), expected);
	}

	void logonIsNotSupported()
	{
		QCOMPARE(m_functions.prepareLogon(QString::fromLatin1(NoSuchUser), secure("x")), false);
		QCOMPARE(m_functions.performLogon(QString::fromLatin1(NoSuchUser), secure("x")), false);
	}

	void logoffEventConstruction()
	{
		// logoff() itself would log out this session; only the event construction is verified
		QVERIFY(OsXCoreNative::sendLoginWindowEvent(OsXCoreNative::PowerAction::LogOut, true));
	}

	void logoffFailsWithoutAutomationGrant()
	{
		const auto permission = OsXCoreNative::loginWindowEventPermission(OsXCoreNative::PowerAction::LogOut);
		if (permission == 0)
		{
			QSKIP("this process may send the logout event to loginwindow - not testing a path that logs out");
		}
		// without the grant the request is refused before anything is sent
		QCOMPARE(OsXUserFunctions::requestLogoff(), false);
	}

	void authenticateRejectsInvalidInput_data()
	{
		QTest::addColumn<QString>("user");
		QTest::addColumn<QByteArray>("password");
		QTest::newRow("empty user") << QString() << QByteArray("password");
		QTest::newRow("domain only") << QStringLiteral("DOMAIN\\") << QByteArray("password");
		QTest::newRow("empty password, unknown user") << QString::fromLatin1(NoSuchUser) << QByteArray();
		QTest::newRow("empty password, current user") << loginName() << QByteArray();
		QTest::newRow("unknown user") << QString::fromLatin1(NoSuchUser) << QByteArray("password");
		QTest::newRow("unknown user with foreign domain") << QStringLiteral("DOMAIN\\") + QString::fromLatin1(NoSuchUser) << QByteArray("password");
		QTest::newRow("unknown user with local domain") << scutilGet("LocalHostName") + QStringLiteral("\\") + QString::fromLatin1(NoSuchUser) << QByteArray("password");
		QTest::newRow("nested domain") << QStringLiteral("\\\\") + QString::fromLatin1(NoSuchUser) << QByteArray("password");
		// no domain prefix is accepted, see authenticateCurrentUserWithPasswordFromStdin for the correct password
		QTest::newRow("current user with empty domain") << QStringLiteral("\\") + loginName() << QByteArray("password");
		QTest::newRow("current user with local domain") << scutilGet("LocalHostName") + QStringLiteral("\\") + loginName() << QByteArray("password");
		QTest::newRow("unicode user") << QStringLiteral("io-veyon-test-ünïçødé-用户-\U0001F600") << QByteArray("p\xc3\xa4ss\xe2\x82\xac");
		QTest::newRow("long user") << QString(10000, QLatin1Char('a')) << QByteArray("password");
		QTest::newRow("long password") << QString::fromLatin1(NoSuchUser) << QByteArray(1024 * 1024, 'x');
		QTest::newRow("binary password") << QString::fromLatin1(NoSuchUser) << QByteArray("\x00\xff\xfe\x01", 4);
		QTest::newRow("control character in user") << QStringLiteral("root\n") << QByteArray("password");
		QTest::newRow("colon in user") << QStringLiteral("root:0") << QByteArray("password");
		QTest::newRow("slash in user") << QStringLiteral("/Users/root") << QByteArray("password");
		QTest::newRow("path traversal") << QStringLiteral("../root") << QByteArray("password");
	}

	void authenticateRejectsInvalidInput()
	{
		QFETCH(QString, user);
		QFETCH(QByteArray, password);
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(m_functions.authenticate(user, secure(password)), false);
		QVERIFY(timer.elapsed() >= TestFailedAuthenticationDelay);
		QVERIFY(timer.elapsed() < OsXUserNative::AuthenticationTimeout + 1000);
	}

	void failedAuthenticationTakesMinimumDuration_data()
	{
		QTest::addColumn<QString>("user");
		QTest::addColumn<QByteArray>("password");
		QTest::addColumn<bool>("wrongPasswordOfExistingAccount");
		// refused by authenticate() itself, by verifyPassword() before OpenDirectory is asked and by the lookup
		QTest::newRow("empty user") << QString() << QByteArray("password") << false;
		QTest::newRow("domain prefix") << QStringLiteral("\\") + loginName() << QByteArray("password") << false;
		QTest::newRow("invalid user name") << QStringLiteral("root:0") << QByteArray("password") << false;
		QTest::newRow("empty password") << loginName() << QByteArray() << false;
		QTest::newRow("password is not UTF-8") << QString::fromLatin1(NoSuchUser) << QByteArray("\xff\xfe") << false;
		QTest::newRow("unknown user") << QString::fromLatin1(NoSuchUser) << QByteArray("password") << false;
		QTest::newRow("alias of root") << QStringLiteral("ROOT") << QByteArray("password") << false;
		QTest::newRow("current user, wrong password") << loginName() << QByteArray("io-veyon-test-wrong-password") << true;
	}

	void failedAuthenticationTakesMinimumDuration()
	{
		QFETCH(QString, user);
		QFETCH(QByteArray, password);
		QFETCH(bool, wrongPasswordOfExistingAccount);
		if (wrongPasswordOfExistingAccount && qEnvironmentVariableIntValue("VEYON_TEST_AUTH_WRONG_PASSWORD") != 1)
		{
			QSKIP("counts as a failed login of the current user (password policy); set VEYON_TEST_AUTH_WRONG_PASSWORD=1");
		}

		OsXUserNative::setFailedAuthenticationDelay(MeasuredFailedAuthenticationDelay);
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(m_functions.authenticate(user, secure(password)), false);
		const auto elapsed = timer.elapsed();
		QVERIFY2(elapsed >= MeasuredFailedAuthenticationDelay, qPrintable(QString::number(elapsed)));
		QVERIFY(elapsed < OsXUserNative::AuthenticationTimeout + 1000);
	}

	void failedAuthenticationTakesMinimumDurationAfterDeadline()
	{
		// a deadline shorter than the minimum duration: the answer still takes the minimum duration
		OsXUserNative::setFailedAuthenticationDelay(MeasuredFailedAuthenticationDelay);
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(OsXUserNative::verifyPassword(QString::fromLatin1(NoSuchUser), secure("password"), 0), false);
		QVERIFY(timer.elapsed() >= MeasuredFailedAuthenticationDelay);
	}

	void failedAuthenticationDelayCanBeDisabled()
	{
		for (const auto delay : {0, -1})
		{
			OsXUserNative::setFailedAuthenticationDelay(delay);
			QElapsedTimer timer;
			timer.start();
			QCOMPARE(m_functions.authenticate(QString(), secure("password")), false);
			QVERIFY(timer.elapsed() < MeasuredFailedAuthenticationDelay);
		}
	}

	void authenticateCurrentUserWithPasswordFromStdin()
	{
		if (qEnvironmentVariableIntValue("VEYON_TEST_AUTH_PASSWORD_ON_STDIN") != 1)
		{
			QSKIP("needs the password of the current user on stdin; set VEYON_TEST_AUTH_PASSWORD_ON_STDIN=1");
		}

		// one line from stdin (never argv or environment), no echo on a terminal, kept in a SecureArray only
		const bool terminal = ::isatty(STDIN_FILENO);
		termios savedAttributes{};
		if (terminal && ::tcgetattr(STDIN_FILENO, &savedAttributes) == 0)
		{
			auto attributes = savedAttributes;
			attributes.c_lflag &= ~tcflag_t(ECHO);
			::tcsetattr(STDIN_FILENO, TCSAFLUSH, &attributes);
			::fprintf(stderr, "password of %s: ", qPrintable(loginName()));
		}

		CryptoCore::SecureArray password;
		char character = 0;
		while (::read(STDIN_FILENO, &character, 1) == 1 && character != '\n')
		{
			if (character != '\r')
			{
				password.resize(password.size() + 1);
				password.data()[password.size() - 1] = character;
			}
		}
		character = 0;

		if (terminal)
		{
			::tcsetattr(STDIN_FILENO, TCSAFLUSH, &savedAttributes);
			::fprintf(stderr, "\n");
		}

		QVERIFY(password.isEmpty() == false);
		const auto authenticated = m_functions.authenticate(loginName(), password);
		// access control compares the authenticated name as a string, so a name with a domain prefix is refused
		// even with the correct password (before the password is checked)
		const auto authenticatedWithEmptyDomain = m_functions.authenticate(QStringLiteral("\\") + loginName(), password);
		const auto authenticatedWithLocalDomain =
			m_functions.authenticate(scutilGet("LocalHostName") + QStringLiteral("\\") + loginName(), password);
		password.fill(0);
		QVERIFY(authenticated);
		QCOMPARE(authenticatedWithEmptyDomain, false);
		QCOMPARE(authenticatedWithLocalDomain, false);
	}
};

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("OsXUserFunctionsTest"));
	OsXUserFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXUserFunctionsTest.moc"
