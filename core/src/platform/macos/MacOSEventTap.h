// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <ApplicationServices/ApplicationServices.h>
#include <atomic>
#include <functional>
#include <thread>

// Runs a CGEventTap (active, session level, head insert) on its own thread with its own CFRunLoop so
// that it keeps working while the Qt main thread is busy. Destroying the object (or calling stop())
// removes the tap again. start()/stop() must not be called concurrently from several threads.
class MacOSEventTap
{
public:
	// returns true if the event shall be swallowed; runs on the tap thread
	using Handler = std::function<bool(CGEventType, CGEventRef)>;

	MacOSEventTap() = default;
	MacOSEventTap(const MacOSEventTap&) = delete;
	MacOSEventTap& operator=(const MacOSEventTap&) = delete;
	~MacOSEventTap();

	// returns false (and logs why) if the tap could not be created, e.g. due to missing permissions
	bool start(CGEventMask mask, Handler handler);
	void stop();

	// false as well if the system has disabled the tap and it could not be enabled again
	bool isRunning() const
	{
		return m_thread.joinable() && m_disabled.load() == false;
	}

private:
	// enables a tap which the system has disabled; returns whether it is enabled. Runs on the tap thread.
	bool enableTap();

	static CGEventRef callback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void* userInfo);

	Handler m_handler;
	std::thread m_thread;
	std::atomic_bool m_stopRequested{false};
	std::atomic_bool m_disabled{false};
	CFRunLoopRef m_runLoop = nullptr;
	CFMachPortRef m_tap = nullptr;
};
