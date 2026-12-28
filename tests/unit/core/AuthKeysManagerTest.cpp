// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "AuthKeysManager.h"
#include "LegacyKeyTestHelpers.h"
#include "Paths.h"
#include "Veyon411Vectors.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"

using Veyon::Crypto::LegacyRsaPublicKey;


// key files as written and identified by the AuthKeys plugin, compared with those of Veyon 4.11
class AuthKeysManagerTest : public QObject
{
	Q_OBJECT
private:
	static QByteArray fileContents(const QString& fileName)
	{
		QFile file(fileName);
		return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray{};
	}

	// 4.11: qHash of the DER encoded public key
	static QString veyon411KeyPairId()
	{
		return QStringLiteral("%1").arg(qHash(Veyon411Vectors::read("public.der")), 8, 16, QLatin1Char('0'));
	}

	QString inputFile(const char* vectorName)
	{
		const auto fileName = m_temporaryDirectory.filePath(QLatin1String(vectorName));
		const auto data = Veyon411Vectors::read(vectorName);
		return LegacyKeyTestHelpers::writeKeyFile(fileName, data.constData(), data.size()) ? fileName : QString{};
	}

	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core{nullptr};

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration or key directory
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("AuthKeysManagerTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::LegacyCrypto));

		VeyonCore::config().setPrivateKeyBaseDir(m_temporaryDirectory.filePath(QStringLiteral("private")));
		VeyonCore::config().setPublicKeyBaseDir(m_temporaryDirectory.filePath(QStringLiteral("public")));
	}

	void cleanupTestCase()
	{
		delete m_core;
	}

	void importedKeysOfVeyon411()
	{
		AuthKeysManager manager;
		const auto privateInput = inputFile("private.pem");
		const auto publicInput = inputFile("public.pem");

		QCOMPARE(manager.detectKeyType(privateInput), QStringLiteral("private"));
		QCOMPARE(manager.detectKeyType(publicInput), QStringLiteral("public"));

		QVERIFY2(manager.importKey(QStringLiteral("imported"), QStringLiteral("private"), privateInput),
				 qPrintable(manager.resultMessage()));
		QVERIFY2(manager.importKey(QStringLiteral("imported"), QStringLiteral("public"), publicInput),
				 qPrintable(manager.resultMessage()));

		QCOMPARE(manager.keyPairId(QStringLiteral("imported/private")), veyon411KeyPairId());
		QCOMPARE(manager.keyPairId(QStringLiteral("imported/public")), veyon411KeyPairId());
		QVERIFY(manager.listKeys().contains(QStringLiteral("imported/private")));
		QVERIFY(manager.listKeys().contains(QStringLiteral("imported/public")));
	}

	// a private key file is for its owner and the key group only, whatever the input file allows
	void privateKeyFilePermissions()
	{
#ifdef Q_OS_UNIX
		AuthKeysManager manager;
		const auto privateInput = inputFile("private.pem");
		QVERIFY(QFile::setPermissions(privateInput, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther));
		QVERIFY2(manager.importKey(QStringLiteral("permissions"), QStringLiteral("private"), privateInput),
				 qPrintable(manager.resultMessage()));
		QVERIFY2(manager.createKeyPair(QStringLiteral("permissions-created")), qPrintable(manager.resultMessage()));

		static constexpr auto NotAllowed = QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther | QFile::WriteOther |
			QFile::ExeOther;
		for (const auto& name : {QStringLiteral("permissions"), QStringLiteral("permissions-created")})
		{
			const auto permissions = QFile::permissions(VeyonCore::paths().privateKeyPath(name));
			QVERIFY(permissions.testFlag(QFile::ReadOwner));
			QVERIFY2((permissions & NotAllowed) == QFile::Permissions{}, qPrintable(name));
		}
#else
		QSKIP("file modes on Unix only");
#endif
	}

	// an input file that is no key leaves nothing behind
	void invalidPrivateKeyIsNotImported()
	{
		AuthKeysManager manager;
		QTemporaryFile input;
		QVERIFY(input.open());
		input.write(QByteArray(Veyon::Crypto::LegacyRsaPrivateKey::MaximumPemSize + 1, 'x'));
		input.close();

		QCOMPARE(manager.importKey(QStringLiteral("invalid"), QStringLiteral("private"), input.fileName()), false);
		QVERIFY(QFileInfo::exists(VeyonCore::paths().privateKeyPath(QStringLiteral("invalid"))) == false);
	}

	void publicKeyExtractedAsByVeyon411()
	{
		AuthKeysManager manager;
		QVERIFY2(manager.importKey(QStringLiteral("extract"), QStringLiteral("private"), inputFile("private.pem")),
				 qPrintable(manager.resultMessage()));
		QVERIFY2(manager.extractPublicFromPrivateKey(QStringLiteral("extract")), qPrintable(manager.resultMessage()));

		QCOMPARE(fileContents(VeyonCore::paths().publicKeyPath(QStringLiteral("extract"))),
				 Veyon411Vectors::read("public.pem"));
	}

	void privateKeyWrittenAsByVeyon411()
	{
		AuthKeysManager manager;
		const auto key = Veyon::Crypto::LegacyRsaPrivateKey::fromPem(Veyon411Vectors::read("private.pem"));
		QVERIFY(key.has_value());

		const auto fileName = m_temporaryDirectory.filePath(QStringLiteral("written/key"));
		QVERIFY2(manager.writePrivateKeyFile(*key, fileName), qPrintable(manager.resultMessage()));

		QCOMPARE(fileContents(fileName), Veyon411Vectors::read("private.pem"));
	}

	void createdKeyPair()
	{
		AuthKeysManager manager;
		QVERIFY2(manager.createKeyPair(QStringLiteral("created")), qPrintable(manager.resultMessage()));

		const auto id = manager.keyPairId(QStringLiteral("created/private"));
		QVERIFY(id.size() >= 8 && id != veyon411KeyPairId());
		QCOMPARE(manager.keyPairId(QStringLiteral("created/public")), id);

		QCOMPARE(manager.createKeyPair(QStringLiteral("created")), false);
	}
};

QTEST_GUILESS_MAIN(AuthKeysManagerTest)
#include "AuthKeysManagerTest.moc"
