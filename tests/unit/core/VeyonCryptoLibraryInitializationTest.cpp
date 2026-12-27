// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "LibraryInitialization.h"

#ifdef Q_OS_WIN
#include <openssl/crypto.h>
#include <openssl/evp.h>
#endif

// On Windows no OpenSSL configuration file may be loaded automatically: the default location
// compiled into OpenSSL can be one which unprivileged users are able to create, and a configuration
// file can make the process load any DLL as provider or engine.
class VeyonCryptoLibraryInitializationTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initialized()
	{
		QVERIFY(Veyon::Crypto::initializeLibrary());
		QVERIFY(Veyon::Crypto::initializeLibrary());
	}

	void configurationFileIsNotLoaded()
	{
#ifdef Q_OS_WIN
		QTemporaryDir directory;
		QVERIFY(directory.isValid());

		// a configuration which is easy to detect: algorithms are only fetched from a FIPS provider
		QFile configuration(directory.filePath(QStringLiteral("openssl.cnf")));
		QVERIFY(configuration.open(QIODevice::WriteOnly));
		configuration.write("openssl_conf = openssl_init\n"
							"[openssl_init]\n"
							"alg_section = evp_properties\n"
							"[evp_properties]\n"
							"default_properties = fips=yes\n");
		configuration.close();

		qputenv("OPENSSL_CONF", QDir::toNativeSeparators(configuration.fileName()).toLocal8Bit());

		// what OPENSSL_init_ssl() (Qt's TLS backend, libldap) and the first algorithm fetch ask for
		QCOMPARE(OPENSSL_init_crypto(OPENSSL_INIT_LOAD_CONFIG, nullptr), 1);

		QCOMPARE(EVP_default_properties_is_fips_enabled(nullptr), 0);
		const auto digest = EVP_MD_fetch(nullptr, "SHA256", nullptr);
		QVERIFY(digest != nullptr);
		EVP_MD_free(digest);
#else
		QSKIP("the OpenSSL configuration of the system stays in effect on this platform");
#endif
	}
};

QTEST_GUILESS_MAIN(VeyonCryptoLibraryInitializationTest)

#include "VeyonCryptoLibraryInitializationTest.moc"
