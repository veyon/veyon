// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>

#include <QGuiApplication>
#include <QScreen>
#include <QWidget>
#include <qpa/qplatformnativeinterface.h>
#include <shlobj.h>
#include <userenv.h>
#include <sddl.h>
#include <tlhelp32.h>
#include "VeyonConfiguration.h"
#include "CoreFunctions.h"
#include "WindowsProcesses.h"
#include "WindowsSecurity.h"
#include "WindowsStrings.h"
#include "WindowsPlatformConfiguration.h"
#include "WindowsSmartObjects.h"
#include "WtsSessionManager.h"
#include "XEventLog.h"

namespace Veyon::Platform {

class CoreFunctionsPrivate
{
public:
	CoreFunctionsPrivate() = default;
	~CoreFunctionsPrivate();

	bool applyConfiguration();

	bool prepareSessionBusAccess() { return false; }

	void initNativeLoggingSystem(const QString& appName);
	void writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel);


	void reboot();
	void powerDown(bool installUpdates);

	void raiseWindow(QWidget* widget, bool stayOnTop);

	void disableScreenSaver();
	void restoreScreenSaverSettings();

	void setSystemUiState(bool enabled);

	QString activeDesktopName();

	bool isRunningAsAdmin() const;
	bool runProgramAsAdmin(const QString& program, const QStringList& parameters);

	bool runProgramAsUser(const QString& program,
						  const QStringList& parameters,
						  const QString& username,
						  const QString& desktop,
						  const QByteArray& stdInData);

	QString genericUrlHandler() const;

	QString queryDisplayDeviceName(const QScreen& screen) const;

	QString getApplicationName(CoreFunctions::ProcessId processId) const;

private:
	static constexpr int ConsoleOutputBufferSize = 256;
	static constexpr size_t ScreenSaverSettingsCount = 3;

	static constexpr auto ShutdownFlags = SHUTDOWN_FORCE_OTHERS | SHUTDOWN_FORCE_SELF;
	static constexpr auto ShutdownReason = SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED;

	const std::array<UINT, ScreenSaverSettingsCount> ScreenSaverSettingsGetList = {
		SPI_GETLOWPOWERTIMEOUT,
		SPI_GETPOWEROFFTIMEOUT,
		SPI_GETSCREENSAVETIMEOUT};

	const std::array<UINT, ScreenSaverSettingsCount> ScreenSaverSettingsSetList = {
		SPI_SETLOWPOWERTIMEOUT,
		SPI_SETPOWEROFFTIMEOUT,
		SPI_SETSCREENSAVETIMEOUT};

	static void setTaskbarState(bool enabled);
	static void setStartMenuState(bool enabled);
	static void setDesktopState(bool enabled);

	CXEventLog* m_eventLog{nullptr};
	std::array<UINT, ScreenSaverSettingsCount> m_screenSaverSettings{};
};



static bool configureSoftwareSAS(bool enabled)
{
	HKEY hkLocal;
	HKEY hkLocalKey;
	DWORD dw;
	if (RegCreateKeyEx(HKEY_LOCAL_MACHINE,
					   L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies",
					   0, REG_NONE, REG_OPTION_NON_VOLATILE,
					   KEY_READ, nullptr, &hkLocal, &dw) != ERROR_SUCCESS)
	{
		return false;
	}

	if (RegOpenKeyEx(hkLocal,
					 L"System",
					 0, KEY_WRITE | KEY_READ,
					 &hkLocalKey) != ERROR_SUCCESS)
	{
		RegCloseKey(hkLocal);
		return false;
	}

	LONG pref = enabled ? 1 : 0;
	RegSetValueEx(hkLocalKey, L"SoftwareSASGeneration", 0, REG_DWORD, reinterpret_cast<LPBYTE>(&pref), sizeof(pref));
	RegCloseKey(hkLocalKey);
	RegCloseKey(hkLocal);

	return true;
}


CoreFunctionsPrivate::~CoreFunctionsPrivate()
{
	delete m_eventLog;
}



bool CoreFunctionsPrivate::applyConfiguration()
{
	WindowsPlatformConfiguration config(&VeyonCore::config());

	if (configureSoftwareSAS(config.isSoftwareSASEnabled()) == false)
	{
		// context of the translations; WindowsPlatformConfiguration has no tr() of its own
		vCritical() << QCoreApplication::translate("WindowsPlatformConfiguration",
												   "Could not change the setting for SAS generation by software. "
												   "Sending Ctrl+Alt+Del via remote control will not work!");
		return false;
	}

	return true;
}



void CoreFunctionsPrivate::initNativeLoggingSystem(const QString& appName)
{
	SetConsoleOutputCP(CP_UTF8);
	setvbuf(stdout, nullptr, _IOFBF, ConsoleOutputBufferSize);
	setvbuf(stderr, nullptr, _IOFBF, ConsoleOutputBufferSize);

	m_eventLog = new CXEventLog(WindowsStrings::toConstWCharArray(appName));
}



void CoreFunctionsPrivate::writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel)
{
	int messageType = -1;

	switch (loglevel)
	{
	case Logger::LogLevel::Critical:
	case Logger::LogLevel::Error: messageType = EVENTLOG_ERROR_TYPE; break;
	case Logger::LogLevel::Warning: messageType = EVENTLOG_WARNING_TYPE; break;
	default:
		break;
	}

	if (messageType > 0 && m_eventLog)
	{
		m_eventLog->Write(static_cast<WORD>(messageType), WindowsStrings::toConstWCharArray(message));
	}
}



void CoreFunctionsPrivate::reboot()
{
	WindowsSecurity::enablePrivilege(SE_SHUTDOWN_NAME, true);
	InitiateShutdown(nullptr, nullptr, 0, ShutdownFlags | SHUTDOWN_RESTART, ShutdownReason);
}



void CoreFunctionsPrivate::powerDown(bool installUpdates)
{
	WindowsSecurity::enablePrivilege(SE_SHUTDOWN_NAME, true);
	InitiateShutdown(nullptr, nullptr, 0,
					 ShutdownFlags | SHUTDOWN_POWEROFF | (installUpdates ? SHUTDOWN_INSTALL_UPDATES : 0),
					 ShutdownReason);
}



static QWindow* windowForWidget(const QWidget* widget)
{
	QWindow* window = widget->windowHandle();
	if (window)
	{
		return window;
	}

	const QWidget* nativeParent = widget->nativeParentWidget();
	if (nativeParent)
	{
		return nativeParent->windowHandle();
	}

	return nullptr;
}



void CoreFunctionsPrivate::raiseWindow(QWidget* widget, bool stayOnTop)
{
	widget->activateWindow();
	widget->raise();

	auto window = windowForWidget(widget);
	if (window)
	{
		auto windowHandle = HWND(QGuiApplication::platformNativeInterface()->nativeResourceForWindow(QByteArrayLiteral("handle"), window));

		SetWindowPos(windowHandle, stayOnTop ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
	}
}



void CoreFunctionsPrivate::disableScreenSaver()
{
	for (size_t i = 0; i < ScreenSaverSettingsCount; ++i)
	{
		SystemParametersInfo(ScreenSaverSettingsGetList.at(i), 0, &m_screenSaverSettings.at(i), 0);
		SystemParametersInfo(ScreenSaverSettingsSetList.at(i), 0, nullptr, 0);
	}

	SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);
}



void CoreFunctionsPrivate::restoreScreenSaverSettings()
{
	for (size_t i = 0; i < ScreenSaverSettingsCount; ++i)
	{
		SystemParametersInfo(ScreenSaverSettingsSetList.at(i), m_screenSaverSettings.at(i), nullptr, 0);
	}

	SetThreadExecutionState(ES_CONTINUOUS);
}



void CoreFunctionsPrivate::setSystemUiState(bool enabled)
{
	WindowsPlatformConfiguration config(&VeyonCore::config());

	if (config.hideTaskbarForScreenLock())
	{
		setTaskbarState(enabled);
	}

	if (config.hideStartMenuForScreenLock())
	{
		setStartMenuState(enabled);
	}

	if (config.hideDesktopForScreenLock())
	{
		setDesktopState(enabled);
	}
}



QString CoreFunctionsPrivate::activeDesktopName()
{
	QString desktopName;

	auto desktopHandle = GetThreadDesktop(GetCurrentThreadId());

	std::array<wchar_t, MAX_PATH> inputDesktopName{};
	if (GetUserObjectInformation(desktopHandle, UOI_NAME, inputDesktopName.data(), inputDesktopName.size() * sizeof(wchar_t), nullptr))
	{
		desktopName = QString(QStringLiteral("winsta0\\%1")).arg(QString::fromWCharArray(inputDesktopName.data()));
	}

	return desktopName;
}



bool CoreFunctionsPrivate::isRunningAsAdmin() const
{
	BOOL runningAsAdmin = false;
	SmartSID adminGroupSid;

	// allocate and initialize a SID of the administrators group.
	SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
	if (AllocateAndInitializeSid(
			&NtAuthority,
			2,
			SECURITY_BUILTIN_DOMAIN_RID,
			DOMAIN_ALIAS_RID_ADMINS,
			0, 0, 0, 0, 0, 0,
			adminGroupSid.put()))
	{
		// determine whether the SID of administrators group is enabled in
		// the primary access token of the process.
		CheckTokenMembership(nullptr, adminGroupSid.get(), &runningAsAdmin);
	}

	return runningAsAdmin;
}



bool CoreFunctionsPrivate::runProgramAsAdmin(const QString& program, const QStringList& parameters)
{
	const auto parametersJoined = parameters.join(QLatin1Char(' '));

	SHELLEXECUTEINFO sei{};
	sei.cbSize = sizeof(sei);
	sei.lpVerb = L"runas";
	sei.lpFile = WindowsStrings::toConstWCharArray(program);
	sei.hwnd = GetForegroundWindow();
	sei.lpParameters = WindowsStrings::toConstWCharArray(parametersJoined);
	sei.nShow = SW_NORMAL;

	if (ShellExecuteEx(&sei) == false)
	{
		return false;
	}

	return true;
}



bool CoreFunctionsPrivate::runProgramAsUser(const QString& program,
											const QStringList& parameters,
											const QString& username,
											const QString& desktop,
											const QByteArray& stdInData)
{
	vDebug() << program << parameters << username << desktop;

	const auto baseProcessId = WtsSessionManager::findUserProcessId(username);
	if (baseProcessId == WtsSessionManager::InvalidProcess)
	{
		vCritical() << "could not determine base process ID for user" << username;
		return false;
	}

	return WindowsProcesses::runProgramInSession(program, parameters, {}, baseProcessId, desktop, stdInData).isValid();
}



QString CoreFunctionsPrivate::genericUrlHandler() const
{
	return QStringLiteral("explorer");
}



QString CoreFunctionsPrivate::queryDisplayDeviceName(const QScreen& screen) const
{
	if (screen.name().isEmpty())
	{
		return {};
	}

	const auto screenDeviceName = WindowsStrings::toConstWCharArray(screen.name());

	const auto fallbackEnumDisplayDevices = [&]() -> QString {
		DISPLAY_DEVICE displayDevice{};
		displayDevice.cb = sizeof(displayDevice);
		if (EnumDisplayDevicesW(screenDeviceName, 0, &displayDevice, 0))
		{
			return QString::fromWCharArray(displayDevice.DeviceString);
		}
		return {};
	};

	UINT32 requiredPaths, requiredModes;
	auto result = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &requiredPaths, &requiredModes);
	if (result != ERROR_SUCCESS || requiredPaths == 0 || requiredModes == 0)
	{
		return fallbackEnumDisplayDevices();
	}

	std::vector<DISPLAYCONFIG_PATH_INFO> paths(requiredPaths);
	std::vector<DISPLAYCONFIG_MODE_INFO> modes(requiredModes);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &requiredPaths, paths.data(),
						   &requiredModes, modes.data(), nullptr) != ERROR_SUCCESS)
	{
		return fallbackEnumDisplayDevices();
	}

	for (const auto& p : paths)
	{
		DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
		sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		sourceName.header.size = sizeof(sourceName);
		sourceName.header.adapterId = p.sourceInfo.adapterId;
		sourceName.header.id = p.sourceInfo.id;

		if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS)
		{
			continue;
		}

		if (wcscmp(screenDeviceName, sourceName.viewGdiDeviceName) == 0)
		{
			DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
			name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
			name.header.size = sizeof(name);
			name.header.adapterId = p.sourceInfo.adapterId;
			name.header.id = p.targetInfo.id;

			if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
			{
				return fallbackEnumDisplayDevices();
			}

			const auto monitorFriendlyDeviceName = QString::fromWCharArray(name.monitorFriendlyDeviceName);
			const auto outputName = [&]() -> QString {
				switch (name.outputTechnology)
				{
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:
					return QStringLiteral("HDMI-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
					return QStringLiteral("DVI-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
					return QStringLiteral("eDP-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
					return QStringLiteral("DP-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS:
					return QStringLiteral("LVDS-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_MIRACAST:
					return QStringLiteral("Miracast-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SVIDEO:
					return QStringLiteral("S-Video-%1").arg(name.connectorInstance);
				case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
					return QCoreApplication::translate("WindowsPlatformPlugin", "Internal display") +
						(name.connectorInstance > 1 ?
							 QStringLiteral(" %2").arg(name.connectorInstance) :
							 QString{});
				default:
					break;
				}
				return {};
			}();
			if (monitorFriendlyDeviceName.isEmpty())
			{
				if (outputName.isEmpty() == false)
				{
					return outputName;
				}
				// use display device string as fallback
			}
			else
			{
				return monitorFriendlyDeviceName +
					(outputName.isEmpty() ? QString{} : QStringLiteral(" [%1]").arg(outputName));
			}
		}
	}

	return fallbackEnumDisplayDevices();
}



QString CoreFunctionsPrivate::getApplicationName(CoreFunctions::ProcessId processId) const
{
	if (processId == CoreFunctions::InvalidProcessId)
	{
		return {};
	}

	struct WindowSearchData
	{
		DWORD pid;
		QString title;
	};

	WindowSearchData data = {DWORD(processId), {}};

	EnumWindows([](HWND window, LPARAM instance) -> WINBOOL CALLBACK {
		WindowSearchData* data = reinterpret_cast<WindowSearchData*>(instance);
		DWORD winPid;
		GetWindowThreadProcessId(window, &winPid);
		if (winPid == data->pid && IsWindowVisible(window))
		{
			const auto len = GetWindowTextLengthW(window);
			if (len > 0)
			{
				std::wstring winTitle(len, L'\0');
				GetWindowTextW(window, &winTitle[0], len + 1);
				data->title = QString::fromStdWString(winTitle);
				return FALSE;
			}
		}
		return TRUE;
	}, reinterpret_cast<LPARAM>(&data));

	if (data.title.isEmpty())
	{
		const auto hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (hSnapshot == INVALID_HANDLE_VALUE)
		{
			return {};
		}

		PROCESSENTRY32W pe;
		pe.dwSize = sizeof(PROCESSENTRY32W);

		if (Process32FirstW(hSnapshot, &pe))
		{
			do
			{
				if (pe.th32ProcessID == data.pid)
				{
					data.title = QString::fromWCharArray(pe.szExeFile);
					break;
				}
			} while (Process32NextW(hSnapshot, &pe));
		}
		CloseHandle(hSnapshot);
	}

	return data.title;
}



void CoreFunctionsPrivate::setTaskbarState(bool enabled)
{
	auto taskbar = FindWindow(L"Shell_TrayWnd", nullptr);
	auto startButton = FindWindow(L"Start", L"Start");
	if (startButton == nullptr)
	{
		// Win 7
		startButton = FindWindow(L"Button", L"Start");
	}

	ShowWindow(taskbar, enabled ? SW_SHOW : SW_HIDE);
	ShowWindow(startButton, enabled ? SW_SHOW : SW_HIDE);

	EnableWindow(taskbar, enabled);
	EnableWindow(startButton, enabled);
}



void CoreFunctionsPrivate::setStartMenuState(bool enabled)
{
	auto startMenu = FindWindow(L"Windows.UI.Core.CoreWindow", L"Start");
	if (startMenu)
	{
		ShowWindow(startMenu, enabled ? SW_SHOWDEFAULT : SW_HIDE);
	}
	else
	{
		startMenu = FindWindow(L"DV2ControlHost", nullptr);
		if (enabled == false)
		{
			ShowWindow(startMenu, SW_HIDE);
		}
		EnableWindow(startMenu, enabled);
	}
}



void CoreFunctionsPrivate::setDesktopState(bool enabled)
{
	ShowWindow(FindWindow(L"Progman", nullptr), enabled ? SW_SHOW : SW_HIDE);
}



CoreFunctions::CoreFunctions() :
	d(std::make_unique<CoreFunctionsPrivate>())
{
}



CoreFunctions::~CoreFunctions() = default;



bool CoreFunctions::applyConfiguration()
{
	return d->applyConfiguration();
}



bool CoreFunctions::prepareSessionBusAccess()
{
	return d->prepareSessionBusAccess();
}



void CoreFunctions::initNativeLoggingSystem(const QString& appName)
{
	d->initNativeLoggingSystem(appName);
}



void CoreFunctions::writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel)
{
	d->writeToNativeLoggingSystem(message, loglevel);
}



void CoreFunctions::reboot()
{
	d->reboot();
}



void CoreFunctions::powerDown(bool installUpdates)
{
	d->powerDown(installUpdates);
}



void CoreFunctions::raiseWindow(QWidget* widget, bool stayOnTop)
{
	d->raiseWindow(widget, stayOnTop);
}



void CoreFunctions::disableScreenSaver()
{
	d->disableScreenSaver();
}



void CoreFunctions::restoreScreenSaverSettings()
{
	d->restoreScreenSaverSettings();
}



void CoreFunctions::setSystemUiState(bool enabled)
{
	d->setSystemUiState(enabled);
}



QString CoreFunctions::activeDesktopName()
{
	return d->activeDesktopName();
}



bool CoreFunctions::isRunningAsAdmin() const
{
	return d->isRunningAsAdmin();
}



bool CoreFunctions::runProgramAsAdmin(const QString& program, const QStringList& parameters)
{
	return d->runProgramAsAdmin(program, parameters);
}



bool CoreFunctions::runProgramAsUser(const QString& program, const QStringList& parameters, const QString& username, const QString& desktop, const QByteArray& stdInData)
{
	return d->runProgramAsUser(program, parameters, username, desktop, stdInData);
}



QString CoreFunctions::genericUrlHandler() const
{
	return d->genericUrlHandler();
}



QString CoreFunctions::queryDisplayDeviceName(const QScreen& screen) const
{
	return d->queryDisplayDeviceName(screen);
}



QString CoreFunctions::getApplicationName(ProcessId processId) const
{
	return d->getApplicationName(processId);
}

} // namespace Veyon::Platform
