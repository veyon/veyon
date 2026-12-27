// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCryptoExport.h"

namespace Veyon::Crypto {

// Initialises OpenSSL for the process. On Windows the directories compiled into OpenSSL
// (configuration file, provider modules) are resolved against the current drive and may name a
// location which unprivileged users can create, so the automatic loading of the OpenSSL
// configuration file is turned off for good and providers are only searched below the directory
// of this library. On other platforms the configuration of the system stays in effect.
//
// Runs when veyon-crypto is loaded, i.e. before main() and before any other OpenSSL user of the
// process (Qt's TLS backend, libldap); calling it again is cheap. Returns false if OpenSSL could
// not be initialised that way.
VEYON_CRYPTO_EXPORT bool initializeLibrary();

} // namespace Veyon::Crypto
