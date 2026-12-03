// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <interception.h>
#include <windows.h>
#include <QCoreApplication>
#include <QProcess>
#include "PlatformPluginInterface.h"
#include "ConfigurationManager.h"
#include "ServiceFunctions.h"
#include "ProcessHelper.h"
#include "VeyonConfiguration.h"
#include "CoreFunctions.h"
#include "WindowsDeviceFunctions.h"
#include "InputDeviceFunctions.h"
#include "WindowsKeyboardShortcutTrapper.h"
#include "WindowsPlatformConfiguration.h"
#include "WtsSessionManager.h"

namespace Veyon::Platform {

class InputDeviceFunctionsPrivate
{
public:
	InputDeviceFunctionsPrivate() = default;
	~InputDeviceFunctionsPrivate();

	void enableInputDevices();
	void disableInputDevices();

	KeyboardShortcutTrapper* createKeyboardShortcutTrapper(QObject* parent);

private:
	const QUuid CustomPowerSchemeId{QStringLiteral("2699bf3e-30c6-4c74-914a-47d4504203f6")};
	const QString CustomPowerSchemeIdString = CustomPowerSchemeId.toString(QUuid::WithoutBraces);

	static constexpr auto OnScreenKeyboardTerminateTimeout = 5000;

	void enableInterception();
	void disableInterception();
	void initHIDServiceStatus();
	void stopHIDService();
	void restoreHIDService();
	void setCustomPowerScheme();
	void restorePowerScheme();

	bool m_inputDevicesDisabled{false};
	InterceptionContext m_interceptionContext{nullptr};
	HHOOK m_keyboardHook{nullptr};
	QString m_hidServiceName{QStringLiteral("hidserv")};
	bool m_hidServiceStatusInitialized{false};
	bool m_hidServiceActivated{false};
	QString m_originalPowerSchemeId{};
};



class Powercfg : public ProcessHelper
{
public:
	Powercfg(const QStringList& arguments) :
		ProcessHelper(QStringLiteral("powercfg"), arguments)
	{
	}
};


static int interception_is_any(InterceptionDevice device)
{
	Q_UNUSED(device)

	return true;
}


static WindowsDeviceFunctions::DeviceList inputDevicesToDisable()
{
	WindowsPlatformConfiguration config(&VeyonCore::config());

	WindowsDeviceFunctions::DeviceList devices;

	if (config.disableKeyboardDevicesForScreenLock())
	{
		devices += WindowsDeviceFunctions::findKeyboardDevices();
	}

	if (config.disableMouseDevicesForScreenLock())
	{
		devices += WindowsDeviceFunctions::findMouseDevices();
	}

	if (config.disableTouchDevicesForScreenLock())
	{
		devices += WindowsDeviceFunctions::findTouchDevices();
	}

	return devices;
}



InputDeviceFunctionsPrivate::~InputDeviceFunctionsPrivate()
{
	if (m_inputDevicesDisabled)
	{
		enableInputDevices();
	}
}



void InputDeviceFunctionsPrivate::enableInputDevices()
{
	disableInterception();
	restoreHIDService();
	restorePowerScheme();

	WindowsDeviceFunctions::setDevicesState(inputDevicesToDisable(), WindowsDeviceFunctions::State::Enabled);

	m_inputDevicesDisabled = false;
}



void InputDeviceFunctionsPrivate::disableInputDevices()
{
	if (m_inputDevicesDisabled == false)
	{
		enableInterception();
		stopHIDService();
		setCustomPowerScheme();

		WindowsDeviceFunctions::setDevicesState(inputDevicesToDisable(), WindowsDeviceFunctions::State::Disabled);

		m_inputDevicesDisabled = true;
	}
}



KeyboardShortcutTrapper* InputDeviceFunctionsPrivate::createKeyboardShortcutTrapper(QObject* parent)
{
	return new WindowsKeyboardShortcutTrapper(parent);
}



static LRESULT CALLBACK swallowPhysicalKeyboardInput(int code, WPARAM wParam, LPARAM lParam)
{
	if (code == HC_ACTION)
	{
		const auto* event = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
		// let injected input pass so that remote control by the teacher keeps working, and let key
		// releases pass so that a key held while locking (Alt, Win…) does not stay stuck afterwards
		const auto isKeyRelease = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;
		if (isKeyRelease == false && (event->flags & (LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED)) == 0)
		{
			return 1;
		}
	}

	return CallNextHookEx(nullptr, code, wParam, lParam);
}



void InputDeviceFunctionsPrivate::enableInterception()
{
	if (WindowsPlatformConfiguration(&VeyonCore::config()).useInterceptionDriver())
	{
		m_interceptionContext = interception_create_context();

		if (m_interceptionContext)
		{
			interception_set_filter(m_interceptionContext,
									interception_is_any,
									InterceptionFilter(INTERCEPTION_FILTER_KEY_ALL) | InterceptionFilter(INTERCEPTION_FILTER_MOUSE_ALL));
		}
		else
		{
			vCritical() << "failed to create interception context";
		}
	}

	if (m_interceptionContext == nullptr && m_keyboardHook == nullptr &&
		VeyonCore::component() == VeyonCore::Component::Worker)
	{
		m_keyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, swallowPhysicalKeyboardInput, GetModuleHandle(nullptr), 0);
		if (m_keyboardHook == nullptr)
		{
			vWarning() << "failed to install low-level keyboard hook:" << GetLastError();
		}
	}
}



void InputDeviceFunctionsPrivate::disableInterception()
{
	if (m_interceptionContext)
	{
		interception_destroy_context(m_interceptionContext);

		m_interceptionContext = nullptr;
	}

	if (m_keyboardHook)
	{
		UnhookWindowsHookEx(m_keyboardHook);
		m_keyboardHook = nullptr;
	}
}



void InputDeviceFunctionsPrivate::initHIDServiceStatus()
{
	if (m_hidServiceStatusInitialized == false)
	{
		m_hidServiceActivated = VeyonCore::platform().serviceFunctions().isRunning(m_hidServiceName);
		m_hidServiceStatusInitialized = true;
	}
}



void InputDeviceFunctionsPrivate::restoreHIDService()
{
	if (m_hidServiceActivated)
	{
		VeyonCore::platform().serviceFunctions().start(m_hidServiceName);
	}
}



void InputDeviceFunctionsPrivate::setCustomPowerScheme()
{
	if (WindowsPlatformConfiguration(&VeyonCore::config()).useCustomPowerSchemeForScreenLock() == false ||
		m_originalPowerSchemeId.isEmpty() == false)
	{
		return;
	}

	QUuid activeSchemeId{Powercfg{{QStringLiteral("/getactivescheme")}}.runAndReadAll().split(':').value(1).trimmed().split(' ').constFirst()};
	if (activeSchemeId.isNull() || activeSchemeId == CustomPowerSchemeId)
	{
		return;
	}

	m_originalPowerSchemeId = activeSchemeId.toString(QUuid::WithoutBraces);
	Powercfg{{QStringLiteral("/delete"), CustomPowerSchemeIdString}}.run();
	Powercfg{{QStringLiteral("/duplicatescheme"), m_originalPowerSchemeId, CustomPowerSchemeIdString}}.run();
	Powercfg{{QStringLiteral("/setacvalueindex"), CustomPowerSchemeIdString,
			  QStringLiteral("4f971e89-eebd-4455-a8de-9e59040e7347"), QStringLiteral("7648efa3-dd9c-4e3e-b566-50f929386280"), QStringLiteral("0")}}
		.run();
	Powercfg{{QStringLiteral("/setdcvalueindex"), CustomPowerSchemeIdString,
			  QStringLiteral("4f971e89-eebd-4455-a8de-9e59040e7347"), QStringLiteral("7648efa3-dd9c-4e3e-b566-50f929386280"), QStringLiteral("0")}}
		.run();
	Powercfg{{QStringLiteral("/setacvalueindex"), CustomPowerSchemeIdString,
			  QStringLiteral("4f971e89-eebd-4455-a8de-9e59040e7347"), QStringLiteral("96996bc0-ad50-47ec-923b-6f41874dd9eb"), QStringLiteral("0")}}
		.run();
	Powercfg{{QStringLiteral("/setdcvalueindex"), CustomPowerSchemeIdString,
			  QStringLiteral("4f971e89-eebd-4455-a8de-9e59040e7347"), QStringLiteral("96996bc0-ad50-47ec-923b-6f41874dd9eb"), QStringLiteral("0")}}
		.run();
	Powercfg{{QStringLiteral("/setactive"), CustomPowerSchemeIdString}}.run();
}



void InputDeviceFunctionsPrivate::restorePowerScheme()
{
	if (m_originalPowerSchemeId.isNull() == false)
	{
		Powercfg{{QStringLiteral("/setactive"), m_originalPowerSchemeId}}.run();
		Powercfg{{QStringLiteral("/delete"), CustomPowerSchemeIdString}}.run();
	}
}



void InputDeviceFunctionsPrivate::stopHIDService()
{
	initHIDServiceStatus();

	if (m_hidServiceActivated)
	{
		VeyonCore::platform().serviceFunctions().stop(m_hidServiceName);
	}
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
