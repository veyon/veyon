// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "Configuration/JsonStore.h"
#include "SecretStore.h"
#include "SelfSignedCertificate.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsTestHostCredentials.h"
#include "VeyonConfiguration.h"

#include <algorithm>
#include <map>

#if !defined(Q_OS_WIN)
#include <sys/stat.h>
#include <unistd.h>
#endif

using Veyon::Crypto::Certificate;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SecureBuffer;

using Result = TlsDefaultHostCertificate::Result;
using Kind = TlsHostCredentials::CertificateKind;

Q_DECLARE_METATYPE(TlsDefaultHostCertificate::Result)
Q_DECLARE_METATYPE(Veyon::Crypto::KeyAlgorithm)

// in-memory SecretStore backend whose writes can be made to fail
class DefaultHostCertificateSecrets : public SecretStore::Backend
{
public:
	std::optional<SecureBuffer> readSecret(const QString& key) override
	{
		if (m_failReads)
		{
			return {};
		}
		const auto it = m_secrets.find(key);
		if (it == m_secrets.end())
		{
			return {};
		}
		return it->second.clone();
	}

	std::optional<bool> secretExists(const QString& key) override
	{
		if (m_existenceUnknown)
		{
			return std::nullopt;
		}
		return m_secrets.find(key) != m_secrets.end();
	}

	bool writeSecret(const QString& key, const SecureBuffer& value) override
	{
		++m_writeCount;
		if (m_failWrites)
		{
			return false;
		}
		m_secrets[key] = value.clone();
		return true;
	}

	bool removeSecret(const QString& key) override
	{
		m_secrets.erase(key);
		return true;
	}

	QStringList secretKeys() override
	{
		QStringList keys;
		for (const auto& entry : m_secrets)
		{
			keys.append(entry.first);
		}
		return keys;
	}

	bool isAvailable() override
	{
		return true;
	}

	bool prepareStorage() override
	{
		return true;
	}

	void clear()
	{
		m_secrets.clear();
		m_writeCount = 0;
		m_failWrites = false;
		m_failReads = false;
		m_existenceUnknown = false;
	}

	bool m_failWrites = false;
	bool m_failReads = false;
	bool m_existenceUnknown = false;
	int m_writeCount = 0;

private:
	std::map<QString, SecureBuffer> m_secrets;
};


// hands out the socket descriptor of the accepted connection unused
class DescriptorServer : public QTcpServer
{
public:
	qintptr m_socketDescriptor = -1;

protected:
	void incomingConnection(qintptr socketDescriptor) override
	{
		m_socketDescriptor = socketDescriptor;
	}
};


// Self-signed default host certificate of veyon-service (05-tls.md §2a, WP24)
class TlsDefaultHostCertificateTest : public QObject
{
	Q_OBJECT
private:
	QDateTime m_now;
	PrivateKey m_caKey;
	Certificate m_caCertificate;
	DefaultHostCertificateSecrets m_secrets;
	std::unique_ptr<QTemporaryDir> m_directory;
	std::unique_ptr<Configuration::JsonStore> m_store;
	std::unique_ptr<VeyonConfiguration> m_configuration;
	TlsDefaultHostCertificate::HostIdentity m_hostIdentity;
	QStringList m_logMessages;

	static QStringList* s_logMessages;

	static void captureMessage(QtMsgType type, const QMessageLogContext& context, const QString& message)
	{
		Q_UNUSED(type)
		Q_UNUSED(context)
		s_logMessages->append(message);
	}

	QString certificatePath() const
	{
		// below a directory that does not exist yet (like /var/lib/veyon/tls on a fresh install)
		return m_directory->filePath(QStringLiteral("lib/veyon/tls/host-cert.pem"));
	}

	QByteArray certificateFileContent() const
	{
		QFile file(m_configuration->tlsHostCertificateFile());
		return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
	}

	Certificate installedCertificate() const
	{
		return Certificate::fromPem(certificateFileContent()).value_or(Certificate{});
	}

	QByteArray storedKeyDer() const
	{
		const auto key = SecretStore::read(TlsHostCredentials::PrivateKeySecret);
		return key.has_value() ? key->toUnprotectedByteArray() : QByteArray();
	}

	void writeCertificateFile(const QByteArray& data)
	{
		// like an administrator would (not writable by others, regardless of the umask)
		const auto directory = QFileInfo(m_configuration->tlsHostCertificateFile()).absolutePath();
		QVERIFY(QDir().mkpath(directory));
		for (auto path = directory; path.startsWith(m_directory->path()) && path != m_directory->path();
			 path = QFileInfo(path).absolutePath())
		{
			QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther));
		}
		QFile file(m_configuration->tlsHostCertificateFile());
		QVERIFY(file.open(QFile::WriteOnly | QFile::Truncate));
		QCOMPARE(file.write(data), data.size());
	}

	void storeKey(const PrivateKey& key)
	{
		QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *key.toPkcs8Der()));
	}

	int countLogMessages(const QString& text) const
	{
		return int(std::count_if(m_logMessages.begin(), m_logMessages.end(),
								 [&](const QString& message) { return message.contains(text); }));
	}

	void verifyNoKeyMaterialLogged() const
	{
		const auto keyDer = storedKeyDer();
		if (keyDer.isEmpty())
		{
			return;
		}
		const auto key = PrivateKey::fromPkcs8Der(SecureBuffer::fromByteArray(keyDer));
		QVERIFY(key.has_value());
		const auto keyPem = key->toPkcs8Pem()->toUnprotectedByteArray();
		for (const auto& message : m_logMessages)
		{
			QVERIFY(message.contains(QLatin1String("PRIVATE KEY")) == false);
			QVERIFY(message.contains(QString::fromLatin1(keyDer.toBase64())) == false);
			QVERIFY(message.contains(QString::fromLatin1(keyDer.toHex())) == false);
			QVERIFY(message.contains(QString::fromLatin1(keyPem.mid(28, 40))) == false);
		}
	}

	// the service's view: what GetTlsHostKey hands to the session servers
	void verifyLoadable() const
	{
		const auto loaded = TlsHostCredentials::load(*m_configuration, m_now);
		QVERIFY(loaded.has_value());
		QCOMPARE(TlsHostCredentials::check(loaded->privateKeyDer, loaded->certificateChainPem, m_now),
				 TlsHostCredentials::Error::None);
	}

private Q_SLOTS:
	void initTestCase()
	{
		m_now = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch()).toUTC();
		m_caKey = TlsTestHostCredentials::generateKey();
		QVERIFY(m_caKey.isNull() == false);
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Veyon CA"), m_now);
		QVERIFY(m_caCertificate.isNull() == false);

		m_hostIdentity.hostName = QStringLiteral("PC01");
		m_hostIdentity.fullyQualifiedDomainName = QStringLiteral("pc01.School.example.");
		m_hostIdentity.ipAddresses = {
			QHostAddress(QStringLiteral("192.0.2.10")),
			QHostAddress(QStringLiteral("127.0.0.1")),
			QHostAddress(QStringLiteral("::1")),
			QHostAddress(QStringLiteral("169.254.1.2")),
			QHostAddress(QStringLiteral("fe80::1%eth0")),
			QHostAddress(QStringLiteral("2001:db8::10")),
			QHostAddress(QStringLiteral("192.0.2.10")),
			QHostAddress(QStringLiteral("224.0.0.1")),
			QHostAddress(),
		};
	}

	void init()
	{
		m_logMessages.clear();
		s_logMessages = &m_logMessages;
		m_secrets.clear();
		SecretStore::setTestBackend(&m_secrets, VeyonCore::InitializationFlag::SecretStore);

		m_directory = std::make_unique<QTemporaryDir>();
		QVERIFY(m_directory->isValid());
		m_store = std::make_unique<Configuration::JsonStore>(Configuration::Store::Scope::System,
															 m_directory->filePath(QStringLiteral("config.json")));
		m_configuration = std::make_unique<VeyonConfiguration>(m_store.get());
		// never the default path (/var/lib/veyon/tls) in tests
		m_configuration->setTlsHostCertificateFile(certificatePath());
#if defined(Q_OS_WIN)
		TlsDefaultHostCertificate::setSkipWindowsDirectoryChecks(true);
#endif

		qInstallMessageHandler(captureMessage);
	}

	void cleanup()
	{
		qInstallMessageHandler(nullptr);
		if (QTest::currentTestFailed())
		{
			for (const auto& message : std::as_const(m_logMessages))
			{
				qInfo().noquote() << "log:" << message;
			}
		}
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
		m_configuration.reset();
		m_store.reset();
		m_directory.reset();
	}

	void firstStart()
	{
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);

		// key: EC P-256 in the SecretStore
		const auto key = PrivateKey::fromPkcs8Der(SecureBuffer::fromByteArray(storedKeyDer()));
		QVERIFY(key.has_value());
		QCOMPARE(key->algorithm(), KeyAlgorithm::EcP256);
		QCOMPARE(m_secrets.secretKeys(), QStringList{TlsHostCredentials::PrivateKeySecret});

		// certificate: self-signed, one PEM block, matching the key
		const auto pem = certificateFileContent();
		QCOMPARE(pem.count("-----BEGIN CERTIFICATE-----"), 1);
		QVERIFY(pem.contains("PRIVATE KEY") == false);
		const auto certificate = installedCertificate();
		QVERIFY(certificate.isNull() == false);
		QVERIFY(certificate.isSelfSigned());
		QCOMPARE(TlsHostCredentials::certificateKind({certificate}), Kind::SelfSigned);
		QCOMPARE(certificate.publicKey(), key->publicKey());

		// SAN: host name and FQDN normalised, usable addresses only, no duplicates
		QCOMPARE(certificate.dnsNames(), QStringList({QStringLiteral("pc01"), QStringLiteral("pc01.school.example")}));
		QCOMPARE(certificate.ipAddresses(),
				 QList<QHostAddress>({QHostAddress(QStringLiteral("192.0.2.10")), QHostAddress(QStringLiteral("2001:db8::10"))}));
		QCOMPARE(certificate.subjectCommonName(), QStringLiteral("pc01"));

		// EKU serverAuth, end entity, 10 years
		QVERIFY(certificate.hasExtendedKeyUsage(Certificate::ExtendedKeyUsage::ServerAuth));
		QVERIFY(certificate.isCa() == false);
		QCOMPARE(certificate.notBefore(), m_now.addSecs(-5 * 60));
		QCOMPARE(certificate.notAfter(), m_now.addDays(TlsDefaultHostCertificate::ValidityDays));
		QCOMPARE(TlsDefaultHostCertificate::ValidityDays, 3650);

		verifyLoadable();

		// logged once that the certificate is self-signed and unpinned, with its fingerprint
		QCOMPARE(countLogMessages(QStringLiteral("self-signed, unpinned")), 1);
		QCOMPARE(countLogMessages(certificate.spkiFingerprint()), 1);
		verifyNoKeyMaterialLogged();

#if !defined(Q_OS_WIN)
		// public certificate 0644, created directories 0755
		const auto publicReadable = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser |
			QFile::ReadGroup | QFile::ReadOther;
		QCOMPARE(QFileInfo(certificatePath()).permissions(), publicReadable);
		const auto directoryPermissions = publicReadable | QFile::ExeOwner | QFile::ExeUser | QFile::ExeGroup | QFile::ExeOther;
		QCOMPARE(QFileInfo(QFileInfo(certificatePath()).absolutePath()).permissions(), directoryPermissions);
		QCOMPARE(QFileInfo(m_directory->filePath(QStringLiteral("lib/veyon"))).permissions(), directoryPermissions);
#endif

		// no temporary files left behind
		QCOMPARE(QDir(QFileInfo(certificatePath()).absolutePath()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot),
				 QStringList{QStringLiteral("host-cert.pem")});
	}

	// every start: no new key or certificate, one log line
	void idempotentAcrossRestarts()
	{
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		const auto pem = certificateFileContent();
		const auto keyDer = storedKeyDer();
		const auto writeCount = m_secrets.m_writeCount;
		const auto modified = QFileInfo(certificatePath()).lastModified();

		for (int start = 0; start < 3; ++start)
		{
			m_logMessages.clear();
			QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now.addDays(start * 100)),
					 Result::Usable);
			QCOMPARE(countLogMessages(QStringLiteral("self-signed, unpinned")), 1);
		}

		// other names/addresses later do not cause a new certificate
		auto otherIdentity = m_hostIdentity;
		otherIdentity.ipAddresses = {QHostAddress(QStringLiteral("198.51.100.7"))};
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, otherIdentity, m_now), Result::Usable);

		QCOMPARE(certificateFileContent(), pem);
		QCOMPARE(storedKeyDer(), keyDer);
		QCOMPARE(m_secrets.m_writeCount, writeCount);
		QCOMPARE(QFileInfo(certificatePath()).lastModified(), modified);
	}

	// never renewed: an expired (or not yet valid) self-signed certificate stays, its pin stays valid
	void neverRenewed()
	{
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		const auto pem = certificateFileContent();

		const auto afterExpiry = m_now.addDays(TlsDefaultHostCertificate::ValidityDays + 1);
		QCOMPARE(TlsHostCredentials::status(*m_configuration, afterExpiry).error, TlsHostCredentials::Error::Expired);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, afterExpiry), Result::Usable);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now.addDays(-1)), Result::Usable);
		QCOMPARE(certificateFileContent(), pem);
	}

	void disabled()
	{
		m_configuration->setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Disabled);
		QVERIFY(QFileInfo::exists(certificatePath()) == false);
		QVERIFY(m_secrets.secretKeys().isEmpty());

		// an invalid mode counts as Required (fail closed), which needs a certificate
		m_configuration->setValue(QStringLiteral("ServerMode"), QStringLiteral("Disabledd"), QStringLiteral("TLS"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);

		m_configuration->setTlsServerMode(VeyonCore::TlsServerMode::Required);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
	}

	// unusable credentials are replaced; an existing EC P-256 key is kept (pin stays valid)
	void unusableCredentialsReplaced_data()
	{
		QTest::addColumn<QString>("situation");
		QTest::addColumn<bool>("keyKept");
		QTest::addColumn<KeyAlgorithm>("algorithm");

		for (const auto algorithm : {KeyAlgorithm::EcP256, KeyAlgorithm::Rsa})
		{
			const auto suffix = algorithm == KeyAlgorithm::Rsa ? " (RSA key)" : "";
			QTest::addRow("no certificate, valid key%s", suffix) << QStringLiteral("no-certificate") << true << algorithm;
			QTest::addRow("empty certificate file%s", suffix) << QStringLiteral("empty-certificate") << true << algorithm;
			QTest::addRow("garbage certificate%s", suffix) << QStringLiteral("garbage-certificate") << true << algorithm;
			QTest::addRow("garbage before the certificate%s", suffix) << QStringLiteral("garbage-first") << true << algorithm;
			QTest::addRow("self-signed certificate of another key%s", suffix) << QStringLiteral("key-mismatch") << true << algorithm;
		}
		QTest::newRow("self-signed certificate, no key") << QStringLiteral("no-key") << false << KeyAlgorithm::EcP256;
		QTest::newRow("self-signed certificate, garbage key") << QStringLiteral("garbage-key") << false << KeyAlgorithm::EcP256;
		QTest::newRow("self-signed certificate, Ed25519 key") << QStringLiteral("ed25519-key") << false << KeyAlgorithm::EcP256;
	}

	void unusableCredentialsReplaced()
	{
		QFETCH(QString, situation);
		QFETCH(bool, keyKept);
		QFETCH(KeyAlgorithm, algorithm);

		const auto key = TlsTestHostCredentials::generateKey(algorithm);
		const auto otherKey = TlsTestHostCredentials::generateKey();
		const auto ownCertificate = TlsTestHostCredentials::createCertificate(key, m_now);
		const auto otherCertificate = TlsTestHostCredentials::createCertificate(otherKey, m_now);

		storeKey(key);
		if (situation == QLatin1String("empty-certificate"))
		{
			writeCertificateFile({});
		}
		else if (situation == QLatin1String("garbage-certificate"))
		{
			writeCertificateFile(QByteArrayLiteral("-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n"));
		}
		else if (situation == QLatin1String("garbage-first"))
		{
			writeCertificateFile(QByteArrayLiteral("-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n") +
								 otherCertificate.toPem());
		}
		else if (situation == QLatin1String("key-mismatch"))
		{
			writeCertificateFile(otherCertificate.toPem());
		}
		else if (situation != QLatin1String("no-certificate"))
		{
			writeCertificateFile(ownCertificate.toPem());
			if (situation == QLatin1String("no-key"))
			{
				QVERIFY(m_secrets.removeSecret(TlsHostCredentials::PrivateKeySecret));
			}
			else if (situation == QLatin1String("garbage-key"))
			{
				QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, SecureBuffer::fromByteArray(QByteArrayLiteral("garbage"))));
			}
			else if (situation == QLatin1String("ed25519-key"))
			{
				storeKey(TlsTestHostCredentials::generateKey(KeyAlgorithm::Ed25519));
			}
		}
		QVERIFY(TlsHostCredentials::isUsable(TlsHostCredentials::status(*m_configuration, m_now).error) == false);

		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);

		const auto certificate = installedCertificate();
		QVERIFY(certificate.isSelfSigned());
		QCOMPARE(certificate.publicKey() == key.publicKey(), keyKept);
		QVERIFY(certificate.publicKey() != otherKey.publicKey());
		const auto storedKey = PrivateKey::fromPkcs8Der(SecureBuffer::fromByteArray(storedKeyDer()));
		QVERIFY(storedKey.has_value());
		QCOMPARE(storedKey->algorithm(), keyKept ? algorithm : KeyAlgorithm::EcP256);
		QCOMPARE(storedKey->publicKey(), certificate.publicKey());
		verifyLoadable();
		verifyNoKeyMaterialLogged();

		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
	}

	// a CA-issued certificate is never replaced, also when it is unusable (enrollment client's job)
	void caIssuedCertificateKept()
	{
		const auto key = TlsTestHostCredentials::generateKey();
		const auto leaf = TlsTestHostCredentials::createCertificate(key, m_now, -60, 86400, &m_caKey,
																	m_caCertificate.subjectCommonName());
		const auto expiredLeaf = TlsTestHostCredentials::createCertificate(key, m_now, -10 * 86400, -60, &m_caKey,
																		   m_caCertificate.subjectCommonName());

		// usable chain and expired leaf with matching key: kept as usable
		storeKey(key);
		writeCertificateFile(leaf.toPem() + m_caCertificate.toPem());
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
		writeCertificateFile(expiredLeaf.toPem());
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
		QCOMPARE(countLogMessages(QStringLiteral("self-signed")), 0);

		// key lost or replaced: certificate and key stay untouched
		const auto expectedPem = leaf.toPem();
		writeCertificateFile(expectedPem);
		QVERIFY(m_secrets.removeSecret(TlsHostCredentials::PrivateKeySecret));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::KeptCaIssued);
		QCOMPARE(certificateFileContent(), expectedPem);
		QVERIFY(m_secrets.secretKeys().isEmpty());

		const auto otherKey = TlsTestHostCredentials::generateKey();
		storeKey(otherKey);
		const auto otherKeyDer = storedKeyDer();
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::KeptCaIssued);
		QCOMPARE(certificateFileContent(), expectedPem);
		QCOMPARE(storedKeyDer(), otherKeyDer);

		// a CA that uses the host's name as its own: still CA-issued
		const auto sameNameLeaf = TlsTestHostCredentials::createCertificate(key, m_now, -60, 86400, &m_caKey,
																			leaf.subjectCommonName());
		QCOMPARE(sameNameLeaf.issuer(), sameNameLeaf.subject());
		writeCertificateFile(sameNameLeaf.toPem());
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::KeptCaIssued);
		QCOMPARE(certificateFileContent(), sameNameLeaf.toPem());
	}

	// files that may hold a CA-issued certificate are never replaced (review R4)
	void possiblyCaIssuedFilesKept()
	{
		const auto key = TlsTestHostCredentials::generateKey();
		const auto otherKey = TlsTestHostCredentials::generateKey();
		storeKey(otherKey);
		const auto leaf = TlsTestHostCredentials::createCertificate(key, m_now, -60, 86400, &m_caKey,
																	m_caCertificate.subjectCommonName());
		const auto selfSigned = TlsTestHostCredentials::createCertificate(key, m_now);

		// CA-issued leaf followed by a damaged block, by more than Certificate::MaximumChainLength
		// certificates, or with an unknown PEM header in the second block
		QByteArray longChain = leaf.toPem();
		for (int i = 0; i < Certificate::MaximumChainLength; ++i)
		{
			longChain += m_caCertificate.toPem();
		}
		auto headerChain = m_caCertificate.toPem();
		headerChain.insert(headerChain.indexOf('\n') + 1, "Proc-Type: 4,ENCRYPTED\n\n");
		for (const auto& pem : QByteArrayList{leaf.toPem() + QByteArrayLiteral("-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n"),
											  longChain, leaf.toPem() + headerChain})
		{
			writeCertificateFile(pem);
			QCOMPARE(TlsHostCredentials::status(*m_configuration, m_now).kind, Kind::CaIssued);
			QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::KeptCaIssued);
			QCOMPARE(certificateFileContent(), pem);
		}

		// a self-signed leaf followed by garbage counts as CA-issued as well (can't tell)
		const QByteArray selfSignedWithGarbage = selfSigned.toPem() + QByteArrayLiteral("-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n");
		writeCertificateFile(selfSignedWithGarbage);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::KeptCaIssued);

		// oversized: not read at all
		const QByteArray huge = leaf.toPem() + QByteArray(Certificate::MaximumPemSize, ' ');
		writeCertificateFile(huge);
		QCOMPARE(TlsHostCredentials::status(*m_configuration, m_now).fileState, TlsHostCredentials::FileState::Oversized);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QCOMPARE(certificateFileContent(), huge);

#if !defined(Q_OS_WIN)
		// unreadable
		if (geteuid() != 0)
		{
			writeCertificateFile(selfSigned.toPem());
			QVERIFY(QFile::setPermissions(certificatePath(), QFile::WriteOwner));
			QCOMPARE(TlsHostCredentials::status(*m_configuration, m_now).fileState, TlsHostCredentials::FileState::Unreadable);
			QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
			QVERIFY(QFile::setPermissions(certificatePath(), QFile::ReadOwner | QFile::WriteOwner));
			QCOMPARE(certificateFileContent(), selfSigned.toPem());
		}
#endif

		QCOMPARE(PrivateKey::fromPkcs8Der(SecureBuffer::fromByteArray(storedKeyDer()))->publicKey(), otherKey.publicKey());
	}

	// a host key that exists but can't be read is never replaced (review R2)
	void unreadableHostKeyKept()
	{
		const auto key = TlsTestHostCredentials::generateKey();
		storeKey(key);
		const auto keyDer = storedKeyDer();
		writeCertificateFile(QByteArrayLiteral("garbage"));

		m_secrets.m_failReads = true;
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QCOMPARE(countLogMessages(QStringLiteral("exists but can't be read")), 1);
		QCOMPARE(certificateFileContent(), QByteArrayLiteral("garbage"));

		// existence can't be determined either
		m_secrets.m_existenceUnknown = true;
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QCOMPARE(certificateFileContent(), QByteArrayLiteral("garbage"));

		// readable again: the certificate is created for the existing key
		m_secrets.m_failReads = false;
		m_secrets.m_existenceUnknown = false;
		QCOMPARE(storedKeyDer(), keyDer);
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		QCOMPARE(installedCertificate().publicKey(), key.publicKey());
		QCOMPARE(storedKeyDer(), keyDer);
	}

	// with a trust anchor the enrollment client provisions the host (06-pki.md §10)
	void trustAnchorConfigured()
	{
		m_configuration->setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::TrustAnchorConfigured);
		QVERIFY(QFileInfo::exists(certificatePath()) == false);
		QVERIFY(m_secrets.secretKeys().isEmpty());
		QCOMPARE(countLogMessages(QStringLiteral("set but invalid")), 0);

		// also an invalid one (masters fail closed with it as well)
		m_configuration->setTlsCaCertificate(QStringLiteral("garbage"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::TrustAnchorConfigured);
		QCOMPARE(countLogMessages(QStringLiteral("set but invalid")), 1);

		// an existing self-signed certificate stays usable until the enrollment client replaces it
		m_configuration->setTlsCaCertificate({});
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		m_configuration->setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
	}

	void secretStoreUnavailable()
	{
		SecretStore::setTestBackend(&m_secrets, VeyonCore::InitializationFlags());
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(QFileInfo::exists(certificatePath()) == false);
	}

	// key not stored: certificate without key, created again at the next start
	void keyStoreFailure()
	{
		m_secrets.m_failWrites = true;
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(m_secrets.secretKeys().isEmpty());
		QVERIFY(TlsHostCredentials::load(*m_configuration, m_now).has_value() == false);

		m_secrets.m_failWrites = false;
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		verifyLoadable();
	}

	// TLS/HostCertificateFile only if the service can write it safely; nothing changes otherwise
	void unwritableCertificateFile()
	{
		m_configuration->setTlsHostCertificateFile(QStringLiteral("relative/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(m_secrets.secretKeys().isEmpty());

#if !defined(Q_OS_WIN)
		const auto sharedDirectory = m_directory->filePath(QStringLiteral("shared"));
		QVERIFY(QDir().mkpath(sharedDirectory));
		QVERIFY(QFile::setPermissions(sharedDirectory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther));
		m_configuration->setTlsHostCertificateFile(sharedDirectory + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(QFileInfo::exists(sharedDirectory + QStringLiteral("/host-cert.pem")) == false);
		QVERIFY(m_secrets.secretKeys().isEmpty());
		QCOMPARE(countLogMessages(QStringLiteral("writable by other users")), 1);

		// symbolic links in trusted directories are followed (macOS: /var -> /private/var), the file
		// is written to the resolved place; never a link at the file itself, never one in an
		// untrusted directory
		const auto targetDirectory = m_directory->filePath(QStringLiteral("target"));
		QVERIFY(QDir().mkpath(targetDirectory));
		QVERIFY(QFile::setPermissions(targetDirectory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser));
		const auto linkedDirectory = m_directory->filePath(QStringLiteral("linked"));
		QVERIFY(QFile::link(targetDirectory, linkedDirectory));
		m_configuration->setTlsHostCertificateFile(linkedDirectory + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		QVERIFY(QFileInfo(targetDirectory + QStringLiteral("/host-cert.pem")).isFile());
		QVERIFY(QFile::remove(targetDirectory + QStringLiteral("/host-cert.pem")));
		m_secrets.clear();

		// relative link with "..", link loop
		const auto relativeLink = m_directory->filePath(QStringLiteral("relative"));
		QVERIFY(QFile::link(QStringLiteral("target/../target"), relativeLink));
		m_configuration->setTlsHostCertificateFile(relativeLink + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		QVERIFY(QFileInfo(targetDirectory + QStringLiteral("/host-cert.pem")).isFile());
		QVERIFY(QFile::remove(targetDirectory + QStringLiteral("/host-cert.pem")));
		m_secrets.clear();

		const auto loop = m_directory->filePath(QStringLiteral("loop"));
		QVERIFY(QFile::link(loop, loop));
		m_configuration->setTlsHostCertificateFile(loop + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QCOMPARE(countLogMessages(QStringLiteral("too many symbolic links")), 1);

		// a link inside a directory others can write to: that directory is refused
		QVERIFY(QFile::link(targetDirectory, sharedDirectory + QStringLiteral("/linked")));
		m_configuration->setTlsHostCertificateFile(sharedDirectory + QStringLiteral("/linked/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(QDir(targetDirectory).isEmpty());

		const auto otherFile = m_directory->filePath(QStringLiteral("other.pem"));
		QVERIFY(QFile::link(otherFile, targetDirectory + QStringLiteral("/host-cert.pem")));
		m_configuration->setTlsHostCertificateFile(targetDirectory + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(QFileInfo::exists(otherFile) == false);
		QVERIFY(m_secrets.secretKeys().isEmpty());

		// a file where a directory is expected
		const auto fileInsteadOfDirectory = m_directory->filePath(QStringLiteral("file"));
		QVERIFY(QFile(fileInsteadOfDirectory).open(QFile::WriteOnly));
		m_configuration->setTlsHostCertificateFile(fileInsteadOfDirectory + QStringLiteral("/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
		QVERIFY(m_secrets.secretKeys().isEmpty());

		if (geteuid() != 0)
		{
			const auto readOnlyDirectory = m_directory->filePath(QStringLiteral("read-only"));
			QVERIFY(QDir().mkpath(readOnlyDirectory));
			QVERIFY(QFile::setPermissions(readOnlyDirectory, QFile::ReadOwner | QFile::ExeOwner | QFile::ReadUser | QFile::ExeUser));
			m_configuration->setTlsHostCertificateFile(readOnlyDirectory + QStringLiteral("/host-cert.pem"));
			QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Failed);
			QVERIFY(m_secrets.secretKeys().isEmpty());
			QVERIFY(QFile::setPermissions(readOnlyDirectory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser));
		}
#endif
	}

#if !defined(Q_OS_WIN)
	// directories 0755 and file 0644 regardless of the umask
	void umaskIndependence_data()
	{
		QTest::addColumn<int>("mask");
		QTest::newRow("restrictive") << 0077;
		QTest::newRow("group-writable") << 0002;
		QTest::newRow("none") << 0;
	}

	void umaskIndependence()
	{
		QFETCH(int, mask);
		const auto previousUmask = umask(mode_t(mask));
		const auto result = TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now);
		umask(previousUmask);
		QCOMPARE(result, Result::Created);

		const auto filePermissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser |
			QFile::ReadGroup | QFile::ReadOther;
		const auto directoryPermissions = filePermissions | QFile::ExeOwner | QFile::ExeUser | QFile::ExeGroup | QFile::ExeOther;
		QCOMPARE(QFileInfo(certificatePath()).permissions(), filePermissions);
		QCOMPARE(QFileInfo(QFileInfo(certificatePath()).absolutePath()).permissions(), directoryPermissions);
		QCOMPARE(QFileInfo(m_directory->filePath(QStringLiteral("lib"))).permissions(), directoryPermissions);
	}
#endif

#if !defined(Q_OS_WIN)
	// the tests and the service work below a symbolically linked directory (macOS: /var/folders is
	// /private/var/folders, TMPDIR may be a link)
	void symbolicallyLinkedAncestor()
	{
		const auto realDirectory = m_directory->filePath(QStringLiteral("real"));
		QVERIFY(QDir().mkpath(realDirectory));
		QVERIFY(QFile::setPermissions(realDirectory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser));
		const auto alias = m_directory->filePath(QStringLiteral("alias"));
		QVERIFY(QFile::link(realDirectory, alias));

		m_configuration->setTlsHostCertificateFile(alias + QStringLiteral("/lib/veyon/tls/host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		QVERIFY(QFileInfo(realDirectory + QStringLiteral("/lib/veyon/tls/host-cert.pem")).isFile());
		verifyLoadable();
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
	}
#endif

	// atomic replacement: never a partially written file, an existing file is replaced as a whole
	void atomicReplacement()
	{
		writeCertificateFile(QByteArray(4096, 'x'));
#if !defined(Q_OS_WIN)
		// permissions of an old file are not inherited
		QVERIFY(QFile::setPermissions(certificatePath(), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser | QFile::ReadOther | QFile::WriteOther));
#endif
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		const auto pem = certificateFileContent();
		QCOMPARE(pem, installedCertificate().toPem());
		QVERIFY(pem.startsWith("-----BEGIN CERTIFICATE-----"));
		QVERIFY(pem.contains(QByteArray(16, 'x')) == false);
#if !defined(Q_OS_WIN)
		QVERIFY(QFileInfo(certificatePath()).permissions().testFlag(QFile::WriteOther) == false);
#endif
		QCOMPARE(QDir(QFileInfo(certificatePath()).absolutePath()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot),
				 QStringList{QStringLiteral("host-cert.pem")});
	}

	// "unpinned" unless this computer's configuration pins its own key
	void pinnedInConfiguration()
	{
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		const auto fingerprint = installedCertificate().spkiFingerprint();

		m_configuration->setTlsPinnedFingerprints({QStringLiteral("pc02.school.example=sha256:") + QString(64, QLatin1Char('0')),
												   QStringLiteral("pc01.school.example=sha256:") + fingerprint.mid(7).toUpper()});
		m_logMessages.clear();
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
		QCOMPARE(countLogMessages(QStringLiteral("unpinned")), 0);
		QCOMPARE(countLogMessages(QStringLiteral("pinned in this computer's TLS/PinnedFingerprints")), 1);

		// a bare entry is no pin (05-tls.md §5.1)
		m_configuration->setTlsPinnedFingerprints({fingerprint});
		m_logMessages.clear();
		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Usable);
		QCOMPARE(countLogMessages(QStringLiteral("self-signed, unpinned")), 1);
	}

	// a TLS 1.3 handshake with the created credentials as the session server does it (05-tls.md
	// §1.3); the client sees the certificate whose SPKI pin the service logged
	void tlsHandshake()
	{
		if (VeyonCore::isTlsAvailable() == false)
		{
			QSKIP("Qt OpenSSL TLS backend not available");
		}

		QCOMPARE(TlsDefaultHostCertificate::provision(*m_configuration, m_hostIdentity, m_now), Result::Created);
		const auto loaded = TlsHostCredentials::load(*m_configuration);
		QVERIFY(loaded.has_value());
		const auto credentials = TlsHostCredentials::fromEncoded(*loaded);
		QVERIFY(credentials.has_value());

		DescriptorServer server;
		QVERIFY(server.listen(QHostAddress::LocalHost));

		QSslSocket client;
		auto clientConfiguration = client.sslConfiguration();
		clientConfiguration.setProtocol(QSsl::TlsV1_3OrLater);
		clientConfiguration.setPeerVerifyMode(QSslSocket::VerifyNone);
		client.setSslConfiguration(clientConfiguration);
		client.connectToHostEncrypted(QStringLiteral("127.0.0.1"), server.serverPort());

		QTRY_VERIFY_WITH_TIMEOUT(server.m_socketDescriptor >= 0, 5000);
		QSslSocket serverSocket;
		auto serverConfiguration = serverSocket.sslConfiguration();
		serverConfiguration.setProtocol(QSsl::TlsV1_3OrLater);
		serverConfiguration.setLocalCertificateChain(credentials->certificateChain());
		serverConfiguration.setPrivateKey(credentials->privateKey());
		serverConfiguration.setPeerVerifyMode(QSslSocket::VerifyNone);
		serverSocket.setSslConfiguration(serverConfiguration);
		QVERIFY(serverSocket.setSocketDescriptor(server.m_socketDescriptor));
		serverSocket.startServerEncryption();

		QTRY_VERIFY_WITH_TIMEOUT(client.isEncrypted() && serverSocket.isEncrypted(), 10000);
		const auto peerCertificate = Certificate::fromDer(client.peerCertificate().toDer());
		QVERIFY(peerCertificate.has_value());
		QCOMPARE(peerCertificate->spkiFingerprint(), installedCertificate().spkiFingerprint());
		QCOMPARE(client.sessionProtocol(), QSsl::TlsV1_3);
	}

	void subjectAlternativeNames()
	{
		const auto key = TlsTestHostCredentials::generateKey();

		// underscores (Windows computer names) are kept, addresses capped
		TlsDefaultHostCertificate::HostIdentity identity;
		identity.hostName = QStringLiteral("PC_01");
		identity.fullyQualifiedDomainName = QStringLiteral("pc_01.school.example");
		for (int i = 1; i <= 40; ++i)
		{
			identity.ipAddresses.append(QHostAddress(QStringLiteral("10.0.0.%1").arg(i)));
		}
		auto certificate = TlsDefaultHostCertificate::createCertificate(key, identity, m_now);
		QVERIFY(certificate.has_value());
		QCOMPARE(certificate->dnsNames(), QStringList({QStringLiteral("pc_01"), QStringLiteral("pc_01.school.example")}));
		QCOMPARE(certificate->ipAddresses().size(), Veyon::Crypto::SelfSignedCertificate::MaximumSubjectAlternativeNames - 2);
		QCOMPARE(certificate->subjectCommonName(), QStringLiteral("pc_01"));
		QCOMPARE(countLogMessages(QStringLiteral("too many addresses")), 1);

		// internationalised names in their ACE form, invalid names skipped, CN fallback
		identity = {};
		identity.hostName = QStringLiteral("Bücher");
		identity.fullyQualifiedDomainName = QStringLiteral("a b.example");
		certificate = TlsDefaultHostCertificate::createCertificate(key, identity, m_now);
		QVERIFY(certificate.has_value());
		QCOMPARE(certificate->dnsNames(), QStringList{QStringLiteral("xn--bcher-kva")});
		identity.hostName = QString(70, QLatin1Char('a'));
		certificate = TlsDefaultHostCertificate::createCertificate(key, identity, m_now);
		QVERIFY(certificate.has_value());
		QVERIFY(certificate->dnsNames().isEmpty());
		QCOMPARE(certificate->subjectCommonName(), QStringLiteral("Veyon host"));

		// no names and no addresses (e.g. offline at the first start): still a certificate (pins
		// identify the key)
		certificate = TlsDefaultHostCertificate::createCertificate(key, {}, m_now);
		QVERIFY(certificate.has_value());
		QVERIFY(certificate->dnsNames().isEmpty() && certificate->ipAddresses().isEmpty());

		// host name equal to the FQDN
		identity = {};
		identity.hostName = QStringLiteral("pc01.school.example");
		identity.fullyQualifiedDomainName = QStringLiteral("pc01.school.example");
		certificate = TlsDefaultHostCertificate::createCertificate(key, identity, m_now);
		QVERIFY(certificate.has_value());
		QCOMPARE(certificate->dnsNames(), QStringList{QStringLiteral("pc01.school.example")});

		// the current identity of this machine is usable
		const auto currentIdentity = TlsDefaultHostCertificate::currentHostIdentity();
		QVERIFY(currentIdentity.hostName.isEmpty() == false);
		QVERIFY(TlsDefaultHostCertificate::createCertificate(key, currentIdentity, m_now).has_value());
	}
};

QStringList* TlsDefaultHostCertificateTest::s_logMessages = nullptr;


QTEST_GUILESS_MAIN(TlsDefaultHostCertificateTest)
#include "TlsDefaultHostCertificateTest.moc"
