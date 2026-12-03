// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <guiddef.h>

// clazy:excludeall=copyable-polymorphic

class VEYON_CORE_EXPORT WindowsDeviceFunctions
{
public:
	enum class State {
		Disabled,
		Enabled
	};

	struct Device
	{
		QString instanceId;
		QString name;
	};

	using DeviceList = QList<Device>;

	enum class FailureLogging {
		// log every failure as warning
		Always,
		// for states applied periodically: log each failure as warning the first time it occurs and as debug message afterwards
		OnceThenDebug
	};

	// fails also if the device still needs a reboot or a restart to change its state (e.g. a disk in use)
	static bool setDeviceState(const Device& device, State state,
							   FailureLogging failureLogging = FailureLogging::Always);
	static bool setDevicesState(const DeviceList& devices, State state,
								FailureLogging failureLogging = FailureLogging::Always);

	// returns whether the device is flagged as disabled (false if its state can't be determined)
	static bool isDeviceDisabled(const Device& device);

	// if given, ok is set to false if the devices could not be enumerated
	static DeviceList findDevicesByClass(const GUID& classGuid, bool* ok = nullptr,
										 FailureLogging failureLogging = FailureLogging::Always);

	static DeviceList findKeyboardDevices();
	static DeviceList findMouseDevices();
	static DeviceList findTouchDevices();
};
