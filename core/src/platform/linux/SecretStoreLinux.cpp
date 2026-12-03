// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "UnixSecretStorage.h"


SecretStore::Backend& SecretStore::platformBackend()
{
	static UnixSecretStorage backend;
	return backend;
}
