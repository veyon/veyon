// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QDialog>
#include <QMessageBox>
#include <QProcess>
#include <QScopeGuard>
#include <QScreen>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QUuid>
#include <QWidget>
#include <QtTest>

#include "CoreFunctions.h"
#include "MacOSCoreNative.h"
#include "MacOSFileTrust.h"
#include "MacOSProcesses.h"
#include "MacOSSessionControl.h"
#include "Platform.h"
#include "VeyonCore.h"

#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

class MacOSCoreFunctionsTest : public QObject
{
	Q_OBJECT
private:
	static Veyon::Platform::CoreFunctions& core()
	{
		return VeyonCore::platform().coreFunctions();
	}

	static QByteArray run(const QString& program, const QStringList& args, int timeoutMs = 20000)
	{
		QProcess p;
		p.start(program, args);
		if (p.waitForFinished(timeoutMs) == false)
		{
			p.kill();
			p.waitForFinished();
		}
		return p.readAllStandardOutput();
	}

	static bool rootTestsEnabled()
	{
		return geteuid() == 0 && qEnvironmentVariableIntValue("VEYON_TEST_ROOT") == 1;
	}

	static QString login()
	{
		return QString::fromUtf8(getpwuid(geteuid())->pw_name);
	}

	static QByteArray readFile(const QString& path)
	{
		QFile f(path);
		return f.open(QFile::ReadOnly) ? f.readAll() : QByteArray();
	}

	static pid_t readPid(const QString& path)
	{
		return pid_t(readFile(path).trimmed().toInt());
	}

	struct WindowInfo
	{
		bool found = false;
		int layer = -1000;
		bool onScreen = false;
		int ownerPid = 0;
	};

	// independent source of truth: the window server's record of exactly this window
	static WindowInfo windowInfo(QWidget* widget)
	{
		WindowInfo result;
		const auto number = CGWindowID(MacOSCoreNative::windowNumber(widget));
		if (number == 0)
		{
			return result;
		}
		CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, number);
		if (list && CFArrayGetCount(list) > 0)
		{
			auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, 0));
			result.found = true;
			CFNumberGetValue(static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowLayer)), kCFNumberIntType, &result.layer);
			CFNumberGetValue(static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowOwnerPID)), kCFNumberIntType, &result.ownerPid);
			auto onScreen = static_cast<CFBooleanRef>(CFDictionaryGetValue(info, kCGWindowIsOnscreen));
			result.onScreen = onScreen && CFBooleanGetValue(onScreen);
		}
		if (list)
		{
			CFRelease(list);
		}
		return result;
	}

	static QString describe(const WindowInfo& info)
	{
		return QStringLiteral("found=%1 layer=%2 kCGWindowIsOnscreen=%3 owner=%4").arg(info.found).arg(info.layer).arg(info.onScreen).arg(info.ownerPid);
	}

	// on-screen windows of the menu bar (owner "Window Server"/"Control Centre", name "Menubar") as seen by the
	// window server, independent of NSApp.presentationOptions
	static int onScreenMenuBarWindows()
	{
		int count = 0;
		CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
		for (CFIndex i = 0; list && i < CFArrayGetCount(list); ++i)
		{
			auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, i));
			auto name = static_cast<CFStringRef>(CFDictionaryGetValue(info, kCGWindowName));
			if (name && CFStringCompare(name, CFSTR("Menubar"), 0) == kCFCompareEqualTo)
			{
				++count;
			}
		}
		if (list)
		{
			CFRelease(list);
		}
		return count;
	}

	// independent of Qt/AppKit state: LaunchServices' frontmost application
	static bool isFrontmost()
	{
		const auto front = run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("front")}).trimmed();
		const auto info = run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("info"), QStringLiteral("-only"), QStringLiteral("pid"), QString::fromUtf8(front)});
		return info.contains(QByteArray(QByteArray("pid = ") + QByteArray::number(getpid()) + ' '));
	}

	// waits for the expected number of on-screen menu bar windows; false only if this application stayed
	// frontmost the whole time and the menu bar still did not change
	static bool waitForMenuBarWindows(int expected, bool* observed)
	{
		*observed = false;
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < 5000)
		{
			processEventsFor(100);
			if (isFrontmost() == false)
			{
				const auto front = run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("front")}).trimmed();
				qInfo().noquote() << "not frontmost (focus taken by another application) - menu bar observation skipped; front:"
								  << run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("info"), QStringLiteral("-only"), QStringLiteral("name"), QString::fromUtf8(front)}).split('\n').value(0);
				return true;
			}
			if (onScreenMenuBarWindows() == expected)
			{
				*observed = true;
				return true;
			}
		}
		qWarning() << "frontmost, but" << onScreenMenuBarWindows() << "menu bar windows on screen instead of" << expected
				   << "options" << MacOSCoreNative::currentPresentationOptions();
		return false;
	}

	static void processEventsFor(int ms)
	{
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < ms)
		{
			QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
			QThread::msleep(5);
		}
	}

	QElapsedTimer m_functionTimer;

private Q_SLOTS:
	// the duration of every case: tells where the time goes when ctest's timeout hits
	void init()
	{
		m_functionTimer.start();
	}

	void cleanup()
	{
		qInfo() << QTest::currentTestFunction() << "took" << m_functionTimer.elapsed() << "ms";
	}

	void configurationAndBusAreNoOps()
	{
		QVERIFY(core().applyConfiguration());
		QVERIFY(core().prepareSessionBusAccess());
	}

	void nativeLoggingIsReadableFromLogShow()
	{
		const auto marker = QUuid::createUuid().toString(QUuid::WithoutBraces);
		core().initNativeLoggingSystem(QStringLiteral("MacOSCoreFunctionsTest"));
		core().writeToNativeLoggingSystem(QStringLiteral("veyon-test-error %1").arg(marker), Logger::LogLevel::Error);
		core().writeToNativeLoggingSystem(QStringLiteral("veyon-test-warn %1").arg(marker), Logger::LogLevel::Warning);
		core().writeToNativeLoggingSystem(QStringLiteral("veyon-test-crit %1").arg(marker), Logger::LogLevel::Critical);
		core().writeToNativeLoggingSystem(QStringLiteral("veyon-test-info %1").arg(marker), Logger::LogLevel::Info);
		core().writeToNativeLoggingSystem(QStringLiteral("veyon-test-debug %1").arg(marker), Logger::LogLevel::Debug);

		QByteArray out;
		for (int i = 0; i < 10 && out.contains(marker.toUtf8()) == false; ++i)
		{
			QTest::qSleep(500);
			out = run(QStringLiteral("/usr/bin/log"),
					  {QStringLiteral("show"), QStringLiteral("--last"), QStringLiteral("2m"),
					   QStringLiteral("--info"), QStringLiteral("--debug"), QStringLiteral("--style"), QStringLiteral("compact"),
					   QStringLiteral("--predicate"),
					   QStringLiteral("subsystem == \"io.veyon\" AND category == \"MacOSCoreFunctionsTest\"")});
		}
		qInfo().noquote() << out;
		QVERIFY(out.contains(marker.toUtf8()));
		QVERIFY(out.contains(QByteArray("veyon-test-error " + marker.toUtf8())));
		QVERIFY(out.contains(QByteArray("veyon-test-crit " + marker.toUtf8())));
		// level mapping as shown by log show: Error / Fault / Info / Default. Debug messages are never
		// persisted by os_log and only visible in "log stream --level debug".
		QVERIFY(QString::fromUtf8(out).contains(QRegularExpression(QStringLiteral("\\sE\\s.*veyon-test-error"))));
		QVERIFY(QString::fromUtf8(out).contains(QRegularExpression(QStringLiteral("\\sF\\s.*veyon-test-crit"))));
		QVERIFY(QString::fromUtf8(out).contains(QRegularExpression(QStringLiteral("\\sI\\s.*veyon-test-info"))));
		QVERIFY(QString::fromUtf8(out).contains(QRegularExpression(QStringLiteral("\\sDf\\s.*veyon-test-warn"))));
	}

	void screenSaverAssertion()
	{
		const auto before = run(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("-g"), QStringLiteral("assertions")});
		QVERIFY(before.contains("Veyon: screen saver") == false);

		core().disableScreenSaver();
		core().disableScreenSaver(); // idempotent
		const auto during = run(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("-g"), QStringLiteral("assertions")});
		qInfo().noquote() << during;
		QVERIFY(during.contains("PreventUserIdleDisplaySleep"));
		QVERIFY(during.contains("Veyon: screen saver and display sleep disabled"));
		QVERIFY(during.contains(QByteArray(QByteArray("pid ") + QByteArray::number(getpid()))));

		// second, independent API: the assertions IOKit attributes to this pid (QtTest holds one of its own)
		const auto assertionsOfThisProcess = []() {
			QStringList result;
			CFDictionaryRef byProcess = nullptr;
			if (IOPMCopyAssertionsByProcess(&byProcess) != kIOReturnSuccess || byProcess == nullptr)
			{
				return result;
			}
			const int pid = getpid();
			CFNumberRef key = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &pid);
			auto assertions = static_cast<CFArrayRef>(CFDictionaryGetValue(byProcess, key));
			for (CFIndex i = 0; assertions && i < CFArrayGetCount(assertions); ++i)
			{
				auto assertion = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(assertions, i));
				auto type = static_cast<CFStringRef>(CFDictionaryGetValue(assertion, kIOPMAssertionTypeKey));
				auto name = static_cast<CFStringRef>(CFDictionaryGetValue(assertion, kIOPMAssertionNameKey));
				const QString description = QString::fromCFString(type) + QLatin1Char('|') + QString::fromCFString(name);
				if (description.contains(QLatin1String("Veyon")))
				{
					result.append(description);
				}
			}
			CFRelease(key);
			CFRelease(byProcess);
			return result;
		};
		const auto held = assertionsOfThisProcess();
		qInfo() << "IOPMCopyAssertionsByProcess for own pid:" << held;
		QCOMPARE(held.count(QStringLiteral("PreventUserIdleDisplaySleep|Veyon: screen saver and display sleep disabled")), 1);
		// Note: that the screen saver really does not start (or the display does not sleep) over minutes of
		// inactivity cannot be observed in a test; the assertion is what macOS documents as preventing it.

		core().restoreScreenSaverSettings();
		const auto after = run(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("-g"), QStringLiteral("assertions")});
		QVERIFY(after.contains("Veyon: screen saver") == false);
		QVERIFY(assertionsOfThisProcess().isEmpty());
		core().restoreScreenSaverSettings(); // harmless when nothing is held
	}

	void isRunningAsAdminMatchesUid()
	{
		// independent source: id(1)
		const auto uid = run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-u")}).trimmed();
		qInfo() << "id -u:" << uid << "isRunningAsAdmin:" << core().isRunningAsAdmin();
		QVERIFY(uid.isEmpty() == false);
		QCOMPARE(core().isRunningAsAdmin(), uid == "0");
	}

	void genericUrlHandlerIsAbsoluteExecutable()
	{
		const QFileInfo fi(core().genericUrlHandler());
		QVERIFY(fi.isAbsolute());
		QVERIFY(fi.isExecutable());
	}

	void activeDesktopNameIsEmpty()
	{
		QVERIFY(core().activeDesktopName().isEmpty());
	}

	void applicationName()
	{
		// this very process: non-bundled executable name
		QCOMPARE(core().getApplicationName(getpid()), QStringLiteral("MacOSCoreFunctionsTest"));
		// well known processes
		QCOMPARE(core().getApplicationName(1), QStringLiteral("launchd"));
		// another user's (root) process
		const auto rootPid = run(QStringLiteral("/usr/bin/pgrep"), {QStringLiteral("-x"), QStringLiteral("logd")}).split('\n').value(0).toLongLong();
		QVERIFY(rootPid > 0);
		QCOMPARE(core().getApplicationName(rootPid), QStringLiteral("logd"));
		// GUI application: localized name
		const auto finderPid = run(QStringLiteral("/usr/bin/pgrep"), {QStringLiteral("-x"), QStringLiteral("Finder")}).split('\n').value(0).toLongLong();
		if (finderPid > 0)
		{
			QCOMPARE(core().getApplicationName(finderPid), QStringLiteral("Finder"));
		}
		// GUI application whose localized name differs from its executable name (e.g. "Control Centre" vs.
		// ControlCenter), picked dynamically; reference: LaunchServices' view via lsappinfo
		const auto list = QString::fromUtf8(run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("list")}));
		static const QRegularExpression entryPattern(QStringLiteral("^\\s*\\d+\\) \"([^\"]+)\" ASN:.*?executable path=\"([^\"]+)\".*?pid = (\\d+)"),
													 QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
		bool checkedDifferentName = false;
		for (const auto& entry : list.split(QRegularExpression(QStringLiteral("\n(?=\\s*\\d+\\) \")"))))
		{
			const auto match = entryPattern.match(entry);
			if (match.hasMatch() == false)
			{
				continue;
			}
			const auto name = match.captured(1);
			const auto executable = QFileInfo(match.captured(2)).fileName();
			const auto pid = match.captured(3).toLongLong();
			if (name == executable || pid <= 0 || name.contains(QLatin1Char('(')))
			{
				continue;
			}
			const auto reference = QString::fromUtf8(run(QStringLiteral("/usr/bin/lsappinfo"),
														 {QStringLiteral("info"), QStringLiteral("-only"), QStringLiteral("name"), QString::number(pid)}));
			qInfo() << "pid" << pid << "lsappinfo name" << name << "executable" << executable << "->" << core().getApplicationName(pid) << reference.trimmed();
			QVERIFY(reference.contains(QStringLiteral("\"%1\"").arg(name)));
			QCOMPARE(core().getApplicationName(pid), name);
			checkedDifferentName = true;
			break;
		}
		if (checkedDifferentName == false)
		{
			qWarning() << "no running application with a localized name different from its executable name";
		}

		// invalid ids
		QVERIFY(core().getApplicationName(Veyon::Platform::CoreFunctions::InvalidProcessId).isEmpty());
		QVERIFY(core().getApplicationName(0).isEmpty());
		QVERIFY(core().getApplicationName(99999999).isEmpty());
	}

	void displayDeviceName()
	{
		// independent source: NSScreen.localizedName per CGDirectDisplayID, queried in a separate process
		const auto jxa = run(QStringLiteral("/usr/bin/osascript"), {QStringLiteral("-l"), QStringLiteral("JavaScript"), QStringLiteral("-e"), QStringLiteral("ObjC.import('AppKit'); var r=[]; var s=$.NSScreen.screens; for (var i=0;i<s.count;i++){var x=s.objectAtIndex(i); "
																																							 "r.push(x.deviceDescription.objectForKey('NSScreenNumber').unsignedIntValue+'\\t'+x.localizedName.js);} r.join('\\n')")});
		QMap<CGDirectDisplayID, QString> nativeNames;
		for (const auto& line : QString::fromUtf8(jxa).trimmed().split(QLatin1Char('\n')))
		{
			const auto fields = line.split(QLatin1Char('\t'));
			if (fields.size() == 2)
			{
				nativeNames[fields[0].toUInt()] = fields[1];
			}
		}
		qInfo() << "NSScreen names by display id:" << nativeNames;

		CGDirectDisplayID displays[16]{};
		uint32_t displayCount = 0;
		QCOMPARE(CGGetActiveDisplayList(16, displays, &displayCount), kCGErrorSuccess);

		const auto screens = QGuiApplication::screens();
		QVERIFY(screens.isEmpty() == false);
		QCOMPARE(qsizetype(displayCount), screens.size());
		QCOMPARE(nativeNames.size(), screens.size());

		for (const auto* screen : screens)
		{
			// QScreen geometry and CGDisplayBounds share the global top-left based point coordinate space
			CGDirectDisplayID displayId = kCGNullDirectDisplay;
			for (uint32_t i = 0; i < displayCount; ++i)
			{
				const auto bounds = CGDisplayBounds(displays[i]);
				if (QRect(int(bounds.origin.x), int(bounds.origin.y), int(bounds.size.width), int(bounds.size.height)) == screen->geometry())
				{
					displayId = displays[i];
				}
			}
			QVERIFY(displayId != kCGNullDirectDisplay);

			const auto name = core().queryDisplayDeviceName(*screen);
			qInfo() << "screen" << screen->geometry() << "display id" << displayId << "builtin" << CGDisplayIsBuiltin(displayId)
					<< "->" << name << "NSScreen:" << nativeNames.value(displayId);
			QVERIFY(name.isEmpty() == false);
			QCOMPARE(name, nativeNames.value(displayId));
		}
	}

	void powerDecisionLogic()
	{
		using namespace MacOSCoreNative;
		QCOMPARE(powerMechanism(true), PowerMechanism::ShutdownTool);
		QCOMPARE(powerMechanism(false), PowerMechanism::LoginWindowEvent);
		QCOMPARE(shutdownToolArguments(PowerAction::Restart), (QStringList{QStringLiteral("-r"), QStringLiteral("now")}));
		QCOMPARE(shutdownToolArguments(PowerAction::ShutDown), (QStringList{QStringLiteral("-h"), QStringLiteral("now")}));
		QVERIFY(QFileInfo(QStringLiteral("/sbin/shutdown")).isExecutable());
		// build (but do NOT send) the Apple events for loginwindow
		QVERIFY(sendLoginWindowEvent(PowerAction::Restart, true));
		QVERIFY(sendLoginWindowEvent(PowerAction::ShutDown, true));
		QVERIFY(sendLoginWindowEvent(PowerAction::LogOut, true));
	}

	void powerRequestWiring()
	{
		using namespace MacOSCoreNative;
		const auto uid = run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-u")}).trimmed();
		const bool isRoot = uid == "0";
		QCOMPARE(powerMechanism(core().isRunningAsAdmin()), isRoot ? PowerMechanism::ShutdownTool : PowerMechanism::LoginWindowEvent);

		// nothing is executed or sent while the handler is set
		QList<QPair<PowerMechanism, QStringList>> requests;
		MacOSSessionControl::setPowerRequestHandler([&requests](PowerMechanism mechanism, const QStringList& command) {
			requests.append({mechanism, command});
		});
		QVERIFY(MacOSSessionControl::hasPowerRequestHandler()); // guard: never reach the real power actions below
		if (MacOSSessionControl::hasPowerRequestHandler())
		{
			core().reboot();
			core().powerDown(false);
			QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("installing updates")));
			core().powerDown(true);
		}
		MacOSSessionControl::setPowerRequestHandler({});
		QVERIFY(MacOSSessionControl::hasPowerRequestHandler() == false);

		qInfo() << "captured power requests:" << requests.size() << (requests.isEmpty() ? QStringList() : requests.first().second);
		QCOMPARE(requests.size(), 3);
		const auto mechanism = isRoot ? PowerMechanism::ShutdownTool : PowerMechanism::LoginWindowEvent;
		const auto restart = isRoot ? QStringList{QStringLiteral("/sbin/shutdown"), QStringLiteral("-r"), QStringLiteral("now")} : QStringList{QStringLiteral("loginwindow"), QStringLiteral("restart")};
		const auto halt = isRoot ? QStringList{QStringLiteral("/sbin/shutdown"), QStringLiteral("-h"), QStringLiteral("now")} : QStringList{QStringLiteral("loginwindow"), QStringLiteral("shutdown")};
		QCOMPARE(requests[0].first, mechanism);
		QCOMPARE(requests[0].second, restart);
		QCOMPARE(requests[1].second, halt);
		QCOMPARE(requests[2].second, halt);
	}

	void loginWindowAutomationPermission()
	{
		using namespace MacOSCoreNative;
		// never prompts; the gate in front of AESendMessage must agree with the raw TCC answer
		for (const auto action : {PowerAction::Restart, PowerAction::ShutDown, PowerAction::LogOut})
		{
			const auto status = loginWindowEventPermission(action);
			qInfo() << "AEDeterminePermissionToAutomateTarget(loginwindow," << int(action) << ") =" << status;
			QVERIFY(status == 0 || status == -1744 || status == -1743 || status == -600);
			if (status != 0)
			{
				QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("cannot request")));
			}
			QCOMPARE(checkLoginWindowEventPermission(action), status == 0);
		}
	}

	void trustedPathRule()
	{
		QString reason;
		QCOMPARE(MacOSFileTrust::trustedCanonicalPath(QStringLiteral("/bin/sh"), &reason), QStringLiteral("/bin/sh"));
		QCOMPARE(MacOSFileTrust::trustedCanonicalPath(QStringLiteral("/usr/bin/../bin/osascript")), QStringLiteral("/usr/bin/osascript"));

		// the Safari of the system resolves to the root:wheel cryptex on the Preboot volume (not via /Applications), so
		// it is accepted; a Safari update installed separately is stored in /Applications (root:admin 0775) like any
		// other application and is refused (e.g. on the GitHub runner images)
		const auto safariPath = QStringLiteral("/Applications/Safari.app/Contents/MacOS/Safari");
		const auto canonicalSafari = QFileInfo(safariPath).canonicalFilePath();
		const auto safari = MacOSFileTrust::trustedCanonicalPath(safariPath, &reason);
		qInfo() << "Safari" << canonicalSafari << "(strict) ->" << safari << reason;
		if (canonicalSafari.startsWith(QStringLiteral("/System/Volumes/Preboot/Cryptexes/")))
		{
			// independently of the implementation: a directory on the way which others can write to (e.g.
			// /System/Volumes/Preboot/Cryptexes on the GitHub runner images) makes it untrusted
			QString writableByOthers;
			for (auto directory = QFileInfo(canonicalSafari).path(); directory != QDir::rootPath();
				 directory = QFileInfo(directory).path())
			{
				struct stat status{};
				if (lstat(QFile::encodeName(directory).constData(), &status) == 0 && (status.st_mode & S_IWOTH))
				{
					writableByOthers = directory;
				}
			}
			if (writableByOthers.isEmpty())
			{
				QVERIFY2(safari == canonicalSafari, qPrintable(reason));
			}
			else
			{
				QVERIFY2(safari.isEmpty() && reason.contains(QLatin1String("writable by others")), qPrintable(reason));
			}
		}
		else if (canonicalSafari.startsWith(QStringLiteral("/Applications/")))
		{
			QVERIFY2(safari.isEmpty() && reason.isEmpty() == false, qPrintable(canonicalSafari));
		}

		// an application really stored in /Applications (root:admin 0775): admins may rename/replace it without a
		// password, so it is refused
		QString adminWritableApp;
		for (const auto& app : QDir(QStringLiteral("/Applications")).entryInfoList({QStringLiteral("*.app")}, QDir::Dirs))
		{
			for (const auto& exe : QDir(app.filePath() + QStringLiteral("/Contents/MacOS")).entryInfoList(QDir::Files))
			{
				if (exe.canonicalFilePath().startsWith(QStringLiteral("/Applications/")))
				{
					adminWritableApp = exe.filePath();
					break;
				}
			}
			if (adminWritableApp.isEmpty() == false)
			{
				break;
			}
		}
		qInfo().noquote() << run(QStringLiteral("/usr/bin/stat"), {QStringLiteral("-f"), QStringLiteral("%Su:%Sg %Sp %N"), QStringLiteral("/Applications")}).trimmed();
		if (adminWritableApp.isEmpty() == false)
		{
			const auto strict = MacOSFileTrust::trustedCanonicalPath(adminWritableApp, &reason);
			qInfo() << adminWritableApp << "->" << strict << reason;
			QVERIFY(strict.isEmpty());
			QVERIFY(reason.isEmpty() == false);
		}
		else
		{
			qWarning() << "no application stored in /Applications to check";
		}

		const auto refused = [](const QString& path, const char* expectedReason) {
			QString reason;
			const auto result = MacOSFileTrust::trustedCanonicalPath(path, &reason);
			qInfo() << path << "->" << result << reason;
			return result.isEmpty() && reason.contains(QLatin1String(expectedReason));
		};
		QVERIFY(refused(QStringLiteral("veyon-cli"), "not absolute"));
		QVERIFY(refused(QStringLiteral("/no/such/program"), "does not exist"));
		QVERIFY(refused(QStringLiteral("/private/tmp"), "writable by others"));
		QVERIFY(refused(QStringLiteral("/bin"), "not a regular file"));

		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto ownFile = dir.filePath(QStringLiteral("prog"));
		QVERIFY(QFile::copy(QStringLiteral("/usr/bin/true"), ownFile));
		QVERIFY(refused(ownFile, "not owned by root"));
		QVERIFY(refused(ownFile, "not owned by root"));
		// a symlink is resolved: the checked and the executed file are the same
		const auto link = dir.filePath(QStringLiteral("link"));
		QVERIFY(QFile::link(QStringLiteral("/bin/sh"), link));
		QCOMPARE(MacOSFileTrust::trustedCanonicalPath(link), QStringLiteral("/bin/sh"));
		QCOMPARE(MacOSFileTrust::trustedCanonicalPath(link), QStringLiteral("/bin/sh"));
		const auto linkToOwn = dir.filePath(QStringLiteral("link2"));
		QVERIFY(QFile::link(ownFile, linkToOwn));
		QVERIFY(refused(linkToOwn, "not owned by root"));

		// stat cross-check of an ancestor that makes the build tree untrusted
		const auto distCli = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("../../../../dist/Library/Application Support/Veyon/veyon-server.app/Contents/MacOS/veyon-cli"));
		if (QFileInfo::exists(distCli))
		{
			qInfo().noquote() << run(QStringLiteral("/usr/bin/stat"), {QStringLiteral("-f"), QStringLiteral("%Su:%Sg %Sp %N"), distCli}).trimmed();
			QVERIFY(refused(distCli, "not owned by root"));
			QVERIFY(refused(distCli, "not owned by root"));
		}
	}

	void extendedAclParser()
	{
		// ACLs added with chmod(1) to an own directory, cross-checked with ls -le
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto path = dir.path();
		const auto chmodAcl = [&path](const QString& entry) {
			QProcess p;
			p.start(QStringLiteral("/bin/chmod"), {QStringLiteral("+a"), entry, path});
			return p.waitForFinished(5000) && p.exitCode() == 0;
		};
		const auto listing = [&path]() { return run(QStringLiteral("/bin/ls"), {QStringLiteral("-led"), path}).trimmed(); };

		const auto file = dir.filePath(QStringLiteral("f"));
		QVERIFY(QFile::copy(QStringLiteral("/usr/bin/true"), file));
		const auto link = dir.filePath(QStringLiteral("l"));
		QVERIFY(QFile::link(file, link));

		QCOMPARE(MacOSFileTrust::writableAclEntry(path), QString());
		QVERIFY(chmodAcl(QStringLiteral("everyone deny delete,write")));
		QVERIFY(chmodAcl(QStringLiteral("user:%1 allow read,list,search,readattr,readextattr,readsecurity").arg(login())));
		qInfo().noquote() << listing();
		QCOMPARE(MacOSFileTrust::writableAclEntry(path), QString()); // deny and read-only entries are harmless

		QVERIFY(chmodAcl(QStringLiteral("group:staff allow add_subdirectory")));
		qInfo().noquote() << listing() << "->" << MacOSFileTrust::writableAclEntry(path);
		QCOMPARE(MacOSFileTrust::writableAclEntry(path), QStringLiteral("allow append/add_subdirectory"));

		QProcess p;
		p.start(QStringLiteral("/bin/chmod"), {QStringLiteral("+a"), QStringLiteral("everyone allow writesecurity"), file});
		QVERIFY(p.waitForFinished(5000) && p.exitCode() == 0);
		QCOMPARE(MacOSFileTrust::writableAclEntry(file), QStringLiteral("allow writesecurity"));
		// a symbolic link itself has no ACL; its target is not followed
		QCOMPARE(MacOSFileTrust::writableAclEntry(link), QString());

		// let QTemporaryDir clean up
		QVERIFY(QProcess::execute(QStringLiteral("/bin/chmod"), {QStringLiteral("-N"), path}) == 0);

		// system directories carry none
		for (const auto& system : {QStringLiteral("/"), QStringLiteral("/usr"), QStringLiteral("/usr/bin"), QStringLiteral("/bin/sh")})
		{
			QCOMPARE(MacOSFileTrust::writableAclEntry(system), QString());
		}
	}

	void rootOnlyTrustedPathRule()
	{
		if (rootTestsEnabled() == false)
		{
			QSKIP("needs root and VEYON_TEST_ROOT=1");
		}

		// root-owned test tree in a strictly trusted parent (/Library/Application Support is root:admin 0755)
		const auto base = QStringLiteral("/Library/Application Support/io.veyon.test-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
		const QString prog = base + QStringLiteral("/prog");
		QVERIFY(QDir().mkpath(base));
		QVERIFY(QFile::copy(QStringLiteral("/usr/bin/true"), prog));
		const auto sh = [](const QStringList& args) {
			QProcess p;
			p.start(args.first(), args.mid(1));
			return p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
		};
		QVERIFY(sh({QStringLiteral("/usr/sbin/chown"), QStringLiteral("-R"), QStringLiteral("root:wheel"), base}));
		QVERIFY(sh({QStringLiteral("/bin/chmod"), QStringLiteral("755"), base, prog}));
		qInfo().noquote() << run(QStringLiteral("/bin/ls"), {QStringLiteral("-led"), base, prog});

		QString reason;
		QCOMPARE(MacOSFileTrust::trustedCanonicalPath(prog, &reason), prog); // control

		// write ACL for the invoking user on the root-owned directory
		const auto user = qEnvironmentVariable("SUDO_USER", QStringLiteral("nobody"));
		QVERIFY(sh({QStringLiteral("/bin/chmod"), QStringLiteral("+a"), QStringLiteral("user:%1 allow add_file,delete_child").arg(user), base}));
		qInfo().noquote() << run(QStringLiteral("/bin/ls"), {QStringLiteral("-led"), base});
		QVERIFY(MacOSFileTrust::trustedCanonicalPath(prog, &reason).isEmpty());
		qInfo() << "ACL:" << reason;
		QVERIFY(reason.contains(QStringLiteral("ACL entry granting write access (allow write/add_file)")));

		// group staff (20) writable root-owned directory
		QVERIFY(sh({QStringLiteral("/bin/chmod"), QStringLiteral("-N"), base}));
		QVERIFY(sh({QStringLiteral("/usr/bin/chgrp"), QStringLiteral("20"), base}));
		QVERIFY(sh({QStringLiteral("/bin/chmod"), QStringLiteral("775"), base}));
		qInfo().noquote() << run(QStringLiteral("/bin/ls"), {QStringLiteral("-led"), base});
		QVERIFY(MacOSFileTrust::trustedCanonicalPath(prog, &reason).isEmpty());
		QCOMPARE(reason, QStringLiteral("%1 is writable by group 20").arg(base));

		QVERIFY(QDir(base).removeRecursively());
		QVERIFY(QFileInfo::exists(base) == false);
	}

	void rootOnlyAdminAndPower()
	{
		if (rootTestsEnabled() == false)
		{
			QSKIP("needs root and VEYON_TEST_ROOT=1");
		}
		QCOMPARE(run(QStringLiteral("/usr/bin/id"), {QStringLiteral("-u")}).trimmed(), QByteArray("0"));
		QVERIFY(core().isRunningAsAdmin());
		QCOMPARE(MacOSCoreNative::powerMechanism(core().isRunningAsAdmin()), MacOSCoreNative::PowerMechanism::ShutdownTool);
		// the captured /sbin/shutdown argv is asserted by powerRequestWiring() (run it in the same root run)

		// root does not start programs for other users either
		QTemporaryDir dir;
		const auto marker = dir.filePath(QStringLiteral("marker"));
		for (const auto& other : {qEnvironmentVariable("SUDO_USER", QStringLiteral("nobody")), QStringLiteral("nobody"), QStringLiteral("daemon")})
		{
			QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("another user's session is not supported")));
			QCOMPARE(core().runProgramAsUser(QStringLiteral("/usr/bin/touch"), {marker}, other, {}, {}), false);
		}
		QTest::qWait(300);
		QVERIFY(QFileInfo::exists(marker) == false);
	}

	void runProgramAsAdminRefusesUntrustedPrograms()
	{
		// must fail before osascript (no dialog): QProcess would not even be started. NEVER add a program here
		// that passes the strict rule - that would show the administrator password dialog.
		QStringList programs{QStringLiteral("veyon-cli"), QStringLiteral("/no/such/program"),
							 QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("MacOSCoreFunctionsTest"))};
		for (const auto& candidate : {QStringLiteral("/Applications/Veyon/veyon-configurator.app/Contents/MacOS/veyon-cli"),
									  QStringLiteral("/Applications/AdBlock.app/Contents/MacOS/AdBlock")})
		{
			if (QFileInfo::exists(candidate) &&
				MacOSFileTrust::trustedCanonicalPath(candidate).isEmpty())
			{
				programs.append(candidate);
			}
		}
		for (const auto& program : programs)
		{
			QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("refusing to run")));
			QElapsedTimer timer;
			timer.start();
			QCOMPARE(core().runProgramAsAdmin(program, {QStringLiteral("service"), QStringLiteral("start")}), false);
			QVERIFY(timer.elapsed() < 1000);
		}
	}

	void adminScriptQuoting()
	{
		const auto args = MacOSProcesses::adminScriptArguments(QStringLiteral("/bin/sh"), {}, true);
		const auto elevated = args.value(args.indexOf(QStringLiteral("end repeat")) + 2);
		qInfo().noquote() << "elevated statement:" << elevated;
		QVERIFY(elevated.startsWith(QStringLiteral("do shell script \"cd / && /usr/bin/env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin \" & cmd with prompt \"")));
		QVERIFY(elevated.endsWith(QStringLiteral("\" with administrator privileges")));
		QCOMPARE(MacOSProcesses::adminScriptArguments(QStringLiteral("/bin/sh"), {QStringLiteral("\" with prompt \"x")}, true).mid(0, 14), args.mid(0, 14));
		QCOMPARE(args.count(QStringLiteral("-e")), 7);

		// run the very same script, only without "with administrator privileges"
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto out = dir.filePath(QStringLiteral("argv.bin"));
		const auto pwned = [&](int n) { return dir.filePath(QStringLiteral("pwned%1").arg(n)); };

		const QStringList hostile{
			QStringLiteral("$(touch %1)").arg(pwned(1)),
			QStringLiteral("`touch %1`").arg(pwned(2)),
			QStringLiteral("\"; touch %1; \"").arg(pwned(3)),
			QStringLiteral("'; touch %1; '").arg(pwned(4)),
			QStringLiteral("a\nb; touch %1").arg(pwned(5)),
			QStringLiteral("x & touch %1 | cat > %1 ; touch %1").arg(pwned(6)),
			QStringLiteral("\" & (do shell script \"touch %1\") & \"").arg(pwned(7)),
			QStringLiteral("-e"),
			QStringLiteral("--"),
			QStringLiteral("a\\b\\\\c\\\""),
			QStringLiteral("it's"),
			QStringLiteral("a  b\tc"),
			QString(),
			QStringLiteral("Grüße ✓ 日本語 😀"),
			QStringLiteral("$HOME ${PATH} ~ * ? [a] !! #x"),
		};

		// argv dumper: program and parameters arrive as $0.. of a fixed sh script, written NUL separated
		const QStringList parameters = QStringList{QStringLiteral("-c"),
												   QStringLiteral("printf '%s\\0' \"$@\" > \"$0\""), out} +
			hostile;

		QProcess osascript;
		osascript.start(QStringLiteral("/usr/bin/osascript"), MacOSProcesses::adminScriptArguments(QStringLiteral("/bin/sh"), parameters, false));
		QVERIFY(osascript.waitForFinished(20000));
		qInfo().noquote() << "osascript exit" << osascript.exitCode() << osascript.readAllStandardError();
		QCOMPARE(osascript.exitCode(), 0);

		QFile file(out);
		QVERIFY(file.open(QFile::ReadOnly));
		// QProcess on macOS encodes arguments like file names (QFile::encodeName, Unicode NFD), so the
		// bytes any exec through QProcess produces are the NFD UTF-8 form; osascript itself keeps the bytes
		QByteArray expected;
		for (const auto& arg : hostile)
		{
			expected += arg.normalized(QString::NormalizationForm_D).toUtf8() + '\0';
		}
		const auto actual = file.readAll();

		// reference: the same dumper executed directly (no osascript, no shell)
		const auto directOut = dir.filePath(QStringLiteral("direct.bin"));
		QProcess direct;
		direct.start(QStringLiteral("/bin/sh"), QStringList{QStringLiteral("-c"), QStringLiteral("printf '%s\\0' \"$@\" > \"$0\""), directOut} + hostile);
		QVERIFY(direct.waitForFinished(10000));
		QFile directFile(directOut);
		QVERIFY(directFile.open(QFile::ReadOnly));
		const auto directBytes = directFile.readAll();
		directFile.remove();
		QCOMPARE(directBytes, expected);

		if (actual != expected)
		{
			qInfo() << "actual  " << actual;
			qInfo() << "expected" << expected;
		}
		QCOMPARE(actual.size(), expected.size());
		QCOMPARE(actual, expected);
		qInfo() << hostile.size() << "hostile arguments arrived byte-identical," << actual.size() << "bytes";

		for (int i = 1; i <= 7; ++i)
		{
			QVERIFY2(QFileInfo::exists(pwned(i)) == false, qPrintable(pwned(i)));
		}
		QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("argv.bin")});

		// exit code propagation: failing command -> osascript exit code != 0 (runProgramAsAdmin returns false)
		QProcess failing;
		failing.start(QStringLiteral("/usr/bin/osascript"), MacOSProcesses::adminScriptArguments(QStringLiteral("/usr/bin/false"), {}, false));
		QVERIFY(failing.waitForFinished(20000));
		QVERIFY(failing.exitCode() != 0);
	}

	void adminScriptEnvironment()
	{
		// the non-elevated equivalent of the exact same script, started with a hostile environment and working
		// directory; the child only reports yes/no per variable, the environment itself is never printed
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto out = dir.filePath(QStringLiteral("env.txt"));
		const QString probe = QStringLiteral(
			"for v in QT_PLUGIN_PATH DYLD_INSERT_LIBRARIES DYLD_LIBRARY_PATH VEYON_TEST_HOSTILE HOME USER; do "
			"eval \"[ -n \\\"\\${$v+x}\\\" ]\" && echo $v=yes || echo $v=no; done; "
			"echo PATH=$PATH; [ \"$(pwd -P)\" = / ] && echo cwd=root || echo cwd=other");

		// dyld ignores DYLD_* for the platform binary osascript only while System Integrity Protection is enabled
		// (it is disabled on the GitHub runner images); otherwise it would refuse to start osascript because of
		// the missing library, which says nothing about the script
		const auto sipEnabled = run(QStringLiteral("/usr/bin/csrutil"), {QStringLiteral("status")}).contains("status: enabled");
		qInfo() << "System Integrity Protection enabled:" << sipEnabled;

		// empty on success, otherwise what went wrong
		const auto runScript = [&](const QStringList& osascriptArguments) -> QString {
			QFile::remove(out);
			auto env = QProcessEnvironment::systemEnvironment();
			env.insert(QStringLiteral("QT_PLUGIN_PATH"), dir.path());
			if (sipEnabled)
			{
				env.insert(QStringLiteral("DYLD_INSERT_LIBRARIES"), dir.filePath(QStringLiteral("evil.dylib")));
			}
			env.insert(QStringLiteral("DYLD_LIBRARY_PATH"), dir.path());
			env.insert(QStringLiteral("VEYON_TEST_HOSTILE"), QStringLiteral("1"));
			QProcess osascript;
			osascript.setProcessEnvironment(env);
			osascript.setWorkingDirectory(dir.path());
			osascript.start(QStringLiteral("/usr/bin/osascript"), osascriptArguments);
			if (osascript.waitForFinished(20000) == false)
			{
				osascript.kill();
				osascript.waitForFinished();
				return QStringLiteral("osascript did not finish: %1").arg(osascript.errorString());
			}
			if (osascript.exitStatus() != QProcess::NormalExit || osascript.exitCode() != 0)
			{
				return QStringLiteral("osascript exit status %1 code %2: %3")
					.arg(int(osascript.exitStatus()))
					.arg(osascript.exitCode())
					.arg(QString::fromUtf8(osascript.readAllStandardError()).trimmed());
			}
			return {};
		};

		const QStringList parameters{QStringLiteral("-c"), QStringLiteral("{ ") + probe + QStringLiteral("; } > \"$0\""), out};
		const auto scriptError = runScript(MacOSProcesses::adminScriptArguments(QStringLiteral("/bin/sh"), parameters, false));
		QVERIFY2(scriptError.isEmpty(), qPrintable(scriptError));
		const auto result = QString::fromUtf8(readFile(out)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
		qInfo() << "child of the script:" << result;
		QCOMPARE(result, (QStringList{QStringLiteral("QT_PLUGIN_PATH=no"), QStringLiteral("DYLD_INSERT_LIBRARIES=no"), QStringLiteral("DYLD_LIBRARY_PATH=no"), QStringLiteral("VEYON_TEST_HOSTILE=no"), QStringLiteral("HOME=no"), QStringLiteral("USER=no"), QStringLiteral("PATH=/usr/bin:/bin:/usr/sbin:/sbin"), QStringLiteral("cwd=root")}));

		// control: the previous script ("do shell script cmd") passes caller environment and directory through,
		// so the probe above is able to see them (DYLD_* are already removed by dyld for the platform binary
		// osascript, which is why they are not part of this comparison)
		auto control = MacOSProcesses::adminScriptArguments(QStringLiteral("/bin/sh"), parameters, false);
		control[control.indexOf(QStringLiteral("end repeat")) + 2] = QStringLiteral("do shell script cmd");
		const auto controlError = runScript(control);
		QVERIFY2(controlError.isEmpty(), qPrintable(controlError));
		const auto controlResult = QString::fromUtf8(readFile(out));
		qInfo() << "control (old script):" << controlResult.split(QLatin1Char('\n'), Qt::SkipEmptyParts).filter(QRegularExpression(QStringLiteral("^(QT_|VEYON|cwd)")));
		QVERIFY(controlResult.contains(QStringLiteral("QT_PLUGIN_PATH=yes")));
		QVERIFY(controlResult.contains(QStringLiteral("VEYON_TEST_HOSTILE=yes")));
		QVERIFY(controlResult.contains(QStringLiteral("cwd=other")));
	}

	void runProgramAsUserStdinAndLifetime()
	{
		const auto login = QString::fromUtf8(getpwuid(geteuid())->pw_name);
		QTemporaryDir dir;
		QVERIFY(dir.isValid());

		// > 64 KiB binary data incl. NUL, CR, LF and invalid UTF-8
		QByteArray data;
		for (int i = 0; i < 200 * 1024; ++i)
		{
			data.append(char((i * 7919 + i / 251) & 0xff));
		}
		data.append("token\n");
		const auto out = dir.filePath(QStringLiteral("stdin.bin"));
		const auto done = dir.filePath(QStringLiteral("eof"));

		QElapsedTimer timer;
		timer.start();
		// cat only terminates on EOF, the marker is written afterwards
		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("cat > \"$0\"; touch \"$1\""), out, done},
										login, {}, data));
		qInfo() << "runProgramAsUser returned after" << timer.elapsed() << "ms";
		QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(done), 10000);
		QFile file(out);
		QVERIFY(file.open(QFile::ReadOnly));
		const auto received = file.readAll();
		QCOMPARE(received.size(), data.size());
		QVERIFY(received == data);
		qInfo() << "child received" << received.size() << "bytes identical, then EOF";

		// without data stdin is /dev/null (immediate EOF, no blocking reader)
		const auto out2 = dir.filePath(QStringLiteral("empty.bin"));
		const auto done2 = dir.filePath(QStringLiteral("eof2"));
		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("cat > \"$0\"; touch \"$1\""), out2, done2},
										login, {}, {}));
		QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(done2), 10000);
		QCOMPARE(QFileInfo(out2).size(), 0);

		// child keeps running after the function returned; relative program is looked up in PATH
		const auto pidFile = dir.filePath(QStringLiteral("pid"));
		QVERIFY(core().runProgramAsUser(QStringLiteral("sh"), {QStringLiteral("-c"), QStringLiteral("echo $$ > \"$0\"; exec sleep 30"), pidFile},
										QStringLiteral("SOMEDOMAIN\\") + login, {}, {}));
		QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(pidFile).size() > 0, 10000);
		QFile pf(pidFile);
		QVERIFY(pf.open(QFile::ReadOnly));
		const auto pid = pid_t(pf.readAll().trimmed().toInt());
		QVERIFY(pid > 0);
		QTest::qWait(1000);
		const auto ps = run(QStringLiteral("/bin/ps"), {QStringLiteral("-o"), QStringLiteral("uid=,ppid=,comm="), QStringLiteral("-p"), QString::number(pid)});
		qInfo().noquote() << "ps of started child" << pid << ":" << ps.trimmed();
		QVERIFY(ps.contains("sleep"));
		QCOMPARE(ps.trimmed().split(' ').first().toInt(), int(geteuid()));
		QCOMPARE(::kill(pid, SIGTERM), 0); // started by this test
		QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) != 0, 5000);

		// not startable program
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("failed to start")));
		QCOMPARE(core().runProgramAsUser(QStringLiteral("/no/such/program"), {}, login, {}, {}), false);
	}

	void runProgramAsUserStdinWithoutEventLoop()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto out = dir.filePath(QStringLiteral("stdin.bin"));
		const auto done = dir.filePath(QStringLiteral("eof"));
		QByteArray data(300 * 1024, 'x'); // more than a pipe buffer
		data.append("token-without-loop\n");

		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("cat > \"$0\"; touch \"$1\""), out, done},
										login(), {}, data));
		// no event processing from here on: only what runProgramAsUser() delivered itself can arrive
		for (int i = 0; i < 100 && QFileInfo::exists(done) == false; ++i)
		{
			::usleep(50000);
		}
		QVERIFY(QFileInfo::exists(done)); // EOF was delivered as well
		QCOMPARE(readFile(out), data);
		qInfo() << "without event loop the child read" << data.size() << "bytes and EOF";

		// a program which never reads stdin must not block the caller for more than the bound
		const auto pidFile = dir.filePath(QStringLiteral("pid"));
		QElapsedTimer timer;
		timer.start();
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("did not read its standard input")));
		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("echo $$ > \"$0\"; exec sleep 30"), pidFile},
										login(), {}, QByteArray(1024 * 1024, 'y')));
		qInfo() << "non-reading child: returned after" << timer.elapsed() << "ms";
		QVERIFY(timer.elapsed() < 8000);
		QTRY_VERIFY(readPid(pidFile) > 0);
		QCOMPARE(::kill(readPid(pidFile), SIGTERM), 0); // started by this test
	}

	void runProgramAsUserDoesNotLeakDescriptors()
	{
		// listening socket without FD_CLOEXEC, like libvncserver's
		const int s = ::socket(AF_INET, SOCK_STREAM, 0);
		QVERIFY(s >= 0);
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		QCOMPARE(::bind(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
		QCOMPARE(::listen(s, 1), 0);
		socklen_t length = sizeof(address);
		QCOMPARE(::getsockname(s, reinterpret_cast<sockaddr*>(&address), &length), 0);
		const auto port = QByteArray::number(ntohs(address.sin_port));
		QCOMPARE(::fcntl(s, F_GETFD) & FD_CLOEXEC, 0);

		QTemporaryDir dir;
		const auto out = dir.filePath(QStringLiteral("lsof.txt"));
		const auto done = dir.filePath(QStringLiteral("done"));
		// the child lists its own internet sockets and file descriptors (lsof replaces the shell, same pid)
		const auto script = QStringLiteral("/usr/sbin/lsof -a -p $$ -d 0-1000 -F fn > \"$0\"; touch \"$1\"");
		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), script, out, done}, login(), {}, {}));
		QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(done), 20000);
		const auto childFds = readFile(out);
		qInfo().noquote() << "child fds:" << QString::fromUtf8(childFds).replace(QLatin1Char('\n'), QLatin1Char(' '));
		QVERIFY(childFds.contains("\nf0\n") || childFds.startsWith("p"));
		QVERIFY(childFds.contains(QByteArray(":" + port)) == false);

		// control: a plain QProcess child does inherit it, so the check above is able to see the socket
		QFile::remove(done);
		QProcess plain;
		plain.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), script, out, done});
		QVERIFY(plain.waitForFinished(20000));
		qInfo() << "control child sees port" << port << ":" << readFile(out).contains(QByteArray(":" + port));
		QVERIFY(readFile(out).contains(QByteArray(":" + port)));

		::close(s);
	}

	void runProgramAsUserNewSession()
	{
		QTemporaryDir dir;
		const auto pidFile = dir.filePath(QStringLiteral("pid"));
		QVERIFY(core().runProgramAsUser(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("echo $$ > \"$0\"; exec sleep 30"), pidFile},
										login(), {}, {}));
		QTRY_VERIFY_WITH_TIMEOUT(readPid(pidFile) > 0, 10000);
		const auto pid = readPid(pidFile);
		const auto ps = run(QStringLiteral("/bin/ps"), {QStringLiteral("-o"), QStringLiteral("pid=,pgid="), QStringLiteral("-p"), QString::number(pid), QStringLiteral("-p"), QString::number(getpid())});
		qInfo().noquote() << "ps pid,pgid (child, test):" << ps.simplified() << "| getsid child" << getsid(pid) << "own" << getsid(0) << "own pgid" << getpgrp();
		QCOMPARE(getpgid(pid), pid); // process group leader of its own group ...
		QCOMPARE(getsid(pid), pid);	 // ... and session
		QVERIFY(getpgid(pid) != getpgrp());
		QVERIFY(getsid(pid) != getsid(0));
		QVERIFY(ps.simplified().contains(QByteArray(QByteArray::number(pid) + ' ' + QByteArray::number(pid))));
		QCOMPARE(::kill(pid, SIGTERM), 0); // started by this test
	}

	void runProgramAsUserSurvivesLaunchdJobExit_data()
	{
		QTest::addColumn<bool>("viaRunProgramAsUser");
		QTest::newRow("runProgramAsUser") << true;
		QTest::newRow("control: plain QProcess") << false;
	}

	void runProgramAsUserSurvivesLaunchdJobExit()
	{
		// a real launchd agent (like veyon-server) starts a program and exits; launchd then kills the
		// remaining processes of the job's process group
		QFETCH(bool, viaRunProgramAsUser);
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto pidFile = dir.filePath(QStringLiteral("pid"));
		const auto label = QStringLiteral("io.veyon.test.runprogram.%1").arg(QUuid::createUuid().toString(QUuid::Id128));
		const auto plist = dir.filePath(label + QStringLiteral(".plist"));
		QSettings settings(plist, QSettings::NativeFormat);
		settings.setValue(QStringLiteral("Label"), label);
		settings.setValue(QStringLiteral("ProgramArguments"), QStringList{QCoreApplication::applicationFilePath(), QStringLiteral("--launchd-helper"), viaRunProgramAsUser ? QStringLiteral("1") : QStringLiteral("0"), pidFile});
		settings.setValue(QStringLiteral("RunAtLoad"), true);
		settings.sync();
		QCOMPARE(settings.status(), QSettings::NoError);

		const auto domain = QStringLiteral("gui/%1").arg(geteuid());
		QProcess bootstrap;
		bootstrap.start(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootstrap"), domain, plist});
		QVERIFY(bootstrap.waitForFinished(10000));
		QCOMPARE(bootstrap.exitCode(), 0);

		QTRY_VERIFY_WITH_TIMEOUT(readPid(pidFile) > 0, 15000);
		const auto child = readPid(pidFile);
		// wait until the job itself has exited (launchctl print shows no pid any more)
		QTRY_VERIFY_WITH_TIMEOUT(run(QStringLiteral("/bin/launchctl"), {QStringLiteral("print"), domain + QLatin1Char('/') + label}).contains("\tpid = ") == false, 15000);
		QTest::qWait(1500);
		const bool alive = ::kill(child, 0) == 0;
		qInfo() << (viaRunProgramAsUser ? "runProgramAsUser" : "plain QProcess") << "child" << child << "alive after job exit:" << alive;

		run(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), domain + QLatin1Char('/') + label});
		if (alive)
		{
			::kill(child, SIGTERM); // started by this test
		}
		QCOMPARE(alive, viaRunProgramAsUser);
	}

	void runProgramAsUserCommandResolution()
	{
		using F = MacOSProcesses;
		const QStringList args{QStringLiteral("-x"), QStringLiteral("a b")};
		QCOMPARE(F::userProgramCommand(QStringLiteral("sh"), args), QStringList{QStringLiteral("/bin/sh")} + args);
		QCOMPARE(F::userProgramCommand(QStringLiteral("/bin/sh"), args), QStringList{QStringLiteral("/bin/sh")} + args);
		QCOMPARE(F::userProgramCommand(QStringLiteral("Calculator"), {}),
				 (QStringList{QStringLiteral("/usr/bin/open"), QStringLiteral("-a"), QStringLiteral("/System/Applications/Calculator.app")}));
		QCOMPARE(F::userProgramCommand(QStringLiteral("Calculator.app"), args),
				 (QStringList{QStringLiteral("/usr/bin/open"), QStringLiteral("-a"), QStringLiteral("/System/Applications/Calculator.app"), QStringLiteral("--args")} + args));
		QCOMPARE(F::userProgramCommand(QStringLiteral("/System/Applications/TextEdit.app"), {}),
				 (QStringList{QStringLiteral("/usr/bin/open"), QStringLiteral("-a"), QStringLiteral("/System/Applications/TextEdit.app")}));
		qInfo() << "Safari ->" << F::userProgramCommand(QStringLiteral("Safari"), {});
		QCOMPARE(F::userProgramCommand(QStringLiteral("Safari"), {}).value(0), QStringLiteral("/usr/bin/open"));
		QVERIFY(F::userProgramCommand(QStringLiteral("io-veyon-no-such-program"), {}).isEmpty());
		QVERIFY(F::userProgramCommand(QStringLiteral("../sh"), {}).value(0) == QStringLiteral("../sh"));
		QVERIFY(F::userProgramCommand(QString(), {}).isEmpty());

		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("neither an executable")));
		QCOMPARE(core().runProgramAsUser(QStringLiteral("io-veyon-no-such-program"), {}, login(), {}, {}), false);
	}

	void runProgramAsUserLaunchesApplication_data()
	{
		QTest::addColumn<QString>("program");
		QTest::newRow("bundle path") << QStringLiteral("/System/Applications/Calculator.app");
		QTest::newRow("bare name") << QStringLiteral("Calculator");
	}

	void runProgramAsUserLaunchesApplication()
	{
		QFETCH(QString, program);
		const auto runningPids = []() {
			return run(QStringLiteral("/usr/bin/pgrep"), {QStringLiteral("-x"), QStringLiteral("-U"), QString::number(geteuid()), QStringLiteral("Calculator")}).trimmed();
		};
		if (runningPids().isEmpty() == false)
		{
			QSKIP("Calculator is already running - not touching an instance the user opened");
		}

		QVERIFY(core().runProgramAsUser(program, {}, login(), {}, {}));
		QTRY_VERIFY_WITH_TIMEOUT(runningPids().isEmpty() == false, 15000);
		const auto pid = pid_t(runningPids().split('\n').first().toInt());
		// terminate exactly the instance started by this test, also if an assertion below fails
		const auto terminate = qScopeGuard([pid]() { ::kill(pid, SIGTERM); });
		const auto info = run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("info"), QStringLiteral("-only"), QStringLiteral("bundleID"), QString::number(pid)});
		qInfo().noquote() << program << "-> started Calculator pid" << pid << info.trimmed();
		QVERIFY(info.contains("com.apple.calculator"));

		QCOMPARE(::kill(pid, SIGTERM), 0);
		QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) != 0, 10000);
	}

	void runProgramAsUserRefusesOtherUsers()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto marker = dir.filePath(QStringLiteral("marker"));

		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("failed to resolve user")));
		QCOMPARE(core().runProgramAsUser(QStringLiteral("/usr/bin/touch"), {marker}, QStringLiteral("io-veyon-no-such-user"), {}, {}), false);
		QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("failed to resolve user")));
		QCOMPARE(core().runProgramAsUser(QStringLiteral("/usr/bin/touch"), {marker}, QString(), {}, {}), false);
		for (const auto& other : {QStringLiteral("root"), QStringLiteral("daemon"), QStringLiteral("nobody")})
		{
			QVERIFY(getpwnam(other.toUtf8().constData()) != nullptr);
			QTest::ignoreMessage(QtCriticalMsg, QRegularExpression(QStringLiteral("another user's session is not supported")));
			QCOMPARE(core().runProgramAsUser(QStringLiteral("/usr/bin/touch"), {marker}, other, {}, QByteArrayLiteral("x\n")), false);
		}
		QTest::qWait(500);
		QVERIFY(QFileInfo::exists(marker) == false);
	}

	void raiseWindowLevels()
	{
		QWidget w;
		w.setWindowTitle(QStringLiteral("raiseWindowLevels"));
		w.setGeometry(100, 100, 300, 200);
		w.show();
		QVERIFY(QTest::qWaitForWindowExposed(&w));
		QTRY_VERIFY2(windowInfo(&w).onScreen, qPrintable(describe(windowInfo(&w))));
		QCOMPARE(windowInfo(&w).layer, 0);
		QCOMPARE(windowInfo(&w).ownerPid, int(getpid()));

		core().raiseWindow(&w, false);
		processEventsFor(200);
		QCOMPARE(windowInfo(&w).layer, 0);

		core().raiseWindow(&w, true);
		core().raiseWindow(nullptr, true);
		QVERIFY(w.isVisible());
		// the level is applied asynchronously by the window server
		QTRY_VERIFY2(windowInfo(&w).layer == 25, qPrintable(describe(windowInfo(&w)))); // NSStatusWindowLevel
		QVERIFY2(windowInfo(&w).onScreen, qPrintable(describe(windowInfo(&w))));
		qInfo() << "after raiseWindow(stayOnTop):" << describe(windowInfo(&w));

		// frontmost only if the activation was granted (another GUI test may hold the focus); Launch Services
		// learns about the activation asynchronously, so lsappinfo may still report the previous application
		const auto frontApplication = []() {
			const auto frontAsn = run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("front")}).trimmed();
			return run(QStringLiteral("/usr/bin/lsappinfo"), {QStringLiteral("info"), QStringLiteral("-only"), QStringLiteral("pid"), QString::fromUtf8(frontAsn)}).trimmed();
		};
		// "pid = 123" or ""pid"=123", depending on the version of macOS
		const QRegularExpression ownPid(QStringLiteral("\"?pid\"?\\s*=\\s*%1\\b").arg(getpid()));
		qInfo().noquote() << "lsappinfo front:" << frontApplication() << "own pid" << getpid() << "active" << QGuiApplication::applicationState();
		if (QGuiApplication::applicationState() == Qt::ApplicationActive)
		{
			QTRY_VERIFY2_WITH_TIMEOUT(ownPid.match(QString::fromUtf8(frontApplication())).hasMatch(),
									  qPrintable(QStringLiteral("front: %1, own pid %2").arg(QString::fromUtf8(frontApplication())).arg(getpid())),
									  5000);
		}
	}

	void raiseWindowCollectionBehaviors_data()
	{
		QTest::addColumn<QString>("kind");
		QTest::addColumn<quint64>("presetBehavior");
		// TextMessageFeaturePlugin: QMessageBox, show(), raiseWindow(messageBox, true)
		QTest::newRow("message box like textmessage") << QStringLiteral("messagebox") << quint64(0);
		// DesktopAccessDialog / PowerControl: QMessageBox/QDialog raised before exec()
		QTest::newRow("dialog") << QStringLiteral("dialog") << quint64(0);
		QTest::newRow("MoveToActiveSpace preset") << QStringLiteral("widget") << quint64(1 << 1);
		QTest::newRow("CanJoinAllSpaces preset") << QStringLiteral("widget") << quint64(1 << 0);
		QTest::newRow("FullScreenPrimary preset") << QStringLiteral("widget") << quint64(1 << 7);
		QTest::newRow("FullScreenNone|Transient preset") << QStringLiteral("widget") << quint64((1 << 9) | (1 << 3));
	}

	void raiseWindowCollectionBehaviors()
	{
		QFETCH(QString, kind);
		QFETCH(quint64, presetBehavior);

		std::unique_ptr<QWidget> window;
		if (kind == QLatin1String("messagebox"))
		{
			auto box = new QMessageBox(QMessageBox::Information, QStringLiteral("Message from teacher"), QStringLiteral("text"));
			box->setTextFormat(Qt::RichText);
			box->setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::TextSelectableByKeyboard);
			// like TextMessageFeaturePlugin: the native message box would block show() until it is closed
			box->setOption(QMessageBox::Option::DontUseNativeDialog);
			window.reset(box);
		}
		else if (kind == QLatin1String("dialog"))
		{
			window.reset(new QDialog);
		}
		else
		{
			window.reset(new QWidget);
		}
		window->resize(300, 150);
		window->show();
		QVERIFY(QTest::qWaitForWindowExposed(window.get()));
		if (presetBehavior != 0)
		{
			QVERIFY(MacOSCoreNative::setWindowCollectionBehavior(window.get(), presetBehavior));
		}
		const auto before = MacOSCoreNative::windowCollectionBehavior(window.get());

		core().raiseWindow(window.get(), true); // used to throw NSInternalInconsistencyException and abort
		const auto after = MacOSCoreNative::windowCollectionBehavior(window.get());
		qInfo() << kind << "collection behavior before" << before << "after" << after;
		QVERIFY(after & (1 << 0));		  // CanJoinAllSpaces
		QVERIFY((after & (1 << 1)) == 0); // not MoveToActiveSpace
		const auto fullScreenBits = after & ((1 << 7) | (1 << 8) | (1 << 9));
		QVERIFY(fullScreenBits == (1 << 7) || fullScreenBits == (1 << 8) || fullScreenBits == (1 << 9)); // exactly one
		QTRY_VERIFY2(windowInfo(window.get()).layer == 25 && windowInfo(window.get()).onScreen, qPrintable(describe(windowInfo(window.get()))));

		core().raiseWindow(window.get(), true); // repeated: idempotent
		QCOMPARE(MacOSCoreNative::windowCollectionBehavior(window.get()), after);
	}

	void systemUiStateLockUnlockRelock()
	{
		QWidget w;
		w.setGeometry(100, 100, 300, 200);
		w.show();
		QVERIFY(QTest::qWaitForWindowExposed(&w));
		core().raiseWindow(&w, false);
		// the options only apply while this application is active; another GUI test may hold the focus
		QTRY_VERIFY_WITH_TIMEOUT(QGuiApplication::applicationState() == Qt::ApplicationActive, 3000);
		const auto active = QGuiApplication::applicationState() == Qt::ApplicationActive;
		const auto original = MacOSCoreNative::currentPresentationOptions();
		const auto menuBarsBefore = onScreenMenuBarWindows();
		qInfo() << "original options" << original << "active" << active << "menu bar windows on screen" << menuBarsBefore;

		for (int round = 1; round <= 2; ++round) // second round: re-lock right after unlock
		{
			core().setSystemUiState(false);
			// like LockWidget: raise (and activate) after disabling - the options apply only while active, and
			// macOS hands the focus back to e.g. Finder after an unlock (the reason a re-lock looked ignored)
			core().raiseWindow(&w, false);
			const auto hidden = MacOSCoreNative::currentPresentationOptions();
			QCOMPARE(hidden & 490, quint64(490)); // HideDock|HideMenuBar|DisableProcessSwitching|ForceQuit|SessionTermination|HideApplication
			core().setSystemUiState(false);		  // twice must not lose the original
			QCOMPARE(MacOSCoreNative::currentPresentationOptions(), hidden);
			bool observed = false;
			if (active && menuBarsBefore > 0)
			{
				// independent observation: the window server no longer shows the menu bar
				QVERIFY(waitForMenuBarWindows(0, &observed));
				qInfo() << "round" << round << "menu bar hidden observed in the window server:" << observed;
			}
			core().setSystemUiState(true);
			QCOMPARE(MacOSCoreNative::currentPresentationOptions(), original);
			if (active && menuBarsBefore > 0)
			{
				QVERIFY(waitForMenuBarWindows(menuBarsBefore, &observed));
				qInfo() << "round" << round << "menu bar shown again observed in the window server:" << observed;
			}
			core().setSystemUiState(true);
			QCOMPARE(MacOSCoreNative::currentPresentationOptions(), original);
			qInfo() << "round" << round << "locked options" << hidden;
		}
	}

	void systemUiStateWithAutoHidePreset()
	{
		// used to abort: "Both NSApplicationPresentationHideMenuBar and NSApplicationPresentationAutoHideMenuBar"
		QWidget w;
		w.show();
		QVERIFY(QTest::qWaitForWindowExposed(&w));
		QVERIFY(MacOSCoreNative::setSystemUiState(true));
		// AutoHideDock | AutoHideMenuBar, as an application (or Qt) may have set them
		const auto preset = quint64(1 | 4);
		QVERIFY(MacOSCoreNative::setPresentationOptions(preset));
		QCOMPARE(MacOSCoreNative::currentPresentationOptions(), preset);

		core().setSystemUiState(false);
		const auto locked = MacOSCoreNative::currentPresentationOptions();
		qInfo() << "auto-hide preset" << preset << "locked" << locked;
		QCOMPARE(locked & 490, quint64(490));
		QCOMPARE(locked & 5, quint64(0));
		core().setSystemUiState(true);
		QCOMPARE(MacOSCoreNative::currentPresentationOptions(), preset);
		QVERIFY(MacOSCoreNative::setPresentationOptions(0));
	}

	void systemUiStateLockWidgetSequence_data()
	{
		QTest::addColumn<bool>("fullScreenFirst");
		// LockWidget: setSystemUiState(false), showFullScreen(), raiseWindow(this, true) ... setSystemUiState(true)
		QTest::newRow("LockWidget order") << false;
		// a full-screen window exists before the lock (options 1029 = FullScreen|AutoHideMenuBar|AutoHideDock)
		QTest::newRow("full-screen window first") << true;
	}

	void systemUiStateLockWidgetSequence()
	{
		QFETCH(bool, fullScreenFirst);
		const auto original = MacOSCoreNative::currentPresentationOptions();

		auto w = std::make_unique<QWidget>();
		if (fullScreenFirst)
		{
			w->showFullScreen();
			QTRY_VERIFY_WITH_TIMEOUT(MacOSCoreNative::currentPresentationOptions() & 1024, 5000);
			qInfo() << "full-screen options before the lock" << MacOSCoreNative::currentPresentationOptions();
		}
		core().setSystemUiState(false); // used to abort with 1029
		if (fullScreenFirst == false)
		{
			w->showFullScreen();
		}
		core().raiseWindow(w.get(), true);
		processEventsFor(1500);
		const auto locked = MacOSCoreNative::currentPresentationOptions();
		qInfo() << "locked + full screen:" << locked << describe(windowInfo(w.get()));
		QVERIFY(windowInfo(w.get()).onScreen);

		core().setSystemUiState(true);
		w.reset();
		processEventsFor(1500);
		qInfo() << "after unlock and window gone:" << MacOSCoreNative::currentPresentationOptions();

		// re-lock right after the unlock takes effect
		core().setSystemUiState(false);
		QCOMPARE(MacOSCoreNative::currentPresentationOptions() & 490, quint64(490));
		core().setSystemUiState(true);
		QTRY_COMPARE_WITH_TIMEOUT(MacOSCoreNative::currentPresentationOptions(), original, 5000);
	}
};

// launchd job helper for runProgramAsUserSurvivesLaunchdJobExit: starts "sleep" and exits right away
static int launchdHelper(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	const auto pidFile = QString::fromLocal8Bit(argv[3]);
	const QStringList arguments{QStringLiteral("-c"), QStringLiteral("echo $$ > \"$0\"; exec sleep 60"), pidFile};
	if (qstrcmp(argv[2], "1") == 0)
	{
		Veyon::Platform::CoreFunctions core;
		core.runProgramAsUser(QStringLiteral("/bin/sh"), arguments, QString::fromUtf8(getpwuid(geteuid())->pw_name), {}, {});
	}
	else
	{
		auto process = new QProcess;
		process->start(QStringLiteral("/bin/sh"), arguments);
		process->waitForStarted();
	}
	for (int i = 0; i < 100 && QFileInfo(pidFile).size() == 0; ++i)
	{
		QThread::msleep(50);
	}
	::_exit(0);
}

int main(int argc, char** argv)
{
	if (argc == 4 && qstrcmp(argv[1], "--launchd-helper") == 0)
	{
		return launchdHelper(argc, argv);
	}

	QApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("MacOSCoreFunctionsTest"),
				   VeyonCore::minimalInitialization());
	MacOSCoreFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "MacOSCoreFunctionsTest.moc"
