// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QFile>

#include "LegacyRsaPrivateKey.h"

// RSA keys of the Veyon 4.x authentication schemes for tests
namespace LegacyKeyTestHelpers {

inline Veyon::Crypto::LegacyRsaPrivateKey generateKey()
{
	auto key = Veyon::Crypto::LegacyRsaPrivateKey::generate();
	return key.has_value() ? std::move(*key) : Veyon::Crypto::LegacyRsaPrivateKey{};
}



// LegacyRsaPrivateKey is move-only
inline Veyon::Crypto::LegacyRsaPrivateKey copyKey(const Veyon::Crypto::LegacyRsaPrivateKey& key)
{
	const auto pem = key.toPem();
	if (pem.has_value() == false)
	{
		return {};
	}
	auto copy = Veyon::Crypto::LegacyRsaPrivateKey::fromPem(*pem);
	return copy.has_value() ? std::move(*copy) : Veyon::Crypto::LegacyRsaPrivateKey{};
}



inline bool writeKeyFile(const QString& fileName, const char* data, qsizetype size)
{
	QFile file(fileName);
	return size > 0 && file.open(QFile::WriteOnly) && file.write(data, size) == size && file.flush();
}



inline bool writePublicKeyFile(const Veyon::Crypto::LegacyRsaPrivateKey& key, const QString& fileName)
{
	const auto pem = key.publicKey().toPem();
	return writeKeyFile(fileName, pem.constData(), pem.size());
}



inline bool writePrivateKeyFile(const Veyon::Crypto::LegacyRsaPrivateKey& key, const QString& fileName)
{
	const auto pem = key.toPem();
	return pem.has_value() && writeKeyFile(fileName, pem->constData(), pem->size());
}

} // namespace LegacyKeyTestHelpers
