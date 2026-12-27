// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtGlobal>

#include "LibraryInitialization.h"

#ifdef Q_OS_WIN
#include <windows.h>

#include <array>
#include <openssl/crypto.h>
#include <openssl/provider.h>
#include <string>
#endif

namespace Veyon::Crypto {

#ifdef Q_OS_WIN

// <directory of this library>\ossl-modules in the ANSI code page (OpenSSL loads modules with
// LoadLibraryA()); the system directory instead if the path can't be represented there. Both can
// only be changed by administrators and neither exists in a Veyon installation.
static std::string providerSearchPath()
{
	static constexpr auto DirectoryName = "\\ossl-modules";

	std::array<wchar_t, 32768> modulePath{};
	HMODULE module = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						   reinterpret_cast<LPCWSTR>(&providerSearchPath), &module))
	{
		const auto length = GetModuleFileNameW(module, modulePath.data(), DWORD(modulePath.size()));
		if (length > 0 && length < modulePath.size())
		{
			std::wstring directory(modulePath.data(), length);
			directory.erase(qMin(directory.find_last_of(L"\\/"), directory.size()));

			std::array<char, MAX_PATH> ansiDirectory{};
			BOOL usedDefaultCharacter = FALSE;
			const auto ansiLength = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, directory.data(), int(directory.size()),
														ansiDirectory.data(), int(ansiDirectory.size()), nullptr,
														&usedDefaultCharacter);
			if (directory.empty() == false && ansiLength > 0 && usedDefaultCharacter == FALSE)
			{
				return std::string(ansiDirectory.data(), size_t(ansiLength)) + DirectoryName;
			}
		}
	}

	std::array<char, MAX_PATH> systemDirectory{};
	const auto length = GetSystemDirectoryA(systemDirectory.data(), UINT(systemDirectory.size()));
	if (length > 0 && length < systemDirectory.size())
	{
		return std::string(systemDirectory.data(), length) + DirectoryName;
	}

	return {};
}



static bool initializeOpenSsl()
{
	// OPENSSL_INIT_NO_LOAD_CONFIG is final: the later OPENSSL_INIT_LOAD_CONFIG of OPENSSL_init_ssl()
	// and of the first algorithm fetch share its once-only control and do nothing then
	if (OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, nullptr) != 1)
	{
		return false;
	}

	// takes precedence over the OPENSSL_MODULES environment variable and the compiled-in directory
	const auto searchPath = providerSearchPath();
	return searchPath.empty() == false &&
		OSSL_PROVIDER_set_default_search_path(nullptr, searchPath.c_str()) == 1;
}

#endif



bool initializeLibrary()
{
#ifdef Q_OS_WIN
	static const bool initialized = initializeOpenSsl();
	return initialized;
#else
	return true;
#endif
}



// no other code of the process may get the chance to initialise OpenSSL first
[[maybe_unused]] static const bool libraryInitializedAtLoadTime = initializeLibrary();

} // namespace Veyon::Crypto
