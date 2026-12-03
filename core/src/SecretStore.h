// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "SecureBuffer.h"
#include "VeyonCore.h"

#include <optional>
#include <veyonconfig.h>

// Privileged storage for secrets such as directory credentials and private keys
// (03-secretstore-config.md §2).
//
// Keys have the form "<scope>/<name>" (scope [a-z0-9-]{1,32}, name [A-Za-z0-9._-]{1,64} not ending
// with "."). Scopes are naming hygiene only, not access control: the access control is the process
// privilege boundary. The store is available only in processes initialized with the SecretStore
// flag (veyon-service, veyon-configurator and veyon-cli) and running as root/SYSTEM/administrator.
// It is never available in veyon-server, veyon-worker, the master, the capture helper or any other
// component, regardless of the user they run as; these components get the few secrets they need via the service's local IPC
// (02-ipc.md §6). When the store is not available all functions fail; there is never a fallback to
// a user-writable location.
class VEYON_CORE_EXPORT SecretStore
{
public:
	using Secret = Veyon::Crypto::SecureBuffer;

	// storage of the platform (LinuxSecretStorage, WindowsSecretStorage); tests provide their own.
	// Keys are validated by SecretStore before they reach the backend; implementations must
	// nevertheless never build paths from unvalidated keys. Implementations refuse (and log the
	// path, never the value) whenever the storage location or a secret file is accessible by anyone
	// but the privileged owner.
	class Backend
	{
	public:
		virtual ~Backend() = default;

		virtual std::optional<Secret> readSecret(const QString& key) = 0;
		virtual bool writeSecret(const QString& key, const Secret& value) = 0;
		virtual bool removeSecret(const QString& key) = 0;
		virtual QStringList secretKeys() = 0;
		// whether a secret is stored for the key, also if it can't be read; std::nullopt if that
		// can't be determined (e.g. untrusted storage location). The default can only confirm a
		// listed key: an empty list may also mean that listing failed, so absence is never reported.
		virtual std::optional<bool> secretExists(const QString& key)
		{
			if (secretKeys().contains(key))
			{
				return true;
			}
			return std::nullopt;
		}
		// true if the process is privileged (root/SYSTEM/elevated) and the backend is usable
		virtual bool isAvailable() = 0;
		// creates the storage location or verifies (Windows: repairs, if safely possible) an existing
		// one, also when nothing is written yet; called at every start of veyon-service
		virtual bool prepareStorage() = 0;
	};

	static constexpr int MaximumScopeLength = 32;
	static constexpr int MaximumNameLength = 64;
	static constexpr qsizetype MaximumSecretSize = Veyon::Crypto::SecureBuffer::MaximumSize;

	[[nodiscard]] static bool isAvailable();
	[[nodiscard]] static std::optional<Secret> read(const QString& key);
	[[nodiscard]] static bool write(const QString& key, const Secret& value);
	[[nodiscard]] static bool remove(const QString& key);
	[[nodiscard]] static QStringList keys();
	// tells a secret that is absent from one that exists but can't be read (read() returns
	// std::nullopt for both); std::nullopt if the store is not available or it can't be determined
	[[nodiscard]] static std::optional<bool> exists(const QString& key);

	// creates or verifies the storage location (at every start of a process with the SecretStore
	// flag, so that a directory pre-created by someone else is detected or fixed before the first
	// secret is written)
	[[nodiscard]] static bool prepareStorage();

	[[nodiscard]] static bool isValidKey(const QString& key);

#if defined(VEYON_WITH_TESTS)
	// unit tests without a VeyonCore instance (flags replace VeyonCore::initializationFlags());
	// nullptr restores the default behaviour
	static void setTestBackend(Backend* backend, VeyonCore::InitializationFlags flags);
#endif

private:
	static Backend* availableBackend();
	// the storage of this platform (SecretStoreLinux.cpp, SecretStoreWindows.cpp): a function-local
	// static, created at first use and destroyed at process exit (after VeyonCore); it therefore
	// reads its storage location (in test builds VEYON_SECRET_DIR) only once per process, also when
	// several VeyonCore instances are created one after another (tests needing another directory
	// construct their own LinuxSecretStorage/WindowsSecretStorage or use setTestBackend())
	static Backend& platformBackend();
};
