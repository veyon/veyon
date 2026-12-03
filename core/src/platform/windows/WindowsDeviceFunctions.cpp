// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>
#include <setupapi.h>
#include <devguid.h>
#include <initguid.h>
#include <cfgmgr32.h>

#include <QMutex>
#include <QMutexLocker>
#include <QSet>

#include "VeyonCore.h"
#include "WindowsDeviceFunctions.h"


static void logFailure(WindowsDeviceFunctions::FailureLogging failureLogging, const QString& message)
{
	static QMutex mutex;
	static QSet<QString> loggedMessages;

	if (failureLogging == WindowsDeviceFunctions::FailureLogging::OnceThenDebug)
	{
		QMutexLocker locker(&mutex);
		if (loggedMessages.contains(message))
		{
			vDebug() << qUtf8Printable(message);
			return;
		}
		loggedMessages.insert(message);
	}

	vWarning() << qUtf8Printable(message);
}


static QString getDeviceInstanceId(SP_DEVINFO_DATA& deviceInfoData)
{
	wchar_t deviceId[MAX_DEVICE_ID_LEN] = {};
	const auto cr = CM_Get_Device_IDW(deviceInfoData.DevInst, deviceId, MAX_DEVICE_ID_LEN, 0);
	if (cr != CR_SUCCESS)
	{
		return {};
	}

	return QString::fromWCharArray(deviceId);
}


static QString getRegistryPropertyString(HDEVINFO deviceInfoSet,
										 SP_DEVINFO_DATA& deviceInfoData,
										 DWORD property)
{
	DWORD propertyType = 0;
	DWORD requiredSize = 0;

	SetupDiGetDeviceRegistryPropertyW(deviceInfoSet,
									  &deviceInfoData,
									  property,
									  &propertyType,
									  nullptr,
									  0,
									  &requiredSize);

	if (requiredSize == 0)
	{
		return {};
	}

	QByteArray buffer(int(requiredSize), '\0');

	if (!SetupDiGetDeviceRegistryPropertyW(deviceInfoSet,
										   &deviceInfoData,
										   property,
										   &propertyType,
										   reinterpret_cast<PBYTE>(buffer.data()),
										   static_cast<DWORD>(buffer.size()),
										   nullptr))
	{
		return {};
	}

	if (propertyType != REG_SZ && propertyType != REG_MULTI_SZ && propertyType != REG_EXPAND_SZ)
	{
		return {};
	}

	const auto wideBuffer = reinterpret_cast<const wchar_t*>(buffer.constData());

	if (propertyType == REG_MULTI_SZ)
	{
		QStringList values;
		const wchar_t* current = wideBuffer;
		while (*current != L'\0')
		{
			values.append(QString::fromWCharArray(current));
			current += wcslen(current) + 1;
		}
		return values.join(u'\n');
	}

	return QString::fromWCharArray(wideBuffer);
}



static QString bestDeviceName(HDEVINFO deviceInfoSet, SP_DEVINFO_DATA& deviceInfoData)
{
	const auto friendlyName = getRegistryPropertyString(deviceInfoSet, deviceInfoData, SPDRP_FRIENDLYNAME);
	if (!friendlyName.isEmpty())
	{
		return friendlyName;
	}

	const auto description = getRegistryPropertyString(deviceInfoSet, deviceInfoData, SPDRP_DEVICEDESC);
	if (!description.isEmpty())
	{
		return description;
	}

	return QStringLiteral("<unknown>");
}



static bool looksLikeTouchpad(const QString& name,
							  const QString& hardwareIds,
							  const QString& compatibleIds,
							  const QString& manufacturer)
{
	const auto nameText = name.toLower();
	const auto hardwareText = hardwareIds.toLower();
	const auto compatibleText = compatibleIds.toLower();
	const auto manufacturerText = manufacturer.toLower();

	const QString idText = hardwareText + u'\n' + compatibleText;
	const QString allText = nameText + u'\n' + manufacturerText + u'\n' + idText;

	const bool mentionsTouchpad =
		nameText.contains(QStringLiteral("touchpad")) ||
		nameText.contains(QStringLiteral("touch pad")) ||
		nameText.contains(QStringLiteral("precision touchpad")) ||
		nameText.contains(QStringLiteral("precision touch pad"));

	const bool mentionsKnownTouchpadVendor =
		manufacturerText.contains(QStringLiteral("synaptics")) ||
		manufacturerText.contains(QStringLiteral("elan")) ||
		manufacturerText.contains(QStringLiteral("alps")) ||
		manufacturerText.contains(QStringLiteral("sentelic")) ||
		manufacturerText.contains(QStringLiteral("cypress")) ||
		nameText.contains(QStringLiteral("synaptics")) ||
		nameText.contains(QStringLiteral("elan")) ||
		nameText.contains(QStringLiteral("alps")) ||
		nameText.contains(QStringLiteral("sentelic")) ||
		nameText.contains(QStringLiteral("cypress"));

	const bool mentionsI2cHid =
		allText.contains(QStringLiteral("i2c hid")) ||
		allText.contains(QStringLiteral("hidi2c"));

	const bool looksLikeTouchscreenOrPen =
		allText.contains(QStringLiteral("touch screen")) ||
		allText.contains(QStringLiteral("touchscreen")) ||
		allText.contains(QStringLiteral("digitizer")) ||
		allText.contains(QStringLiteral("pen")) ||
		allText.contains(QStringLiteral("stylus"));

	const bool looksLikeMouseOnly =
		nameText.contains(QStringLiteral("mouse")) &&
		!mentionsTouchpad;

	if (looksLikeTouchscreenOrPen || looksLikeMouseOnly)
	{
		return false;
	}

	if (mentionsTouchpad)
	{
		return true;
	}

	if (mentionsKnownTouchpadVendor && mentionsI2cHid)
	{
		return true;
	}

	return false;
}



static bool looksLikeTouchscreen(const QString& name,
								 const QString& hardwareIds,
								 const QString& compatibleIds,
								 const QString& manufacturer)
{
	const auto nameText = name.toLower();
	const auto hardwareText = hardwareIds.toLower();
	const auto compatibleText = compatibleIds.toLower();
	const auto manufacturerText = manufacturer.toLower();

	const QString idText = hardwareText + u'\n' + compatibleText;
	const QString allText = nameText + u'\n' + manufacturerText + u'\n' + idText;

	const bool mentionsTouchscreen =
		nameText.contains(QStringLiteral("touch screen")) ||
		nameText.contains(QStringLiteral("touchscreen")) ||
		nameText.contains(QStringLiteral("hid-compliant touch screen")) ||
		nameText.contains(QStringLiteral("hid compliant touch screen"));

	const bool mentionsTouchscreenInIds =
		idText.contains(QStringLiteral("touch screen")) ||
		idText.contains(QStringLiteral("touchscreen"));

	const bool mentionsDigitizer =
		nameText.contains(QStringLiteral("digitizer")) ||
		manufacturerText.contains(QStringLiteral("digitizer"));

	const bool looksLikeTouchpad =
		allText.contains(QStringLiteral("touchpad")) ||
		allText.contains(QStringLiteral("touch pad")) ||
		allText.contains(QStringLiteral("precision touchpad")) ||
		allText.contains(QStringLiteral("precision touch pad"));

	const bool looksLikePenOnly =
		allText.contains(QStringLiteral("pen")) ||
		allText.contains(QStringLiteral("stylus"));

	const bool looksLikeMouse =
		nameText.contains(QStringLiteral("mouse"));

	if (looksLikeTouchpad || looksLikeMouse)
	{
		return false;
	}

	if (mentionsTouchscreen || mentionsTouchscreenInIds)
	{
		return true;
	}

	if (mentionsDigitizer && !looksLikePenOnly)
	{
		return true;
	}

	return false;
}



static bool changeDeviceState(HDEVINFO deviceInfoSet,
							  SP_DEVINFO_DATA& deviceInfoData,
							  const QString& instanceId,
							  WindowsDeviceFunctions::State state,
							  WindowsDeviceFunctions::FailureLogging failureLogging)
{
	SP_PROPCHANGE_PARAMS params = {};
	params.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
	params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
	params.StateChange = state == WindowsDeviceFunctions::State::Disabled ? DICS_DISABLE : DICS_ENABLE;
	params.Scope = DICS_FLAG_GLOBAL;
	params.HwProfile = 0;

	if (!SetupDiSetClassInstallParamsW(deviceInfoSet,
									   &deviceInfoData,
									   &params.ClassInstallHeader,
									   sizeof(params)))
	{
		logFailure(failureLogging,
				   QStringLiteral("SetupDiSetClassInstallParamsW failed for %1, error: %2")
					   .arg(instanceId)
					   .arg(GetLastError()));
		return false;
	}

	if (!SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, deviceInfoSet, &deviceInfoData))
	{
		logFailure(failureLogging,
				   QStringLiteral("SetupDiCallClassInstaller failed for %1, error: %2")
					   .arg(instanceId)
					   .arg(GetLastError()));
		return false;
	}

	// e.g. a disk in use can't be disabled until the next reboot
	SP_DEVINSTALL_PARAMS installParams = {};
	installParams.cbSize = sizeof(installParams);
	if (SetupDiGetDeviceInstallParamsW(deviceInfoSet, &deviceInfoData, &installParams) &&
		(installParams.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)))
	{
		logFailure(failureLogging, QStringLiteral("Changing state of %1 requires a reboot").arg(instanceId));
		return false;
	}

	return true;
}



bool WindowsDeviceFunctions::setDeviceState(const Device& device, State state, FailureLogging failureLogging)
{
	if (device.instanceId.isEmpty())
	{
		vWarning() << "empty instance ID";
		return false;
	}

	const HDEVINFO deviceInfoSet =
		SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);

	if (deviceInfoSet == INVALID_HANDLE_VALUE)
	{
		logFailure(failureLogging, QStringLiteral("SetupDiGetClassDevsW failed, error: %1").arg(GetLastError()));
		return false;
	}

	bool found = false;
	bool success = false;

	SP_DEVINFO_DATA deviceInfoData;
	deviceInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

	for (DWORD index = 0; SetupDiEnumDeviceInfo(deviceInfoSet, index, &deviceInfoData); ++index)
	{
		const auto currentInstanceId = getDeviceInstanceId(deviceInfoData);
		if (currentInstanceId.compare(device.instanceId, Qt::CaseInsensitive) != 0)
		{
			continue;
		}

		found = true;
		success = changeDeviceState(deviceInfoSet, deviceInfoData, device.instanceId, state, failureLogging);
		break;
	}

	SetupDiDestroyDeviceInfoList(deviceInfoSet);

	if (!found)
	{
		vWarning() << "device not found:" << device.instanceId;
	}

	return found && success;
}



bool WindowsDeviceFunctions::setDevicesState(const DeviceList& devices, State state, FailureLogging failureLogging)
{
	if (devices.isEmpty())
	{
		return true;
	}

	// enumerate all devices only once instead of once per device
	const HDEVINFO deviceInfoSet =
		SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);

	if (deviceInfoSet == INVALID_HANDLE_VALUE)
	{
		logFailure(failureLogging, QStringLiteral("SetupDiGetClassDevsW failed, error: %1").arg(GetLastError()));
		return false;
	}

	bool success = true;

	QSet<QString> pendingInstanceIds;
	for (const auto& device : devices)
	{
		if (device.instanceId.isEmpty())
		{
			vWarning() << "empty instance ID";
			success = false;
			continue;
		}
		pendingInstanceIds.insert(device.instanceId.toLower());
	}

	SP_DEVINFO_DATA deviceInfoData;
	deviceInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

	for (DWORD index = 0; !pendingInstanceIds.isEmpty() && SetupDiEnumDeviceInfo(deviceInfoSet, index, &deviceInfoData); ++index)
	{
		const auto instanceId = getDeviceInstanceId(deviceInfoData);
		if (pendingInstanceIds.remove(instanceId.toLower()) == false)
		{
			continue;
		}

		success &= changeDeviceState(deviceInfoSet, deviceInfoData, instanceId, state, failureLogging);
	}

	SetupDiDestroyDeviceInfoList(deviceInfoSet);

	for (const auto& instanceId : std::as_const(pendingInstanceIds))
	{
		vWarning() << "device not found:" << instanceId;
		success = false;
	}

	return success;
}



bool WindowsDeviceFunctions::isDeviceDisabled(const Device& device)
{
	auto instanceId = device.instanceId.toStdWString();

	DEVINST deviceInstance = 0;
	if (CM_Locate_DevNodeW(&deviceInstance, instanceId.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
	{
		return false;
	}

	ULONG status = 0;
	ULONG problemNumber = 0;
	if (CM_Get_DevNode_Status(&status, &problemNumber, deviceInstance, 0) != CR_SUCCESS)
	{
		return false;
	}

	return (status & DN_HAS_PROBLEM) && problemNumber == CM_PROB_DISABLED;
}



WindowsDeviceFunctions::DeviceList WindowsDeviceFunctions::findDevicesByClass(const GUID& classGuid, bool* ok,
																			  FailureLogging failureLogging)
{
	if (ok)
	{
		*ok = true;
	}

	DeviceList devices;
	QSet<QString> seenInstanceIds;

	const HDEVINFO deviceInfoSet = SetupDiGetClassDevsW(&classGuid, nullptr, nullptr, DIGCF_PRESENT);

	if (deviceInfoSet == INVALID_HANDLE_VALUE)
	{
		logFailure(failureLogging, QStringLiteral("SetupDiGetClassDevsW failed, error: %1").arg(GetLastError()));
		if (ok)
		{
			*ok = false;
		}
		return devices;
	}

	SP_DEVINFO_DATA deviceInfoData;
	deviceInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

	for (DWORD index = 0; SetupDiEnumDeviceInfo(deviceInfoSet, index, &deviceInfoData); ++index)
	{
		const auto instanceId = getDeviceInstanceId(deviceInfoData);
		if (instanceId.isEmpty())
		{
			continue;
		}

		const auto normalizedInstanceId = instanceId.toLower();
		if (seenInstanceIds.contains(normalizedInstanceId))
		{
			continue;
		}

		seenInstanceIds.insert(normalizedInstanceId);
		devices.append({instanceId, bestDeviceName(deviceInfoSet, deviceInfoData)});
	}

	SetupDiDestroyDeviceInfoList(deviceInfoSet);
	return devices;
}



WindowsDeviceFunctions::DeviceList WindowsDeviceFunctions::findKeyboardDevices()
{
	return findDevicesByClass(GUID_DEVCLASS_KEYBOARD);
}



WindowsDeviceFunctions::DeviceList WindowsDeviceFunctions::findMouseDevices()
{
	return findDevicesByClass(GUID_DEVCLASS_MOUSE);
}



WindowsDeviceFunctions::DeviceList WindowsDeviceFunctions::findTouchDevices()
{
	DeviceList devices;
	QSet<QString> seenInstanceIds;

	const HDEVINFO deviceInfoSet = SetupDiGetClassDevsW(&GUID_DEVCLASS_HIDCLASS, nullptr, nullptr, DIGCF_PRESENT);

	if (deviceInfoSet == INVALID_HANDLE_VALUE)
	{
		vWarning() << "SetupDiGetClassDevsW failed";
		return devices;
	}

	SP_DEVINFO_DATA deviceInfoData;
	deviceInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

	for (DWORD index = 0; SetupDiEnumDeviceInfo(deviceInfoSet, index, &deviceInfoData); ++index)
	{
		const auto instanceId = getDeviceInstanceId(deviceInfoData);
		if (instanceId.isEmpty())
		{
			continue;
		}

		const auto name = bestDeviceName(deviceInfoSet, deviceInfoData);
		const auto hardwareIds = getRegistryPropertyString(deviceInfoSet, deviceInfoData, SPDRP_HARDWAREID);
		const auto compatibleIds = getRegistryPropertyString(deviceInfoSet, deviceInfoData, SPDRP_COMPATIBLEIDS);
		const auto manufacturer = getRegistryPropertyString(deviceInfoSet, deviceInfoData, SPDRP_MFG);

		const bool isTouchpad = looksLikeTouchpad(name, hardwareIds, compatibleIds, manufacturer);
		const bool isTouchscreen = looksLikeTouchscreen(name, hardwareIds, compatibleIds, manufacturer);

		if (!isTouchpad && !isTouchscreen)
		{
			continue;
		}

		const auto normalizedInstanceId = instanceId.toLower();
		if (seenInstanceIds.contains(normalizedInstanceId))
		{
			continue;
		}

		seenInstanceIds.insert(normalizedInstanceId);
		devices.append({instanceId, name});
	}

	SetupDiDestroyDeviceInfoList(deviceInfoSet);
	return devices;
}
