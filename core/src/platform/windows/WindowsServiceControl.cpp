// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsServiceControl.h"
#include "WindowsStrings.h"

#include <QElapsedTimer>

#include <array>


WindowsServiceControl::WindowsServiceControl(const QString& name) :
	m_name(name),
	m_serviceManager(nullptr),
	m_serviceHandle(nullptr)
{
	m_serviceManager = OpenSCManager(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);

	if (m_serviceManager)
	{
		m_serviceHandle = OpenService(m_serviceManager, WindowsStrings::toConstWCharArray(m_name),
									  SERVICE_ALL_ACCESS);
		if (m_serviceHandle == nullptr)
		{
			const auto error = GetLastError();
			vCritical() << qUtf8Printable(QStringLiteral("failed to open service \"%1\" (error %2)")
											  .arg(m_name)
											  .arg(error));
		}
	}
	else
	{
		const auto error = GetLastError();
		vCritical() << qUtf8Printable(QStringLiteral("failed to contact the Service Control Manager (error %1)").arg(error));
	}
}



WindowsServiceControl::~WindowsServiceControl()
{
	CloseServiceHandle(m_serviceHandle);
	CloseServiceHandle(m_serviceManager);
}



bool WindowsServiceControl::isRegistered()
{
	return m_serviceHandle != nullptr;
}



bool WindowsServiceControl::isRunning()
{
	if (checkService() == false)
	{
		return false;
	}

	SERVICE_STATUS status{};
	if (QueryServiceStatus(m_serviceHandle, &status))
	{
		return status.dwCurrentState == SERVICE_RUNNING;
	}

	return false;
}



bool WindowsServiceControl::start()
{
	if (checkService() == false)
	{
		return false;
	}

	SERVICE_STATUS status{};
	status.dwCurrentState = SERVICE_START_PENDING;

	if (StartService(m_serviceHandle, 0, nullptr))
	{
		QElapsedTimer waitTimer;
		waitTimer.start();
		while (QueryServiceStatus(m_serviceHandle, &status))
		{
			if (status.dwCurrentState == SERVICE_START_PENDING && waitTimer.elapsed() < MaximumServiceWaitTime)
			{
				Sleep(ServiceWaitSleepInterval);
			}
			else
			{
				break;
			}
		}
	}

	if (status.dwCurrentState != SERVICE_RUNNING)
	{
		vWarning() << "service" << m_name << "could not be started.";
		return false;
	}

	return true;
}



bool WindowsServiceControl::stop()
{
	if (checkService() == false)
	{
		return false;
	}

	// stays zero-initialized (no known state) if the query fails
	SERVICE_STATUS status{};
	if (QueryServiceStatus(m_serviceHandle, &status) &&
		status.dwCurrentState == SERVICE_STOPPED)
	{
		return true;
	}

	QElapsedTimer waitTimer;
	waitTimer.start();

	while (status.dwCurrentState == SERVICE_STOP_PENDING && waitTimer.elapsed() < MaximumServiceWaitTime)
	{
		Sleep(1000);
		if (QueryServiceStatus(m_serviceHandle, &status) == false)
		{
			const auto error = GetLastError();
			vWarning() << "failed to wait for stopping service" << m_name
					   << qUtf8Printable(QStringLiteral("(error %1)").arg(error));

			return false;
		}

		if (status.dwCurrentState == SERVICE_STOPPED)
		{
			return true;
		}
	}

	if (ControlService(m_serviceHandle, SERVICE_CONTROL_STOP, &status))
	{
		while (QueryServiceStatus(m_serviceHandle, &status))
		{
			if (status.dwCurrentState == SERVICE_STOP_PENDING && waitTimer.elapsed() < MaximumServiceWaitTime)
			{
				Sleep(ServiceWaitSleepInterval);
			}
			else
			{
				break;
			}
		}

		if (status.dwCurrentState != SERVICE_STOPPED)
		{
			vWarning() << "failed to stop service" << m_name;
			return false;
		}

		return true;
	}

	const auto error = GetLastError();
	vWarning() << "failed to stop service" << m_name
			   << qUtf8Printable(QStringLiteral("(error %1)").arg(error));

	return false;
}



bool WindowsServiceControl::install(const QString& filePath, const QString& displayName)
{
	const auto binaryPath = QStringLiteral("\"%1\"").arg(QString(filePath).replace(QLatin1Char('"'), QString()));

	const wchar_t* dependencies = L"Tcpip\0RpcSs\0LSM\0\0";

	if (m_serviceHandle)
	{
		CloseServiceHandle(m_serviceHandle);
		m_serviceHandle = nullptr;
	}

	m_serviceHandle = CreateService(
		m_serviceManager,								// SCManager database
		WindowsStrings::toConstWCharArray(m_name),		// name of service
		WindowsStrings::toConstWCharArray(displayName), // name to display
		SERVICE_ALL_ACCESS,								// desired access
		SERVICE_WIN32_OWN_PROCESS,
		// service type
		SERVICE_AUTO_START,							   // start type
		SERVICE_ERROR_NORMAL,						   // error control type
		WindowsStrings::toConstWCharArray(binaryPath), // service's binary
		nullptr,									   // no load ordering group
		nullptr,									   // no tag identifier
		dependencies,								   // dependencies
		nullptr,									   // LocalSystem account
		nullptr);									   // no password

	if (m_serviceHandle == nullptr)
	{
		const auto error = GetLastError();
		if (error == ERROR_SERVICE_EXISTS)
		{
			vCritical() << qUtf8Printable(tr("The service \"%1\" is already installed.").arg(m_name));
		}
		else
		{
			vCritical() << qUtf8Printable(tr("The service \"%1\" could not be installed (error %2).")
											  .arg(m_name)
											  .arg(error));
		}

		return false;
	}

	// restart the service up to three times in case it fails (e.g. crashes or gets killed during
	// system startup) and reset the failure counter once per day so transient boot-time issues
	// do not leave the service permanently stopped
	std::array<SC_ACTION, 3> serviceActions{{
		{SC_ACTION_RESTART, ServiceActionDelay},
		{SC_ACTION_RESTART, ServiceActionDelay * 3},
		{SC_ACTION_RESTART, ServiceActionDelay * 6},
	}};

	SERVICE_FAILURE_ACTIONS serviceFailureActions{};
	serviceFailureActions.dwResetPeriod = 60 * 60 * 24;
	serviceFailureActions.lpsaActions = serviceActions.data();
	serviceFailureActions.cActions = static_cast<DWORD>(serviceActions.size());
	if (ChangeServiceConfig2(m_serviceHandle, SERVICE_CONFIG_FAILURE_ACTIONS, &serviceFailureActions) == false)
	{
		const auto error = GetLastError();
		vCritical() << qUtf8Printable(tr("Could not change the failure actions config for service \"%1\" (error %2).")
										  .arg(m_name)
										  .arg(error));
		return false;
	}

	// Everything went fine
	vInfo() << qUtf8Printable(tr("The service \"%1\" has been installed successfully.").arg(m_name));

	return true;
}



bool WindowsServiceControl::uninstall()
{
	if (checkService() == false)
	{
		return false;
	}

	if (stop() == false)
	{
		return false;
	}

	if (DeleteService(m_serviceHandle) == false)
	{
		const auto error = GetLastError();
		vCritical() << qUtf8Printable(tr("The service \"%1\" could not be uninstalled (error %2).")
										  .arg(m_name)
										  .arg(error));
		return false;
	}

	vInfo() << qUtf8Printable(tr("The service \"%1\" has been uninstalled successfully.").arg(m_name));

	return true;
}



bool WindowsServiceControl::setStartType(int startType)
{
	if (checkService() == false)
	{
		return false;
	}

	if (ChangeServiceConfig(m_serviceHandle,
							SERVICE_NO_CHANGE, // dwServiceType
							static_cast<DWORD>(startType),
							SERVICE_NO_CHANGE, // dwErrorControl
							nullptr,		   // lpBinaryPathName
							nullptr,		   // lpLoadOrderGroup
							nullptr,		   // lpdwTagId
							nullptr,		   // lpDependencies
							nullptr,		   // lpServiceStartName
							nullptr,		   // lpPassword
							nullptr			   // lpDisplayName
							) == false)
	{
		const auto error = GetLastError();
		vCritical() << qUtf8Printable(tr("The start type of service \"%1\" could not be changed (error %2).")
										  .arg(m_name)
										  .arg(error));
		return false;
	}

	return true;
}



bool WindowsServiceControl::checkService() const
{
	if (m_serviceHandle == nullptr)
	{
		vCritical() << qUtf8Printable(tr("Service \"%1\" could not be found.").arg(m_name));
		return false;
	}

	return true;
}
