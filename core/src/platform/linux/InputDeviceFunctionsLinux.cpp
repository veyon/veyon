// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QGuiApplication>

#include "InputBlockHelper.h"
#include "InputDeviceFunctions.h"
#include "LinuxKeyboardShortcutTrapper.h"

#include <X11/XKBlib.h>

namespace Veyon::Platform {

class InputDeviceFunctionsPrivate
{
public:
	InputDeviceFunctionsPrivate();
	~InputDeviceFunctionsPrivate();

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



InputDeviceFunctions::InputDeviceFunctions() :
	d(std::make_unique<InputDeviceFunctionsPrivate>())
{
}



InputDeviceFunctions::~InputDeviceFunctions() = default;



void InputDeviceFunctions::enableInputDevices()
{
	if (d->m_isWaylandSession)
	{
		// always, unblocking is idempotent
		d->enableInputDevicesWayland();
		d->m_inputDevicesDisabled = false;
		return;
	}

	if (d->m_inputDevicesDisabled == false)
		return;

	d->restoreKeyMapTable();
	d->m_inputDevicesDisabled = false;
}



void InputDeviceFunctions::disableInputDevices()
{
	if (d->m_inputDevicesDisabled)
		return;

	if (d->m_isWaylandSession)
	{
		// not disabled unless the helper took the request, so that the next call asks again
		d->disableInputDevicesWayland();
		d->m_inputDevicesDisabled = d->m_inputBlockHelper && d->m_inputBlockHelper->isBlocked();
		return;
	}

	d->setEmptyKeyMapTable();

	d->m_inputDevicesDisabled = true;
}



KeyboardShortcutTrapper* InputDeviceFunctions::createKeyboardShortcutTrapper(QObject* parent)
{
	return new LinuxKeyboardShortcutTrapper(parent);
}



// the X server of the session is only touched by a process displaying on it through Qt's xcb platform
// (never e.g. by tests with the offscreen platform, which would otherwise disable the screen saver or
// clear the key map of the developer's desktop, or by a Wayland client through XWayland)
static bool usesX11Display()
{
	return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) &&
		QGuiApplication::platformName() == QLatin1String("xcb");
}



void InputDeviceFunctionsPrivate::setEmptyKeyMapTable()
{
	if (usesX11Display() == false)
	{
		return;
	}

	if (m_origKeyTable)
	{
		XFree(m_origKeyTable);
		m_origKeyTable = nullptr;
	}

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
	if (display == nullptr)
	{
		vCritical() << "cannot open X display";
	}
	else
	{
		if (m_origKeyTable)
		{
			XChangeKeyboardMapping(display, m_keyCodeMin, m_keySymsPerKeyCode,
								   static_cast<::KeySym*>(m_origKeyTable), m_keyCodeCount);
			XFlush(display);
		}
		XCloseDisplay(display);
	}

	if (m_origKeyTable)
	{
		XFree(m_origKeyTable);
		m_origKeyTable = nullptr;
	}
}



// ---------------------------------------------------------------------------
// Wayland input device blocking via privileged helper (EVIOCGRAB)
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

} // namespace Veyon::Platform
