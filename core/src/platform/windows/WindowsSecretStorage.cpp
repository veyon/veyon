// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <windows.h>
#include <aclapi.h>
#include <dpapi.h>
#include <sddl.h>
#include <shlobj.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>

#include "Platform.h"
#include "CoreFunctions.h"
#include "WindowsSecretStorage.h"
#include "WindowsSmartObjects.h"
#include "WindowsTrustedDirectory.h"
#include "Random.h"

#include <array>

// owner Administrators; SYSTEM and Administrators only, not inherited from the parent; inherited by
// files and directories (the installer creates both directories the same way, nsis/veyon.nsi.in)
static constexpr auto SecretDirectorySecurityDescriptor = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
static constexpr auto SecretFileSecurityDescriptor = L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)";
// %ProgramData%\Veyon: SYSTEM and Administrators full control, users read and execute
static constexpr auto ParentDirectorySecurityDescriptor =
	L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";
static constexpr auto TemporaryFileSuffix = ".tmp";
static constexpr int StaleTemporaryFileAge = 60;


static LPCWSTR wideString(const QString& string)
{
	return reinterpret_cast<LPCWSTR>(string.utf16());
}



// %ProgramData%\Veyon: created if missing; it is never moved (it contains keys\ and more), a
// reparse point in its place is moved aside, a directory with a foreign owner or a DACL that grants
// others more than read access is taken over
static bool ensureParentDirectory(const QString& path)
{
	if (WindowsTrustedDirectory::isReparsePoint(path) && WindowsTrustedDirectory::moveAside(path) == false)
	{
		return false;
	}

	if (WindowsTrustedDirectory::create(path, ParentDirectorySecurityDescriptor) == false)
	{
		return false;
	}

	// also a DACL that lets users create files or directories (e.g. inherited from %ProgramData% by
	// a directory created by an older version) is replaced, so that nobody can pre-create
	// directories the service creates later (tls)
	bool isUntrusted = false;
	if (WindowsTrustedDirectory::open(path, WindowsTrustedDirectory::DaclCheck::ReadOnlyForOthers, &isUntrusted).isValid())
	{
		return true;
	}

	return isUntrusted && WindowsTrustedDirectory::isReparsePoint(path) == false &&
		WindowsTrustedDirectory::takeOver(path, ParentDirectorySecurityDescriptor) &&
		WindowsTrustedDirectory::open(path, WindowsTrustedDirectory::DaclCheck::ReadOnlyForOthers).isValid();
}



// the secrets directory: a reparse point or an empty directory with foreign owner or DACL (e.g.
// pre-created by a user to block the store) is moved aside (or, if that fails, an empty one is
// taken over); a foreign directory that already contains files is never replaced silently by an
// empty store
static bool ensureSecretDirectory(const QString& path)
{
	if (WindowsTrustedDirectory::isReparsePoint(path) && WindowsTrustedDirectory::moveAside(path) == false)
	{
		return false;
	}

	if (WindowsTrustedDirectory::create(path, SecretDirectorySecurityDescriptor) == false)
	{
		return false;
	}

	bool isUntrusted = false;
	if (WindowsTrustedDirectory::open(path, WindowsTrustedDirectory::DaclCheck::TrustedOnly, &isUntrusted).isValid())
	{
		return true;
	}
	if (isUntrusted == false)
	{
		return false;
	}

	if (WindowsTrustedDirectory::isEmpty(path) == false)
	{
		const auto message = QStringLiteral("Secret directory %1 has a foreign owner or permissions and contains files - "
											"refusing to use it; check its content and move it aside manually")
								 .arg(QDir::toNativeSeparators(path));
		vCritical() << qUtf8Printable(message);
		// the service keeps running without secrets, which would go unnoticed otherwise
		VeyonCore::platform().coreFunctions().writeToNativeLoggingSystem(message, Logger::LogLevel::Critical);
		return false;
	}

	if (WindowsTrustedDirectory::moveAside(path) && WindowsTrustedDirectory::create(path, SecretDirectorySecurityDescriptor) &&
		WindowsTrustedDirectory::open(path, WindowsTrustedDirectory::DaclCheck::TrustedOnly).isValid())
	{
		return true;
	}

	// e.g. re-created by someone else in the meantime: take over what is there if it is empty
	return WindowsTrustedDirectory::isReparsePoint(path) == false && WindowsTrustedDirectory::isEmpty(path) &&
		WindowsTrustedDirectory::takeOver(path, SecretDirectorySecurityDescriptor) &&
		WindowsTrustedDirectory::open(path, WindowsTrustedDirectory::DaclCheck::TrustedOnly).isValid();
}



// temporary files of writers that were killed before the move; recent ones may belong to a
// concurrent writer
static void removeStaleTemporaryFiles(const QString& directory)
{
	const auto now = QDateTime::currentDateTimeUtc();
	const auto files = QDir(directory).entryInfoList(QStringList{QString(QStringLiteral(".*") + QLatin1String(TemporaryFileSuffix))},
													 QDir::Files | QDir::Hidden | QDir::System);
	for (const auto& file : files)
	{
		if (file.isSymLink() == false && file.lastModified().toUTC().secsTo(now) > StaleTemporaryFileAge)
		{
			DeleteFileW(wideString(QDir::toNativeSeparators(file.absoluteFilePath())));
		}
	}
}



WindowsSecretStorage::WindowsSecretStorage() :
	m_directory(secretDirectory())
{
#if defined(VEYON_WITH_TESTS)
	m_checkParentDirectory = qEnvironmentVariableIsEmpty("VEYON_SECRET_DIR");
#endif
}



// %ProgramData%\Veyon must belong to SYSTEM or Administrators: its owner could otherwise rename
// or replace the secrets directory
SmartFileHandle WindowsSecretStorage::openParentDirectory() const
{
	const auto parentDirectory = QFileInfo(m_directory).absolutePath();
	if (m_checkParentDirectory == false)
	{
		return SmartFileHandle(CreateFileW(wideString(parentDirectory), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE,
										   nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
	}

	return WindowsTrustedDirectory::open(parentDirectory, WindowsTrustedDirectory::DaclCheck::None);
}



std::optional<Veyon::Crypto::SecureBuffer> WindowsSecretStorage::readSecret(const QString& key)
{
	if (m_directory.isEmpty() || QFileInfo::exists(m_directory) == false)
	{
		return {};
	}

	const auto parentHandle = openParentDirectory();
	const auto directoryHandle = WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly);
	if (parentHandle.isInvalid() || directoryHandle.isInvalid())
	{
		return {};
	}

	const auto path = filePath(key);
	// FILE_SHARE_DELETE: a concurrent writer replaces the file by renaming (MoveFileExW), which
	// must not fail while a reader holds it open; the open handle keeps reading the old content
	SmartFileHandle file(CreateFileW(wideString(path), GENERIC_READ | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_DELETE,
									 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	if (file.isInvalid())
	{
		const auto error = GetLastError();
		if (error != ERROR_FILE_NOT_FOUND)
		{
			vWarning() << "failed to open secret file" << path << "- error" << error;
		}
		return {};
	}

	BY_HANDLE_FILE_INFORMATION information{};
	LARGE_INTEGER fileSize{};
	if (GetFileInformationByHandle(file.get(), &information) == FALSE ||
		(information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
		information.nNumberOfLinks != 1 ||
		WindowsTrustedDirectory::hasTrustedSecurity(file.get(), WindowsTrustedDirectory::DaclCheck::TrustedOnly) == false ||
		GetFileSizeEx(file.get(), &fileSize) == FALSE)
	{
		vCritical() << "refusing to read secret file with wrong type, owner or permissions:" << path;
		return {};
	}

	// DPAPI adds less than 1 KiB
	if (fileSize.QuadPart > Veyon::Crypto::SecureBuffer::MaximumSize + 4096)
	{
		vCritical() << "secret file too large:" << path;
		return {};
	}

	QByteArray protectedData(qsizetype(fileSize.QuadPart), Qt::Uninitialized);
	DWORD bytesRead = 0;
	if (ReadFile(file.get(), protectedData.data(), DWORD(protectedData.size()), &bytesRead, nullptr) == FALSE ||
		bytesRead != DWORD(protectedData.size()))
	{
		vCritical() << "failed to read secret file" << path;
		return {};
	}

	DATA_BLOB input{DWORD(protectedData.size()), reinterpret_cast<BYTE*>(protectedData.data())};
	DATA_BLOB output{};
	if (CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output) == FALSE)
	{
		vCritical() << "failed to unprotect secret file" << path << "- error" << GetLastError();
		return {};
	}

	Veyon::Crypto::SecureBuffer value(reinterpret_cast<const char*>(output.pbData), qsizetype(output.cbData));
	SecureZeroMemory(output.pbData, output.cbData);
	LocalFree(output.pbData);

	return value;
}



bool WindowsSecretStorage::writeSecret(const QString& key, const Veyon::Crypto::SecureBuffer& value)
{
	if (prepareStorage() == false)
	{
		return false;
	}

	const auto parentHandle = openParentDirectory();
	const auto directoryHandle = WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly);
	if (parentHandle.isInvalid() || directoryHandle.isInvalid())
	{
		return false;
	}

	DATA_BLOB input{DWORD(value.size()), const_cast<BYTE*>(reinterpret_cast<const BYTE*>(value.constData()))};
	DATA_BLOB output{};
	if (CryptProtectData(&input, L"Veyon secret", nullptr, nullptr, nullptr,
						 CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &output) == FALSE)
	{
		vCritical() << "failed to protect secret" << key << "- error" << GetLastError();
		return false;
	}
	const auto freeOutput = qScopeGuard([&output]() { LocalFree(output.pbData); });

	const auto randomSuffix = Veyon::Crypto::Random::hex(8);
	if (randomSuffix.has_value() == false)
	{
		return false;
	}

	const auto path = filePath(key);
	const QString temporaryPath = m_directory + QLatin1Char('\\') + QLatin1Char('.') + QFileInfo(path).fileName() +
		QLatin1Char('.') + *randomSuffix + QLatin1String(TemporaryFileSuffix);

	SECURITY_ATTRIBUTES fileAttributes{};
	fileAttributes.nLength = sizeof(fileAttributes);
	if (ConvertStringSecurityDescriptorToSecurityDescriptorW(SecretFileSecurityDescriptor, SDDL_REVISION_1,
															 &fileAttributes.lpSecurityDescriptor, nullptr) == FALSE)
	{
		return false;
	}
	const auto freeFileDescriptor = qScopeGuard([&fileAttributes]() { LocalFree(fileAttributes.lpSecurityDescriptor); });

	auto success = false;
	{
		SmartFileHandle file(CreateFileW(wideString(temporaryPath), GENERIC_WRITE, 0, &fileAttributes, CREATE_NEW,
										 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
		if (file.isInvalid())
		{
			vCritical() << "failed to create temporary secret file in" << m_directory << "- error" << GetLastError();
			return false;
		}

		DWORD bytesWritten = 0;
		success = WriteFile(file.get(), output.pbData, output.cbData, &bytesWritten, nullptr) &&
			bytesWritten == output.cbData &&
			FlushFileBuffers(file.get());
	}

	// a reader (opened with FILE_SHARE_DELETE) or a virus scanner may hold the target briefly: on
	// file systems/Windows versions without POSIX rename semantics the replacement fails then
	const auto replaceFile = [&]() {
		for (int attempt = 0; attempt < 10; ++attempt)
		{
			if (MoveFileExW(wideString(temporaryPath), wideString(path), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				return true;
			}
			const auto error = GetLastError();
			if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)
			{
				return false;
			}
			Sleep(20);
		}
		return false;
	};

	if (success == false || replaceFile() == false)
	{
		vCritical() << "failed to write secret file" << path << "- error" << GetLastError();
		DeleteFileW(wideString(temporaryPath));
		return false;
	}

	return true;
}



bool WindowsSecretStorage::removeSecret(const QString& key)
{
	if (m_directory.isEmpty())
	{
		return false;
	}

	if (QFileInfo::exists(m_directory) == false)
	{
		return true;
	}

	const auto parentHandle = openParentDirectory();
	const auto directoryHandle = WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly);
	if (parentHandle.isInvalid() || directoryHandle.isInvalid())
	{
		return false;
	}

	const auto path = filePath(key);
	if (DeleteFileW(wideString(path)) == FALSE && GetLastError() != ERROR_FILE_NOT_FOUND)
	{
		vCritical() << "failed to remove secret file" << path << "- error" << GetLastError();
		return false;
	}

	return true;
}



QStringList WindowsSecretStorage::secretKeys()
{
	if (m_directory.isEmpty() || QFileInfo::exists(m_directory) == false)
	{
		return {};
	}

	const auto directoryHandle = WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly);
	if (directoryHandle.isInvalid())
	{
		return {};
	}

	QStringList keys;
	const auto names = QDir(m_directory).entryList(QDir::Files | QDir::Hidden | QDir::System);
	for (const auto& name : names)
	{
		const auto separatorIndex = name.indexOf(QLatin1String("__"));
		// temporary files start with "." and scopes never do
		if (name.startsWith(QLatin1Char('.')) || separatorIndex <= 0)
		{
			continue;
		}
		keys.append(name.left(separatorIndex) + QLatin1Char('/') + name.mid(separatorIndex + 2));
	}

	return keys;
}



std::optional<bool> WindowsSecretStorage::secretExists(const QString& key)
{
	if (m_directory.isEmpty())
	{
		return {};
	}
	if (QFileInfo::exists(m_directory) == false)
	{
		return false;
	}

	const auto parentHandle = openParentDirectory();
	const auto directoryHandle = WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly);
	if (parentHandle.isInvalid() || directoryHandle.isInvalid())
	{
		return {};
	}

	if (GetFileAttributesW(wideString(filePath(key))) != INVALID_FILE_ATTRIBUTES)
	{
		return true;
	}

	const auto error = GetLastError();
	if (error == ERROR_FILE_NOT_FOUND)
	{
		return false;
	}

	return {};
}



bool WindowsSecretStorage::prepareStorage()
{
	if (m_directory.isEmpty())
	{
		return false;
	}

	const auto parentDirectory = QFileInfo(m_directory).absolutePath();
	if ((m_checkParentDirectory ? ensureParentDirectory(parentDirectory) : WindowsTrustedDirectory::create(parentDirectory, ParentDirectorySecurityDescriptor)) == false ||
		ensureSecretDirectory(m_directory) == false)
	{
		return false;
	}

	removeStaleTemporaryFiles(m_directory);

	return true;
}



std::optional<QString> WindowsSecretStorage::lockFilePath(const QString& scope)
{
	// the verified directory grants access to SYSTEM and Administrators only (inherited by the lock
	// file); its name starts with "." like temporary files, so it's never listed as a secret
	if (prepareStorage() == false ||
		WindowsTrustedDirectory::open(m_directory, WindowsTrustedDirectory::DaclCheck::TrustedOnly).isInvalid())
	{
		return std::nullopt;
	}

	return m_directory + QStringLiteral("\\.") + scope + QStringLiteral(".lock");
}



bool WindowsSecretStorage::isAvailable()
{
	// SYSTEM (service) or an elevated administrator (configurator, CLI)
	return m_directory.isEmpty() == false &&
		VeyonCore::platform().coreFunctions().isRunningAsAdmin();
}



QString WindowsSecretStorage::secretDirectory() const
{
#if defined(VEYON_WITH_TESTS)
	const auto testDirectory = qEnvironmentVariable("VEYON_SECRET_DIR");
	if (testDirectory.isEmpty() == false)
	{
		return QDir::toNativeSeparators(QDir::cleanPath(testDirectory));
	}
#endif

	QString programDataPath;
	SmartCoTaskMemPtr<wchar_t> path;
	if (SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DEFAULT, nullptr, path.put()) == S_OK)
	{
		programDataPath = QString::fromWCharArray(path.get());
	}

	// empty (all operations fail) if the known folder can't be determined
	if (programDataPath.isEmpty())
	{
		return {};
	}

	return QDir::toNativeSeparators(programDataPath + QStringLiteral("/Veyon/secrets"));
}



QString WindowsSecretStorage::filePath(const QString& key) const
{
	// keys are validated by SecretStore: one "/", ASCII only, scopes never contain "_"
	return m_directory + QLatin1Char('\\') + QString(key).replace(QLatin1Char('/'), QLatin1String("__"));
}
