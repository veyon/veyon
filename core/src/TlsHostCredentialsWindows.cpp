// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>

#include "TlsHostCredentials.h"
#include "platform/FilesystemFunctions.h"


QString TlsHostCredentials::defaultCertificateFilePath()
{
	// %ProgramData%\Veyon; FilesystemFunctions has no state, so this also works without a VeyonCore instance
	return QDir::toNativeSeparators(Veyon::Platform::FilesystemFunctions{}.globalAppDataPath() +
									QStringLiteral("/tls/host-cert.pem"));
}
