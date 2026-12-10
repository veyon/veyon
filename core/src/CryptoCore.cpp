// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QRandomGenerator>

#include "CryptoCore.h"
#include "CryptoError.h"

CryptoCore::CryptoCore()
{
	auto defaultPrivateKey = Veyon::Crypto::LegacyRsaPrivateKey::fromPemFile(QStringLiteral(":/core/default-pkey.pem"));
	if (defaultPrivateKey.has_value() == false)
	{
		vCritical() << "failed to load the built-in key:" << Veyon::Crypto::lastError();
		return;
	}

	m_defaultPrivateKey = std::move(*defaultPrivateKey);
}



CryptoCore::~CryptoCore()
{
	vDebug();
}



QByteArray CryptoCore::generateChallenge()
{
	static_assert(ChallengeSize % sizeof(quint32) == 0);

	using ChallengeWords = std::array<quint32, ChallengeSize / sizeof(quint32)>;

	ChallengeWords challenge{};
	QRandomGenerator::system()->fillRange(challenge.data(), challenge.size());

	return QByteArray(reinterpret_cast<const char*>(challenge.data()), ChallengeSize);
}



QByteArray CryptoCore::boundKeyAuthenticationMessage(const QByteArray& challenge, const QByteArray& serverSpkiSha256)
{
	static constexpr char DomainSeparator[] = "veyon-keyauth-v2";

	// the terminating NUL of DomainSeparator is the 0x00 separator
	return QByteArray(DomainSeparator, sizeof(DomainSeparator)) + challenge + serverSpkiSha256;
}



std::optional<Veyon::Crypto::SecureBuffer> CryptoCore::decryptPassword(const QString& encryptedPassword) const
{
	auto decryptedPassword = Veyon::Crypto::LegacyRsa::decryptPasswordHex(m_defaultPrivateKey, encryptedPassword);
	if (decryptedPassword.has_value() == false)
	{
		vCritical() << "failed to decrypt password:" << Veyon::Crypto::lastError();
	}

	return decryptedPassword;
}
