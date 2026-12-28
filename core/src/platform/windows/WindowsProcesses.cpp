// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>
#include <shlobj.h>
#include <userenv.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <vector>

#include "WindowsProcesses.h"
#include "WindowsSecurity.h"
#include "WindowsStrings.h"
#include "WtsSessionManager.h"


SmartHandle WindowsProcesses::runProgramInSession(const QString& program,
												  const QStringList& parameters,
												  const QStringList& extraEnvironment,
												  DWORD baseProcessId,
												  const QString& desktop,
												  const QByteArray& stdInData)
{
	vDebug() << program << parameters << extraEnvironment << baseProcessId;

	WindowsSecurity::enablePrivilege(SE_ASSIGNPRIMARYTOKEN_NAME, true);
	WindowsSecurity::enablePrivilege(SE_INCREASE_QUOTA_NAME, true);
	WindowsSecurity::enablePrivilege(SE_TCB_NAME, true);

	SmartHandle userProcessHandle{OpenProcess(PROCESS_ALL_ACCESS, false, baseProcessId)};
	if (userProcessHandle.isInvalid())
	{
		vCritical() << "OpenProcess()" << GetLastError();
		return {};
	}

	SmartToken userProcessToken;
	if (OpenProcessToken(userProcessHandle.get(), MAXIMUM_ALLOWED, userProcessToken.put()) == false)
	{
		vCritical() << "OpenProcessToken()" << GetLastError();
		return {};
	}

	SmartEnvBlockPtr userEnvironment;
	if (CreateEnvironmentBlock(userEnvironment.put(), userProcessToken.get(), false) == false)
	{
		vCritical() << "CreateEnvironmentBlock()" << GetLastError();
		return {};
	}

	SmartCoTaskMemPtr<wchar_t> profileDir;
	if (SHGetKnownFolderPath(FOLDERID_Profile, 0, userProcessToken.get(), profileDir.put()) != S_OK)
	{
		vCritical() << "SHGetKnownFolderPath()" << GetLastError();
		return {};
	}

	if (ImpersonateLoggedOnUser(userProcessToken.get()) == false) // Flawfinder: ignore
	{
		vCritical() << "ImpersonateLoggedOnUser()" << GetLastError();
		return {};
	}

	const auto revertToSelfGuard = qScopeGuard(RevertToSelf);

	auto desktopWide = WindowsStrings::toWCharArray(desktop);

	if (desktop.isEmpty())
	{
		desktopWide = WindowsStrings::toWCharArray(QStringLiteral("Winsta0\\Default"));
	}

	STARTUPINFOEX startupInfo{};
	auto& si = startupInfo.StartupInfo;
	si.cb = sizeof(si);
	DWORD creationFlags = CREATE_UNICODE_ENVIRONMENT | NORMAL_PRIORITY_CLASS;
	si.lpDesktop = desktopWide.get();

	const SmartWCharPtr fullEnvironment{appendToEnvironmentBlock(reinterpret_cast<const wchar_t*>(userEnvironment.get()), extraEnvironment)};

	if (extraEnvironment.isEmpty() == false && fullEnvironment.isInvalid())
	{
		// never start the program with the variables of the user's environment in place of ours
		vCritical() << "could not extend the environment";
		return {};
	}

	SmartToken newToken;
	if (DuplicateTokenEx(userProcessToken.get(), TOKEN_ASSIGN_PRIMARY | TOKEN_ALL_ACCESS, nullptr,
						 SecurityImpersonation, TokenPrimary, newToken.put()) == false ||
		newToken.isInvalid())
	{
		vCritical() << "DuplicateTokenEx()" << GetLastError();
		return {};
	}

	SmartFileHandle stdinRead;
	SmartFileHandle stdinWrite;

	std::vector<std::byte> attributeListBuffer;
	std::array<HANDLE, 1> inheritedHandles{};
	const auto attributeListGuard = qScopeGuard([&startupInfo]() {
		if (startupInfo.lpAttributeList)
		{
			DeleteProcThreadAttributeList(startupInfo.lpAttributeList);
		}
	});

	if (stdInData.isEmpty() == false)
	{
		SECURITY_ATTRIBUTES sa{};
		sa.nLength = sizeof(sa);
		sa.lpSecurityDescriptor = nullptr;
		sa.bInheritHandle = true;

		if (CreatePipe(stdinRead.put(), stdinWrite.put(), &sa, 0) == false)
		{
			vCritical() << "could not create stdin pipe";
			return {};
		}

		if (SetHandleInformation(stdinWrite.get(), HANDLE_FLAG_INHERIT, 0) == false)
		{
			return {};
		}

		si.dwFlags |= STARTF_USESTDHANDLES;
		si.hStdInput = stdinRead.get();

		// the read end of the pipe is the only handle the new process inherits: other inheritable
		// handles of this process (e.g. sockets) must not end up in a process of the session user
		SIZE_T attributeListSize = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeListSize);
		attributeListBuffer.resize(attributeListSize);
		const auto attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeListBuffer.data());
		if (attributeListSize == 0 ||
			InitializeProcThreadAttributeList(attributeList, 1, 0, &attributeListSize) == false)
		{
			vCritical() << "InitializeProcThreadAttributeList()" << GetLastError();
			return {};
		}

		startupInfo.lpAttributeList = attributeList;
		inheritedHandles[0] = stdinRead.get();

		if (UpdateProcThreadAttribute(attributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritedHandles.data(),
									  inheritedHandles.size() * sizeof(HANDLE), nullptr, nullptr) == false)
		{
			vCritical() << "UpdateProcThreadAttribute()" << GetLastError();
			return {};
		}

		si.cb = sizeof(startupInfo);
		creationFlags |= EXTENDED_STARTUPINFO_PRESENT;
	}

	const auto commandLine = WindowsStrings::toWCharArray(QStringLiteral("\"%1\" %2").arg(program, parameters.join(QLatin1Char(' '))));

	PROCESS_INFORMATION pi{};
	if (CreateProcessAsUser(
			newToken.get(),													 // client's access token
			nullptr,														 // file to execute
			commandLine.get(),												 // command line
			nullptr,														 // pointer to process SECURITY_ATTRIBUTES
			nullptr,														 // pointer to thread SECURITY_ATTRIBUTES
			stdInData.isEmpty() == false,									 // handles are inheritable when we need to pass data via stdin
			creationFlags,													 // creation flags
			fullEnvironment ? fullEnvironment.get() : userEnvironment.get(), // pointer to new environment block
			profileDir.get(),												 // name of current directory
			&si,															 // pointer to STARTUPINFO(EX) structure
			&pi																 // receives information about new process
			) == false)
	{
		vCritical() << "CreateProcessAsUser()" << GetLastError();
		return {};
	}

	SmartHandle threadHandle{pi.hThread};
	SmartHandle processHandle{pi.hProcess};

	if (stdInData.isEmpty() == false)
	{
		DWORD written = 0;
		const auto stdInDataSize = DWORD(stdInData.size());
		if (WriteFile(stdinWrite.get(), stdInData.constData(), stdInDataSize, &written, nullptr) == false ||
			written != stdInDataSize)
		{
			vCritical() << "failed to write stdin data";
		}
	}

	return processHandle;
}



QStringList WindowsProcesses::queryProcessEnvironmentVariables(DWORD processId)
{
	SmartHandle processHandle{OpenProcess(PROCESS_QUERY_INFORMATION, false, processId)};
	if (processHandle.isInvalid())
	{
		vCritical() << "OpenProcess()" << GetLastError();
		return {};
	}

	SmartToken processToken;
	if (OpenProcessToken(processHandle.get(), MAXIMUM_ALLOWED, processToken.put()) == false)
	{
		vCritical() << "OpenProcessToken()" << GetLastError();
		return {};
	}

	SmartEnvBlockPtr envBlock;
	if (CreateEnvironmentBlock(envBlock.put(), processToken.get(), false) == false ||
		envBlock.isInvalid())
	{
		vCritical() << "CreateEnvironmentBlock()" << GetLastError();
		return {};
	}

	const auto env = reinterpret_cast<const wchar_t*>(envBlock.get());
	size_t envPos = 0;
	size_t envCurVarStart = 0;

	QStringList envVars;
	while (envPos < MaximumEnvironmentBlockSize - 1 && !(env[envPos] == 0 && env[envPos + 1] == 0))
	{
		if (env[envPos] == 0)
		{
			envVars.append(QString::fromWCharArray(env + envCurVarStart));
			envCurVarStart = envPos + 1;
		}
		++envPos;
	}

	return envVars;
}



bool WindowsProcesses::terminateProcess(ProcessId processId, DWORD timeout)
{
	if (processId != WtsSessionManager::InvalidProcess)
	{
		SmartHandle processHandle{OpenProcess(PROCESS_TERMINATE, false, processId)};
		if (processHandle)
		{
			const auto result = TerminateProcess(processHandle.get(), 0);
			WaitForSingleObject(processHandle.get(), timeout);

			return result;
		}

		vCritical() << "could not open process with ID" << processId;
	}

	return false;
}



wchar_t* WindowsProcesses::appendToEnvironmentBlock(const wchar_t* env, const QStringList& strings)
{
	if (env == nullptr)
	{
		return nullptr;
	}

	static constexpr auto MaximumExtraStringsLength = 1024 * 1024;

	size_t envPos = 0;
	while (envPos < MaximumEnvironmentBlockSize - 1 && !(env[envPos] == 0 && env[envPos + 1] == 0))
	{
		++envPos;
	}

	++envPos;

	if (envPos >= MaximumEnvironmentBlockSize - 1)
	{
		return nullptr;
	}

	const auto stringsTotalLength = size_t(strings.join(QLatin1Char(' ')).size());
	if (stringsTotalLength >= MaximumExtraStringsLength)
	{
		return nullptr;
	}

	// a variable which is set already (e.g. in the environment of the user) must not take
	// precedence over the one to append, so skip it
	const auto isReplaced = [&strings](const wchar_t* variable) {
		const auto name = QString::fromWCharArray(variable).section(QLatin1Char('='), 0, 0);
		return name.isEmpty() == false &&
			std::any_of(strings.cbegin(), strings.cend(), [&name](const QString& string) {
			return string.startsWith(name + QLatin1Char('='), Qt::CaseInsensitive);
		});
	};

	auto newEnv = new wchar_t[envPos + stringsTotalLength + 2];
	size_t newEnvPos = 0;

	for (size_t variableStart = 0; variableStart < envPos && env[variableStart] != 0;)
	{
		const auto variableLength = wcslen(&env[variableStart]) + 1;
		if (isReplaced(&env[variableStart]) == false)
		{
			memcpy(&newEnv[newEnvPos], &env[variableStart], variableLength * sizeof(wchar_t)); // Flawfinder: ignore
			newEnvPos += variableLength;
		}
		variableStart += variableLength;
	}

	for (const auto& string : strings)
	{
		const auto stringLength = size_t(string.size());
		memcpy(&newEnv[newEnvPos], WindowsStrings::toConstWCharArray(string), stringLength * sizeof(wchar_t)); // Flawfinder: ignore
		newEnvPos += stringLength;
		newEnv[newEnvPos] = 0;
		++newEnvPos;
	}

	newEnv[newEnvPos] = 0;

	return newEnv;
}
