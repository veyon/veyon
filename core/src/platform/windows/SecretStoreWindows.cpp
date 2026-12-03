// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WindowsSecretStorage.h"


SecretStore::Backend& SecretStore::platformBackend()
{
	static WindowsSecretStorage backend;
	return backend;
}
