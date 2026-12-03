// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>

#include "Logger.h"
#include "MacOSEventTap.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>


MacOSEventTap::~MacOSEventTap()
{
	stop();
}



bool MacOSEventTap::start(CGEventMask mask, Handler handler)
{
	if (isRunning())
	{
		return true;
	}

	// a tap which could not be enabled again is replaced by a new one
	stop();

	m_handler = std::move(handler);

	std::promise<bool> started;
	auto startedFuture = started.get_future();

	static constexpr CFTimeInterval StopPollInterval = 0.1;

	m_stopRequested = false;
	m_disabled = false;
	m_thread = std::thread([this, mask, &started]() {
		m_tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
								 mask, callback, this);
		if (m_tap == nullptr)
		{
			started.set_value(false);
			return;
		}

		auto source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, m_tap, 0);
		if (source == nullptr)
		{
			CFMachPortInvalidate(m_tap);
			CFRelease(m_tap);
			m_tap = nullptr;
			started.set_value(false);
			return;
		}

		const auto runLoop = CFRunLoopGetCurrent();
		CFRunLoopAddSource(runLoop, source, kCFRunLoopCommonModes);
		CGEventTapEnable(m_tap, true);

		// retained for stop(), which may run after this thread has finished its run loop
		CFRetain(runLoop);
		m_runLoop = runLoop;

		started.set_value(true);

		// CFRunLoopStop() of stop() gets lost if it is called before the run loop is entered, so the flag decides
		while (m_stopRequested.load() == false)
		{
			CFRunLoopRunInMode(kCFRunLoopDefaultMode, StopPollInterval, false);

			// no further event (and thus no notification) arrives once the tap is disabled for good
			if (CGEventTapIsEnabled(m_tap) == false)
			{
				enableTap();
			}
		}

		CFRunLoopRemoveSource(runLoop, source, kCFRunLoopCommonModes);
		CFRelease(source);
		CGEventTapEnable(m_tap, false);
		CFMachPortInvalidate(m_tap);
		CFRelease(m_tap);
		m_tap = nullptr;
	});

	if (startedFuture.get() == false)
	{
		m_thread.join();
		m_handler = nullptr;

		// callers (e.g. LockWidget) can't react to a failure, so explain it loudly, but only once per process
		static std::atomic_bool reported{false};
		if (reported.exchange(true) == false)
		{
			vCritical() << "CGEventTapCreate() failed, input events can NOT be intercepted."
						<< "Grant the Accessibility permission (required for active event taps) and the Input"
						<< "Monitoring permission in System Settings > Privacy & Security to the executable"
						<< QCoreApplication::applicationFilePath()
						<< "- current state: AXIsProcessTrusted =" << AXIsProcessTrusted()
						<< "CGPreflightPostEventAccess =" << CGPreflightPostEventAccess()
						<< "CGPreflightListenEventAccess =" << CGPreflightListenEventAccess();
		}
		else
		{
			vWarning() << "CGEventTapCreate() failed (missing permissions, see above)";
		}
		return false;
	}

	return true;
}



void MacOSEventTap::stop()
{
	if (m_thread.joinable())
	{
		m_stopRequested = true;
		CFRunLoopStop(m_runLoop);
		m_thread.join();
		CFRelease(m_runLoop);
		m_runLoop = nullptr;
		m_handler = nullptr;
		m_disabled = false;
	}
}



bool MacOSEventTap::enableTap()
{
	CGEventTapEnable(m_tap, true);
	const auto enabled = CGEventTapIsEnabled(m_tap);

	// report every change once, however often the system has disabled the tap before
	if (m_disabled.exchange(enabled == false) == enabled)
	{
		if (enabled)
		{
			vWarning() << "tap could be enabled again, input events are intercepted again";
		}
		else
		{
			vCritical() << "tap was disabled by the system and could not be enabled again,"
						<< "input events are NOT intercepted any longer";
		}
	}

	return enabled;
}



CGEventRef MacOSEventTap::callback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void* userInfo)
{
	Q_UNUSED(proxy)

	auto self = static_cast<MacOSEventTap*>(userInfo);

	if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput)
	{
		// the system disables slow taps, so switch it on again - first of all, as no event is intercepted
		// until then
		if (self->enableTap() == false)
		{
			return event;
		}

		// logging can be slow and a tap which is too slow is disabled again, so report it only now and then
		static constexpr std::int64_t LogInterval = 10000;
		static std::atomic<std::int64_t> lastLogTime{-LogInterval};
		const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
							 std::chrono::steady_clock::now().time_since_epoch())
							 .count();
		auto last = lastLogTime.load();
		if (now - last >= LogInterval && lastLogTime.compare_exchange_strong(last, now))
		{
			vWarning() << "tap was disabled by the system, re-enabled it";
		}
		return event;
	}

	return self->m_handler(type, event) ? nullptr : event;
}
