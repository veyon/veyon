// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFileInfo>

#include "InputDeviceFunctions.h"
#include "MacOSEventTap.h"
#include "MacOSKeyboardShortcutTrapper.h"
#include "Paths.h"

#include <Carbon/Carbon.h> // kVK_* key codes, IsSecureEventInputEnabled()
#include <climits>
#include <cstdlib>
#include <libproc.h>
#include <string>
#include <sys/proc_info.h>

namespace {

CGEventFlags modifierFlagForKeyCode(int64_t keyCode)
{
	switch (keyCode)
	{
	case kVK_Shift:
	case kVK_RightShift:
		return kCGEventFlagMaskShift;
	case kVK_Control:
	case kVK_RightControl:
		return kCGEventFlagMaskControl;
	case kVK_Option:
	case kVK_RightOption:
		return kCGEventFlagMaskAlternate;
	case kVK_Command:
	case kVK_RightCommand:
		return kCGEventFlagMaskCommand;
	case kVK_CapsLock:
		return kCGEventFlagMaskAlphaShift;
	case kVK_Function:
		return kCGEventFlagMaskSecondaryFn;
	default:
		break;
	}

	return 0;
}



// Releases pass the lock (from any source), so that nothing stays pressed after unlocking:
// - key up and left/right/other mouse button up
// - flags changed (modifier keys) if the flag of the modifier key is cleared in the event, i.e. the
//   key was released (or Caps Lock was switched off); presses of modifier keys are swallowed. With
//   both keys of a pair held (e.g. both Shift keys) the first release still has the flag set and is
//   swallowed, the second one clears it and passes.
// - tablet proximity events which report leaving the proximity
// Everything else counts as a press/action and is swallowed, including system defined events (media
// keys: their key up is part of the same event type and is not separated, media keys can't get stuck).
bool isRelease(CGEventType type, CGEventRef event)
{
	switch (type)
	{
	case kCGEventKeyUp:
	case kCGEventLeftMouseUp:
	case kCGEventRightMouseUp:
	case kCGEventOtherMouseUp:
		return true;
	case kCGEventFlagsChanged:
	{
		const auto flag = modifierFlagForKeyCode(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
		return flag != 0 && (CGEventGetFlags(event) & flag) == 0;
	}
	case kCGEventTabletProximity:
		return CGEventGetIntegerValueField(event, kCGTabletProximityEventEnterProximity) == 0;
	default:
		break;
	}

	return false;
}



bool processStartTime(pid_t pid, uint64_t& seconds, uint64_t& microseconds)
{
	proc_bsdinfo info{};
	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != int(sizeof(info)))
	{
		return false;
	}

	seconds = info.pbi_start_tvsec;
	microseconds = info.pbi_start_tvusec;
	return true;
}



std::string canonicalExecutablePath(pid_t pid)
{
	char path[PROC_PIDPATHINFO_MAXSIZE]{};
	if (proc_pidpath(pid, path, sizeof(path)) <= 0)
	{
		return {};
	}

	char canonicalPath[PATH_MAX]{};
	if (realpath(path, canonicalPath) == nullptr)
	{
		return {};
	}

	return canonicalPath;
}



// Decides whether a pid is the trusted injector process. The verdict for the last pid is cached
// together with the start time of the process, so the executable path is looked up once per process
// and not per event, and a reused pid (other start time) is checked again. Runs on the tap thread only.
class TrustedInjector
{
public:
	explicit TrustedInjector(const std::string& canonicalPath) :
		m_path(canonicalPath)
	{
	}

	bool matches(pid_t pid)
	{
		uint64_t seconds = 0;
		uint64_t microseconds = 0;
		if (m_path.empty() || pid <= 0 || processStartTime(pid, seconds, microseconds) == false)
		{
			return false;
		}

		if (pid == m_pid && seconds == m_startSeconds && microseconds == m_startMicroseconds)
		{
			return m_trusted;
		}

		const auto trusted = canonicalExecutablePath(pid) == m_path;

		// the pid must still belong to the same process after the path lookup
		uint64_t secondsAfter = 0;
		uint64_t microsecondsAfter = 0;
		if (processStartTime(pid, secondsAfter, microsecondsAfter) == false ||
			secondsAfter != seconds || microsecondsAfter != microseconds)
		{
			return false;
		}

		m_pid = pid;
		m_startSeconds = seconds;
		m_startMicroseconds = microseconds;
		m_trusted = trusted;

		return trusted;
	}

private:
	std::string m_path;
	pid_t m_pid{0};
	uint64_t m_startSeconds{0};
	uint64_t m_startMicroseconds{0};
	bool m_trusted{false};
};

// pid which the window server reports for an active secure event input request, 0 if secure
// event input is off, -1 if it is on but no pid is reported
pid_t secureEventInputProcess()
{
	if (IsSecureEventInputEnabled() == false)
	{
		return 0;
	}

	pid_t pid = -1;
	if (const auto session = CGSessionCopyCurrentDictionary())
	{
		const auto value = CFDictionaryGetValue(session, CFSTR("kCGSSessionSecureInputPID"));
		int number = 0;
		if (value && CFGetTypeID(value) == CFNumberGetTypeID() &&
			CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberIntType, &number))
		{
			pid = number;
		}
		CFRelease(session);
	}

	return pid;
}

} // namespace



namespace Veyon::Platform {

// Locks the local input devices with an active CGEventTap (session level, head insert).
//
// While disabled, the tap swallows EVERY event it sees (keyboard, modifiers, mouse, scroll, tablet,
// system defined/media keys) except
//   - releases (key up, modifier release, mouse button up, tablet proximity leave), so that nothing
//     stays pressed after unlocking (Windows lets key-ups pass for the same reason), and
//   - events posted by the Veyon server process, i.e. the remote control input of the teacher which
//     the VNC server (in veyon-server) injects with CGEventPost/CGPostMouseEvent while a screen lock or
//     demo is shown. Windows lets injected input pass for the same purpose; on X11 Linux blocks everything.
// The poster of an event is identified by kCGEventSourceUnixProcessID which the window server fills in
// with the real pid of the posting process (a poster cannot forge it, setting the field before posting
// has no effect). The pid is trusted only if the canonical path of its executable (proc_pidpath) equals
// the canonical Paths::serverFilePath(). Process names are never compared.
class InputDeviceFunctionsPrivate
{
public:
	MacOSEventTap m_eventTap;
};



InputDeviceFunctions::InputDeviceFunctions() :
	d(std::make_unique<InputDeviceFunctionsPrivate>())
{
}



InputDeviceFunctions::~InputDeviceFunctions() = default;



void InputDeviceFunctions::enableInputDevices()
{
	d->m_eventTap.stop();
}



void InputDeviceFunctions::disableInputDevices()
{
	if (d->m_eventTap.isRunning())
	{
		return;
	}

	const auto injectorPath = VeyonCore::paths().serverFilePath();
	const auto canonicalInjectorPath = QFileInfo(injectorPath).canonicalFilePath();
	if (canonicalInjectorPath.isEmpty())
	{
		vWarning() << "server executable" << injectorPath << "not found,"
				   << "remote control input is blocked as well while input devices are disabled";
	}

	if (const auto securePid = secureEventInputProcess(); securePid != 0)
	{
		vWarning() << "secure event input is enabled, reported by the window server"
				   << "for pid" << securePid << "(the frontmost application if the requesting process has no"
				   << "window server connection) - keyboard input might bypass the input lock while it is active";
	}

	auto injector = TrustedInjector(canonicalInjectorPath.toStdString());

	// all event types, including mouse, scroll, tablet and system defined (media keys) events
	const auto started = d->m_eventTap.start(kCGEventMaskForAllEvents,
											 [injector](CGEventType type, CGEventRef event) mutable {
		if (isRelease(type, event))
		{
			return false;
		}
		const auto sourcePid = pid_t(CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID));
		return injector.matches(sourcePid) == false;
	});

	if (started == false)
	{
		vCritical() << "input devices are NOT disabled, the event tap could not be created";
	}
}



KeyboardShortcutTrapper* InputDeviceFunctions::createKeyboardShortcutTrapper(QObject* parent)
{
	return new MacOSKeyboardShortcutTrapper(parent);
}

} // namespace Veyon::Platform
