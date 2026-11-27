// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QRandomGenerator>
#ifdef Q_OS_MACOS
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPluginLoader>
#endif

#include "CryptoCore.h"

#ifdef Q_OS_MACOS
namespace {

// Application bundles ship the QCA OpenSSL plugin. QCA would additionally scan the plugin directory it has been
// built for and load whatever is found there, i.e. a second copy of the plugin linked against other Qt and QCA
// libraries. Therefore VeyonCore::setupApplicationParameters() turns off QCA's plugin scanning for bundles and
// the bundled plugin is registered explicitly. The plugin always belongs to the bundled QCA library (both are
// copied from the same installation), so the version check done by QCA's plugin scanner is not needed.
QString bundledQcaPlugin()
{
	const auto plugin = QDir(QCoreApplication::applicationDirPath())
							.absoluteFilePath(QStringLiteral("../PlugIns/crypto/libqca-ossl.dylib"));
	return QFileInfo::exists(plugin) ? QFileInfo(plugin).canonicalFilePath() : QString{};
}

void loadBundledQcaPlugin(const QString& pluginPath)
{
	QPluginLoader loader(pluginPath);
	auto plugin = qobject_cast<QCAPlugin*>(loader.instance());
	if (plugin == nullptr)
	{
		vCritical() << "failed to load" << pluginPath << loader.errorString();
		return;
	}

	if (QCA::insertProvider(plugin->createProvider()) == false)
	{
		vCritical() << "failed to register QCA provider from" << pluginPath;
	}
}

}
#endif


CryptoCore::CryptoCore() :
	m_qcaInitializer(),
	m_defaultPrivateKey()
{
#ifdef Q_OS_MACOS
	if (const auto bundledPlugin = bundledQcaPlugin(); bundledPlugin.isEmpty() == false)
	{
		loadBundledQcaPlugin(bundledPlugin);
	}
#endif

	const auto features = QCA::supportedFeatures();

	vDebug() << "CryptoCore instance created - features supported by QCA" << qcaVersionStr() << features;

	if (features.contains(QStringLiteral("rsa")) == false)
	{
		qFatal("CryptoCore: RSA not supported! Please install a QCA plugin which provides RSA support "
			   "(e.g. packages such as libqca-qt5-2-plugins or qca-qt5-ossl).");
	}

	m_defaultPrivateKey = PrivateKey::fromPEMFile(QStringLiteral(":/core/default-pkey.pem"));
}



CryptoCore::~CryptoCore()
{
	vDebug();
}



QByteArray CryptoCore::generateChallenge()
{
	static_assert(ChallengeSize % sizeof(quint32) == 0);

	using ChallengeWords = std::array<quint32, ChallengeSize / sizeof(quint32)>;

	ChallengeWords challenge{};
	QRandomGenerator::system()->fillRange(challenge.data(), challenge.size());

	return QByteArray(reinterpret_cast<const char*>(challenge.data()), ChallengeSize);
}



QString CryptoCore::encryptPassword(const PlaintextPassword& password) const
{
	return QString::fromLatin1(m_defaultPrivateKey.toPublicKey().encrypt(password, DefaultEncryptionAlgorithm).toByteArray().toHex());
}



CryptoCore::PlaintextPassword CryptoCore::decryptPassword(const QString& encryptedPassword) const
{
	PlaintextPassword decryptedPassword;

	if (PrivateKey(m_defaultPrivateKey).decrypt(QByteArray::fromHex(encryptedPassword.toUtf8()), &decryptedPassword, DefaultEncryptionAlgorithm))
	{
		return decryptedPassword;
	}

	vCritical() << "failed to decrypt password!";

	return {};
}
