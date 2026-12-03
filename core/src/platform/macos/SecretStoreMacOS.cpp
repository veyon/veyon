// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include "UnixSecretStorage.h"


SecretStore::Backend& SecretStore::platformBackend()
{
	static UnixSecretStorage backend;
	return backend;
}
