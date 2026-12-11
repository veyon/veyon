// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFileInfo>

#include "Certificate.h"
#include "PrivateKey.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentialInstaller.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"

using Veyon::Crypto::Certificate;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SecureBuffer;

namespace {

// unreadable: the secret exists (or that can't be told) but can't be read, e.g. a transient
// SecretStore error; a missing or damaged key is no read error
std::optional<PrivateKey> readKey(const QString& secret, bool* unreadable = nullptr)
{
	const auto der = SecretStore::read(secret);
	if (der.has_value() == false && unreadable)
	{
		const auto exists = SecretStore::exists(secret);
		*unreadable = exists.has_value() == false || *exists;
	}
	return der.has_value() ? PrivateKey::fromPkcs8Der(*der) : std::nullopt;
}

// the first certificate of the chain belongs to the key
bool belongsTo(const QByteArray& certificateChainPem, const std::optional<PrivateKey>& key)
{
	if (key.has_value() == false || certificateChainPem.isEmpty())
	{
		return false;
	}
	const auto chain = Certificate::chainFromPem(certificateChainPem);
	return chain.has_value() && chain->isEmpty() == false && chain->constFirst().publicKey().isNull() == false &&
		chain->constFirst().publicKey() == key->publicKey();
}

bool sameKey(const std::optional<PrivateKey>& a, const std::optional<PrivateKey>& b)
{
	return a.has_value() && b.has_value() && a->publicKey() == b->publicKey();
}

}



TlsHostCredentialInstaller::Lock TlsHostCredentialInstaller::lock(int timeoutMs)
{
	return SecretStore::lockScope(LockScope, timeoutMs);
}



QString TlsHostCredentialInstaller::nextCertificateFilePath(const QString& certificateFilePath)
{
	return certificateFilePath + NextFileSuffix;
}



TlsHostCredentialInstaller::Result TlsHostCredentialInstaller::installNextKey(const VeyonConfiguration& configuration,
																			  const QByteArray& certificateChainPem)
{
	return install(configuration, certificateChainPem, true);
}



TlsHostCredentialInstaller::Result TlsHostCredentialInstaller::installForCurrentKey(const VeyonConfiguration& configuration,
																					const QByteArray& certificateChainPem)
{
	return install(configuration, certificateChainPem, false);
}



TlsHostCredentialInstaller::Result TlsHostCredentialInstaller::install(const VeyonConfiguration& configuration,
																	   const QByteArray& certificateChainPem, bool replaceKey)
{
	const auto keySecret = replaceKey ? NextPrivateKeySecret : TlsHostCredentials::PrivateKeySecret;
	const auto keyDer = SecretStore::read(keySecret);
	const auto key = keyDer.has_value() ? PrivateKey::fromPkcs8Der(*keyDer) : std::nullopt;
	if (belongsTo(certificateChainPem, key) == false)
	{
		return Result::KeyMismatch;
	}

	const auto certificateFilePath = TlsHostCredentials::certificateFilePath(configuration);
	const auto nextFilePath = nextCertificateFilePath(certificateFilePath);

	// 1.
	if (TlsDefaultHostCertificate::writeCertificateFile(nextFilePath, certificateChainPem) == false)
	{
		return Result::Failed;
	}

	// 2.
	if (replaceKey && SecretStore::write(TlsHostCredentials::PrivateKeySecret, *keyDer) == false)
	{
		vCritical() << "tls: failed to store the new host key - the installation is completed at the next attempt";
		return Result::Failed;
	}

	// 3.
	if (TlsDefaultHostCertificate::writeCertificateFile(certificateFilePath, certificateChainPem) == false)
	{
		return Result::Failed;
	}

	// 4.
	if (removeNextCertificateFile(certificateFilePath) == false ||
		(replaceKey && SecretStore::remove(NextPrivateKeySecret) == false))
	{
		// harmless: recover() removes the leftovers
		vWarning() << "tls: failed to remove the leftovers of the certificate installation";
	}

	return Result::Installed;
}



TlsHostCredentialInstaller::Recovery TlsHostCredentialInstaller::recover(const VeyonConfiguration& configuration)
{
	const auto certificateFilePath = TlsHostCredentials::certificateFilePath(configuration);
	const auto nextFilePath = nextCertificateFilePath(certificateFilePath);

	bool currentKeyUnreadable = false;
	bool nextKeyUnreadable = false;
	const auto currentKey = readKey(TlsHostCredentials::PrivateKeySecret, &currentKeyUnreadable);
	const auto nextKey = readKey(NextPrivateKeySecret, &nextKeyUnreadable);

	QByteArray nextChainPem;
	const auto nextFileState = TlsHostCredentials::readCertificateFile(nextFilePath, nextChainPem);
	if (nextFileState == TlsHostCredentials::FileState::Unreadable)
	{
		vCritical() << "tls:" << nextFilePath << "exists but can't be read";
		return Recovery::Failed;
	}
	if (nextFileState != TlsHostCredentials::FileState::Missing && (currentKeyUnreadable || nextKeyUnreadable))
	{
		// the file may belong to a key that can't be read right now: decide later
		vWarning() << "tls: can't read the host keys to complete an interrupted certificate installation";
		return Recovery::Failed;
	}

	if (nextFileState != TlsHostCredentials::FileState::Missing)
	{
		if (belongsTo(nextChainPem, nextKey))
		{
			// interrupted after step 1 or 2
			const auto keyDer = SecretStore::read(NextPrivateKeySecret);
			if (sameKey(currentKey, nextKey) == false &&
				(keyDer.has_value() == false || SecretStore::write(TlsHostCredentials::PrivateKeySecret, *keyDer) == false))
			{
				vCritical() << "tls: failed to complete an interrupted certificate installation (host key)";
				return Recovery::Failed;
			}
		}
		else if (belongsTo(nextChainPem, currentKey) == false)
		{
			vInfo() << "tls: removing the leftover" << nextFilePath;
			return removeNextCertificateFile(certificateFilePath) ? Recovery::Completed : Recovery::Failed;
		}

		// interrupted after step 2 (or the local certificate of the CA host after step 1)
		if (TlsDefaultHostCertificate::writeCertificateFile(certificateFilePath, nextChainPem) == false ||
			removeNextCertificateFile(certificateFilePath) == false)
		{
			vCritical() << "tls: failed to complete an interrupted certificate installation (certificate)";
			return Recovery::Failed;
		}
		if (belongsTo(nextChainPem, nextKey) && SecretStore::remove(NextPrivateKeySecret) == false)
		{
			return Recovery::Failed;
		}

		vInfo() << "tls: completed an interrupted certificate installation" << certificateFilePath;
		return Recovery::Completed;
	}

	// interrupted in step 4: the next key is installed already
	if (sameKey(currentKey, nextKey))
	{
		return SecretStore::remove(NextPrivateKeySecret) ? Recovery::Completed : Recovery::Failed;
	}

	return Recovery::Nothing;
}



bool TlsHostCredentialInstaller::removeNextKey()
{
	const auto exists = SecretStore::exists(NextPrivateKeySecret);
	if (exists.has_value() && *exists == false)
	{
		return true;
	}
	return SecretStore::remove(NextPrivateKeySecret);
}



bool TlsHostCredentialInstaller::removeNextCertificateFile(const QString& certificateFilePath)
{
	return TlsDefaultHostCertificate::removeCertificateFile(nextCertificateFilePath(certificateFilePath));
}
