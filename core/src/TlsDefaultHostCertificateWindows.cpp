// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>

#include <QDir>
#include <QFileInfo>

#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentials.h"
#include "WindowsStrings.h"
#include "WindowsTrustedDirectory.h"

// SYSTEM and Administrators full control, users read and execute (like %ProgramData%\Veyon); not
// inherited from the parent, inherited by the certificate file
static constexpr auto CertificateDirectorySecurityDescriptor =
	L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";


static bool isSamePath(const QString& path, const QString& otherPath)
{
	return QDir::cleanPath(QDir::fromNativeSeparators(path)).compare(QDir::cleanPath(QDir::fromNativeSeparators(otherPath)), Qt::CaseInsensitive) == 0;
}



// which condition a directory fails (for the log)
static QString untrustedDirectoryReason(const QString& path)
{
	using DaclCheck = WindowsTrustedDirectory::DaclCheck;

	if (GetFileAttributesW(WindowsStrings::toConstWCharArray(path)) == INVALID_FILE_ATTRIBUTES)
	{
		return QStringLiteral("it does not exist or can't be accessed (error %1)").arg(GetLastError());
	}
	if (WindowsTrustedDirectory::isReparsePoint(path))
	{
		return QStringLiteral("it is a junction or symbolic link");
	}
	bool isUntrusted = false;
	if (WindowsTrustedDirectory::open(path, DaclCheck::None, &isUntrusted).isInvalid())
	{
		return isUntrusted ? QStringLiteral("it is no directory or its owner is not SYSTEM or Administrators (e.g. TrustedInstaller)") : QStringLiteral("the service can't open it (error %1)").arg(GetLastError());
	}
	return QStringLiteral("its DACL is not protected or grants other users more than read and execute access");
}



// %ProgramData%\Veyon\tls: created with the SDDL above; anything else at that place (a directory a
// user created while %ProgramData%\Veyon was writable for users, a junction, a directory the service
// can't open) is moved aside with its content and the directory is created anew; the creation must
// really happen (a directory someone else created in between is not accepted)
static bool ensureDefaultCertificateDirectory(const QString& directory)
{
	using DaclCheck = WindowsTrustedDirectory::DaclCheck;
	static constexpr int Attempts = 3;

	for (int attempt = 0; attempt < Attempts; ++attempt)
	{
		const auto exists = GetFileAttributesW(WindowsStrings::toConstWCharArray(directory)) != INVALID_FILE_ATTRIBUTES ||
			(GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND);

		if (exists == false)
		{
			if (WindowsTrustedDirectory::create(directory, CertificateDirectorySecurityDescriptor, true) &&
				WindowsTrustedDirectory::open(directory, DaclCheck::ReadOnlyForOthers).isValid())
			{
				return true;
			}
			continue;
		}

		if (WindowsTrustedDirectory::isReparsePoint(directory) == false &&
			WindowsTrustedDirectory::open(directory, DaclCheck::ReadOnlyForOthers).isValid())
		{
			return true;
		}

		vWarning() << "tls: moving untrusted host certificate directory" << directory << "aside -"
				   << qUtf8Printable(untrustedDirectoryReason(directory));
		if (WindowsTrustedDirectory::moveAside(directory) == false)
		{
			break;
		}
	}

	vCritical() << "tls: failed to create a trusted host certificate directory" << directory;
	return false;
}



static QString defaultCertificateDirectory()
{
	return QDir::toNativeSeparators(QFileInfo(TlsHostCredentials::defaultCertificateFilePath()).path());
}



#if defined(VEYON_WITH_TESTS)
static bool skipDirectoryChecks = false;

void TlsDefaultHostCertificate::setSkipWindowsDirectoryChecks(bool skip)
{
	skipDirectoryChecks = skip;
}
#endif



bool TlsDefaultHostCertificate::prepareDefaultCertificateDirectory()
{
	const auto directory = defaultCertificateDirectory();
	const auto parentDirectory = QDir::toNativeSeparators(QFileInfo(directory).path());

	// %ProgramData%\Veyon: created or repaired by SecretStore::prepareStorage() at every start
	if (WindowsTrustedDirectory::open(parentDirectory, WindowsTrustedDirectory::DaclCheck::ReadOnlyForOthers).isInvalid())
	{
		vCritical() << "tls: refusing to use" << directory << "- its parent directory is untrusted:"
					<< qUtf8Printable(untrustedDirectoryReason(parentDirectory));
		return false;
	}

	return ensureDefaultCertificateDirectory(directory);
}



bool TlsDefaultHostCertificate::withCertificateFile(const QString& path, const CertificateFileWriter& writer)
{
	using DaclCheck = WindowsTrustedDirectory::DaclCheck;

	const auto fileInfo = QFileInfo(QDir::cleanPath(QDir::fromNativeSeparators(path)));
	const auto directory = QDir::toNativeSeparators(fileInfo.path());
	const auto parentDirectory = QDir::toNativeSeparators(QFileInfo(fileInfo.path()).path());
	const auto nativePath = QDir::toNativeSeparators(fileInfo.filePath());

#if defined(VEYON_WITH_TESTS)
	// unit tests can't create directories owned by SYSTEM or Administrators
	if (skipDirectoryChecks)
	{
		return QDir().mkpath(directory) && writer(nativePath);
	}
#endif

	const auto refuse = [&path](const QString& reason) {
		vCritical() << "tls: refusing to write the host certificate" << path << "-" << qUtf8Printable(reason);
		return false;
	};

	const auto isDefaultDirectory = isSamePath(directory, defaultCertificateDirectory());
	if (isDefaultDirectory && prepareDefaultCertificateDirectory() == false)
	{
		return false;
	}

	// held until the file is written: without FILE_SHARE_DELETE nobody can rename the directories
	const auto parentHandle = WindowsTrustedDirectory::open(parentDirectory,
															isDefaultDirectory ? DaclCheck::ReadOnlyForOthers : DaclCheck::None);
	if (parentHandle.isInvalid())
	{
		return refuse(QStringLiteral("parent directory %1 is untrusted: %2").arg(parentDirectory, untrustedDirectoryReason(parentDirectory)));
	}

	const auto directoryHandle = WindowsTrustedDirectory::open(directory, DaclCheck::ReadOnlyForOthers);
	if (directoryHandle.isInvalid())
	{
		return refuse(QStringLiteral("directory %1 is untrusted: %2").arg(directory, untrustedDirectoryReason(directory)));
	}

	// QSaveFile would follow a symbolic link at the target
	const auto attributes = GetFileAttributesW(WindowsStrings::toConstWCharArray(nativePath));
	if (attributes != INVALID_FILE_ATTRIBUTES &&
		(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
	{
		return refuse(QStringLiteral("not a regular file"));
	}

	return writer(nativePath);
}
