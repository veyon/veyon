// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

#include <memory>

class KeyboardShortcutTrapper;

namespace Veyon::Platform {

class InputDeviceFunctionsPrivate;

// input devices of the platform (InputDeviceFunctionsLinux.cpp, InputDeviceFunctionsWindows.cpp)
class VEYON_CORE_EXPORT InputDeviceFunctions
{
public:
	InputDeviceFunctions();
	~InputDeviceFunctions();

	void enableInputDevices();
	void disableInputDevices();

	KeyboardShortcutTrapper* createKeyboardShortcutTrapper(QObject* parent);

private:
	std::unique_ptr<InputDeviceFunctionsPrivate> d;
};

} // namespace Veyon::Platform
