// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "LinuxSecretStorage.h"


SecretStore::Backend& SecretStore::platformBackend()
{
	static LinuxSecretStorage backend;
	return backend;
}
