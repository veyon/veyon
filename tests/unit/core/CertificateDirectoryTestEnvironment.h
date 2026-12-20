// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QtGlobal>

#include "TlsDefaultHostCertificate.h"

#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif

// The certificate directory checks (TlsDefaultHostCertificate::withCertificateFile()) refuse a
// temporary directory
// - on Windows always (not owned by SYSTEM or Administrators, DACL not protected): tests skip the
//   Windows directory checks (WindowsTrustedDirectoryTest covers them), like TlsDefaultHostCertificateTest
// - on Unix only in a user namespace whose root directory belongs to an unmapped user (test sandbox)
// Tests writing host credentials may skip there, but must fail anywhere else, so that CI never
// passes without running them.
// prepare() also sets the umask of the test process so that directories the tests create aren't
// group-writable (the product sets the modes of its own directories and files explicitly).
namespace CertificateDirectoryTestEnvironment {

inline void prepare()
{
#ifdef Q_OS_WIN
	TlsDefaultHostCertificate::setSkipWindowsDirectoryChecks(true);
#else
	// the checks refuse directories writable by the group, which a umask like 002 (user private groups)
	// would create
	umask(S_IWGRP | S_IWOTH);
#endif
}

inline bool refusesTemporaryDirectories()
{
#ifdef Q_OS_WIN
	return false;
#else
	struct stat status{};
	return stat("/", &status) == 0 && status.st_uid != 0 && status.st_uid != geteuid();
#endif
}

} // namespace CertificateDirectoryTestEnvironment
