// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include "../common/PlatformSessionManager.h"
#include "ConfigurationManager.h"
#include "OsXLaunchd.h"
#include "OsXServiceCore.h"
#include "OsXServiceFunctions.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"

#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

// every launchd job of this test runs under one of these FIXED labels (enable/disable overrides stay in
// "launchctl print-disabled" forever, so random labels would accumulate)
static const auto ServiceLabel = QStringLiteral("io.veyon.test.OsXServiceFunctionsTest");
static const auto PidCheckLabel = QStringLiteral("io.veyon.test.OsXLaunchdPidCheck");
static const auto UserDomainLabel = QStringLiteral("io.veyon.test.OsXLaunchdUserDomain");
static const auto CoreLabel = QStringLiteral("io.veyon.test.OsXServiceCoreTest");
static const auto RunAsServiceLabel = QStringLiteral("io.veyon.test.OsXServiceRunAsServiceTest");
static const auto BootoutLabelA = QStringLiteral("io.veyon.test.OsXServiceCoreBootoutA");
static const auto BootoutLabelB = QStringLiteral("io.veyon.test.OsXServiceCoreBootoutB");
static const auto SystemLabel = QStringLiteral("io.veyon.test.OsXServiceFunctionsTest.system");
static const auto ServiceChildArgument = QStringLiteral("--service-child");
static const auto IgnoreSigtermArgument = "--ignore-sigterm";
static const auto SessionMapServerArgument = QStringLiteral("--session-map-server");
static const auto SessionMapLookupArgument = QStringLiteral("--session-map-lookup");
static const auto ChildApplicationName = QStringLiteral("OsXServiceFunctionsTestChild");
static const auto RootTestDirectory = QStringLiteral("/Library/Application Support/io.veyon.test.OsXServiceFunctionsTest");
static const auto SessionMapSocket = QStringLiteral("/var/run/io.veyon.VeyonSessionManager");

// "launchctl print" outputs captured on macOS 27.2.1 (gui domain, plist path and label replaced, nothing else changed)
static const char* PrintRunning =
	"gui/502/io.veyon.veyon-server = {\n"
	"\tactive count = 1\n"
	"\tpath = /Library/Application Support/Veyon/io.veyon.veyon-server.plist\n"
	"\ttype = LaunchAgent\n"
	"\tstate = running\n"
	"\n"
	"\tprogram = /bin/sleep\n"
	"\targuments = {\n"
	"\t\t/bin/sleep\n"
	"\t\t600\n"
	"\t}\n"
	"\n"
	"\tinherited environment = {\n"
	"\t\tSSH_AUTH_SOCK => /var/run/com.apple.launchd.XXXXXXXXXX/Listeners\n"
	"\t}\n"
	"\n"
	"\tdefault environment = {\n"
	"\t\tPATH => /usr/bin:/bin:/usr/sbin:/sbin\n"
	"\t}\n"
	"\n"
	"\tenvironment = {\n"
	"\t\tOSLogRateLimit => 64\n"
	"\t\tpath => /fake\n"
	"\t\tXPC_SERVICE_NAME => io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tdomain = gui/502 [100021]\n"
	"\tasid = 100021\n"
	"\tminimum runtime = 10\n"
	"\texit timeout = 10\n"
	"\truns = 1\n"
	"\tpid = 57743\n"
	"\timmediate reason = speculative\n"
	"\tforks = 0\n"
	"\texecs = 1\n"
	"\tinitialized = 1\n"
	"\ttrampolined = 1\n"
	"\tstarted suspended = 0\n"
	"\tproxy started suspended = 0\n"
	"\tchecked allocations = 0 (queried = 1)\n"
	"\tchecked allocations reason = no host\n"
	"\tchecked allocations flags = 0x0\n"
	"\tlast exit code = (never exited)\n"
	"\n"
	"\tresource coalition = {\n"
	"\t\tID = 3469\n"
	"\t\ttype = resource\n"
	"\t\tstate = active\n"
	"\t\tactive count = 1\n"
	"\t\tname = io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tjetsam coalition = {\n"
	"\t\tID = 3470\n"
	"\t\ttype = jetsam\n"
	"\t\tstate = active\n"
	"\t\tactive count = 1\n"
	"\t\tname = io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tspawn type = daemon (3)\n"
	"\tjetsam priority = 40\n"
	"\tjetsam memory limit (active) = (unlimited)\n"
	"\tjetsam memory limit (inactive) = (unlimited)\n"
	"\tjetsamproperties category = daemon\n"
	"\tjetsam thread limit = 32\n"
	"\tcpumon = default\n"
	"\tsanitizer flags = 0x0\n"
	"\n"
	"\tproperties = keepalive | runatload | inferred program\n"
	"}\n";

static const char* PrintSigtermed =
	"gui/502/io.veyon.veyon-server = {\n"
	"\tactive count = 1\n"
	"\tpath = /Library/Application Support/Veyon/io.veyon.veyon-server.plist\n"
	"\ttype = LaunchAgent\n"
	"\tstate = SIGTERMed\n"
	"\n"
	"\tprogram = /bin/sh\n"
	"\targuments = {\n"
	"\t\t/bin/sh\n"
	"\t\t-c\n"
	"\t\ttrap \"\" TERM; exec /bin/sleep 600\n"
	"\t}\n"
	"\n"
	"\tinherited environment = {\n"
	"\t\tSSH_AUTH_SOCK => /var/run/com.apple.launchd.XXXXXXXXXX/Listeners\n"
	"\t}\n"
	"\n"
	"\tdefault environment = {\n"
	"\t\tPATH => /usr/bin:/bin:/usr/sbin:/sbin\n"
	"\t}\n"
	"\n"
	"\tenvironment = {\n"
	"\t\tOSLogRateLimit => 64\n"
	"\t\tXPC_SERVICE_NAME => io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tdomain = gui/502 [100021]\n"
	"\tasid = 100021\n"
	"\tminimum runtime = 10\n"
	"\texit timeout = 60\n"
	"\truns = 1\n"
	"\tpid = 57851\n"
	"\timmediate reason = speculative\n"
	"\tforks = 0\n"
	"\texecs = 3\n"
	"\tinitialized = 1\n"
	"\ttrampolined = 1\n"
	"\tstarted suspended = 0\n"
	"\tproxy started suspended = 0\n"
	"\tchecked allocations = 0 (queried = 1)\n"
	"\tchecked allocations reason = no host\n"
	"\tchecked allocations flags = 0x0\n"
	"\tlast exit code = (never exited)\n"
	"\n"
	"\tresource coalition = {\n"
	"\t\tID = 3477\n"
	"\t\ttype = resource\n"
	"\t\tstate = active\n"
	"\t\tactive count = 1\n"
	"\t\tname = io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tjetsam coalition = {\n"
	"\t\tID = 3478\n"
	"\t\ttype = jetsam\n"
	"\t\tstate = active\n"
	"\t\tactive count = 1\n"
	"\t\tname = io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tspawn type = daemon (3)\n"
	"\tjetsam priority = 40\n"
	"\tjetsam memory limit (active) = (unlimited)\n"
	"\tjetsam memory limit (inactive) = (unlimited)\n"
	"\tjetsamproperties category = daemon\n"
	"\tjetsam thread limit = 32\n"
	"\tcpumon = default\n"
	"\tsanitizer flags = 0x0\n"
	"\n"
	"\tproperties = runatload | inferred program\n"
	"}\n";

static const char* PrintNotRunning =
	"gui/502/io.veyon.veyon-server = {\n"
	"\tactive count = 0\n"
	"\tpath = /Library/Application Support/Veyon/io.veyon.veyon-server.plist\n"
	"\ttype = LaunchAgent\n"
	"\tstate = not running\n"
	"\n"
	"\tprogram = /bin/sleep\n"
	"\targuments = {\n"
	"\t\t/bin/sleep\n"
	"\t\t600\n"
	"\t}\n"
	"\n"
	"\tinherited environment = {\n"
	"\t\tSSH_AUTH_SOCK => /var/run/com.apple.launchd.XXXXXXXXXX/Listeners\n"
	"\t}\n"
	"\n"
	"\tdefault environment = {\n"
	"\t\tPATH => /usr/bin:/bin:/usr/sbin:/sbin\n"
	"\t}\n"
	"\n"
	"\tenvironment = {\n"
	"\t\tOSLogRateLimit => 64\n"
	"\t\tXPC_SERVICE_NAME => io.veyon.veyon-server\n"
	"\t}\n"
	"\n"
	"\tdomain = gui/502 [100021]\n"
	"\tasid = 100021\n"
	"\tminimum runtime = 10\n"
	"\texit timeout = 10\n"
	"\truns = 0\n"
	"\tlast exit code = (never exited)\n"
	"\n"
	"\tspawn type = daemon (3)\n"
	"\tjetsam priority = 40\n"
	"\tjetsam memory limit (active) = (unlimited)\n"
	"\tjetsam memory limit (inactive) = (unlimited)\n"
	"\tjetsamproperties category = daemon\n"
	"\tjetsam thread limit = 32\n"
	"\tcpumon = default\n"
	"\tsanitizer flags = 0x0\n"
	"\n"
	"\tproperties = inferred program\n"
	"}\n";

static const char* PrintDisabled =
	"\tdisabled services = {\n"
	"\t\t\"io.veyon.test.OsXServiceFunctionsTest\" => enabled\n"
	"\t\t\"com.apple.ManagedClientAgent.enrollagent\" => disabled\n"
	"\t\t\"io.veyon.veyon-server\" => disabled\n"
	"\t\t\"com.apple.Siri.agent\" => enabled\n"
	"\t\t\"com.example.legacy\" => true\n"
	"\t}\n";

struct CommandResult
{
	int exitCode;
	QString output;
};

static CommandResult runCommand(const QString& program, const QStringList& arguments)
{
	QProcess process;
	process.setProcessChannelMode(QProcess::MergedChannels);
	process.start(program, arguments);
	process.waitForFinished(60000);
	return {process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1,
			QString::fromUtf8(process.readAll())};
}

static bool isRoot()
{
	return geteuid() == 0;
}

static bool rootTestsEnabled()
{
	return isRoot() && qgetenv("VEYON_TEST_SYSTEM_DOMAIN") == "1";
}

// the session user of the root tests
static uid_t sudoUid()
{
	bool ok = false;
	const auto uid = qEnvironmentVariable("SUDO_UID").toUInt(&ok);
	return ok ? uid_t(uid) : 0;
}

#define SKIP_AS_ROOT() \
	if (isRoot()) \
	{ \
		QSKIP("user domain test, skipped as root"); \
	}

#define SKIP_UNLESS_ROOT_TESTS() \
	if (rootTestsEnabled() == false) \
	{ \
		QSKIP("needs root and VEYON_TEST_SYSTEM_DOMAIN=1"); \
	} \
	if (sudoUid() == 0) \
	{ \
		QFAIL("SUDO_UID must name the logged-in session user"); \
	}

static QString guiTarget(const QString& label, uid_t uid = getuid())
{
	return QStringLiteral("gui/%1/%2").arg(uid).arg(label);
}

// independent source of truth: "launchctl print" (exit code 0 = loaded, 113 = unknown) and its "pid = " line
static CommandResult launchctlPrint(const QString& target)
{
	return runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("print"), target});
}

static int launchctlPid(const QString& target)
{
	const auto match = QRegularExpression(QStringLiteral("\\n\\tpid = (\\d+)\\n")).match(launchctlPrint(target).output);
	return match.hasMatch() ? match.captured(1).toInt() : -1;
}

static QString launchctlPath(const QString& target)
{
	const auto match = QRegularExpression(QStringLiteral("\\n\\tpath = ([^\\n]+)\\n")).match(launchctlPrint(target).output);
	return match.hasMatch() ? QFileInfo(match.captured(1)).canonicalFilePath() : QString();
}

static QString processCommand(int pid)
{
	return runCommand(QStringLiteral("/bin/ps"), {QStringLiteral("-p"), QString::number(pid), QStringLiteral("-o"), QStringLiteral("comm=")}).output.trimmed();
}

static QString processUser(int pid)
{
	return runCommand(QStringLiteral("/bin/ps"), {QStringLiteral("-p"), QString::number(pid), QStringLiteral("-o"), QStringLiteral("user=")}).output.trimmed();
}

static QString plistValue(const QString& path, const QString& keyPath)
{
	const auto result = runCommand(QStringLiteral("/usr/bin/plutil"),
								   {QStringLiteral("-extract"), keyPath, QStringLiteral("raw"), QStringLiteral("-o"),
									QStringLiteral("-"), path});
	return result.exitCode == 0 ? result.output.trimmed() : QStringLiteral("<missing>");
}

static QString disabledState(const QString& label, const QString& domain = QStringLiteral("gui/%1").arg(getuid()))
{
	const auto output = runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("print-disabled"), domain}).output;
	const auto match = QRegularExpression(QStringLiteral("\"%1\" => (\\w+)").arg(QRegularExpression::escape(label))).match(output);
	return match.hasMatch() ? match.captured(1) : QStringLiteral("<none>");
}

static bool processExists(int pid)
{
	return pid > 0 && (kill(pid, 0) == 0 || errno != ESRCH);
}

static QString repositoryPath(const QString& relativePath)
{
	return QDir(QStringLiteral(QT_TESTCASE_SOURCEDIR)).absoluteFilePath(QStringLiteral("../../") + relativePath);
}

static QStringList untrustedPaths(const QList<OsXLaunchdJob::UntrustedImage>& images)
{
	QStringList paths;
	for (const auto& image : images)
	{
		paths.append(image.path);
	}
	return paths;
}

// boots a test job out, also when its process ignores SIGTERM
static void removeJob(const QString& target)
{
	runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), target});
	runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("kill"), QStringLiteral("9"), target});
	for (int i = 0; i < 50 && launchctlPrint(target).exitCode == 0; ++i)
	{
		QThread::msleep(100);
	}
}

// counts critical messages containing s_expectedMessage and passes everything on
static QString s_expectedMessage;
static int s_messageCount = 0;
static QtMessageHandler s_previousHandler = nullptr;

static void countingMessageHandler(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
	if (type == QtCriticalMsg && message.contains(s_expectedMessage))
	{
		++s_messageCount;
	}
	s_previousHandler(type, context, message);
}



class OsXServiceFunctionsTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		removeTestJobs();
	}

	void cleanup()
	{
		// also runs after a failed test function
		removeTestJobs();
	}

	void cleanupTestCase()
	{
		removeTestJobs();
		if (isRoot() == false)
		{
			for (const auto& label : userLabels())
			{
				QVERIFY2(launchctlPrint(guiTarget(label)).exitCode != 0, qPrintable(label));
			}
			QVERIFY(QFileInfo::exists(OsXLaunchdJob(OsXLaunchdDomain::currentUserGui(), ServiceLabel).plistPath()) == false);
		}
	}

	void serviceName()
	{
		QCOMPARE(OsXServiceFunctions().veyonServiceName(), QStringLiteral("io.veyon.veyon-service"));
		QVERIFY(OsXLaunchdJob::isValidLabel(OsXServiceFunctions().veyonServiceName()));
	}

	void labelValidation()
	{
		SKIP_AS_ROOT()

		for (const auto& label : {QStringLiteral("io.veyon.veyon-service"), QStringLiteral("a"), QString(128, QLatin1Char('a'))})
		{
			QVERIFY2(OsXLaunchdJob::isValidLabel(label), qPrintable(label));
		}
		for (const auto& label : {QString(), QStringLiteral(".hidden"), QStringLiteral("-x"), QStringLiteral("a/b"),
								  QStringLiteral("../../etc/x"), QStringLiteral("a..b"), QStringLiteral("a b"),
								  QStringLiteral("a\nb"), QStringLiteral("a_b"), QString(129, QLatin1Char('a'))})
		{
			QVERIFY2(OsXLaunchdJob::isValidLabel(label) == false, qPrintable(label));
		}

		// invalid labels are rejected before anything touches a path or launchctl
		OsXServiceFunctions functions(OsXLaunchdDomain::currentUserGui());
		const auto evil = QStringLiteral("../../evil");
		QCOMPARE(functions.installJob(evil, {QStringLiteral("/bin/sleep"), QStringLiteral("600")},
									  PlatformServiceFunctions::StartMode::Auto),
				 false);
		QCOMPARE(functions.isRegistered(evil), false);
		QCOMPARE(functions.start(evil), false);
		QVERIFY(QFileInfo::exists(QDir::homePath() + QStringLiteral("/evil.plist")) == false);
	}

	void pathTrustRule()
	{
		SKIP_AS_ROOT()

		QString reason;
		// this repository's dist/ binary is owned by the developer -> never acceptable for a root daemon
		const auto distService = repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-service"));
		QVERIFY2(QFileInfo::exists(distService), qPrintable(distService));
		QCOMPARE(OsXLaunchdJob::isTrustedPath(distService, &reason), false);
		QVERIFY2(reason.contains(QStringLiteral("is not owned by root")), qPrintable(reason));
		qInfo() << "dist binary rejected:" << reason;
		QCOMPARE(OsXServiceFunctions::isTrustedExecutable(distService), false);

		// a root-owned system binary is accepted, /Applications (root:admin 0775) is not: members of group admin
		// can replace its entries without a password
		QVERIFY2(OsXLaunchdJob::isTrustedPath(QStringLiteral("/bin/sleep"), &reason), qPrintable(reason));
		QVERIFY(OsXServiceFunctions::isTrustedExecutable(QStringLiteral("/bin/sleep")));
		QCOMPARE(OsXLaunchdJob::isTrustedPath(QStringLiteral("/Applications"), &reason), false);
		QVERIFY2(reason.contains(QStringLiteral("writable by group 80")), qPrintable(reason));

		// world-writable ancestor (/tmp is root:wheel 1777), relative and missing paths
		QCOMPARE(OsXLaunchdJob::isTrustedPath(QStringLiteral("/private/tmp")), false);
		QCOMPARE(OsXLaunchdJob::isTrustedPath(QStringLiteral("bin/sleep")), false);
		QCOMPARE(OsXLaunchdJob::isTrustedPath(QStringLiteral("/bin/io-veyon-does-not-exist")), false);

		// symlinks are resolved: /etc -> /private/etc (root:wheel 0755, link owned by root)
		QVERIFY(OsXLaunchdJob::isTrustedPath(QStringLiteral("/etc/hosts")));
		// group-writable for a group other than wheel: /private/var/run is root:daemon 0775
		QCOMPARE(OsXLaunchdJob::isTrustedPath(QStringLiteral("/var/run")), false);

		// a link in a user-owned directory pointing at a trusted file: realpath() alone would accept it, but whoever
		// owns the directory can point the link elsewhere later
		QTemporaryDir directory;
		const auto link = directory.filePath(QStringLiteral("sleep"));
		QVERIFY(QFile::link(QStringLiteral("/bin/sleep"), link));
		QCOMPARE(QFileInfo(link).canonicalFilePath(), QStringLiteral("/bin/sleep"));
		QCOMPARE(OsXLaunchdJob::isTrustedPath(link, &reason), false);
		qInfo() << "link in user directory rejected:" << reason;

		// missing files: acceptable for search paths only if no normal user can create them
		bool exists = true;
		QVERIFY(OsXLaunchdJob::isTrustedOrUncreatablePath(QStringLiteral("/usr/lib/io-veyon-missing.dylib"), &exists));
		QCOMPARE(exists, false);
		QCOMPARE(OsXLaunchdJob::isTrustedOrUncreatablePath(QStringLiteral("/private/tmp/io-veyon-missing.dylib"), &exists), false);
		QCOMPARE(OsXLaunchdJob::isTrustedOrUncreatablePath(directory.filePath(QStringLiteral("x/y.dylib")), &exists), false);

		// the test process itself was loaded from user-owned locations
		const auto untrusted = OsXServiceCore::untrustedLoadedImage();
		qInfo() << "untrusted image of the test process:" << untrusted;
		QVERIFY(untrusted.isEmpty() == false);
	}

	void imageTrustWalker()
	{
		SKIP_AS_ROOT()

		// this build's service links libveyon-core via @rpath and the Qt frameworks of its (user-owned) bundle
		const auto distService = repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-service"));
		const auto canonicalService = QFileInfo(distService).canonicalFilePath();
		const auto untrusted = OsXLaunchdJob::untrustedImages(distService);
		const auto paths = untrustedPaths(untrusted);
		qInfo() << untrusted.size() << "untrusted images, e.g.:";
		for (const auto& image : untrusted.mid(0, 6))
		{
			qInfo() << " " << image.path << "-" << image.reason;
		}
		QVERIFY(paths.contains(canonicalService));

		const auto qtCore = QFileInfo(repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore"))).canonicalFilePath();
		QVERIFY2(paths.contains(qtCore), qPrintable(paths.join(QLatin1Char('\n'))));
		const auto qtCoreReason = untrusted.at(paths.indexOf(qtCore)).reason;
		qInfo() << "QtCore:" << qtCoreReason;
		QVERIFY2(qtCoreReason.contains(QStringLiteral("is not owned by root")), qPrintable(qtCoreReason));
		// nothing outside of the bundle and the system is loaded
		for (const auto& path : paths)
		{
			QVERIFY2(path.contains(QStringLiteral("/veyon-server.app/Contents/")), qPrintable(path));
		}

		// @rpath/libveyon-core.dylib resolved through LC_RPATH @executable_path/../Frameworks
		const auto core = QFileInfo(repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/Frameworks/libveyon-core.dylib"))).canonicalFilePath();
		QVERIFY2(paths.contains(core), qPrintable(core));

		// OS libraries (shared cache only, e.g. /usr/lib/libSystem.B.dylib) and root-owned universal binaries
		QCOMPARE(QFileInfo::exists(QStringLiteral("/usr/lib/libSystem.B.dylib")), false);
		for (const auto& program : {QStringLiteral("/bin/sleep"), QStringLiteral("/usr/bin/log"), QStringLiteral("/usr/bin/zless")})
		{
			const auto images = OsXLaunchdJob::untrustedImages(program);
			QVERIFY2(images.isEmpty(), qPrintable(program + QStringLiteral(": ") + (images.isEmpty() ? QString() : images.first().path + images.first().reason)));
		}

		// everything the service would load as root, incl. the Qt plugin path of the same Qt and the server
		const auto serviceImages = untrustedPaths(OsXServiceFunctions::untrustedServiceImages(distService));
		qInfo() << serviceImages.size() << "untrusted files for the service in total";
		QVERIFY(serviceImages.contains(qtCore));
		const auto server = QFileInfo(repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-server"))).canonicalFilePath();
		QVERIFY2(serviceImages.contains(server), qPrintable(server));

		// what a program elevated by runProgramAsAdmin() loads: its images and the plugins of its bundle
		const auto distCli = repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-cli"));
		const auto bundleImages = untrustedPaths(OsXServiceFunctions::untrustedBundleImages(distCli));
		QVERIFY(bundleImages.contains(qtCore));
		// a plugin directory which is not trusted itself is reported as a whole, its content is not listed
		const auto bundlePlugIns = QFileInfo(repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/PlugIns"))).canonicalFilePath();
		QVERIFY2(bundleImages.contains(bundlePlugIns), qPrintable(bundleImages.join(QLatin1Char('\n'))));
		// qt.conf in the resources of the bundle tells Qt where to load plugins from
		const auto bundleResources = QFileInfo(repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/Resources"))).canonicalFilePath();
		QVERIFY2(bundleImages.contains(bundleResources), qPrintable(bundleImages.join(QLatin1Char('\n'))));
		QVERIFY2(serviceImages.contains(bundleResources), qPrintable(serviceImages.join(QLatin1Char('\n'))));
		QVERIFY(OsXServiceFunctions::untrustedBundleImages(QStringLiteral("/bin/sleep")).isEmpty());
	}

	void launchctlPrintParser()
	{
		const auto running = OsXLaunchdJob::parsePrint(QString::fromUtf8(PrintRunning));
		QVERIFY(running.loaded);
		// "path => /fake" of the nested environment block must not win
		QCOMPARE(running.path, QStringLiteral("/Library/Application Support/Veyon/io.veyon.veyon-server.plist"));
		QCOMPARE(running.program, QStringLiteral("/bin/sleep"));
		QCOMPARE(running.state, QStringLiteral("running"));
		QCOMPARE(running.pid, pid_t(57743));

		const auto sigtermed = OsXLaunchdJob::parsePrint(QString::fromUtf8(PrintSigtermed));
		QVERIFY(sigtermed.loaded);
		QCOMPARE(sigtermed.state, QStringLiteral("SIGTERMed"));
		QCOMPARE(sigtermed.program, QStringLiteral("/bin/sh"));
		QCOMPARE(sigtermed.pid, pid_t(57851));

		const auto notRunning = OsXLaunchdJob::parsePrint(QString::fromUtf8(PrintNotRunning));
		QVERIFY(notRunning.loaded);
		QCOMPARE(notRunning.state, QStringLiteral("not running"));
		QCOMPARE(notRunning.pid, pid_t(-1));

		for (const auto& output : {QString(), QStringLiteral("Could not find service \"x\" in domain for user gui: 502\n")})
		{
			QCOMPARE(OsXLaunchdJob::parsePrint(output).loaded, false);
		}

		QCOMPARE(OsXLaunchdJob::parsePrintDisabled(QString::fromUtf8(PrintDisabled), true),
				 QStringList({QStringLiteral("com.apple.ManagedClientAgent.enrollagent"), QStringLiteral("io.veyon.veyon-server"),
							  QStringLiteral("com.example.legacy")}));
		QCOMPARE(OsXLaunchdJob::parsePrintDisabled(QString::fromUtf8(PrintDisabled), false),
				 QStringList({QStringLiteral("io.veyon.test.OsXServiceFunctionsTest"), QStringLiteral("com.apple.Siri.agent")}));

		// live output of an Apple daemon in the system domain
		const auto logd = OsXLaunchdJob(OsXLaunchdDomain::system(), QStringLiteral("com.apple.logd")).print();
		QVERIFY(logd.loaded);
		QCOMPARE(logd.path, QStringLiteral("/System/Library/LaunchDaemons/com.apple.logd.plist"));
		QCOMPARE(logd.program, QStringLiteral("/usr/libexec/logd"));
		QCOMPARE(int(logd.pid), launchctlPid(QStringLiteral("system/com.apple.logd")));
	}

	void systemDomainReadsUnprivileged()
	{
		// read path of the production domain against an Apple daemon
		const OsXLaunchdJob logd(OsXLaunchdDomain::system(), QStringLiteral("com.apple.logd"));
		const auto printedPid = launchctlPid(QStringLiteral("system/com.apple.logd"));
		qInfo() << "com.apple.logd: launchctl print pid =" << printedPid << "OsXLaunchdJob::pid() =" << logd.pid();
		QVERIFY(printedPid > 0);
		QCOMPARE(logd.pid(), printedPid);
		QVERIFY(logd.isLoaded());

		OsXServiceFunctions functions;
		const auto name = functions.veyonServiceName();
		const auto registered = QFileInfo::exists(QStringLiteral("/Library/LaunchDaemons/%1.plist").arg(name));
		QCOMPARE(functions.isRegistered(name), registered);
		QCOMPARE(functions.isRunning(name), launchctlPid(QStringLiteral("system/") + name) > 0);
		QCOMPARE(functions.isRunning(QStringLiteral("com.apple.logd")), true);
	}

	void systemDomainMutationsRequireRoot()
	{
		SKIP_AS_ROOT()

		OsXServiceFunctions functions;
		const auto name = functions.veyonServiceName();
		const auto plist = QStringLiteral("/Library/LaunchDaemons/%1.plist").arg(name);
		const auto existedBefore = QFileInfo::exists(plist);
		const auto printBefore = launchctlPrint(QStringLiteral("system/") + name).exitCode;

		const QRegularExpression requiresRoot(QStringLiteral("requires root"));
		for (int i = 0; i < 6; ++i)
		{
			QTest::ignoreMessage(QtCriticalMsg, requiresRoot);
		}
		QCOMPARE(functions.install(name, QStringLiteral("/bin/sleep"), PlatformServiceFunctions::StartMode::Auto,
								   QStringLiteral("Veyon Service")),
				 false);
		QCOMPARE(functions.installJob(name, {QStringLiteral("/bin/sleep")}, PlatformServiceFunctions::StartMode::Auto), false);
		QCOMPARE(functions.start(name), false);
		QCOMPARE(functions.stop(name), false);
		// a start mode the installed service does not have (setting the current one succeeds without privileges)
		QCOMPARE(functions.setStartMode(name, PlatformServiceFunctions::StartMode::Manual), false);
		QCOMPARE(functions.uninstall(name), false);

		QCOMPARE(QFileInfo::exists(plist), existedBefore);
		QCOMPARE(launchctlPrint(QStringLiteral("system/") + name).exitCode, printBefore);
	}

	void configurationApplyUnprivileged()
	{
		SKIP_AS_ROOT()

		// the Veyon Service is not registered here: applying the configuration (configurator "Apply",
		// "veyon-cli config apply") must neither need root nor report an error
		if (OsXServiceFunctions().isRegistered(OsXServiceFunctions().veyonServiceName()))
		{
			QSKIP("the Veyon Service is registered on this machine");
		}
		ConfigurationManager configurationManager;
		QVERIFY2(configurationManager.applyConfiguration(), qPrintable(configurationManager.errorString()));
	}

	void serviceLifecycleInGuiDomain()
	{
		SKIP_AS_ROOT()

		// the production code path (OsXServiceFunctions) with the domain as its only parameter
		OsXServiceFunctions functions(OsXLaunchdDomain::currentUserGui());
		const OsXLaunchdJob job(OsXLaunchdDomain::currentUserGui(), ServiceLabel);
		const auto plist = job.plistPath();
		const auto target = guiTarget(ServiceLabel);
		using StartMode = PlatformServiceFunctions::StartMode;

		QCOMPARE(functions.isRegistered(ServiceLabel), false);
		QVERIFY(launchctlPrint(target).exitCode != 0);

		// install: registered, not started
		QVERIFY(functions.installJob(ServiceLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("600")}, StartMode::Manual));
		QVERIFY(functions.isRegistered(ServiceLabel));
		QCOMPARE(runCommand(QStringLiteral("/usr/bin/plutil"), {QStringLiteral("-lint"), plist}).exitCode, 0);
		QCOMPARE(plistValue(plist, QStringLiteral("Label")), ServiceLabel);
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.0")), QStringLiteral("/bin/sleep"));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("600"));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("false"));
		QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive")), QStringLiteral("<missing>"));
		QCOMPARE(plistValue(plist, QStringLiteral("ExitTimeOut")), QStringLiteral("30"));
		QCOMPARE(plistValue(plist, QStringLiteral("AssociatedBundleIdentifiers.0")), QStringLiteral("io.veyon.veyonconfigurator"));
		struct stat st{};
		QCOMPARE(stat(plist.toUtf8().constData(), &st), 0);
		QCOMPARE(st.st_mode & 07777, mode_t(0644));
		QCOMPARE(disabledState(ServiceLabel), QStringLiteral("enabled"));
		QCOMPARE(job.isDisabled(), false);
		QVERIFY(launchctlPrint(target).exitCode != 0);
		QCOMPARE(functions.isRunning(ServiceLabel), false);
		QVERIFY(job.legacyStatus() != OsXLaunchdJob::LegacyStatus::RequiresApproval);
		qInfo() << "statusForLegacyURL:" << int(job.legacyStatus());

		// start: loaded and running, PID equals launchctl print and belongs to /bin/sleep
		QVERIFY(functions.start(ServiceLabel));
		QVERIFY(functions.isRunning(ServiceLabel));
		const auto pid = launchctlPid(target);
		qInfo() << "started: launchctl print pid =" << pid << "OsXLaunchdJob::pid() =" << job.pid() << "ps comm =" << processCommand(pid);
		QVERIFY(pid > 0);
		QCOMPARE(job.pid(), pid);
		QCOMPARE(processCommand(pid), QStringLiteral("/bin/sleep"));
		const auto info = job.print();
		QCOMPARE(int(info.pid), pid);
		QCOMPARE(QFileInfo(info.path).canonicalFilePath(), launchctlPath(target));
		QCOMPARE(QFileInfo(info.path).canonicalFilePath(), QFileInfo(plist).canonicalFilePath());
		QVERIFY(job.isOwnJob(info, QStringLiteral("/bin/sleep")));
		QCOMPARE(job.isOwnJob(info, QStringLiteral("/bin/cat")), false);

		// starting again keeps the instance
		QVERIFY(functions.start(ServiceLabel));
		QCOMPARE(launchctlPid(target), pid);

		// stop: unloaded and process gone
		QVERIFY(functions.stop(ServiceLabel));
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(pid) == false);
		QCOMPARE(functions.isRunning(ServiceLabel), false);
		QVERIFY(functions.stop(ServiceLabel)); // stopping a stopped service succeeds
		QVERIFY(functions.isRegistered(ServiceLabel));

		// Auto: RunAtLoad + KeepAlive (restart unless it exited cleanly), enabled
		QVERIFY(functions.setStartMode(ServiceLabel, StartMode::Auto));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("true"));
		QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive.SuccessfulExit")), QStringLiteral("false"));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("600"));
		QCOMPARE(disabledState(ServiceLabel), QStringLiteral("enabled"));
		QVERIFY(functions.setStartMode(ServiceLabel, StartMode::Auto)); // unchanged
		QVERIFY(functions.start(ServiceLabel));
		const auto autoPid = launchctlPid(target);
		QVERIFY(autoPid > 0);
		QCOMPARE(job.pid(), autoPid);

		// changing the mode of a running job keeps it running
		QVERIFY(functions.setStartMode(ServiceLabel, StartMode::Manual));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("false"));
		QCOMPARE(launchctlPid(target), autoPid);
		QVERIFY(functions.stop(ServiceLabel));
		QVERIFY(processExists(autoPid) == false);

		// Disabled: launchd refuses to load it, start() fails and leaves it unloaded
		QVERIFY(functions.setStartMode(ServiceLabel, StartMode::Disabled));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("false"));
		QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive")), QStringLiteral("<missing>"));
		QCOMPARE(disabledState(ServiceLabel), QStringLiteral("disabled"));
		QCOMPARE(job.isDisabled(), true);
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("failed to bootstrap")));
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("could not be loaded")));
		QCOMPARE(functions.start(ServiceLabel), false);
		QCOMPARE(launchctlPrint(target).exitCode, 113);

		// Manual again (same plist content as Disabled, but enabled): startable
		QVERIFY(functions.setStartMode(ServiceLabel, StartMode::Manual));
		QCOMPARE(disabledState(ServiceLabel), QStringLiteral("enabled"));
		QVERIFY(functions.start(ServiceLabel));
		const auto manualPid = launchctlPid(target);
		QVERIFY(manualPid > 0);

		// uninstall a running service: unloaded, process gone, plist removed
		QVERIFY(functions.uninstall(ServiceLabel));
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(manualPid) == false);
		QVERIFY(QFileInfo::exists(plist) == false);
		QCOMPARE(functions.isRegistered(ServiceLabel), false);
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("is not registered")));
		QCOMPARE(functions.setStartMode(ServiceLabel, StartMode::Auto), false);
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("is not registered")));
		QCOMPARE(functions.start(ServiceLabel), false);
		// uninstalling an unregistered service succeeds (documented, no caller depends on Windows' false)
		QVERIFY(functions.uninstall(ServiceLabel));

		// install() as called by ServiceControl: { filePath }, Auto, not started
		QVERIFY(functions.install(ServiceLabel, QStringLiteral("/bin/sleep"), StartMode::Auto, QStringLiteral("Test")));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.0")), QStringLiteral("/bin/sleep"));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("<missing>"));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("true"));
		QVERIFY(launchctlPrint(target).exitCode != 0);
		QVERIFY(functions.uninstall(ServiceLabel));
		QVERIFY(QFileInfo::exists(plist) == false);
	}

	void installRefusesExistingRegistration()
	{
		SKIP_AS_ROOT()

		OsXServiceFunctions functions(OsXLaunchdDomain::currentUserGui());
		const OsXLaunchdJob job(OsXLaunchdDomain::currentUserGui(), ServiceLabel);
		const auto plist = job.plistPath();
		const auto target = guiTarget(ServiceLabel);
		using StartMode = PlatformServiceFunctions::StartMode;

		QVERIFY(functions.installJob(ServiceLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("600")}, StartMode::Manual));
		QVERIFY(functions.start(ServiceLabel));
		const auto pid = launchctlPid(target);
		QVERIFY(pid > 0);

		// "veyon-cli service register" a second time (e.g. with another binary): refused, nothing changed
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("is already registered")));
		QCOMPARE(functions.installJob(ServiceLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("601")}, StartMode::Auto), false);
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("600"));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("false"));
		QCOMPARE(launchctlPid(target), pid);

		// loaded although the plist is gone: still refused, so start() can never report the old program as the new one
		QVERIFY(QFile::remove(plist));
		QCOMPARE(functions.isRegistered(ServiceLabel), false);
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("is already registered")));
		QCOMPARE(functions.installJob(ServiceLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("601")}, StartMode::Auto), false);
		QVERIFY(QFileInfo::exists(plist) == false);

		// unregister, then register works
		QVERIFY(functions.uninstall(ServiceLabel));
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(pid) == false);
		QVERIFY(functions.installJob(ServiceLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("601")}, StartMode::Auto));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("601"));
		QVERIFY(functions.uninstall(ServiceLabel));
	}

	void pidIsVerifiedAgainstProgram()
	{
		SKIP_AS_ROOT()

		// a job whose process image differs from its program: launchd reports a PID, pid() refuses it
		QTemporaryDir directory;
		const OsXLaunchdJob job(OsXLaunchdDomain::gui(getuid(), directory.path(), false), PidCheckLabel);
		QVERIFY(job.writePlist({{QStringLiteral("Label"), PidCheckLabel},
								{QStringLiteral("ProgramArguments"), QStringList{QStringLiteral("/bin/sh"), QStringLiteral("-c"), QStringLiteral("exec /bin/sleep 600")}},
								{QStringLiteral("RunAtLoad"), true}}));
		QVERIFY(job.bootstrap());
		int printedPid = -1;
		for (int i = 0; i < 50 && processCommand(printedPid) != QLatin1String("/bin/sleep"); ++i)
		{
			QTest::qWait(100);
			printedPid = launchctlPid(guiTarget(PidCheckLabel));
		}
		qInfo() << "launchctl print pid =" << printedPid << "ps comm =" << processCommand(printedPid) << "pid() =" << job.pid();
		QCOMPARE(processCommand(printedPid), QStringLiteral("/bin/sleep"));
		QCOMPARE(job.pid(), -1);
		QCOMPARE(job.isOwnJob(job.print(), QStringLiteral("/bin/sh")), false);
		QVERIFY(job.bootout());
		QVERIFY(processExists(printedPid) == false);
	}

	void unqueryableDomainUsesLaunchctl()
	{
		SKIP_AS_ROOT()

		// domains ServiceManagement can not query (the root daemon's view of gui/<uid>) fall back to launchctl print;
		// "gui/0<uid>" is the same launchd domain (launchctl parses the number) but is not mapped to
		// kSMDomainUserLaunchd, so this exercises exactly that path ("user/<uid>" refuses bootstrap with error 5 here)
		QTemporaryDir directory;
		const OsXLaunchdDomain domain{QStringLiteral("gui/0%1").arg(getuid()), directory.path(), false};
		const OsXLaunchdJob job(domain, UserDomainLabel);
		QVERIFY(job.writePlist({{QStringLiteral("Label"), UserDomainLabel},
								{QStringLiteral("ProgramArguments"), QStringList{QStringLiteral("/bin/sleep"), QStringLiteral("600")}},
								{QStringLiteral("RunAtLoad"), true}}));
		QCOMPARE(job.isLoaded(), false);
		QVERIFY(job.bootstrap());
		QCOMPARE(launchctlPrint(guiTarget(UserDomainLabel)).exitCode, 0);
		QVERIFY(job.isLoaded());
		// pid from "launchctl print", verified against the program
		QTRY_VERIFY(launchctlPid(guiTarget(UserDomainLabel)) > 0);
		QCOMPARE(int(job.pid()), launchctlPid(guiTarget(UserDomainLabel)));
		QVERIFY(job.bootout());
		QCOMPARE(launchctlPrint(guiTarget(UserDomainLabel)).exitCode, 113);
		QCOMPARE(job.isLoaded(), false);
	}

	void serviceCoreReconcile()
	{
		SKIP_AS_ROOT()

		QTemporaryDir directory;
		QList<OsXServiceCore::GuiSession> sessions{{getuid(), true, true}};
		const auto target = guiTarget(CoreLabel);
		const QStringList program{QStringLiteral("/bin/sleep"), QStringLiteral("600")};
		{
			OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel, program);
			QVERIFY(core.prepare());
			QVERIFY(core.isWatchingConsoleUser());

			const auto plist = core.agentJob(getuid()).plistPath();
			QCOMPARE(runCommand(QStringLiteral("/usr/bin/plutil"), {QStringLiteral("-lint"), plist}).exitCode, 0);
			QCOMPARE(plistValue(plist, QStringLiteral("LimitLoadToSessionType")), QStringLiteral("Aqua"));
			QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive")), QStringLiteral("true"));
			QCOMPARE(plistValue(plist, QStringLiteral("ProcessType")), QStringLiteral("Interactive"));

			// the start-up cleanup bootout is asynchronous, the server follows once it is done
			QTRY_VERIFY(core.startedSessions().contains(getuid()));
			QTRY_VERIFY(launchctlPid(target) > 0);
			const auto pid = launchctlPid(target);
			qInfo() << "server agent started: pid" << pid << processCommand(pid);
			QCOMPARE(processCommand(pid), QStringLiteral("/bin/sleep"));
			QCOMPARE(launchctlPath(target), QFileInfo(plist).canonicalFilePath());

			// unchanged sessions: nothing restarted
			core.reconcile();
			QCOMPARE(launchctlPid(target), pid);

			// session gone
			sessions = {};
			core.reconcile();
			QVERIFY(core.startedSessions().isEmpty());
			QTRY_COMPARE(launchctlPrint(target).exitCode, 113);
			QTRY_VERIFY(processExists(pid) == false);

			// not on console (fast user switching, non-multi mode) and login not finished: no server
			sessions = {{getuid(), false, true}};
			core.reconcile();
			QCOMPARE(launchctlPrint(target).exitCode, 113);
			sessions = {{getuid(), true, false}};
			core.reconcile();
			QCOMPARE(launchctlPrint(target).exitCode, 113);
			sessions = {{0, true, true}};
			core.reconcile();
			QCOMPARE(launchctlPrint(target).exitCode, 113);

			// back on console
			sessions = {{getuid(), true, true}};
			core.reconcile();
			QTRY_VERIFY(launchctlPid(target) > 0);

			// booted out behind the supervisor's back: the watchdog reconcile loads it again
			QCOMPARE(runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), target}).exitCode, 0);
			QTRY_COMPARE(launchctlPrint(target).exitCode, 113);
			QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("no longer loaded")));
			core.reconcile();
			QTRY_VERIFY(launchctlPid(target) > 0);
		}
		// destruction boots out all servers and removes the agent plist
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(QFileInfo::exists(directory.filePath(CoreLabel + QStringLiteral(".plist"))) == false);

		// a server left loaded by a crashed service is booted out at startup
		const OsXLaunchdJob leftover(OsXLaunchdDomain::gui(getuid(), directory.path(), false), CoreLabel);
		QVERIFY(leftover.writePlist(OsXServiceCore::agentJobDescription(CoreLabel, program)));
		QVERIFY(leftover.bootstrap());
		QTRY_VERIFY(launchctlPid(target) > 0);
		const auto leftoverPid = launchctlPid(target);
		{
			sessions = {{getuid(), false, true}}; // session exists but must not get a server
			OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel, program);
			QVERIFY(core.prepare());
			QTRY_COMPARE(launchctlPrint(target).exitCode, 113);
			QTRY_VERIFY(processExists(leftoverPid) == false);
		}

		// untrusted server executable is refused (M1), logged once with the resolved path
		{
			const auto untrustedServer = repositoryPath(QStringLiteral("dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-server"));
			s_expectedMessage = QStringLiteral("refusing to run untrusted server executable \"%1\"")
									.arg(QFileInfo(untrustedServer).canonicalFilePath());
			s_messageCount = 0;
			s_previousHandler = qInstallMessageHandler(countingMessageHandler);
			const auto restoreHandler = qScopeGuard([]() { qInstallMessageHandler(s_previousHandler); });
			OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel, {untrustedServer});
			QCOMPARE(core.prepare(), false);
			QCOMPARE(core.prepare(), false); // second failure only goes to the debug log
			QCOMPARE(s_messageCount, 1);
			QCOMPARE(launchctlPrint(target).exitCode, 113);
		}
	}

	void multiSessionMode()
	{
		SKIP_AS_ROOT()

		// session ids handed out by the supervisor, read back through the production lookup on a private socket
		QTemporaryDir directory;
		const auto socketPath = directory.filePath(QStringLiteral("s"));
		QVERIFY(socketPath.toUtf8().size() < 100);
		PlatformSessionManager::setServerNameForTesting(socketPath);
		VeyonCore::config().setMultiSessionModeEnabled(true);
		const auto restore = qScopeGuard([]() {
			VeyonCore::config().setMultiSessionModeEnabled(false);
			PlatformSessionManager::setServerNameForTesting({});
		});

		const auto uid = QString::number(getuid());
		QList<OsXServiceCore::GuiSession> sessions{{getuid(), false, true}}; // not on console: multi mode still serves it
		const auto target = guiTarget(CoreLabel);
		{
			OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel,
								{QStringLiteral("/bin/sleep"), QStringLiteral("600")});
			QVERIFY(core.prepare());
			QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(socketPath), 5000);
			QTRY_VERIFY(core.startedSessions().contains(getuid()));
			QTRY_VERIFY(launchctlPid(target) > 0);
			QCOMPARE(PlatformSessionManager::resolveSessionId(uid), 0);

			// session ends: server gone, id released
			sessions = {};
			core.reconcile();
			QCOMPARE(PlatformSessionManager::resolveSessionId(uid), PlatformSessionFunctions::InvalidSessionId);
			QTRY_COMPARE(launchctlPrint(target).exitCode, 113);

			// back: id 0 again, no leaked ids from the earlier session
			sessions = {{getuid(), true, true}};
			core.reconcile();
			QTRY_VERIFY(core.startedSessions().contains(getuid()));
			QCOMPARE(PlatformSessionManager::resolveSessionId(uid), 0);
		}
		QCOMPARE(launchctlPrint(target).exitCode, 113);
	}

	void foreignJobIsReplaced()
	{
		SKIP_AS_ROOT()

		// S2 (b)+(c): the session user loads their own job under the server label (e.g. via
		// ~/Library/LaunchAgents/<label>.plist), one that ignores SIGTERM and has a huge ExitTimeOut
		QTemporaryDir directory;
		QTemporaryDir plantedDirectory;
		QList<OsXServiceCore::GuiSession> sessions;
		const auto uid = getuid();
		const auto target = guiTarget(CoreLabel);

		OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel,
							{QStringLiteral("/bin/sleep"), QStringLiteral("600")});
		OsXServiceCore::Timing timing;
		timing.watchdogInterval = 3600000;
		timing.bootoutKillDelay = 1500;
		timing.retryBaseDelay = 2000;
		timing.retryMaximumDelay = 4000;
		timing.stableTicks = 1000;
		core.setTiming(timing);
		QVERIFY(core.prepare());
		const auto ownPlist = QFileInfo(core.agentJob(uid).plistPath()).canonicalFilePath();

		const OsXLaunchdJob planted(OsXLaunchdDomain::gui(uid, plantedDirectory.path(), false), CoreLabel);
		QVERIFY(planted.writePlist({{QStringLiteral("Label"), CoreLabel},
									{QStringLiteral("ProgramArguments"), QStringList{QCoreApplication::applicationFilePath(), QString::fromLatin1(IgnoreSigtermArgument)}},
									{QStringLiteral("RunAtLoad"), true},
									{QStringLiteral("KeepAlive"), true},
									{QStringLiteral("ExitTimeOut"), 100000}}));
		QVERIFY(planted.bootstrap());
		QTRY_VERIFY(launchctlPid(target) > 0);
		const auto foreignPid = launchctlPid(target);
		QCOMPARE(launchctlPath(target), QFileInfo(planted.plistPath()).canonicalFilePath());
		qInfo() << "planted foreign job: pid" << foreignPid << processCommand(foreignPid);
		QTest::qWait(500); // let it install its SIGTERM handler

		// the session appears: our bootstrap fails with error 5, the foreign job must not be adopted; reconcile
		// must not block while the foreign process ignores SIGTERM
		sessions = {{uid, true, true}};
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("uid %1 : launchd job .* is not the Veyon Server").arg(uid)));
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("did not exit after SIGTERM, sending SIGKILL")));
		QElapsedTimer timer;
		timer.start();
		core.reconcile();
		const auto reconcileTime = timer.elapsed();
		qInfo() << "reconcile with a stubborn foreign job took" << reconcileTime << "ms";
		QVERIFY(reconcileTime < 1000);
		QVERIFY(core.startedSessions().contains(uid) == false);
		QVERIFY(core.hasPendingBootout(uid));

		QTRY_VERIFY_WITH_TIMEOUT(core.startedSessions().contains(uid), 15000);
		qInfo() << "own server started" << timer.elapsed() << "ms after the foreign job was found";
		QCOMPARE(launchctlPath(target), ownPlist);
		QVERIFY(processExists(foreignPid) == false);
		QTRY_VERIFY(launchctlPid(target) > 0);
		QCOMPARE(processCommand(launchctlPid(target)), QStringLiteral("/bin/sleep"));

		// the user keeps fighting (boots ours out, loads theirs again): replaced on the next watchdog tick, with a
		// growing back-off and without another warning
		QTest::failOnWarning(QRegularExpression(QStringLiteral("is not the Veyon Server")));
		QVERIFY(planted.writePlist({{QStringLiteral("Label"), CoreLabel},
									{QStringLiteral("ProgramArguments"), QStringList{QStringLiteral("/bin/sleep"), QStringLiteral("601")}},
									{QStringLiteral("RunAtLoad"), true}}));
		for (const auto expectedDelay : {2000, 4000, 4000})
		{
			removeJob(target);
			QVERIFY(planted.bootstrap());
			QTRY_VERIFY(launchctlPid(target) > 0);
			const auto plantedPid = launchctlPid(target);

			timer.start();
			core.reconcile();
			QCOMPARE(core.retryDelay(uid), expectedDelay);
			QTRY_VERIFY(processExists(plantedPid) == false);
			QVERIFY(core.startedSessions().contains(uid) == false);
			QTRY_VERIFY_WITH_TIMEOUT(core.startedSessions().contains(uid), expectedDelay + 5000);
			qInfo() << "replaced again after" << timer.elapsed() << "ms (back-off" << expectedDelay << "ms)";
			QVERIFY(timer.elapsed() >= expectedDelay);
			QCOMPARE(launchctlPath(target), ownPlist);
		}
	}

	void disabledLabelIsEnabledAgain()
	{
		SKIP_AS_ROOT()

		// S2 (a): "launchctl disable gui/<uid>/<label>" by the session user persists across logins
		QTemporaryDir directory;
		QList<OsXServiceCore::GuiSession> sessions;
		const auto target = guiTarget(CoreLabel);
		OsXServiceCore core([&sessions]() { return sessions; }, directory.path(), CoreLabel,
							{QStringLiteral("/bin/sleep"), QStringLiteral("600")});
		QVERIFY(core.prepare());

		QCOMPARE(runCommand(QStringLiteral("/bin/launchctl"), {QStringLiteral("disable"), target}).exitCode, 0);
		QCOMPARE(disabledState(CoreLabel), QStringLiteral("disabled"));

		sessions = {{getuid(), true, true}};
		core.reconcile();
		QVERIFY(core.startedSessions().contains(getuid()));
		QCOMPARE(disabledState(CoreLabel), QStringLiteral("enabled"));
		QCOMPARE(launchctlPath(target), QFileInfo(core.agentJob(getuid()).plistPath()).canonicalFilePath());
		QTRY_VERIFY(launchctlPid(target) > 0);
	}

	void shutdownBootsOutInParallel()
	{
		SKIP_AS_ROOT()

		// B4: one well-behaved server and one that ignores SIGTERM with a huge ExitTimeOut
		QTemporaryDir directory;
		const OsXLaunchdJob jobA(OsXLaunchdDomain::gui(getuid(), directory.path(), false), BootoutLabelA);
		const OsXLaunchdJob jobB(OsXLaunchdDomain::gui(getuid(), directory.path(), false), BootoutLabelB);
		QVERIFY(jobA.writePlist(OsXServiceCore::agentJobDescription(BootoutLabelA, {QStringLiteral("/bin/sleep"), QStringLiteral("600")})));
		auto stubborn = OsXServiceCore::agentJobDescription(BootoutLabelB, {QCoreApplication::applicationFilePath(), QString::fromLatin1(IgnoreSigtermArgument)});
		stubborn[QStringLiteral("ExitTimeOut")] = 100000;
		QVERIFY(jobB.writePlist(stubborn));
		QVERIFY(jobA.bootstrap());
		QVERIFY(jobB.bootstrap());
		QTRY_VERIFY(launchctlPid(guiTarget(BootoutLabelA)) > 0 && launchctlPid(guiTarget(BootoutLabelB)) > 0);
		const auto pidA = launchctlPid(guiTarget(BootoutLabelA));
		const auto pidB = launchctlPid(guiTarget(BootoutLabelB));
		QTest::qWait(500); // let the child install its SIGTERM handler

		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("%1.? did not exit after SIGTERM").arg(QRegularExpression::escape(BootoutLabelB))));
		QElapsedTimer timer;
		timer.start();
		QVERIFY(OsXServiceCore::bootoutAll({jobA, jobB}, 2000, 8000));
		const auto elapsed = timer.elapsed();
		qInfo() << "both server instances gone after" << elapsed << "ms";
		QVERIFY(elapsed >= 2000 && elapsed < 5000);
		QCOMPARE(launchctlPrint(guiTarget(BootoutLabelA)).exitCode, 113);
		QCOMPARE(launchctlPrint(guiTarget(BootoutLabelB)).exitCode, 113);
		QVERIFY(processExists(pidA) == false);
		QVERIFY(processExists(pidB) == false);
	}

	void runAsServiceHandlesSigterm()
	{
		SKIP_AS_ROOT()

		QTemporaryDir directory;
		const auto target = guiTarget(RunAsServiceLabel);

		QProcess child;
		child.setProcessChannelMode(QProcess::MergedChannels);
		child.start(QCoreApplication::applicationFilePath(), {ServiceChildArgument, directory.path()});
		QVERIFY(child.waitForStarted());

		QTRY_VERIFY_WITH_TIMEOUT(launchctlPid(target) > 0, 15000);
		const auto serverPid = launchctlPid(target);
		qInfo() << "child" << child.processId() << "started server agent" << serverPid << processCommand(serverPid);

		QCOMPARE(kill(pid_t(child.processId()), SIGTERM), 0);
		QVERIFY(child.waitForFinished(30000));
		const auto output = QString::fromUtf8(child.readAll());
		qInfo() << "child exit status" << child.exitStatus() << "exit code" << child.exitCode();
		QCOMPARE(child.exitStatus(), QProcess::NormalExit);
		QCOMPARE(child.exitCode(), 0);
		QVERIFY2(output.contains(QStringLiteral("runAsService returned true")), qPrintable(output));

		// the service core booted out its server before the service exited
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(serverPid) == false);
	}

	// ------------------------------------------------------------------------------------------------------------
	// root tests (run by an administrator with VEYON_TEST_SYSTEM_DOMAIN=1, see systemDomainLifecycleAsRoot)

	void systemDomainLifecycleAsRoot()
	{
		SKIP_UNLESS_ROOT_TESTS()

		const auto target = QStringLiteral("system/") + SystemLabel;
		const OsXLaunchdJob job(OsXLaunchdDomain::system(), SystemLabel);
		const auto plist = job.plistPath();
		const auto cleanup = qScopeGuard([&]() {
			removeJob(target);
			QFile::remove(plist);
			QDir(RootTestDirectory).removeRecursively();
		});

		OsXServiceFunctions functions; // the production domain
		using StartMode = PlatformServiceFunctions::StartMode;
		QCOMPARE(plist, QStringLiteral("/Library/LaunchDaemons/%1.plist").arg(SystemLabel));
		QCOMPARE(functions.isRegistered(SystemLabel), false);
		QVERIFY(launchctlPrint(target).exitCode != 0);

		// install (Manual): root:wheel 0644 plist with the expected keys, not started
		QVERIFY(functions.installJob(SystemLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("600")}, StartMode::Manual));
		struct stat st{};
		QCOMPARE(stat(plist.toUtf8().constData(), &st), 0);
		QCOMPARE(st.st_uid, uid_t(0));
		QCOMPARE(st.st_gid, gid_t(0));
		QCOMPARE(st.st_mode & 07777, mode_t(0644));
		QCOMPARE(runCommand(QStringLiteral("/usr/bin/plutil"), {QStringLiteral("-lint"), plist}).exitCode, 0);
		QCOMPARE(plistValue(plist, QStringLiteral("Label")), SystemLabel);
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.0")), QStringLiteral("/bin/sleep"));
		QCOMPARE(plistValue(plist, QStringLiteral("ProgramArguments.1")), QStringLiteral("600"));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("false"));
		QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive")), QStringLiteral("<missing>"));
		QCOMPARE(plistValue(plist, QStringLiteral("ExitTimeOut")), QStringLiteral("30"));
		QVERIFY(functions.isRegistered(SystemLabel));
		QCOMPARE(functions.isRunning(SystemLabel), false);
		QVERIFY(launchctlPrint(target).exitCode != 0);

		// start: runs as root, pid equals launchctl print
		QVERIFY(functions.start(SystemLabel));
		const auto pid = launchctlPid(target);
		qInfo() << "system job pid" << pid << "ps:" << processUser(pid) << processCommand(pid);
		QVERIFY(pid > 0);
		QCOMPARE(int(job.pid()), pid);
		QCOMPARE(processUser(pid), QStringLiteral("root"));
		QCOMPARE(processCommand(pid), QStringLiteral("/bin/sleep"));
		QVERIFY(functions.isRunning(SystemLabel));
		QCOMPARE(launchctlPath(target), plist);

		// a second registration is refused
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("is already registered")));
		QCOMPARE(functions.installJob(SystemLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("601")}, StartMode::Auto), false);

		// stop
		QVERIFY(functions.stop(SystemLabel));
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(pid) == false);

		// Disabled: start refused
		QVERIFY(functions.setStartMode(SystemLabel, StartMode::Disabled));
		QCOMPARE(disabledState(SystemLabel, QStringLiteral("system")), QStringLiteral("disabled"));
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("failed to bootstrap")));
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("could not be loaded")));
		QCOMPARE(functions.start(SystemLabel), false);
		QCOMPARE(launchctlPrint(target).exitCode, 113);

		// Auto: enabled, RunAtLoad + KeepAlive
		QVERIFY(functions.setStartMode(SystemLabel, StartMode::Auto));
		QCOMPARE(disabledState(SystemLabel, QStringLiteral("system")), QStringLiteral("enabled"));
		QCOMPARE(plistValue(plist, QStringLiteral("RunAtLoad")), QStringLiteral("true"));
		QCOMPARE(plistValue(plist, QStringLiteral("KeepAlive.SuccessfulExit")), QStringLiteral("false"));
		QVERIFY(functions.start(SystemLabel));
		QVERIFY(launchctlPid(target) > 0);

		// uninstall
		QVERIFY(functions.uninstall(SystemLabel));
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(QFileInfo::exists(plist) == false);
		QCOMPARE(functions.isRegistered(SystemLabel), false);

		// negative: a copy of sleep owned by the session user (in a root-owned directory) is refused, no plist written
		QVERIFY(QDir().mkpath(RootTestDirectory));
		const auto userCopy = RootTestDirectory + QStringLiteral("/sleep");
		QVERIFY(QFile::copy(QStringLiteral("/bin/sleep"), userCopy));
		QCOMPARE(chown(userCopy.toUtf8().constData(), sudoUid(), 20), 0);
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("refusing to register .*is not owned by root")));
		QCOMPARE(functions.installJob(SystemLabel, {userCopy, QStringLiteral("600")}, StartMode::Manual), false);
		QVERIFY(QFileInfo::exists(plist) == false);
		QCOMPARE(launchctlPrint(target).exitCode, 113);
	}

	void guiAgentBootstrapAsRoot()
	{
		SKIP_UNLESS_ROOT_TESTS()

		const auto uid = sudoUid();
		const auto target = guiTarget(CoreLabel, uid);
		const auto plantedDirectory = RootTestDirectory + QStringLiteral("-planted");
		const auto cleanup = qScopeGuard([&]() {
			removeJob(target);
			QDir(RootTestDirectory).removeRecursively();
			QDir(plantedDirectory).removeRecursively();
		});

		// the daemon's view: root-owned plist directory, the session user's GUI domain
		const OsXLaunchdJob job(OsXLaunchdDomain::gui(uid, RootTestDirectory, true), CoreLabel);
		QVERIFY(job.writePlist(OsXServiceCore::agentJobDescription(CoreLabel, {QStringLiteral("/bin/sleep"), QStringLiteral("600")})));
		struct stat st{};
		QCOMPARE(stat(job.plistPath().toUtf8().constData(), &st), 0);
		QCOMPARE(st.st_uid, uid_t(0));
		QCOMPARE(st.st_mode & 07777, mode_t(0644));
		QCOMPARE(stat(RootTestDirectory.toUtf8().constData(), &st), 0);
		QCOMPARE(st.st_uid, uid_t(0));
		QCOMPARE(st.st_mode & 07777, mode_t(0755));

		// a job planted by the session user under the label (plist in a directory the user owns)
		QVERIFY(QDir().mkpath(plantedDirectory));
		QCOMPARE(chown(plantedDirectory.toUtf8().constData(), uid, 20), 0);
		const OsXLaunchdJob planted(OsXLaunchdDomain::gui(uid, plantedDirectory, false), CoreLabel);
		QVERIFY(planted.writePlist({{QStringLiteral("Label"), CoreLabel},
									{QStringLiteral("ProgramArguments"), QStringList{QStringLiteral("/bin/sleep"), QStringLiteral("601")}},
									{QStringLiteral("RunAtLoad"), true}}));
		QCOMPARE(chown(planted.plistPath().toUtf8().constData(), uid, 20), 0);
		const auto plantResult = runCommand(QStringLiteral("/bin/launchctl"),
											{QStringLiteral("asuser"), QString::number(uid), QStringLiteral("/bin/launchctl"),
											 QStringLiteral("bootstrap"), QStringLiteral("gui/%1").arg(uid), planted.plistPath()});
		QVERIFY2(plantResult.exitCode == 0, qPrintable(plantResult.output));
		QTRY_VERIFY(launchctlPid(target) > 0);
		const auto plantedPid = launchctlPid(target);
		QCOMPARE(launchctlPath(target), planted.plistPath());

		// production sequence of OsXServiceCore::startServer(): enable, bootstrap, verify - the foreign job is refused
		QVERIFY(job.setEnabled(true));
		QCOMPARE(job.bootstrap(), false);
		auto info = job.print();
		QVERIFY(info.loaded);
		QCOMPARE(job.isOwnJob(info, QStringLiteral("/bin/sleep")), false);
		QVERIFY(OsXServiceCore::bootoutAll({job}, 5000, 15000));
		QVERIFY(processExists(plantedPid) == false);

		QVERIFY(job.bootstrap());
		QTRY_VERIFY(launchctlPid(target) > 0);
		const auto pid = launchctlPid(target);
		info = job.print();
		QVERIFY(job.isOwnJob(info, QStringLiteral("/bin/sleep")));
		QCOMPARE(launchctlPath(target), job.plistPath());
		QCOMPARE(int(job.pid()), pid);

		// runs as the session user, not as root
		const auto user = getpwuid(uid);
		QVERIFY(user != nullptr);
		qInfo() << "agent pid" << pid << "user" << processUser(pid) << processCommand(pid);
		QCOMPARE(processUser(pid), QString::fromUtf8(user->pw_name));

		QVERIFY(job.bootout());
		QCOMPARE(launchctlPrint(target).exitCode, 113);
		QVERIFY(processExists(pid) == false);
	}

	void sessionMapSocketAsRoot()
	{
		SKIP_UNLESS_ROOT_TESTS()

		if (QFileInfo::exists(SessionMapSocket))
		{
			QSKIP("the session map socket exists (Veyon Service running?) - not touching it");
		}

		const auto uid = sudoUid();
		const auto user = getpwuid(uid);
		QVERIFY(user != nullptr);
		QTemporaryDir serverHome;
		QTemporaryDir lookupHome;
		QCOMPARE(chown(lookupHome.path().toUtf8().constData(), uid, user->pw_gid), 0);
		const auto logDirectory = QStringLiteral("/Library/Logs/Veyon");
		const auto logDirectoryExisted = QFileInfo::exists(logDirectory);

		QProcess server;
		const auto cleanup = qScopeGuard([&]() {
			server.kill();
			server.waitForFinished();
			QFile::remove(SessionMapSocket);
			for (const auto& log : QDir(logDirectory).entryInfoList({QStringLiteral("Veyon%1*").arg(ChildApplicationName)}))
			{
				QFile::remove(log.absoluteFilePath());
			}
			if (logDirectoryExisted == false)
			{
				QDir().rmdir(logDirectory);
			}
		});

		const auto childEnvironment = [](const QString& home) {
			QProcessEnvironment environment;
			environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
			environment.insert(QStringLiteral("HOME"), home);
			environment.insert(QStringLiteral("TMPDIR"), home);
			return environment;
		};

		// the service side: PlatformSessionManager as root on the real path
		server.setProcessEnvironment(childEnvironment(serverHome.path()));
		server.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		server.start(QCoreApplication::applicationFilePath(), {SessionMapServerArgument, QString::number(uid)});
		QVERIFY(server.waitForStarted());
		QString ready;
		QTRY_VERIFY_WITH_TIMEOUT((ready += QString::fromUtf8(server.readAllStandardOutput())).contains(QLatin1Char('\n')), 20000);
		ready = ready.trimmed();
		qInfo() << "server child:" << ready;
		QCOMPARE(ready, QStringLiteral("ready 0"));

		struct stat st{};
		QCOMPARE(lstat(SessionMapSocket.toUtf8().constData(), &st), 0);
		QVERIFY(S_ISSOCK(st.st_mode));
		QCOMPARE(st.st_uid, uid_t(0));

		// the server side of a session: an unprivileged process of the session user
		QProcess lookup;
		lookup.setProcessEnvironment(childEnvironment(lookupHome.path()));
		const auto gid = user->pw_gid;
		lookup.setChildProcessModifier([uid, gid]() {
			if (setgid(gid) != 0 || setuid(uid) != 0)
			{
				_exit(127);
			}
		});
		lookup.start(QCoreApplication::applicationFilePath(), {SessionMapLookupArgument, QString::number(uid)});
		QVERIFY(lookup.waitForFinished(30000));
		const auto result = QString::fromUtf8(lookup.readAllStandardOutput()).trimmed().section(QLatin1Char('\n'), -1);
		qInfo() << "lookup child:" << result;
		QCOMPARE(result, QStringLiteral("uid %1 session id 0").arg(uid));

		server.closeWriteChannel();
		QVERIFY(server.waitForFinished(15000));
		QCOMPARE(server.exitCode(), 0);
		QVERIFY(QFile::remove(SessionMapSocket));
		QCOMPARE(QFileInfo::exists(SessionMapSocket), false);
	}

private:
	static QStringList userLabels()
	{
		return {ServiceLabel, PidCheckLabel, UserDomainLabel, CoreLabel, RunAsServiceLabel, BootoutLabelA, BootoutLabelB};
	}

	static void removeTestJobs()
	{
		if (isRoot())
		{
			if (rootTestsEnabled())
			{
				removeJob(QStringLiteral("system/") + SystemLabel);
				QFile::remove(OsXLaunchdJob(OsXLaunchdDomain::system(), SystemLabel).plistPath());
				if (sudoUid() > 0)
				{
					removeJob(guiTarget(CoreLabel, sudoUid()));
				}
			}
			return;
		}

		for (const auto& label : userLabels())
		{
			removeJob(guiTarget(label));
		}
		QFile::remove(OsXLaunchdJob(OsXLaunchdDomain::currentUserGui(), ServiceLabel).plistPath());
	}
};



// child mode for runAsServiceHandlesSigterm: veyon-service's main() with an injected session source
static int runServiceChild(const QString& agentDirectory)
{
	const QList<OsXServiceCore::GuiSession> sessions{{getuid(), true, true}};
	OsXServiceFunctions functions(OsXLaunchdDomain::currentUserGui());
	const auto result = functions.runAsService(RunAsServiceLabel, [&]() {
		OsXServiceCore core([&sessions]() { return sessions; }, agentDirectory, RunAsServiceLabel,
							{QStringLiteral("/bin/sleep"), QStringLiteral("600")});
		core.run();
	});
	printf("runAsService returned %s\n", result ? "true" : "false");
	return result ? 0 : 1;
}



// child modes for sessionMapSocketAsRoot
static int runSessionMapServer(const QString& uid)
{
	VeyonCore::config().setMultiSessionModeEnabled(true);
	PlatformSessionManager manager;
	const auto sessionId = manager.openSession(uid);
	for (int i = 0; i < 100 && QFileInfo::exists(SessionMapSocket) == false; ++i)
	{
		QThread::msleep(50);
	}
	printf("ready %d\n", sessionId);
	fflush(stdout);

	// serve until the parent closes our stdin
	QFile input;
	if (input.open(stdin, QFile::ReadOnly))
	{
		input.readAll();
	}
	return 0;
}



static int runSessionMapLookup(const QString& uid)
{
	printf("uid %d session id %d\n", int(getuid()), PlatformSessionManager::resolveSessionId(uid));
	return 0;
}



int main(int argc, char** argv)
{
	if (argc == 2 && qstrcmp(argv[1], IgnoreSigtermArgument) == 0)
	{
		// a server instance that ignores SIGTERM (shutdown and foreign job tests)
		signal(SIGTERM, SIG_IGN);
		sleep(600);
		return 0;
	}

	QCoreApplication app(argc, argv);

	if (argc == 3 && (QString::fromLocal8Bit(argv[1]) == SessionMapServerArgument || QString::fromLocal8Bit(argv[1]) == SessionMapLookupArgument))
	{
		VeyonCore core(&app, VeyonCore::Component::CLI, ChildApplicationName);
		const auto uid = QString::fromLocal8Bit(argv[2]);
		return QString::fromLocal8Bit(argv[1]) == SessionMapServerArgument ? runSessionMapServer(uid) : runSessionMapLookup(uid);
	}

	// root tests do without VeyonCore: it would write configuration and log files as root
	std::unique_ptr<VeyonCore> core;
	if (isRoot() == false)
	{
		core = std::make_unique<VeyonCore>(&app, VeyonCore::Component::CLI, QStringLiteral("OsXServiceFunctionsTest"));
	}

	if (argc == 3 && QString::fromLocal8Bit(argv[1]) == ServiceChildArgument)
	{
		return runServiceChild(QString::fromLocal8Bit(argv[2]));
	}

	OsXServiceFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXServiceFunctionsTest.moc"
