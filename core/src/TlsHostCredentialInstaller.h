// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "SecretStore.h"
#include "VeyonCore.h"

#include <memory>

class VeyonConfiguration;

// Switch-over of the host's TLS identity to a newly issued certificate (06-pki.md §9.4, §10, WP11e):
// the private key in the SecretStore (tls/hostKey, next key tls/hostKey.next) and the public chain in
// TLS/HostCertificateFile or the default path (TlsHostCredentials).
//
// Order, so that an interruption at any point leaves either the old or the new pair usable, and
// recover() completes it at the next start:
// 1. the validated chain is written to "<certificate file>.next" (atomic, same directory checks as
//    the certificate file),
// 2. tls/hostKey <- tls/hostKey.next,
// 3. the certificate file <- the chain (atomic),
// 4. "<certificate file>.next" and tls/hostKey.next are removed.
//
// All functions except lock() require the caller to hold lock(), which TlsHostCredentials::load()
// (IPC GetTlsHostKey) takes as well, so that a session server never gets a key and a certificate
// from different sides of the switch. The lock is SecretStore::lockScope("tls") (process mutex
// shared by all scopes + lock file): never call PkiAuthority (scope "pki") while holding it.
// Never logs key material.
class VEYON_CORE_EXPORT TlsHostCredentialInstaller
{
public:
	static constexpr auto LockScope = QLatin1String("tls");
	static constexpr auto NextPrivateKeySecret = QLatin1String("tls/hostKey.next");
	static constexpr auto NextFileSuffix = QLatin1String(".next");
	static constexpr int DefaultLockTimeoutMs = 10 * 1000;

	using Lock = std::unique_ptr<SecretStore::ScopeLock>;

	enum class Result {
		Installed,
		KeyMismatch, // the leaf does not belong to the expected key (nothing changed)
		Failed,		 // a step failed; what has been written is completed by recover()
	};

	enum class Recovery {
		Nothing,
		Completed, // an interrupted installation was completed or leftovers were removed
		Failed,
	};

	// null if the lock could not be taken (SecretStore unavailable, timeout, nested lock)
	[[nodiscard]] static Lock lock(int timeoutMs = DefaultLockTimeoutMs);

	static QString nextCertificateFilePath(const QString& certificateFilePath);

	// the leaf of certificateChainPem must belong to tls/hostKey.next, which becomes tls/hostKey;
	// the chain must have been validated by the caller
	[[nodiscard]] static Result installNextKey(const VeyonConfiguration& configuration, const QByteArray& certificateChainPem);

	// the leaf of certificateChainPem must belong to tls/hostKey (local certificate of the CA host,
	// 06-pki.md §11.1); tls/hostKey.next is left alone
	[[nodiscard]] static Result installForCurrentKey(const VeyonConfiguration& configuration, const QByteArray& certificateChainPem);

	// completes steps 2-4 for a "<certificate file>.next" matching tls/hostKey.next or tls/hostKey,
	// removes a stale one and a tls/hostKey.next equal to tls/hostKey
	[[nodiscard]] static Recovery recover(const VeyonConfiguration& configuration);

	// removes tls/hostKey.next (dropped by the enrollment client, e.g. after "denied")
	[[nodiscard]] static bool removeNextKey();

private:
	[[nodiscard]] static Result install(const VeyonConfiguration& configuration, const QByteArray& certificateChainPem,
										bool replaceKey);
	[[nodiscard]] static bool removeNextCertificateFile(const QString& certificateFilePath);
};
