// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "TlsHostCredentials.h"


QString TlsHostCredentials::defaultCertificateFilePath()
{
#if defined(Q_OS_MACOS)
	// next to secrets.d (host key) like the other system-wide data on macOS (no /var/lib there)
	return QStringLiteral("/Library/Application Support/Veyon/tls/host-cert.pem");
#else
	return QStringLiteral("/var/lib/veyon/tls/host-cert.pem");
#endif
}
