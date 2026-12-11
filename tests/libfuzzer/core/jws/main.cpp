// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Jws.h"
#include "PublicKey.h"

#include <cstdlib>

// key of tests/unit/core/data/pki-enrollment; the corpus holds the token vectors
static constexpr auto TokenKey = "-----BEGIN PUBLIC KEY-----\n"
								 "MCowBQYDK2VwAyEAebVWLo/mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ=\n"
								 "-----END PUBLIC KEY-----\n";
static constexpr qsizetype MaximumSize = 4 * 1024;



// JWS verification: the token comes from any host on the network before authentication; it must
// never crash, and an accepted token must have valid syntax and a header that names the key
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto key = Veyon::Crypto::PublicKey::fromPem(QByteArray(TokenKey));
	if (key.has_value() == false)
	{
		abort();
	}

	const auto token = QByteArray(data, qsizetype(size));
	const auto keyId = Veyon::Crypto::Jws::keyIdOf(token, MaximumSize);
	const auto payload = Veyon::Crypto::Jws::verify(token, *key, MaximumSize, MaximumSize);
	if (payload.has_value())
	{
		if (Veyon::Crypto::Jws::isCompactSyntaxValid(token, MaximumSize) == false || keyId.has_value() == false ||
			*keyId != Veyon::Crypto::Jws::keyId(*key) || payload->size() > MaximumSize)
		{
			abort();
		}
	}

	return 0;
}
