// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputBlockHelper.h"
#include "InputDeviceFunctions.h"
#include "LinuxKeyboardShortcutTrapper.h"
#include "PlatformServiceFunctions.h"

#include <X11/XKBlib.h>

namespace Veyon::Platform {

class InputDeviceFunctionsPrivate
{
public:
	InputDeviceFunctionsPrivate();
	~InputDeviceFunctionsPrivate();

	void enableInputDevices();
	void disableInputDevices();

	KeyboardShortcutTrapper* createKeyboardShortcutTrapper(QObject* parent);

private:
	void setEmptyKeyMapTable();
	void restoreKeyMapTable();

	void disableInputDevicesWayland();
	void enableInputDevicesWayland();

	bool m_inputDevicesDisabled{false};
	void* m_origKeyTable{nullptr};
	int m_keyCodeMin{0};
	int m_keyCodeMax{0};
	int m_keyCodeCount{0};
	int m_keySymsPerKeyCode{0};

	const bool m_isWaylandSession;
	InputBlockHelper* m_inputBlockHelper{nullptr};
};



InputDeviceFunctionsPrivate::InputDeviceFunctionsPrivate() :
	m_isWaylandSession(qEnvironmentVariableIsSet("WAYLAND_DISPLAY"))
{
	if (m_isWaylandSession)
	{
		m_inputBlockHelper = new InputBlockHelper;
	}
}

InputDeviceFunctionsPrivate::~InputDeviceFunctionsPrivate()
{
	delete m_inputBlockHelper;
}



void InputDeviceFunctionsPrivate::enableInputDevices()
{
	if (m_isWaylandSession)
	{
		// Always send unblock — the daemon tracks state, unblock is idempotent
		enableInputDevicesWayland();
		m_inputDevicesDisabled = false;
		return;
	}

	if (m_inputDevicesDisabled == false)
		return;

	restoreKeyMapTable();
	m_inputDevicesDisabled = false;
}



void InputDeviceFunctionsPrivate::disableInputDevices()
{
	if (m_inputDevicesDisabled)
		return;

	if (m_isWaylandSession)
		disableInputDevicesWayland();
	else
		setEmptyKeyMapTable();

	m_inputDevicesDisabled = true;
}



KeyboardShortcutTrapper* InputDeviceFunctionsPrivate::createKeyboardShortcutTrapper(QObject* parent)
{
	return new LinuxKeyboardShortcutTrapper(parent);
}



void InputDeviceFunctionsPrivate::setEmptyKeyMapTable()
{
	if (m_origKeyTable)
		XFree(m_origKeyTable);

	auto display = XOpenDisplay(nullptr);
	if (display == nullptr)
	{
		vCritical() << "cannot open X display";
		return;
	}

	XDisplayKeycodes(display, &m_keyCodeMin, &m_keyCodeMax);
	m_keyCodeCount = m_keyCodeMax - m_keyCodeMin + 1;

	m_origKeyTable = XGetKeyboardMapping(display, ::KeyCode(m_keyCodeMin), m_keyCodeCount, &m_keySymsPerKeyCode);

	auto newKeyTable = XGetKeyboardMapping(display, ::KeyCode(m_keyCodeMin), m_keyCodeCount, &m_keySymsPerKeyCode);

	for (int i = 0; i < m_keyCodeCount * m_keySymsPerKeyCode; i++)
		newKeyTable[i] = 0;

	XChangeKeyboardMapping(display, m_keyCodeMin, m_keySymsPerKeyCode, newKeyTable, m_keyCodeCount);
	XFlush(display);
	XFree(newKeyTable);
	XCloseDisplay(display);
}



void InputDeviceFunctionsPrivate::restoreKeyMapTable()
{
	Display* display = XOpenDisplay(nullptr);

	XChangeKeyboardMapping(display, m_keyCodeMin, m_keySymsPerKeyCode,
						   static_cast<::KeySym*>(m_origKeyTable), m_keyCodeCount);

	XFlush(display);
	XCloseDisplay(display);

	XFree(m_origKeyTable);
	m_origKeyTable = nullptr;
}



// ---------------------------------------------------------------------------
// Wayland input device blocking via privileged daemon (EVIOCGRAB)
// ---------------------------------------------------------------------------

void InputDeviceFunctionsPrivate::disableInputDevicesWayland()
{
	if (m_inputBlockHelper)
		m_inputBlockHelper->block();
}



void InputDeviceFunctionsPrivate::enableInputDevicesWayland()
{
	if (m_inputBlockHelper)
		m_inputBlockHelper->unblock();
}



InputDeviceFunctions::InputDeviceFunctions() :
	d(std::make_unique<InputDeviceFunctionsPrivate>())
{
}



InputDeviceFunctions::~InputDeviceFunctions() = default;



void InputDeviceFunctions::enableInputDevices()
{
	d->enableInputDevices();
}



void InputDeviceFunctions::disableInputDevices()
{
	d->disableInputDevices();
}



KeyboardShortcutTrapper* InputDeviceFunctions::createKeyboardShortcutTrapper(QObject* parent)
{
	return d->createKeyboardShortcutTrapper(parent);
}

} // namespace Veyon::Platform
