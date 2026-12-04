// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include "MacOSServerLauncher.h"
#include "MacOSServerProcess.h"
#include "MacOSServiceCore.h"
#include "MacOSSessions.h"
#include "MacOSUserNative.h"
#include "VeyonCore.h"

#include <ApplicationServices/ApplicationServices.h>
#include <Security/AuthSession.h>
#include <csignal>
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <pwd.h>
#include <unistd.h>

namespace {

constexpr auto FakeServerArgument = "--fake-server";
constexpr auto CredentialsLine = "VEYONIPC1 veyon-ipc-0-0123abcd 0123456789abcdef\n";

QString selfPath()
{
	return QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
}

struct ParsedArguments
{
	uid_t userId;
	QList<QByteArray> serverArguments;
};

std::optional<ParsedArguments> parse(QList<QByteArray> values)
{
	std::vector<char*> argv;
	for (auto& value : values)
	{
		argv.push_back(value.data());
	}

	const auto result = MacOSServerLauncher::parseHelperArguments(int(argv.size()), argv.data());
	if (result.has_value() == false)
	{
		return std::nullopt;
	}

	ParsedArguments parsed{result->userId, {}};
	for (const auto argument : result->serverArguments)
	{
		parsed.serverArguments.append(QByteArray(argument));
	}
	return parsed;
}

}

class MacOSServerLauncherTest : public QObject
{
	Q_OBJECT
private:
	static bool rootTestsEnabled()
	{
		return geteuid() == 0 && qEnvironmentVariableIntValue("VEYON_TEST_ROOT") == 1;
	}

	static QMap<QString, QString> readReport(const QString& path)
	{
		QMap<QString, QString> report;
		QFile file(path);
		if (file.open(QFile::ReadOnly))
		{
			const auto lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
			for (const auto& line : lines)
			{
				report[line.section(QLatin1Char('='), 0, 0)] = line.section(QLatin1Char('='), 1);
			}
		}
		return report;
	}

private Q_SLOTS:
	void launchArguments()
	{
		QCOMPARE(MacOSServerLauncher::launchArguments(501, QStringLiteral("/Applications/Veyon/veyon-service"),
													  QStringLiteral("/Applications/Veyon/veyon-server")),
				 QStringList({QStringLiteral("asuser"), QStringLiteral("501"), QStringLiteral("/Applications/Veyon/veyon-service"),
							  QStringLiteral("--macos-session-server"), QStringLiteral("501"),
							  QStringLiteral("/Applications/Veyon/veyon-server")}));

		QCOMPARE(MacOSServerLauncher::launchArguments(502, QStringLiteral("/h"), QStringLiteral("/s"), {QStringLiteral("-x")}).mid(4),
				 QStringList({QStringLiteral("502"), QStringLiteral("/s"), QStringLiteral("-x")}));
	}

	void helperArguments()
	{
		const auto valid = parse({"veyon-service", "--macos-session-server", "501", "/usr/local/bin/veyon-server"});
		QVERIFY(valid.has_value());
		QCOMPARE(valid->userId, uid_t(501));
		QCOMPARE(valid->serverArguments, QList<QByteArray>({"/usr/local/bin/veyon-server"}));

		const auto withArguments = parse({"veyon-service", "--macos-session-server", "501", "/s", "-a", "b"});
		QVERIFY(withArguments.has_value());
		QCOMPARE(withArguments->serverArguments, QList<QByteArray>({"/s", "-a", "b"}));

		// never a server as root, only absolute server paths, strict numbers
		QVERIFY(parse({"veyon-service", "--macos-session-server", "0", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "501", "s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "501"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "-1", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "+501", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "501x", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "4294967295", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--macos-session-server", "", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service", "--other", "501", "/s"}).has_value() == false);
		QVERIFY(parse({"veyon-service"}).has_value() == false);
	}

	void processIdLine()
	{
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 1234\n"), pid_t(1234));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 1234"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 0\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 1\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 01234\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID -5\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 12 34\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID 99999999999\n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("VEYONPID \n"), pid_t(-1));
		QCOMPARE(MacOSServerLauncher::parseProcessIdLine("PID 1234\n"), pid_t(-1));
	}

	void processIdentity()
	{
		QVERIFY(MacOSServerLauncher::isProcessOf(getpid(), {selfPath()}));
		QVERIFY(MacOSServerLauncher::isProcessOf(getpid(), {QStringLiteral("/bin/ls")}) == false);
		QVERIFY(MacOSServerLauncher::isProcessOf(-1, {selfPath()}) == false);

		const auto startTime = MacOSServerLauncher::processStartTime(getpid());
		QVERIFY(startTime > 0);
		QCOMPARE(MacOSServerLauncher::processStartTime(getpid()), startTime);
		QVERIFY(MacOSServerLauncher::processStartTime(getppid()) <= startTime);
		QCOMPARE(MacOSServerLauncher::processStartTime(-1), quint64(0));
		bool ok = false;
		QCOMPARE(MacOSServerLauncher::processUserId(getpid(), &ok), geteuid());
		QVERIFY(ok);

		// the helper has to run as root
		QVERIFY(MacOSServerLauncher::isHelperProcess(getpid(), getpid(), selfPath()) == (geteuid() == 0 && getuid() == 0));
		QVERIFY(MacOSServerLauncher::isHelperProcess(getpid(), getppid(), selfPath()) == (geteuid() == 0 && getuid() == 0));
		QVERIFY(MacOSServerLauncher::isHelperProcess(getpid(), 12345678, selfPath()) == false);
		QVERIFY(MacOSServerLauncher::isHelperProcess(getpid(), getpid(), QStringLiteral("/bin/ls")) == false);
	}

	void helperRefusesToRunWithoutRoot()
	{
		if (geteuid() == 0)
		{
			QSKIP("runs as root");
		}

		QProcess helper;
		helper.start(selfPath(), {QStringLiteral("--macos-session-server"), QString::number(getuid()), QStringLiteral("/bin/sh")});
		QVERIFY(helper.waitForFinished());
		QCOMPARE(helper.exitCode(), int(MacOSServerLauncher::NotRoot));
		QVERIFY(helper.readAllStandardOutput().isEmpty());
	}

	void tlsHostKeyRefusal()
	{
		// the test binary has the ad-hoc signature of the linker (or none), so a debugger an administrator allows
		// could attach to it
		const auto ownRefusal = MacOSServerLauncher::tlsHostKeyRefusal({selfPath()});
		qInfo() << ownRefusal;
		QVERIFY(ownRefusal.startsWith(selfPath()));
		QVERIFY2(ownRefusal.contains(QLatin1String("ad-hoc signature")) ||
					 ownRefusal.contains(QLatin1String("no valid code signature")),
				 qPrintable(ownRefusal));

		QVERIFY(MacOSServerLauncher::tlsHostKeyRefusal({QStringLiteral("/nonexistent/veyon-server")})
					.contains(QLatin1String("SecStaticCodeCreateWithPath")));
	}

	void desiredSessions()
	{
		using GuiSession = MacOSServiceCore::GuiSession;
		const QList<GuiSession> sessions{
			{0, false, true},	 // login window
			{501, false, true},	 // switched away
			{502, true, true},	 // on the console
			{503, false, false}, // still logging in
			{504, false, true},
		};

		QCOMPARE(MacOSServiceCore::desiredSessions(sessions, false), QList<uid_t>({502}));
		QCOMPARE(MacOSServiceCore::desiredSessions(sessions, true), QList<uid_t>({501, 502, 504}));
		QCOMPARE(MacOSServiceCore::desiredSessions({{0, true, true}}, false), QList<uid_t>());
		QCOMPARE(MacOSServiceCore::desiredSessions({{502, true, false}}, false), QList<uid_t>());
		QCOMPARE(MacOSServiceCore::desiredSessions({{502, true, true}, {502, true, true}}, true), QList<uid_t>({502}));
	}

	void authenticationOfUnknownUserFails()
	{
		const auto password = Veyon::Crypto::SecureBuffer::fromByteArray(QByteArrayLiteral("password"));

		QElapsedTimer timer;
		timer.start();
		QCOMPARE(MacOSUserNative::verifyPassword(QStringLiteral("veyon-test-no-such-user-4711"), password),
				 MacOSUserNative::PasswordVerification::Failed);
		// as long as a failure caused by a wrong password
		QVERIFY(timer.elapsed() >= MacOSUserNative::FailedVerificationDelay - 10);

		QCOMPARE(MacOSUserNative::verifyPassword(QStringLiteral("bad:name"), password),
				 MacOSUserNative::PasswordVerification::Failed);
		QCOMPARE(MacOSUserNative::verifyPassword(QStringLiteral("DOMAIN\\user"), password),
				 MacOSUserNative::PasswordVerification::Failed);
		QCOMPARE(MacOSUserNative::verifyPassword(QStringLiteral("someone"), Veyon::Crypto::SecureBuffer{}),
				 MacOSUserNative::PasswordVerification::Failed);
	}

	void serviceAuthenticatorAnswersInContextThread()
	{
		using AuthenticationResult = ServiceIpcCommandHandler::AuthenticationResult;

		QObject context;
		std::optional<AuthenticationResult> result;
		MacOSServiceCore::authenticate(QStringLiteral("veyon-test-no-such-user-4711"),
									   Veyon::Crypto::SecureBuffer::fromByteArray(QByteArrayLiteral("password")),
									   &context, [&result, &context](AuthenticationResult value) {
			QCOMPARE(QThread::currentThread(), context.thread());
			result = value;
		});
		QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 15000);
		QCOMPARE(*result, AuthenticationResult::Failed);

		// no answer after the context is gone
		bool called = false;
		{
			QObject shortLivedContext;
			MacOSServiceCore::authenticate(QStringLiteral("veyon-test-no-such-user-4711"),
										   Veyon::Crypto::SecureBuffer::fromByteArray(QByteArrayLiteral("password")),
										   &shortLivedContext, [&called](AuthenticationResult) { called = true; });
		}
		QTest::qWait(MacOSUserNative::FailedVerificationDelay + 500);
		QVERIFY(called == false);
	}

	// needs root (sudo VEYON_TEST_ROOT=1) and a user logged in at the console: the complete launch chain through
	// launchctl asuser into the GUI login session, with this test binary as helper and as server
	void serverRunsInGuiSessionOfUser()
	{
		if (rootTestsEnabled() == false)
		{
			QSKIP("needs root and VEYON_TEST_ROOT=1");
		}

		const auto sessions = MacOSServiceCore::desiredSessions(MacOSSessions::guiSessions(), true);
		if (sessions.isEmpty())
		{
			QSKIP("no GUI login session");
		}
		const auto userId = sessions.first();
		const auto user = getpwuid(userId);
		QVERIFY(user != nullptr);
		const auto homeDirectory = QString::fromUtf8(user->pw_dir);
		const auto groupId = user->pw_gid;

		QTemporaryDir directory(QStringLiteral("/tmp/veyon-server-launcher-test-XXXXXX"));
		QVERIFY(directory.isValid());
		QCOMPARE(chown(QFile::encodeName(directory.path()).constData(), userId, gid_t(-1)), 0);
		const auto reportPath = directory.filePath(QStringLiteral("report"));

		// like veyon-service, which ignores SIGTERM (the helper restores the default action for the server)
		signal(SIGTERM, SIG_IGN);
		const auto restoreSignal = qScopeGuard([]() { signal(SIGTERM, SIG_DFL); });

		MacOSServerProcess process(userId, selfPath(), selfPath(), {QString::fromLatin1(FakeServerArgument), reportPath});
		QSignalSpy finishedSpy(&process, &MacOSServerProcess::finished);

		pid_t registeredProcessId = -1;
		process.start([&registeredProcessId](pid_t processId) -> std::optional<Veyon::Crypto::SecureBuffer> {
			registeredProcessId = processId;
			return Veyon::Crypto::SecureBuffer::fromByteArray(QByteArray(CredentialsLine));
		});

		QTRY_VERIFY_WITH_TIMEOUT(readReport(reportPath).contains(QStringLiteral("done")), 20000);
		QVERIFY(process.isRunning());

		const auto report = readReport(reportPath);
		qInfo() << "report of the server:" << report;
		QCOMPARE(report.value(QStringLiteral("pid")).toInt(), int(registeredProcessId));
		QCOMPARE(process.serverProcessId(), registeredProcessId);
		QCOMPARE(report.value(QStringLiteral("uid")).toUInt(), uint(userId));
		QCOMPARE(report.value(QStringLiteral("euid")).toUInt(), uint(userId));
		QCOMPARE(report.value(QStringLiteral("gid")).toUInt(), uint(groupId));
		QCOMPARE(report.value(QStringLiteral("credentials")), QString::fromLatin1(CredentialsLine).trimmed());
		QCOMPARE(report.value(QStringLiteral("graphicAccess")), QStringLiteral("1"));
		QCOMPARE(report.value(QStringLiteral("windowServerSession")), QStringLiteral("1"));
		QCOMPARE(report.value(QStringLiteral("home")), homeDirectory);
		QCOMPARE(report.value(QStringLiteral("sigterm")), QStringLiteral("default"));
		QCOMPARE(report.value(QStringLiteral("openDescriptors")), QStringLiteral("0,1,2"));
		if (report.contains(QStringLiteral("responsible")))
		{
			// disclaimed: the server is responsible for itself, not this test (veyon-service)
			QCOMPARE(report.value(QStringLiteral("responsible")).toInt(), int(registeredProcessId));
		}

		QElapsedTimer timer;
		timer.start();
		process.stop();
		QVERIFY(timer.elapsed() < MacOSServerProcess::DefaultTerminateTimeout);
		QVERIFY(process.isRunning() == false);
		QVERIFY(::kill(registeredProcessId, 0) != 0);
		QCOMPARE(finishedSpy.count(), 1);
	}

	void startIsCancelledWithoutCredentials()
	{
		if (rootTestsEnabled() == false)
		{
			QSKIP("needs root and VEYON_TEST_ROOT=1");
		}

		const auto sessions = MacOSServiceCore::desiredSessions(MacOSSessions::guiSessions(), true);
		if (sessions.isEmpty())
		{
			QSKIP("no GUI login session");
		}

		QTemporaryDir directory;
		const auto reportPath = directory.filePath(QStringLiteral("report"));

		MacOSServerProcess process(sessions.first(), selfPath(), selfPath(), {QString::fromLatin1(FakeServerArgument), reportPath});
		QSignalSpy finishedSpy(&process, &MacOSServerProcess::finished);
		process.start([](pid_t) -> std::optional<Veyon::Crypto::SecureBuffer> { return std::nullopt; });

		QVERIFY(finishedSpy.wait(20000));
		QVERIFY(process.isRunning() == false);
		QVERIFY(QFile::exists(reportPath) == false);
	}
};



// stands in for veyon-server: reports its identity and environment to the file given as argument, then waits
// for SIGTERM
static int fakeServer(const char* reportPath)
{
	// before anything else could open a file
	QStringList openDescriptors;
	for (int fd = 0; fd < 256; ++fd)
	{
		if (fcntl(fd, F_GETFD) != -1)
		{
			openDescriptors.append(QString::number(fd));
		}
	}

	char line[256] = {0};
	size_t length = 0;
	while (length < sizeof(line) - 1)
	{
		char character = 0;
		if (read(STDIN_FILENO, &character, 1) != 1 || character == '\n')
		{
			break;
		}
		line[length++] = character;
	}

	SecuritySessionId securitySessionId = 0;
	SessionAttributeBits sessionAttributes = 0;
	const auto graphicAccess = SessionGetInfo(callerSecuritySession, &securitySessionId, &sessionAttributes) == errSecSuccess &&
		(sessionAttributes & sessionHasGraphicAccess);

	const auto session = CGSessionCopyCurrentDictionary();
	if (session)
	{
		CFRelease(session);
	}

	struct sigaction action{};
	sigaction(SIGTERM, nullptr, &action);

	const auto file = fopen(reportPath, "w");
	if (file == nullptr)
	{
		return 1;
	}

	fprintf(file, "pid=%d\nuid=%u\neuid=%u\ngid=%u\ncredentials=%s\ngraphicAccess=%d\nwindowServerSession=%d\n",
			int(getpid()), getuid(), geteuid(), getgid(), line, graphicAccess ? 1 : 0, session ? 1 : 0);
	fprintf(file, "home=%s\nsigterm=%s\nopenDescriptors=%s\n", getenv("HOME") ? getenv("HOME") : "",
			action.sa_handler == SIG_DFL ? "default" : "changed", openDescriptors.join(QLatin1Char(',')).toUtf8().constData());

	using ResponsiblePidFunction = pid_t (*)(pid_t);
	if (const auto responsiblePid = reinterpret_cast<ResponsiblePidFunction>(dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid")))
	{
		fprintf(file, "responsible=%d\n", int(responsiblePid(getpid())));
	}
	fprintf(file, "done=1\n");
	fclose(file);

	for (;;)
	{
		pause();
	}
}



int main(int argc, char** argv)
{
	if (MacOSServerLauncher::isHelperInvocation(argc, argv))
	{
		return MacOSServerLauncher::runHelper(argc, argv);
	}

	if (argc == 3 && qstrcmp(argv[1], FakeServerArgument) == 0)
	{
		return fakeServer(argv[2]);
	}

	QCoreApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("MacOSServerLauncherTest"),
				   VeyonCore::minimalInitialization());
	MacOSServerLauncherTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "MacOSServerLauncherTest.moc"
