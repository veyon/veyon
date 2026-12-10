// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "LegacyRsa.h"
#include "VeyonCore.h"

// The parts of the Veyon 4.x protocols and configuration formats which are not part of VeyonCrypto
// (its LegacyRsa classes implement the RSA operations)
class VEYON_CORE_EXPORT CryptoCore
{
	Q_DISABLE_COPY_MOVE(CryptoCore)
public:
	enum {
		ChallengeSize = 128,
	};

	CryptoCore();
	~CryptoCore();

	static QByteArray generateChallenge();

	// what the master signs in the key file authentication bound to the server identity
	// (RfbVeyonAuth::KeyFileBound, 05-tls.md §6b): "veyon-keyauth-v2" 0x00 challenge
	// SHA-256(SPKI DER of the server certificate); the domain separator keeps signatures of the
	// bound and the unbound (raw challenge) variant apart
	static QByteArray boundKeyAuthenticationMessage(const QByteArray& challenge, const QByteArray& serverSpkiSha256);

	// legacy obfuscation with the public default-pkey.pem: only for LegacySecretMigration, which reads
	// values stored by 4.x (03-secretstore-config.md §4, 05-tls.md §7); nothing encrypts with it any
	// more
	[[nodiscard]] std::optional<Veyon::Crypto::SecureBuffer> decryptPassword(const QString& encryptedPassword) const;

private:
	Veyon::Crypto::LegacyRsaPrivateKey m_defaultPrivateKey;
};
