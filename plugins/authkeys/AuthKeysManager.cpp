// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>

#include "AuthKeysManager.h"
#include "CommandLineIO.h"
#include "CryptoError.h"
#include "Paths.h"
#include "VeyonConfiguration.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"


using Veyon::Crypto::LegacyRsaPrivateKey;
using Veyon::Crypto::LegacyRsaPublicKey;


// as QCA::PrivateKey::toPEMFile() of Veyon 4.x: truncating, no newline conversion;
// unbuffered so that no copy of a private key remains in QFile's write buffer
static bool writeKeyFile(const QString& fileName, const char* data, qsizetype size)
{
	QFile file(fileName);
	return file.open(QFile::WriteOnly | QFile::Unbuffered) && file.write(data, size) == size;
}



// A private key file is never readable by others, also not while it is being written: it is created
// for its owner only (the group gets read access once the file is complete) and never replaces or
// follows an existing file.
static bool writePrivateKeyData(const QString& fileName, const char* data, qsizetype size)
{
	QFile file(fileName);
	if (VeyonCore::platform().filesystemFunctions().openFileSafely(
			&file, QFile::WriteOnly | QFile::NewOnly | QFile::Unbuffered, QFile::ReadOwner | QFile::WriteOwner) == false)
	{
		return false;
	}

	if (file.write(data, size) != size)
	{
		// no incomplete key file, which would also be in the way of the next attempt (the file was
		// created here)
		file.close();
		QFile::remove(fileName);
		return false;
	}

	return true;
}



AuthKeysManager::AuthKeysManager(QObject* parent) :
	QObject(parent),
	m_keyTypePrivate(QStringLiteral("private")),
	m_keyTypePublic(QStringLiteral("public")),
	m_checkPermissions(tr("Please check your permissions.")),
	m_invalidKeyName(tr("Key name contains invalid characters!")),
	m_invalidKeyType(tr("Invalid key type specified! Please specify \"%1\" or \"%2\".").arg(m_keyTypePrivate, m_keyTypePublic)),
	m_keyDoesNotExist(tr("Specified key does not exist! Please use the \"list\" command to list all installed keys.")),
	m_keysAlreadyExists(tr("One or more key files already exist! Please delete them using the \"delete\" command.")),
	m_resultMessage()
{
}



bool AuthKeysManager::createKeyPair(const QString& name)
{
	if (VeyonCore::isAuthenticationKeyNameValid(name) == false)
	{
		m_resultMessage = m_invalidKeyName;
		return false;
	}

	const auto privateKeyFileName = VeyonCore::paths().privateKeyPath(name);
	const auto publicKeyFileName = VeyonCore::paths().publicKeyPath(name);

	if (QFileInfo::exists(privateKeyFileName) || QFileInfo::exists(publicKeyFileName))
	{
		m_resultMessage = m_keysAlreadyExists;
		return false;
	}

	CommandLineIO::print(tr("Creating new key pair for \"%1\"").arg(name));

	const auto privateKey = LegacyRsaPrivateKey::generate();
	const auto publicKey = privateKey.has_value() ? privateKey->publicKey() : LegacyRsaPublicKey{};

	if (publicKey.isNull())
	{
		vCritical() << "failed to create key pair:" << Veyon::Crypto::lastError();
		m_resultMessage = tr("Failed to create public or private key!");
		return false;
	}

	if (writePrivateKeyFile(*privateKey, privateKeyFileName) == false ||
		writePublicKeyFile(publicKey, publicKeyFileName) == false)
	{
		// m_resultMessage already set by write functions
		return false;
	}

	m_resultMessage = tr("Newly created key pair has been saved to \"%1\" and \"%2\".").arg(privateKeyFileName, publicKeyFileName);

	return true;
}



bool AuthKeysManager::deleteKey(const QString& name, const QString& type)
{
	if (checkKey(name, type) == false)
	{
		return false;
	}

	const auto keyFileName = keyFilePathFromType(name, type);

	QFile keyFile(keyFileName);
	keyFile.setPermissions(QFile::WriteOwner | QFile::WriteGroup | QFile::WriteOther);

	if (keyFile.remove() == false)
	{
		m_resultMessage = tr("Could not remove key file \"%1\"!").arg(keyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	auto keyFileDirectory = QFileInfo(keyFileName).absoluteDir();
	auto keyFileBaseDirectory = keyFileDirectory;
	keyFileBaseDirectory.cdUp();

	if (keyFileBaseDirectory.rmdir(keyFileDirectory.dirName()) == false)
	{
		m_resultMessage = tr("Could not remove key file directory \"%1\"!").arg(keyFileDirectory.path()) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	return true;
}



bool AuthKeysManager::exportKey(const QString& name, const QString& type, const QString& outputFile, bool overwriteExisting)
{
	if (checkKey(name, type) == false)
	{
		return false;
	}

	const auto keyFileName = keyFilePathFromType(name, type);

	if (VeyonCore::paths().ensurePathExists(QFileInfo(outputFile).path()) == false)
	{
		m_resultMessage = tr("Failed to create directory for output file.");
		return false;
	}

	if (overwriteExisting == false && QFileInfo::exists(outputFile))
	{
		m_resultMessage = tr("File \"%1\" already exists.").arg(outputFile);
		return false;
	}

	if (QFile::copy(keyFileName, outputFile) == false)
	{
		m_resultMessage = tr("Failed to write output file.") + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	m_resultMessage = tr("Key \"%1/%2\" has been exported to \"%3\" successfully.").arg(name, type, outputFile);

	return true;
}



bool AuthKeysManager::importKey(const QString& name, const QString& type, const QString& inputFile)
{
	if (VeyonCore::isAuthenticationKeyNameValid(name) == false)
	{
		m_resultMessage = m_invalidKeyName;
		return false;
	}

	if (QFileInfo(inputFile).isReadable() == false)
	{
		m_resultMessage = tr("Failed read input file.") + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	QString keyFileName;
	// the private key as it is checked and written (read once); cleared when done
	QByteArray privateKeyData;
	const auto clearPrivateKeyData = qScopeGuard([&privateKeyData]() { privateKeyData.fill(0); });

	if (type == m_keyTypePrivate)
	{
		QFile input(inputFile);
		if (input.open(QFile::ReadOnly | QFile::Unbuffered))
		{
			privateKeyData = input.read(LegacyRsaPrivateKey::MaximumPemSize + 1);
		}

		if (privateKeyData.size() > LegacyRsaPrivateKey::MaximumPemSize ||
			LegacyRsaPrivateKey::fromPem(privateKeyData).has_value() == false)
		{
			m_resultMessage = tr("File \"%1\" does not contain a valid private key!").arg(inputFile);
			return false;
		}

		keyFileName = VeyonCore::paths().privateKeyPath(name);
	}
	else if (type == m_keyTypePublic)
	{
		if (LegacyRsaPublicKey::fromPemFile(inputFile).has_value() == false)
		{
			m_resultMessage = tr("File \"%1\" does not contain a valid public key!").arg(inputFile);
			return false;
		}

		keyFileName = VeyonCore::paths().publicKeyPath(name);
	}
	else
	{
		m_resultMessage = m_invalidKeyType;
		return false;
	}

	if (QFileInfo::exists(keyFileName))
	{
		m_resultMessage = m_keysAlreadyExists;
		return false;
	}

	if (VeyonCore::paths().ensurePathExists(QFileInfo(keyFileName).path()) == false)
	{
		m_resultMessage = tr("Failed to create directory for key file.") + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	auto written = false;
	if (type == m_keyTypePrivate)
	{
		// not QFile::copy(), which creates the file with the permissions of the input file
		written = writePrivateKeyData(keyFileName, privateKeyData.constData(), privateKeyData.size());
	}
	else
	{
		written = QFile::copy(inputFile, keyFileName);
	}

	if (written == false)
	{
		m_resultMessage = tr("Failed to write key file \"%1\".").arg(keyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	if (setKeyFilePermissions(name, type) == false)
	{
		m_resultMessage = tr("Failed to set permissions for key file \"%1\"!").arg(keyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	m_resultMessage = tr("Key \"%1/%2\" has been imported successfully. Please check file permissions of \"%3\" "
						 "in order to prevent unauthorized accesses.")
						  .arg(name, type, keyFileName);

	return true;
}



QStringList AuthKeysManager::listKeys()
{
	const auto privateKeyBaseDir = VeyonCore::paths().expandPath(VeyonCore::config().privateKeyBaseDir());
	const auto privateKeyDirs = QDir(privateKeyBaseDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);

	const auto publicKeyBaseDir = VeyonCore::paths().expandPath(VeyonCore::config().publicKeyBaseDir());
	const auto publicKeyDirs = QDir(publicKeyBaseDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);

	QStringList keys;
	keys.reserve(privateKeyDirs.size() + publicKeyDirs.size());

	for (const auto& privateKeyDir : privateKeyDirs)
	{
		if (QFileInfo(keyFilePathFromType(privateKeyDir, m_keyTypePrivate)).isFile())
		{
			keys.append(QStringLiteral("%1/%2").arg(privateKeyDir, m_keyTypePrivate));
		}
	}

	for (const auto& publicKeyDir : publicKeyDirs)
	{
		if (QFileInfo(keyFilePathFromType(publicKeyDir, m_keyTypePublic)).isFile())
		{
			keys.append(QStringLiteral("%1/%2").arg(publicKeyDir, m_keyTypePublic));
		}
	}

	std::sort(keys.begin(), keys.end());

	return keys;
}



bool AuthKeysManager::extractPublicFromPrivateKey(const QString& name)
{
	if (VeyonCore::isAuthenticationKeyNameValid(name) == false)
	{
		m_resultMessage = m_invalidKeyName;
		return false;
	}

	const auto privateKeyFileName = VeyonCore::paths().privateKeyPath(name);
	const auto publicKeyFileName = VeyonCore::paths().publicKeyPath(name);

	if (QFileInfo::exists(privateKeyFileName) == false)
	{
		m_resultMessage = m_keyDoesNotExist;
		return false;
	}

	if (QFileInfo::exists(publicKeyFileName))
	{
		m_resultMessage = m_keysAlreadyExists;
		return false;
	}

	const auto privateKey = LegacyRsaPrivateKey::fromPemFile(privateKeyFileName);
	const auto publicKey = privateKey.has_value() ? privateKey->publicKey() : LegacyRsaPublicKey{};
	if (publicKey.isNull())
	{
		m_resultMessage = tr("Failed to convert private key to public key");
		return false;
	}

	return writePublicKeyFile(publicKey, publicKeyFileName);
}



bool AuthKeysManager::writePrivateKeyFile(const LegacyRsaPrivateKey& privateKey, const QString& privateKeyFileName)
{
	if (VeyonCore::paths().ensurePathExists(QFileInfo(privateKeyFileName).path()) == false)
	{
		m_resultMessage = tr("Failed to create directory for private key file \"%1\".").arg(privateKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	const auto pem = privateKey.toPem();
	if (pem.has_value() == false || writePrivateKeyData(privateKeyFileName, pem->constData(), pem->size()) == false)
	{
		m_resultMessage = tr("Failed to save private key in file \"%1\"!").arg(privateKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	if (setPrivateKeyFilePermissions(privateKeyFileName) == false)
	{
		m_resultMessage = tr("Failed to set permissions for private key file \"%1\"!").arg(privateKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	return true;
}



bool AuthKeysManager::writePublicKeyFile(const LegacyRsaPublicKey& publicKey, const QString& publicKeyFileName)
{
	if (VeyonCore::paths().ensurePathExists(QFileInfo(publicKeyFileName).path()) == false)
	{
		m_resultMessage = tr("Failed to create directory for public key file \"%1\".").arg(publicKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	const auto pem = publicKey.toPem();
	if (pem.isEmpty() || writeKeyFile(publicKeyFileName, pem.constData(), pem.size()) == false)
	{
		m_resultMessage = tr("Failed to save public key in file \"%1\"!").arg(publicKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	if (setPublicKeyFilePermissions(publicKeyFileName) == false)
	{
		m_resultMessage = tr("Failed to set permissions for public key file \"%1\"!").arg(publicKeyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	return true;
}



QString AuthKeysManager::detectKeyType(const QString& keyFile)
{
	if (LegacyRsaPrivateKey::fromPemFile(keyFile).has_value())
	{
		return m_keyTypePrivate;
	}

	if (LegacyRsaPublicKey::fromPemFile(keyFile).has_value())
	{
		return m_keyTypePublic;
	}

	return {};
}



bool AuthKeysManager::setAccessGroup(const QString& key, const QString& group)
{
	const auto nameAndType = key.split(QLatin1Char('/'));
	const auto name = nameAndType.value(0);
	const auto type = nameAndType.value(1);

	if (checkKey(name, type) == false)
	{
		return false;
	}

	const auto keyFileName = keyFilePathFromType(name, type);

	if (VeyonCore::platform().filesystemFunctions().setFileOwnerGroup(keyFileName, group) == false)
	{
		m_resultMessage = tr("Failed to set owner of key file \"%1\" to \"%2\".").arg(keyFileName, group) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	if (VeyonCore::platform().filesystemFunctions().setFileOwnerGroupPermissions(keyFileName, QFile::ReadOwner | QFile::ReadGroup) == false)
	{
		m_resultMessage = tr("Failed to set permissions for key file \"%1\".").arg(keyFileName) + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	m_resultMessage = tr("Key \"%1\" is now accessible by user group \"%2\".").arg(key, group);

	return true;
}



QString AuthKeysManager::accessGroup(const QString& key)
{
	const auto nameAndType = key.split(QLatin1Char('/'));
	const auto name = nameAndType.value(0);
	const auto type = nameAndType.value(1);

	if (checkKey(name, type, false) == false)
	{
		return {};
	}

	return VeyonCore::platform().filesystemFunctions().fileOwnerGroup(keyFilePathFromType(name, type));
}



QString AuthKeysManager::keyPairId(const QString& key) // clazy:exclude=qt6-qhash-signature
{
	const auto nameAndType = key.split(QLatin1Char('/'));
	const auto name = nameAndType.value(0);
	const auto type = nameAndType.value(1);

	if (checkKey(name, type) == false)
	{
		return tr("<N/A>");
	}

	const auto keyFileName = keyFilePathFromType(name, type);

	const auto privateKey = LegacyRsaPrivateKey::fromPemFile(keyFileName);
	if (privateKey.has_value())
	{
		return QStringLiteral("%1").arg(qHash(privateKey->publicKey().toDer()), 8, 16, QLatin1Char('0'));
	}

	const auto publicKey = LegacyRsaPublicKey::fromPemFile(keyFileName);
	if (publicKey.has_value())
	{
		return QStringLiteral("%1").arg(qHash(publicKey->toDer()), 8, 16, QLatin1Char('0'));
	}

	return QStringLiteral("???");
}



QString AuthKeysManager::exportedKeyFileName(const QString& name, const QString& type)
{
	return QStringLiteral("%1_%2_key.pem").arg(name, type);
}



QString AuthKeysManager::keyNameFromExportedKeyFile(const QString& keyFile)
{
	static const QRegularExpression keyNameRX{QStringLiteral("^(.*)_(.*)_key.pem$")};
	const auto keyNameMatch = keyNameRX.match(QFileInfo(keyFile).fileName());

	if (keyNameMatch.hasMatch())
	{
		return keyNameMatch.captured(1);
	}

	return {};
}



bool AuthKeysManager::checkKey(const QString& name, const QString& type, bool checkIsReadable)
{
	if (VeyonCore::isAuthenticationKeyNameValid(name) == false)
	{
		m_resultMessage = m_invalidKeyName;
		return false;
	}

	const auto keyFileName = keyFilePathFromType(name, type);

	if (keyFileName.isEmpty())
	{
		m_resultMessage = m_invalidKeyType;
		return false;
	}

	QFileInfo keyFileInfo(keyFileName);

	if (keyFileInfo.exists() == false)
	{
		m_resultMessage = m_keyDoesNotExist;
		return false;
	}

	if (checkIsReadable && keyFileInfo.isReadable() == false)
	{
		m_resultMessage = tr("Failed to read key file.") + QLatin1Char(' ') + m_checkPermissions;
		return false;
	}

	return true;
}



QString AuthKeysManager::keyFilePathFromType(const QString& name, const QString& type) const
{
	if (type == m_keyTypePrivate)
	{
		return VeyonCore::paths().privateKeyPath(name);
	}
	else if (type == m_keyTypePublic)
	{
		return VeyonCore::paths().publicKeyPath(name);
	}

	return {};
}



bool AuthKeysManager::setKeyFilePermissions(const QString& name, const QString& type) const
{
	const auto keyFilePath = keyFilePathFromType(name, type);

	if (type == m_keyTypePrivate)
	{
		return setPrivateKeyFilePermissions(keyFilePath);
	}
	else if (type == m_keyTypePublic)
	{
		return setPublicKeyFilePermissions(keyFilePath);
	}

	return false;
}



bool AuthKeysManager::setPrivateKeyFilePermissions(const QString& fileName) const
{
	return VeyonCore::platform().filesystemFunctions().setFileOwnerGroupPermissions(fileName, QFile::ReadOwner | QFile::ReadGroup);
}



bool AuthKeysManager::setPublicKeyFilePermissions(const QString& fileName) const
{
	return QFile::setPermissions(fileName, QFile::ReadOwner | QFile::ReadUser | QFile::ReadGroup | QFile::ReadOther);
}
