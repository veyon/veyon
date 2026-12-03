// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

// Live test of OsXInputDeviceFunctions and OsXKeyboardShortcutTrapper with real CGEventTaps.
//
// SAFETY: input is really blocked while a scenario runs. Therefore every scenario runs in a child process
// (this executable with --scenario=<name>) which the parent kills with SIGKILL after 10 seconds and which
// kills itself with alarm() after 8 seconds; the kernel then removes the child's event taps. Input is
// blocked for well below 2 seconds (asserted). Every event a scenario posts carries a marker in
// kCGEventSourceUserData and is swallowed by a "sink" tap at the end of the session tap chain (verified
// before anything else is posted), so no posted event reaches an application, not even if the code under
// test fails. Only F13, Shift, zero distance mouse moves/scrolls, clicks of mouse button 31 and system
// defined events without data are posted outside of the shortcut cases. Events are counted only if their
// source pid is one of the test processes, so real input of a person using the desktop does not matter.
// The test needs the Accessibility and Input Monitoring permission and is skipped without it.

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <QtTest>

#include "OsXInputDeviceFunctions.h"
#include "OsXKeyboardShortcutTrapper.h"
#include "PlatformInputDeviceFunctions.h"
#include "VeyonCore.h"

#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <csignal>
#include <dlfcn.h>
#include <unistd.h>

namespace {

constexpr int64_t Marker = 0x5665796f6e;			 // "Veyon"
constexpr auto SystemDefinedEvent = CGEventType(14); // NX_SYSDEFINED (media keys etc.)

using TypeCounts = QMap<int, int>;

// counts all events of the watched pids per pid and event type
struct Observation
{
	QSet<pid_t> watched;
	QMap<pid_t, TypeCounts> counts;
	int afterSinkMarked{0};

	TypeCounts take(pid_t pid)
	{
		return counts.take(pid);
	}
};

CGEventRef observe(CGEventTapProxy, CGEventType type, CGEventRef event, void* userInfo)
{
	auto* o = static_cast<Observation*>(userInfo);
	const auto pid = pid_t(CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID));
	if (o->watched.contains(pid))
	{
		o->counts[pid][int(type)]++;
	}
	return event;
}

CGEventRef sink(CGEventTapProxy, CGEventType, CGEventRef event, void*)
{
	return CGEventGetIntegerValueField(event, kCGEventSourceUserData) == Marker ? nullptr : event;
}

CGEventRef observeAfterSink(CGEventTapProxy, CGEventType, CGEventRef event, void* userInfo)
{
	if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == Marker)
	{
		static_cast<Observation*>(userInfo)->afterSinkMarked++;
	}
	return event;
}

class Tap
{
public:
	Tap(CGEventTapOptions options, CGEventTapCallBack callback, void* userInfo)
	{
		m_tap = CGEventTapCreate(kCGSessionEventTap, kCGTailAppendEventTap, options, kCGEventMaskForAllEvents,
								 callback, userInfo);
		if (m_tap)
		{
			m_source = CFMachPortCreateRunLoopSource(nullptr, m_tap, 0);
			CFRunLoopAddSource(CFRunLoopGetCurrent(), m_source, kCFRunLoopCommonModes);
		}
	}
	~Tap()
	{
		if (m_tap)
		{
			CFRunLoopRemoveSource(CFRunLoopGetCurrent(), m_source, kCFRunLoopCommonModes);
			CFRelease(m_source);
			CFMachPortInvalidate(m_tap);
			CFRelease(m_tap);
		}
	}
	bool valid() const
	{
		return m_tap != nullptr;
	}

private:
	CFMachPortRef m_tap = nullptr;
	CFRunLoopSourceRef m_source = nullptr;
};

void post(CGEventRef event)
{
	CGEventSetIntegerValueField(event, kCGEventSourceUserData, Marker);
	CGEventPost(kCGSessionEventTap, event);
	CFRelease(event);
}

void postKey(CGKeyCode key, CGEventFlags flags = CGEventFlags(0))
{
	for (const auto down : {true, false})
	{
		auto event = CGEventCreateKeyboardEvent(nullptr, key, down);
		CGEventSetFlags(event, flags);
		post(event);
	}
}

// one event of every kind, posted like macvnc does (private source, session tap, CGPostMouseEvent)
void postEverything()
{
	auto source = CGEventSourceCreate(kCGEventSourceStatePrivate);

	for (const auto down : {true, false})
	{
		auto key = CGEventCreateKeyboardEvent(source, kVK_F13, down);
		CGEventSetFlags(key, CGEventFlags(0));
		post(key);
	}
	for (const auto down : {true, false})
	{
		auto shift = CGEventCreateKeyboardEvent(source, kVK_Shift, down); // kCGEventFlagsChanged
		CGEventSetFlags(shift, down ? kCGEventFlagMaskShift : CGEventFlags(0));
		post(shift);
	}

	auto current = CGEventCreate(nullptr);
	const auto position = CGEventGetLocation(current);
	CFRelease(current);

	post(CGEventCreateMouseEvent(source, kCGEventMouseMoved, position, kCGMouseButtonLeft));
	post(CGEventCreateMouseEvent(source, kCGEventOtherMouseDown, position, CGMouseButton(31)));
	post(CGEventCreateMouseEvent(source, kCGEventOtherMouseUp, position, CGMouseButton(31)));
	post(CGEventCreateScrollWheelEvent(source, kCGScrollEventUnitPixel, 1, 0));

	auto systemDefined = CGEventCreate(source);
	CGEventSetType(systemDefined, SystemDefinedEvent);
	post(systemDefined);

	CFRelease(source);

	// pointer events of macvnc: deprecated API, zero distance
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	CGPostMouseEvent(position, true, 3, false, false, false);
#pragma clang diagnostic pop
}

void settle(int ms = 250)
{
	const auto end = QDeadlineTimer(ms);
	while (end.hasExpired() == false)
	{
		CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
		QCoreApplication::processEvents();
	}
}

int eventTapCount()
{
	uint32_t n = 0;
	CGGetEventTapList(0, nullptr, &n);
	return int(n);
}

QString describe(const TypeCounts& counts)
{
	QStringList list;
	for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
	{
		list.append(QStringLiteral("%1:%2").arg(it.key()).arg(it.value()));
	}
	return list.join(QLatin1Char(' '));
}

// observer + sink + check that the sink really swallows marked events; empty string on success
struct Harness
{
	Observation obs;
	Tap observer{kCGEventTapOptionListenOnly, observe, &obs};
	Tap sinkTap{kCGEventTapOptionDefault, sink, nullptr};
	Tap afterSink{kCGEventTapOptionListenOnly, observeAfterSink, &obs};

	QString verify()
	{
		if (observer.valid() == false || sinkTap.valid() == false || afterSink.valid() == false)
		{
			return QStringLiteral("observer/sink taps not creatable (permissions?)");
		}
		obs.watched.insert(getpid());
		postKey(kVK_F13);
		settle();
		const auto seen = obs.take(getpid());
		if (seen.value(kCGEventKeyDown) != 1 || seen.value(kCGEventKeyUp) != 1)
		{
			return QStringLiteral("observer does not see posted keys: %1").arg(describe(seen));
		}
		if (obs.afterSinkMarked != 0)
		{
			return QStringLiteral("sink does not swallow marked events");
		}
		return {};
	}
};

// helper process which posts everything after receiving a line on stdin
class Poster
{
public:
	explicit Poster(const QString& program)
	{
		m_process.start(program, {QStringLiteral("--scenario=post")});
	}
	~Poster()
	{
		if (m_process.state() != QProcess::NotRunning)
		{
			m_process.kill();
			m_process.waitForFinished(1000);
		}
	}
	bool waitReady()
	{
		while (m_process.canReadLine() == false)
		{
			if (m_process.waitForReadyRead(3000) == false)
			{
				return false;
			}
		}
		m_pid = pid_t(m_process.processId());
		return m_process.readLine().trimmed() == "READY";
	}
	// QProcess::processId() returns 0 once the process has finished
	pid_t pid() const
	{
		return m_pid;
	}
	bool postNow()
	{
		m_process.write("go\n");
		m_process.waitForBytesWritten(500);
		settle(150);
		return true;
	}
	bool finished()
	{
		if (m_process.state() != QProcess::NotRunning)
		{
			m_process.waitForFinished(1500);
		}
		return m_process.state() == QProcess::NotRunning && m_process.exitStatus() == QProcess::NormalExit &&
			m_process.exitCode() == 0;
	}

private:
	QProcess m_process;
	pid_t m_pid{0};
};

int runPoster()
{
	alarm(5);
	printf("READY\n");
	fflush(stdout);
	char line[16];
	if (fgets(line, sizeof(line), stdin) == nullptr)
	{
		return 1;
	}
	postEverything();
	// events of a process which already exited may be dropped
	usleep(300000);
	return 0;
}

// returns an empty string on success
using Scenario = QString (*)();

QString scenarioLock()
{
	Harness harness;
	if (const auto error = harness.verify(); error.isEmpty() == false)
	{
		return error;
	}
	auto& obs = harness.obs;
	const auto self = getpid();

	// a copy of this executable plays veyon-server, the original one an arbitrary other program
	QTemporaryDir dir;
	const auto trustedPath = dir.filePath(QStringLiteral("trusted-injector"));
	if (QFile::copy(QCoreApplication::applicationFilePath(), trustedPath) == false ||
		QFile::setPermissions(trustedPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) == false)
	{
		return QStringLiteral("could not create the trusted injector copy");
	}

	// unlocked: everything of every poster passes
	postEverything();
	settle();
	// kCGEventNull (0) is what a zero distance CGPostMouseEvent() arrives as; it is not always seen for
	// the own process, so it is compared separately
	auto all = obs.take(self);
	all.remove(kCGEventNull);
	for (const auto type : {kCGEventKeyDown, kCGEventKeyUp, kCGEventMouseMoved, kCGEventOtherMouseDown,
							kCGEventOtherMouseUp, kCGEventScrollWheel, SystemDefinedEvent})
	{
		if (all.value(int(type)) < 1)
		{
			return QStringLiteral("event type %1 not observed while unlocked: %2").arg(type).arg(describe(all));
		}
	}
	if (all.value(kCGEventFlagsChanged) != 2)
	{
		return QStringLiteral("Shift down/up not observed while unlocked: %1").arg(describe(all));
	}

	Poster foreign(QCoreApplication::applicationFilePath());
	Poster trusted(trustedPath);
	if (foreign.waitReady() == false || trusted.waitReady() == false)
	{
		return QStringLiteral("poster processes did not start");
	}
	obs.watched += {foreign.pid(), trusted.pid()};

	const auto baseline = eventTapCount();
	OsXInputDeviceFunctions functions(trustedPath);

	QElapsedTimer locked;
	locked.start();
	functions.disableInputDevices();
	functions.disableInputDevices(); // must be idempotent
	const auto tapsWhileDisabled = eventTapCount();

	// own process and foreign process: only releases pass (F13 up, Shift up, button 31 up)
	postEverything();
	settle();
	const auto foreignPosted = foreign.postNow();
	settle();
	// the trusted injector (veyon-server): everything passes
	const auto trustedPosted = trusted.postNow();
	settle();

	functions.enableInputDevices();
	const auto lockDuration = locked.elapsed();
	functions.enableInputDevices(); // idempotent

	if (lockDuration > 2000)
	{
		return QStringLiteral("input was blocked for %1 ms").arg(lockDuration);
	}
	if (functions.inputDevicesDisabled() || tapsWhileDisabled != baseline + 1 || eventTapCount() != baseline)
	{
		return QStringLiteral("tap count %1 while disabled, %2 after enable, baseline %3")
			.arg(tapsWhileDisabled)
			.arg(eventTapCount())
			.arg(baseline);
	}
	if (foreignPosted == false || trustedPosted == false || foreign.finished() == false || trusted.finished() == false)
	{
		return QStringLiteral("a poster process failed");
	}

	const TypeCounts releasesOnly{{kCGEventKeyUp, 1}, {kCGEventFlagsChanged, 1}, {kCGEventOtherMouseUp, 1}};
	if (const auto own = obs.take(self); own != releasesOnly)
	{
		return QStringLiteral("own process while locked: %1 passed, expected %2").arg(describe(own), describe(releasesOnly));
	}
	if (const auto other = obs.take(foreign.pid()); other != releasesOnly)
	{
		return QStringLiteral("foreign process while locked: %1 passed, expected %2").arg(describe(other), describe(releasesOnly));
	}
	auto injected = obs.take(trusted.pid());
	if (injected.take(kCGEventNull) < 1)
	{
		return QStringLiteral("CGPostMouseEvent() of the trusted injector did not pass");
	}
	if (injected != all)
	{
		return QStringLiteral("trusted injector while locked: %1 passed, expected %2").arg(describe(injected), describe(all));
	}

	// unlocked again: everything passes
	postEverything();
	settle();
	auto again = obs.take(self);
	again.remove(kCGEventNull);
	if (again != all)
	{
		return QStringLiteral("after enable: %1 passed, expected %2").arg(describe(again), describe(all));
	}

	printf("input blocked for %lld ms\n", lockDuration);
	return {};
}

QString scenarioNoTapLeft()
{
	const auto baseline = eventTapCount();

	for (int i = 0; i < 25; ++i)
	{
		OsXInputDeviceFunctions functions(QStringLiteral("/nonexistent"));
		functions.disableInputDevices();
		functions.enableInputDevices();
		functions.disableInputDevices();
		functions.disableInputDevices();
		functions.enableInputDevices();
	}
	if (eventTapCount() != baseline)
	{
		return QStringLiteral("tap leaked by enable/disable: %1 vs %2").arg(eventTapCount()).arg(baseline);
	}

	{
		// destruction while disabled must remove the tap
		OsXInputDeviceFunctions functions(QStringLiteral("/nonexistent"));
		functions.disableInputDevices();
		if (eventTapCount() != baseline + 1)
		{
			return QStringLiteral("no tap while disabled");
		}
	}
	if (eventTapCount() != baseline)
	{
		return QStringLiteral("tap left behind by destructor: %1 vs %2").arg(eventTapCount()).arg(baseline);
	}

	for (int i = 0; i < 25; ++i)
	{
		OsXKeyboardShortcutTrapper trapper;
		trapper.setEnabled(true);
		trapper.setEnabled(true);
		trapper.setEnabled(false);
		trapper.setEnabled(false);
		trapper.setEnabled(true);
	} // destroyed while enabled
	if (eventTapCount() != baseline)
	{
		return QStringLiteral("tap left behind by trapper: %1 vs %2").arg(eventTapCount()).arg(baseline);
	}
	return {};
}

struct ShortcutCase
{
	CGKeyCode key;
	CGEventFlags flags;
	bool swallowed;
	KeyboardShortcutTrapper::Shortcut emitted;
	const char* name;
};

// posts the case and checks signal(s) and what reached the downstream observer
QString checkCase(Harness& harness, QList<KeyboardShortcutTrapper::Shortcut>& trapped, const ShortcutCase& c)
{
	trapped.clear();
	postKey(c.key, c.flags);
	settle();
	const auto seen = harness.obs.take(getpid());
	const auto expectedSignals = c.emitted == KeyboardShortcutTrapper::NoShortcut ?
		QList<KeyboardShortcutTrapper::Shortcut>{} :
		QList<KeyboardShortcutTrapper::Shortcut>{c.emitted};
	if (trapped != expectedSignals)
	{
		return QStringLiteral("%1: %2 signal(s), expected %3").arg(QLatin1String(c.name)).arg(trapped.size()).arg(expectedSignals.size());
	}
	const auto downstream = seen.value(kCGEventKeyDown) + seen.value(kCGEventKeyUp);
	if (downstream != (c.swallowed ? 0 : 2))
	{
		return QStringLiteral("%1: %2 key events downstream (%3)").arg(QLatin1String(c.name)).arg(downstream).arg(describe(seen));
	}
	return {};
}

QString scenarioTrapper()
{
	Harness harness;
	if (const auto error = harness.verify(); error.isEmpty() == false)
	{
		return error;
	}

	using T = KeyboardShortcutTrapper;
	const auto baseline = eventTapCount();

	// exactly what VncView does
	std::unique_ptr<KeyboardShortcutTrapper> created(VeyonCore::platform().inputDeviceFunctions().createKeyboardShortcutTrapper(nullptr));
	auto trapper = qobject_cast<OsXKeyboardShortcutTrapper*>(created.get());
	if (trapper == nullptr || dynamic_cast<OsXKeyboardShortcutTrapper*>(created.get()) != trapper)
	{
		return QStringLiteral("createKeyboardShortcutTrapper() did not return an OsXKeyboardShortcutTrapper");
	}
	trapper->setRequireFrontmostApplication(false);
	QList<T::Shortcut> trapped;
	QObject::connect(trapper, &T::shortcutTrapped, trapper, [&trapped](T::Shortcut s) { trapped.append(s); });

	const ShortcutCase cmdTab{kVK_Tab, kCGEventFlagMaskCommand, true, T::AltTab, "Cmd+Tab"};
	const ShortcutCase cmdTabPassing{kVK_Tab, kCGEventFlagMaskCommand, false, T::NoShortcut, "Cmd+Tab (not trapping)"};

	// not enabled: nothing trapped, events pass
	if (trapper->isEnabled() || eventTapCount() != baseline)
	{
		return QStringLiteral("trapper active before setEnabled(true)");
	}
	if (const auto error = checkCase(harness, trapped, cmdTabPassing); error.isEmpty() == false)
	{
		return QStringLiteral("disabled trapper: ") + error;
	}

	trapper->setEnabled(true);
	if (trapper->isEnabled() == false || eventTapCount() != baseline + 1)
	{
		return QStringLiteral("setEnabled(true) installed no tap");
	}

	const QList<ShortcutCase> cases = {
		cmdTab,
		{kVK_Tab, kCGEventFlagMaskCommand | kCGEventFlagMaskShift, true, T::AltTab, "Cmd+Shift+Tab"},
		{kVK_Escape, kCGEventFlagMaskCommand | kCGEventFlagMaskAlternate, true, T::AltEsc, "Cmd+Option+Esc"},
		{kVK_LeftArrow, kCGEventFlagMaskControl, true, T::NoShortcut, "Ctrl+Left"},
		{kVK_Tab, kCGEventFlagMaskAlternate, false, T::NoShortcut, "Option+Tab"},
		{kVK_F4, kCGEventFlagMaskAlternate, false, T::NoShortcut, "Option+F4"},
		{kVK_Escape, kCGEventFlagMaskControl, false, T::NoShortcut, "Ctrl+Esc"},
		{kVK_F13, CGEventFlags(0), false, T::NoShortcut, "F13"},
	};
	for (const auto& c : cases)
	{
		if (const auto error = checkCase(harness, trapped, c); error.isEmpty() == false)
		{
			return error;
		}
	}

	trapper->setEnabled(false);
	if (trapper->isEnabled() || eventTapCount() != baseline)
	{
		return QStringLiteral("setEnabled(false) left the tap installed");
	}
	if (const auto error = checkCase(harness, trapped, cmdTabPassing); error.isEmpty() == false)
	{
		return QStringLiteral("after setEnabled(false): ") + error;
	}

	// default rule (frontmost application only): this CLI process is never frontmost, nothing is trapped
	if (OsXKeyboardShortcutTrapper::isApplicationFrontmost())
	{
		return QStringLiteral("test process unexpectedly frontmost");
	}
	std::unique_ptr<KeyboardShortcutTrapper> guarded(VeyonCore::platform().inputDeviceFunctions().createKeyboardShortcutTrapper(nullptr));
	QList<T::Shortcut> guardedTrapped;
	QObject::connect(guarded.get(), &T::shortcutTrapped, guarded.get(), [&guardedTrapped](T::Shortcut s) { guardedTrapped.append(s); });
	guarded->setEnabled(true);
	const auto guardedError = checkCase(harness, guardedTrapped, cmdTabPassing);
	guarded->setEnabled(false);
	if (guardedError.isEmpty() == false)
	{
		return QStringLiteral("not frontmost: ") + guardedError;
	}
	return {};
}

// positive frontmost path: a widget application which activates itself traps with the default rule
QString scenarioFrontmost()
{
	QWidget window;
	window.resize(200, 100);
	window.setWindowTitle(QStringLiteral("OsXInputDeviceFunctionsTest"));
	window.show();
	window.raise();
	window.activateWindow();
	for (int i = 0; i < 100 && OsXKeyboardShortcutTrapper::isApplicationFrontmost() == false; ++i)
	{
		settle(20);
	}
	if (OsXKeyboardShortcutTrapper::isApplicationFrontmost() == false)
	{
		return QStringLiteral("could not become the frontmost application");
	}

	Harness harness;
	if (const auto error = harness.verify(); error.isEmpty() == false)
	{
		return error;
	}

	using T = KeyboardShortcutTrapper;
	OsXKeyboardShortcutTrapper trapper; // default: frontmost application only
	QList<T::Shortcut> trapped;
	bool onMainThread = true;
	QObject::connect(&trapper, &T::shortcutTrapped, &trapper, [&](T::Shortcut s) {
		trapped.append(s);
		onMainThread = onMainThread && QThread::currentThread() == qApp->thread();
	});
	trapper.setEnabled(true);

	const QList<ShortcutCase> cases = {
		{kVK_Tab, kCGEventFlagMaskCommand, true, T::AltTab, "Cmd+Tab"},
		{kVK_UpArrow, kCGEventFlagMaskControl, true, T::NoShortcut, "Ctrl+Up"},
		{kVK_F13, CGEventFlags(0), false, T::NoShortcut, "F13"},
	};
	for (const auto& c : cases)
	{
		if (OsXKeyboardShortcutTrapper::isApplicationFrontmost() == false)
		{
			return QStringLiteral("lost frontmost state before %1").arg(QLatin1String(c.name));
		}
		if (const auto error = checkCase(harness, trapped, c); error.isEmpty() == false)
		{
			return error;
		}
	}
	trapper.setEnabled(false);

	if (onMainThread == false)
	{
		return QStringLiteral("shortcutTrapped() was not emitted on the main thread");
	}
	return {};
}

QString scenarioSecureInput()
{
	// Carbon is loaded by the plugin, the test itself does not link it
	using SecureInputFunction = OSStatus (*)();
	using IsEnabledFunction = Boolean (*)();
	const auto enableSecureEventInput = reinterpret_cast<SecureInputFunction>(dlsym(RTLD_DEFAULT, "EnableSecureEventInput"));
	const auto disableSecureEventInput = reinterpret_cast<SecureInputFunction>(dlsym(RTLD_DEFAULT, "DisableSecureEventInput"));
	const auto isSecureEventInputEnabled = reinterpret_cast<IsEnabledFunction>(dlsym(RTLD_DEFAULT, "IsSecureEventInputEnabled"));
	if (enableSecureEventInput == nullptr || disableSecureEventInput == nullptr || isSecureEventInputEnabled == nullptr)
	{
		return QStringLiteral("secure event input functions not found");
	}

	if (isSecureEventInputEnabled())
	{
		return QStringLiteral("secure event input already enabled by somebody else");
	}
	if (OsXInputDeviceFunctions::secureEventInputProcess() != 0)
	{
		return QStringLiteral("secure event input reported although disabled");
	}

	enableSecureEventInput();
	const auto pid = OsXInputDeviceFunctions::secureEventInputProcess();
	// the lock must warn about it (the parent checks the log output)
	OsXInputDeviceFunctions functions(QStringLiteral("/nonexistent"));
	functions.disableInputDevices();
	functions.enableInputDevices();
	disableSecureEventInput();

	if (pid == 0)
	{
		return QStringLiteral("secure event input not detected");
	}
	if (OsXInputDeviceFunctions::secureEventInputProcess() != 0)
	{
		return QStringLiteral("secure event input still reported after DisableSecureEventInput()");
	}
	printf("secure event input pid reported by the window server: %d (own pid %d)\n", pid, getpid());
	return {};
}

int runScenario(const QString& name)
{
	alarm(8); // second watchdog besides the parent's SIGKILL

	static const QMap<QString, Scenario> scenarios = {
		{QStringLiteral("lock"), scenarioLock},
		{QStringLiteral("notapleft"), scenarioNoTapLeft},
		{QStringLiteral("trapper"), scenarioTrapper},
		{QStringLiteral("frontmost"), scenarioFrontmost},
		{QStringLiteral("secureinput"), scenarioSecureInput},
	};
	const auto scenario = scenarios.value(name);
	const auto error = scenario ? scenario() : QStringLiteral("unknown scenario");
	printf("RESULT: %s\n", error.isEmpty() ? "OK" : qPrintable(error));
	fflush(stdout);
	return error.isEmpty() ? 0 : 1;
}

} // namespace


class OsXInputDeviceFunctionsTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		if (AXIsProcessTrusted() == false || CGPreflightListenEventAccess() == false)
		{
			QSKIP("Accessibility/Input Monitoring permission missing");
		}
	}

	void lockSwallowsAllButReleasesAndServerInput()
	{
		runChild(QStringLiteral("lock"));
	}

	void noEventTapIsLeftBehind()
	{
		runChild(QStringLiteral("notapleft"));
	}

	void trapperFromPlatformReportsAndSwallowsShortcuts()
	{
		runChild(QStringLiteral("trapper"));
	}

	void trapperTrapsWhileApplicationIsFrontmost()
	{
		runChild(QStringLiteral("frontmost"));
	}

	void secureEventInputIsDetectedAndLogged()
	{
		const auto output = runChild(QStringLiteral("secureinput"));
		QVERIFY2(output.contains(QLatin1String("secure event input is enabled")), qPrintable(output));
	}

	void shortcutMapping()
	{
		using T = KeyboardShortcutTrapper;
		using S = OsXKeyboardShortcutTrapper;
		const auto cmd = kCGEventFlagMaskCommand;
		const auto ctrl = kCGEventFlagMaskControl;
		const auto alt = kCGEventFlagMaskAlternate;
		const auto shift = kCGEventFlagMaskShift;
		const auto none = CGEventFlags(0);
		const auto check = [](int key, QChar ch, CGEventFlags flags, bool swallow, T::Shortcut shortcut) {
			const auto action = S::actionFor(key, ch, flags);
			return action.swallow == swallow && action.shortcut == shortcut;
		};
		const QChar noChar;

		// trapped and forwarded
		QVERIFY(check(kVK_Tab, noChar, cmd, true, T::AltTab));
		QVERIFY(check(kVK_Tab, noChar, cmd | shift, true, T::AltTab));
		QVERIFY(check(kVK_Space, QLatin1Char(' '), cmd, true, T::AltSpace));
		QVERIFY(check(kVK_Space, QLatin1Char(' '), cmd | alt, true, T::AltSpace));
		QVERIFY(check(kVK_Escape, noChar, cmd | alt, true, T::AltEsc));
		// trapped, nothing forwarded
		QVERIFY(check(kVK_ANSI_Grave, QLatin1Char('`'), cmd, true, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_Q, QLatin1Char('q'), cmd, true, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_Q, QLatin1Char('q'), cmd | shift, true, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_Q, QLatin1Char('q'), cmd | ctrl, true, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_A, QLatin1Char('q'), cmd, true, T::NoShortcut)); // AZERTY Q key
		QVERIFY(check(kVK_ANSI_H, QLatin1Char('h'), cmd, true, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_H, QLatin1Char('h'), cmd | alt, true, T::NoShortcut));
		for (const auto arrow : {kVK_LeftArrow, kVK_RightArrow, kVK_UpArrow, kVK_DownArrow})
		{
			QVERIFY(check(arrow, noChar, ctrl, true, T::NoShortcut));
			QVERIFY(check(arrow, noChar, none, false, T::NoShortcut));
		}
		// not intercepted by macOS: reach Qt, VncView forwards them
		QVERIFY(check(kVK_ANSI_Q, QLatin1Char('a'), cmd, false, T::NoShortcut)); // AZERTY A key
		QVERIFY(check(kVK_ANSI_M, QLatin1Char('m'), cmd, false, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_C, QLatin1Char('c'), cmd, false, T::NoShortcut));
		QVERIFY(check(kVK_ANSI_Q, QLatin1Char('q'), none, false, T::NoShortcut));
		QVERIFY(check(kVK_Tab, noChar, alt, false, T::NoShortcut));
		QVERIFY(check(kVK_Tab, noChar, none, false, T::NoShortcut));
		QVERIFY(check(kVK_F4, noChar, alt, false, T::NoShortcut));
		QVERIFY(check(kVK_Escape, noChar, alt, false, T::NoShortcut));
		QVERIFY(check(kVK_Escape, noChar, ctrl, false, T::NoShortcut));
		QVERIFY(check(kVK_Escape, noChar, cmd, false, T::NoShortcut));
		QVERIFY(check(kVK_Space, QLatin1Char(' '), alt, false, T::NoShortcut));
		QVERIFY(check(kVK_Space, QLatin1Char(' '), cmd | ctrl, false, T::NoShortcut));
		QVERIFY(check(kVK_LeftArrow, noChar, ctrl | cmd, false, T::NoShortcut));
	}

private:
	static QString runChild(const QString& scenario)
	{
		QProcess child;
		child.setProcessChannelMode(QProcess::MergedChannels);
		child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--scenario=") + scenario});
		// watchdog independent of the code under test: SIGKILL destroys the child's event taps
		if (child.waitForFinished(10000) == false)
		{
			::kill(static_cast<pid_t>(child.processId()), SIGKILL);
			child.waitForFinished(2000);
			QTest::qFail("scenario hung and was killed", __FILE__, __LINE__);
			return {};
		}
		const auto output = QString::fromUtf8(child.readAll());
		qInfo().noquote() << output.trimmed();
		if (child.exitCode() != 0 || output.contains(QLatin1String("RESULT: OK")) == false)
		{
			QTest::qFail(qPrintable(output), __FILE__, __LINE__);
		}
		return output;
	}
};


int main(int argc, char** argv)
{
	for (int i = 1; i < argc; ++i)
	{
		if (qstrcmp(argv[i], "--scenario=post") == 0)
		{
			return runPoster();
		}
	}

	const auto frontmost = argc > 1 && qstrcmp(argv[1], "--scenario=frontmost") == 0;
	std::unique_ptr<QCoreApplication> app(frontmost ? new QApplication(argc, argv) : new QCoreApplication(argc, argv));
	VeyonCore core(app.get(), VeyonCore::Component::CLI, QStringLiteral("OsXInputDeviceFunctionsTest"));

	for (const auto& arg : app->arguments())
	{
		if (arg.startsWith(QLatin1String("--scenario=")))
		{
			return runScenario(arg.mid(11));
		}
	}

	OsXInputDeviceFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXInputDeviceFunctionsTest.moc"
