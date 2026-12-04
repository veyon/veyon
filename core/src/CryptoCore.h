// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#ifdef __MINGW32__
// QCA includes windows.h, which must not be included before winsock2.h (e.g. by rfb/rfbproto.h);
// targets without the precompiled header (tests) rely on this order as well
#include <winsock2.h>
#endif

#include <QtCrypto>

#include "VeyonCore.h"

// clazy:excludeall=rule-of-three

class VEYON_CORE_EXPORT CryptoCore
{
public:
	using KeyGenerator = QCA::KeyGenerator;
	using PrivateKey = QCA::PrivateKey;
	using PublicKey = QCA::PublicKey;
	using SecureArray = QCA::SecureArray;
	using PlaintextPassword = SecureArray;

	enum {
		RsaKeySize = 4096,
		ChallengeSize = 128,
	};

	static constexpr QCA::EncryptionAlgorithm DefaultEncryptionAlgorithm = QCA::EME_PKCS1_OAEP;
	static constexpr QCA::SignatureAlgorithm DefaultSignatureAlgorithm = QCA::EMSA3_SHA512;

	CryptoCore();
	~CryptoCore();

	static QByteArray generateChallenge();

	// what the master signs in the key file authentication bound to the server identity
	// (RfbVeyonAuth::KeyFileBound, 05-tls.md §6b): "veyon-keyauth-v2" 0x00 challenge
	// SHA-256(SPKI DER of the server certificate); the domain separator keeps signatures of the
	// bound and the unbound (raw challenge) variant apart
	static QByteArray boundKeyAuthenticationMessage(const QByteArray& challenge, const QByteArray& serverSpkiSha256);

	// legacy obfuscation with the public default-pkey.pem: only for the UserLogin feature message
	// (replaced in 4.12, 05-tls.md §7) and LegacySecretMigration, never for new stored data
	QString encryptPassword(const PlaintextPassword& password) const;
	// ok (if given) tells a failure apart from an empty plaintext
	PlaintextPassword decryptPassword(const QString& encryptedPassword, bool* ok = nullptr) const;

private:
	QCA::Initializer m_qcaInitializer;
	PrivateKey m_defaultPrivateKey;
};
