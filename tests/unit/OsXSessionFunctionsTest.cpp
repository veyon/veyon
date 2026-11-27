// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include "../../plugins/platform/common/PlatformSessionManager.h"
#include "OsXSessionFunctions.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"

#include <CoreGraphics/CGSession.h>
#include <Security/AuthSession.h>
#include <atomic>
#include <memory>
#include <thread>
#include <unistd.h>
#include <vector>

class OsXSessionFunctionsTest : public QObject
{
	Q_OBJECT
private:
	static QString run(const QString& program, const QStringList& arguments, const QByteArray& input = {})
	{
		QProcess process;
		process.start(program, arguments);
		if (input.isEmpty() == false)
		{
			process.write(input);
		}
		process.closeWriteChannel();
		process.waitForFinished(10000);
		return QString::fromUtf8(process.readAllStandardOutput());
	}

	OsXSessionFunctions m_functions;

private Q_SLOTS:
	void guiSessionsMatchScutil()
	{
		// /dev/console belongs to the user of the active GUI session
		if (QFileInfo(QStringLiteral("/dev/console")).ownerId() != getuid())
		{
			QSKIP("not running inside the console user's GUI session (e.g. SSH or CI)");
		}

		const auto output = run(QStringLiteral("/usr/sbin/scutil"), {}, "show State:/Users/ConsoleUser\n");
		QVERIFY(output.contains(QStringLiteral("SessionInfo")));

		// every kCGSSessionUserIDKey in scutil output has to be reported with the same flags
		QList<uint> uids;
		const auto uidMatches = QRegularExpression(QStringLiteral("kCGSSessionUserIDKey : (\\d+)")).globalMatch(output);
		auto it = uidMatches;
		while (it.hasNext())
		{
			uids.append(it.next().captured(1).toUInt());
		}
		const auto sessions = OsXSessionFunctions::guiSessions();
		QCOMPARE(sessions.size(), uids.size());
		QVERIFY(sessions.size() >= 1);
		for (int i = 0; i < sessions.size(); ++i)
		{
			QCOMPARE(uint(sessions[i].uid), uids[i]);
		}
		const bool onConsole = output.contains(QStringLiteral("kCGSSessionOnConsoleKey : TRUE"));
		const bool loginDone = output.contains(QStringLiteral("kCGSessionLoginDoneKey : TRUE"));
		QCOMPARE(sessions.constFirst().onConsole, onConsole);
		QCOMPARE(sessions.constFirst().loginDone, loginDone);
		// this test runs in the console user's session
		QCOMPARE(uint(sessions.constFirst().uid), uint(getuid()));
	}

	void hasUserMatchesConsoleUser()
	{
		// real run: this test runs inside the console user's GUI session
		const auto uid = run(QStringLiteral("/usr/bin/stat"), {QStringLiteral("-f"), QStringLiteral("%u"), QStringLiteral("/dev/console")}).trimmed();
		if (uid.toUInt() != getuid())
		{
			QSKIP("not running inside the console user's GUI session (e.g. SSH or CI)");
		}
		QVERIFY(m_functions.currentSessionHasUser());
	}

	void hasUserDecisionLogicOnly()
	{
		// LOGIC ONLY (synthetic CGSession dictionaries): the false branches need a process outside the GUI
		// session (ssh, no root here) and could not be run for real
		const auto makeSession = [](bool withUid, qint64 uid, bool withLoginDone, bool loginDone) {
			CFMutableDictionaryRef dictionary = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
			if (withUid)
			{
				const auto number = CFNumberCreate(nullptr, kCFNumberSInt64Type, &uid);
				CFDictionarySetValue(dictionary, kCGSessionUserIDKey, number);
				CFRelease(number);
			}
			if (withLoginDone)
			{
				CFDictionarySetValue(dictionary, kCGSessionLoginDoneKey, loginDone ? kCFBooleanTrue : kCFBooleanFalse);
			}
			return dictionary;
		};

		const auto check = [&](bool withUid, qint64 uid, bool withLoginDone, bool loginDone) {
			const auto dictionary = makeSession(withUid, uid, withLoginDone, loginDone);
			const bool result = OsXSessionFunctions::sessionDictionaryHasUser(dictionary);
			CFRelease(dictionary);
			return result;
		};

		QVERIFY(OsXSessionFunctions::sessionDictionaryHasUser(nullptr) == false);
		QVERIFY(check(true, 502, true, true));
		QVERIFY(check(true, 502, true, false) == false);  // login not done (login window)
		QVERIFY(check(true, 0, true, true) == false);	  // root
		QVERIFY(check(false, 0, true, true) == false);	  // no uid
		QVERIFY(check(true, 502, false, false) == false); // no login done key
	}

	void sessionTypeMatchesLaunchdSessionType()
	{
		// independent source: launchctl reports the session type of the calling process ("Aqua" = local GUI)
		const auto managerName = run(QStringLiteral("/bin/launchctl"), {QStringLiteral("managername")}).trimmed();
		QCOMPARE(managerName, QStringLiteral("Aqua"));
		QCOMPARE(m_functions.currentSessionType(), QStringLiteral("console"));
	}

	void sessionTypeDecisionLogicOnly()
	{
		// LOGIC ONLY (synthetic SessionGetInfo bits): "remote" and "tty" need a screen sharing / ssh session
		QCOMPARE(OsXSessionFunctions::sessionTypeFromAttributes(sessionHasGraphicAccess | sessionIsRemote | sessionHasTTY), QStringLiteral("remote"));
		QCOMPARE(OsXSessionFunctions::sessionTypeFromAttributes(0x6030), QStringLiteral("console")); // bits observed in this GUI session
		QCOMPARE(OsXSessionFunctions::sessionTypeFromAttributes(sessionHasTTY), QStringLiteral("tty"));
		QCOMPARE(OsXSessionFunctions::sessionTypeFromAttributes(sessionIsRemote), QStringLiteral("tty"));
		QCOMPARE(OsXSessionFunctions::sessionTypeFromAttributes(0), QStringLiteral("tty"));
		QVERIFY(OsXSessionFunctions::attributesHaveGraphicAccess(sessionHasGraphicAccess));
		QVERIFY(OsXSessionFunctions::attributesHaveGraphicAccess(sessionIsRemote) == false);
	}

	void clientAddressLogicOnly()
	{
		// LOGIC ONLY (synthetic utmpx host fields): remote logins need a second session
		char host[256];
		memset(host, 0, sizeof(host));
		QVERIFY(OsXSessionFunctions::clientAddressFromUtmpHost(host, sizeof(host)).isEmpty());
		strcpy(host, "192.168.1.20");
		QCOMPARE(OsXSessionFunctions::clientAddressFromUtmpHost(host, sizeof(host)), QStringLiteral("192.168.1.20"));
		// not NUL terminated: bounded by the field size
		memset(host, 'a', sizeof(host));
		QCOMPARE(OsXSessionFunctions::clientAddressFromUtmpHost(host, 4), QStringLiteral("aaaa"));
	}

	void hostNameMatchesScutil()
	{
		// independent source: the Bonjour local host name as configured in System Settings > Sharing
		const auto scutilName = run(QStringLiteral("/usr/sbin/scutil"), {QStringLiteral("--get"), QStringLiteral("LocalHostName")}).trimmed();
		if (scutilName.isEmpty())
		{
			QSKIP("LocalHostName not set");
		}
		QCOMPARE(m_functions.currentSessionHostName(), scutilName);
		// short name, never the network dependent "<name>.local" form of /bin/hostname
		QVERIFY(m_functions.currentSessionHostName().contains(QLatin1Char('.')) == false);
	}

	void environmentContainsGuiDomainVariable()
	{
		const QString name = QStringLiteral("VEYON_TEST_SESSION_VAR");
		const QString value = QStringLiteral("value-%1").arg(QCoreApplication::applicationPid());
		const auto cleanup = qScopeGuard([&]() {
			run(QStringLiteral("/bin/launchctl"), {QStringLiteral("unsetenv"), name});
		});

		// before: neither launchd nor the function know the variable
		QVERIFY(run(QStringLiteral("/bin/launchctl"), {QStringLiteral("getenv"), name}).trimmed().isEmpty());
		QVERIFY(m_functions.currentSessionEnvironmentVariables().contains(name) == false);

		run(QStringLiteral("/bin/launchctl"), {QStringLiteral("setenv"), name, value});
		// independent source: launchd itself
		QCOMPARE(run(QStringLiteral("/bin/launchctl"), {QStringLiteral("getenv"), name}).trimmed(), value);

		// (a) this process (started before the variable existed, so its own environment lacks it)
		QVERIFY(qEnvironmentVariableIsSet("VEYON_TEST_SESSION_VAR") == false);
		const auto environment = m_functions.currentSessionEnvironmentVariables();
		QCOMPARE(environment.value(name), value);
		QVERIFY(environment.contains(QStringLiteral("PATH")));
		QCOMPARE(environment.value(QStringLiteral("HOME")), QString::fromLocal8Bit(qgetenv("HOME")));

		// (b) a process with a completely cleared environment
		QProcess child;
		child.setProcessEnvironment(QProcessEnvironment());
		child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child-env")});
		QVERIFY(child.waitForFinished(20000));
		const auto childOutput = QString::fromUtf8(child.readAllStandardOutput());
		QVERIFY2(childOutput.contains(name + QLatin1Char('=') + value + QLatin1Char('\n')), qPrintable(childOutput + QString::fromUtf8(child.readAllStandardError())));

		// after unsetting, the domain no longer contributes the variable
		run(QStringLiteral("/bin/launchctl"), {QStringLiteral("unsetenv"), name});
		QVERIFY(m_functions.currentSessionEnvironmentVariables().contains(name) == false);
	}

	void launchctlEnvironmentParsingLogicOnly()
	{
		// LOGIC ONLY: format of `launchctl print gui/<uid>` as observed on macOS 27 and malformed variants
		const QByteArray output =
			"gui/502 = {\n\ttype = login\n\tenvironment = {\n\t\tA => 1\n\t\tB => x => y\n\t\tEMPTY => \n\t}\n\n"
			"\tservices = {\n\t\t  1 - com.example\n\t}\n\tenvironment = {\n\t\tNOT => taken\n\t}\n}\n";
		const auto environment = OsXSessionFunctions::parseLaunchctlEnvironment(output);
		QCOMPARE(environment.size(), 3);
		QCOMPARE(environment.value(QStringLiteral("A")), QStringLiteral("1"));
		QCOMPARE(environment.value(QStringLiteral("B")), QStringLiteral("x => y"));
		QVERIFY(environment.contains(QStringLiteral("EMPTY")));
		QVERIFY(OsXSessionFunctions::parseLaunchctlEnvironment("garbage").isEmpty());
		QVERIFY(OsXSessionFunctions::parseLaunchctlEnvironment({}).isEmpty());
	}

	void uptimeAndClientMatchWho()
	{
		// "who" lists the console login with its start time and, for remote logins, a host in parentheses
		const auto who = run(QStringLiteral("/usr/bin/who"), {}).split(QLatin1Char('\n'));
		QString consoleLine;
		for (const auto& line : who)
		{
			if (line.contains(QStringLiteral(" console ")))
			{
				consoleLine = line;
			}
		}
		QVERIFY2(consoleLine.isEmpty() == false, "no console login in who output");

		const auto uptime = m_functions.currentSessionUptime();
		QVERIFY(uptime > 0);

		// compare with the start time printed by who (minute resolution, current year)
		const auto match = QRegularExpression(QStringLiteral("console\\s+(\\w{3})\\s+(\\d+)\\s+(\\d+):(\\d+)")).match(consoleLine);
		QVERIFY(match.hasMatch());
		const auto start = QDateTime::currentDateTime().addSecs(-uptime);
		QCOMPARE(start.date().day(), match.captured(2).toInt());
		QCOMPARE(start.time().hour(), match.captured(3).toInt());
		QCOMPARE(start.time().minute(), match.captured(4).toInt());

		const bool whoHasHost = consoleLine.contains(QLatin1Char('('));
		QCOMPARE(m_functions.currentSessionClientAddress().isEmpty(), whoHasHost == false);
		QCOMPARE(m_functions.currentSessionClientName(), m_functions.currentSessionClientAddress());
	}

	void concurrentUptimeQueriesAreStable()
	{
		// MonitoringMode queries the session info from QtConcurrent threads; utmpx and getpwuid keep
		// static state, so unsynchronised scans used to fail sporadically
		std::atomic<int> failures{0};
		std::vector<std::thread> threads;
		for (int t = 0; t < 16; ++t)
		{
			threads.emplace_back([&failures]() {
				OsXSessionFunctions functions;
				for (int i = 0; i < 2000; ++i)
				{
					if (functions.currentSessionUptime() < 0)
					{
						++failures;
					}
				}
			});
		}
		for (auto& thread : threads)
		{
			thread.join();
		}
		QCOMPARE(failures.load(), 0);
	}


	void splitPreferencesKeyLogicOnly()
	{
		QString domain, key;
		QVERIFY(OsXSessionFunctions::splitPreferencesKey(QStringLiteral("NSGlobalDomain/AppleLocale"), domain, key));
		QCOMPARE(domain, QStringLiteral("NSGlobalDomain"));
		QCOMPARE(key, QStringLiteral("AppleLocale"));
		QVERIFY(OsXSessionFunctions::splitPreferencesKey(QStringLiteral("loginwindow/a/b"), domain, key));
		QCOMPARE(domain, QStringLiteral("loginwindow"));
		QCOMPARE(key, QStringLiteral("a/b"));
		QVERIFY(OsXSessionFunctions::splitPreferencesKey(QStringLiteral("plain"), domain, key) == false);
		QVERIFY(OsXSessionFunctions::splitPreferencesKey(QStringLiteral("/key"), domain, key) == false);
		QVERIFY(OsXSessionFunctions::splitPreferencesKey(QStringLiteral("domain/"), domain, key) == false);
	}

	void preferencesTypes()
	{
		// dot-less domain on purpose
		const QString domain = QStringLiteral("veyontestprefs");
		const QString plist = QDir::homePath() + QStringLiteral("/Library/Preferences/") + domain + QStringLiteral(".plist");
		const auto cleanup = qScopeGuard([&]() {
			run(QStringLiteral("/usr/bin/defaults"), {QStringLiteral("delete"), domain});
			QFile::remove(plist);
		});
		const auto defaults = [&](const QStringList& arguments) {
			return run(QStringLiteral("/usr/bin/defaults"), arguments).trimmed();
		};
		const auto write = [&](const QString& key, const QStringList& valueArguments) {
			defaults(QStringList{QStringLiteral("write"), domain, key} + valueArguments);
		};

		write(QStringLiteral("Int"), {QStringLiteral("-int"), QStringLiteral("42")});
		write(QStringLiteral("String"), {QStringLiteral("Alice")});
		write(QStringLiteral("Bool"), {QStringLiteral("-bool"), QStringLiteral("true")});
		write(QStringLiteral("Float"), {QStringLiteral("-float"), QStringLiteral("2.5")});
		write(QStringLiteral("Array"), {QStringLiteral("-array"), QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three")});
		write(QStringLiteral("Mixed"), {QStringLiteral("-array"), QStringLiteral("one"), QStringLiteral("-int"), QStringLiteral("2")});
		write(QStringLiteral("Date"), {QStringLiteral("-date"), QStringLiteral("2026-01-02 03:04:05 +0000")});
		write(QStringLiteral("Data"), {QStringLiteral("-data"), QStringLiteral("48656c6c6f00ff")});
		write(QStringLiteral("Dict"), {QStringLiteral("-dict"), QStringLiteral("k"), QStringLiteral("v")});

		const auto query = [&](const QString& key) {
			return m_functions.querySettingsValueInCurrentSession(domain + QLatin1Char('/') + key);
		};

		// every expectation is cross-checked against `defaults read`
		QCOMPARE(defaults({QStringLiteral("read"), domain, QStringLiteral("Int")}), QStringLiteral("42"));
		QCOMPARE(query(QStringLiteral("Int")).toInt(), 42);
		QCOMPARE(defaults({QStringLiteral("read"), domain, QStringLiteral("String")}), QStringLiteral("Alice"));
		QCOMPARE(query(QStringLiteral("String")).toString(), QStringLiteral("Alice"));
		QCOMPARE(defaults({QStringLiteral("read"), domain, QStringLiteral("Bool")}), QStringLiteral("1"));
		QCOMPARE(query(QStringLiteral("Bool")).toBool(), true);
		QCOMPARE(defaults({QStringLiteral("read"), domain, QStringLiteral("Float")}), QStringLiteral("2.5"));
		QCOMPARE(query(QStringLiteral("Float")).toDouble(), 2.5);

		const auto array = defaults({QStringLiteral("read"), domain, QStringLiteral("Array")});
		QVERIFY2(array.contains(QStringLiteral("one")) && array.contains(QStringLiteral("two")) && array.contains(QStringLiteral("three")), qPrintable(array));
		QCOMPARE(query(QStringLiteral("Array")).toStringList(), QStringList({QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three")}));
		const auto mixed = query(QStringLiteral("Mixed"));
		QCOMPARE(mixed.typeId(), int(QMetaType::QVariantList));
		QCOMPARE(mixed.toList().size(), 2);
		QCOMPARE(mixed.toList().at(1).toInt(), 2);

		QCOMPARE(defaults({QStringLiteral("read"), domain, QStringLiteral("Date")}), QStringLiteral("2026-01-02 03:04:05 +0000"));
		const auto date = query(QStringLiteral("Date")).toDateTime();
		QVERIFY(date.isValid());
		QCOMPARE(date.toUTC(), QDateTime(QDate(2026, 1, 2), QTime(3, 4, 5), QTimeZone::UTC));

		QVERIFY(defaults({QStringLiteral("read"), domain, QStringLiteral("Data")}).contains(QStringLiteral("bytes = 0x48656c6c6f00ff")));
		QCOMPARE(query(QStringLiteral("Data")).toByteArray(), QByteArray::fromHex("48656c6c6f00ff"));

		// dictionaries are not supported
		QVERIFY(defaults({QStringLiteral("read"), domain, QStringLiteral("Dict")}).contains(QStringLiteral("k")));
		QVERIFY(query(QStringLiteral("Dict")).isValid() == false);

		QVERIFY(query(QStringLiteral("NoSuchKey")).isNull());
	}

	void globalDomain()
	{
		// dot-less / global domains, compared with `defaults read -g`
		const auto locale = run(QStringLiteral("/usr/bin/defaults"), {QStringLiteral("read"), QStringLiteral("-g"), QStringLiteral("AppleLocale")}).trimmed();
		QVERIFY2(locale.isEmpty() == false, "AppleLocale not set");
		QCOMPARE(m_functions.querySettingsValueInCurrentSession(QStringLiteral("NSGlobalDomain/AppleLocale")).toString(), locale);
		QCOMPARE(m_functions.querySettingsValueInCurrentSession(QStringLiteral("-g/AppleLocale")).toString(), locale);

		const auto languages = run(QStringLiteral("/usr/bin/defaults"), {QStringLiteral("read"), QStringLiteral("-g"), QStringLiteral("AppleLanguages")});
		const auto languageList = m_functions.querySettingsValueInCurrentSession(QStringLiteral("NSGlobalDomain/AppleLanguages")).toStringList();
		QVERIFY(languageList.isEmpty() == false);
		for (const auto& language : languageList)
		{
			QVERIFY2(languages.contains(language), qPrintable(language));
		}

		// a regular app domain
		const auto tileSize = run(QStringLiteral("/usr/bin/defaults"), {QStringLiteral("read"), QStringLiteral("com.apple.dock"), QStringLiteral("tilesize")}).trimmed();
		if (tileSize.isEmpty() == false)
		{
			QCOMPARE(m_functions.querySettingsValueInCurrentSession(QStringLiteral("com.apple.dock/tilesize")).toInt(), tileSize.toInt());
		}
	}

	void plainKeyUsesQSettings()
	{
		QVERIFY(m_functions.querySettingsValueInCurrentSession(QStringLiteral("Veyon.Test.NoSuchPlainKey")).isNull());
	}

	void sessionIdWithoutSocketIsInvalid()
	{
		// nothing listens on a private path: Invalid (the real /var/run socket is not touched)
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		PlatformSessionManager::setServerNameForTesting(directory.filePath(QStringLiteral("s")));
		const auto cleanup = qScopeGuard([]() { PlatformSessionManager::setServerNameForTesting({}); });
		QCOMPARE(m_functions.currentSessionId(), PlatformSessionFunctions::InvalidSessionId);
	}

	void sessionIdFromSessionMap()
	{
		// real PlatformSessionManager server on a private socket, same open/close API as the service daemon.
		// The real /var/run socket (created by the root daemon) cannot be exercised without root.
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto socketPath = directory.filePath(QStringLiteral("s"));
		QVERIFY(socketPath.toUtf8().size() < 100);

		PlatformSessionManager::setServerNameForTesting(socketPath);
		VeyonCore::config().setMultiSessionModeEnabled(true);
		auto manager = std::make_unique<PlatformSessionManager>();
		const auto cleanup = qScopeGuard([&]() {
			manager.reset();
			VeyonCore::config().setMultiSessionModeEnabled(false);
			PlatformSessionManager::setServerNameForTesting({});
		});
		QCOMPARE(manager->mode(), PlatformSessionManager::Mode::Multi);
		QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(socketPath), 5000);

		const auto uid = QString::number(getuid());
		const auto childSessionId = [&]() {
			QProcess child;
			child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child-session-id"), socketPath});
			child.waitForFinished(20000);
			return QString::fromUtf8(child.readAllStandardOutput()).trimmed();
		};

		// uid not in the map
		QCOMPARE(m_functions.currentSessionId(), PlatformSessionFunctions::InvalidSessionId);
		QCOMPARE(childSessionId(), QString::number(PlatformSessionFunctions::InvalidSessionId));

		// another platform session takes id 0, ours gets 1 (so the result cannot be the default)
		QCOMPARE(manager->openSession(QStringLiteral("999999")), 0);
		QCOMPARE(manager->openSession(uid), 1);

		QCOMPARE(m_functions.currentSessionId(), 1);
		QCOMPARE(PlatformSessionManager::resolveSessionId(QStringLiteral("999999")), 0);
		QCOMPARE(PlatformSessionManager::resolveSessionId(QStringLiteral("4242424")), PlatformSessionFunctions::InvalidSessionId);

		// from another thread
		int threadResult = -99;
		std::thread thread([&]() {
			OsXSessionFunctions functions;
			threadResult = functions.currentSessionId();
		});
		thread.join();
		QCOMPARE(threadResult, 1);

		// from a separate process
		QCOMPARE(childSessionId(), QStringLiteral("1"));

		manager->closeSession(uid);
		QCOMPARE(m_functions.currentSessionId(), PlatformSessionFunctions::InvalidSessionId);
	}

	void serviceComponentUsesDefaultSession()
	{
		// separate process created as Service component: DefaultSessionId without any socket
		QProcess child;
		child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child-service-session-id")});
		QVERIFY(child.waitForFinished(20000));
		QCOMPARE(QString::fromUtf8(child.readAllStandardOutput()).trimmed(), QString::number(PlatformSessionFunctions::DefaultSessionId));
	}
};

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);

	// helper modes: the test starts itself as a child process (also with a cleared environment)
	const auto arguments = app.arguments();
	if (arguments.size() >= 2 && arguments.at(1).startsWith(QLatin1String("--child-")))
	{
		const auto mode = arguments.at(1);
		VeyonCore core(&app, mode == QLatin1String("--child-service-session-id") ? VeyonCore::Component::Service : VeyonCore::Component::CLI,
					   QStringLiteral("OsXSessionFunctionsTestChild"));
		OsXSessionFunctions functions;
		if (mode == QLatin1String("--child-env"))
		{
			const auto environment = functions.currentSessionEnvironmentVariables();
			for (auto it = environment.constBegin(); it != environment.constEnd(); ++it)
			{
				printf("%s=%s\n", qPrintable(it.key()), qPrintable(it.value()));
			}
		}
		else
		{
			if (arguments.size() >= 3)
			{
				PlatformSessionManager::setServerNameForTesting(arguments.at(2));
			}
			printf("%d\n", int(functions.currentSessionId()));
		}
		fflush(stdout);
		return 0;
	}

	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("OsXSessionFunctionsTest"));
	OsXSessionFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXSessionFunctionsTest.moc"
