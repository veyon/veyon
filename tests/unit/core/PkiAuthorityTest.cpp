// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QTemporaryDir>
#include <QtTest>

#include "Aead.h"
#include "MemorySecretStorage.h"
#include "PasswordKdf.h"
#include "PkiAuthority.h"
#include "PkiEnrollmentToken.h"
#include "SecretExport.h"
#include "SecretStore.h"

#if defined(Q_OS_UNIX)
#include "UnixSecretStorage.h"

#include <unistd.h>
#endif

#include <map>
#include <thread>

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SecureBuffer;
using IssueKind = PkiAuthority::IssueKind;
using State = PkiIssueLogEntry::State;

static constexpr auto Passphrase = "correct horse battery staple";
static constexpr qint64 Day = 24 * 60 * 60;


class PkiAuthorityTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QDateTime m_now;

	PkiAuthority authority()
	{
		return PkiAuthority([this]() { return m_now; });
	}

	static CertificateRequest request(const QString& commonName = QStringLiteral("claimed.example"),
									  KeyAlgorithm algorithm = KeyAlgorithm::EcP256)
	{
		const auto key = PrivateKey::generate(algorithm);
		const auto request = key.has_value() ? CertificateRequest::create(*key, commonName) : std::nullopt;
		return request.value_or(CertificateRequest{});
	}

	static PkiAuthority::IssueRequest issueRequest(IssueKind kind, const QStringList& dnsNames,
												   const QList<QHostAddress>& ipAddresses = {})
	{
		PkiAuthority::IssueRequest issueRequest;
		issueRequest.kind = kind;
		issueRequest.request = request();
		issueRequest.dnsNames = dnsNames;
		issueRequest.ipAddresses = ipAddresses;
		issueRequest.sourceAddress = QHostAddress(QStringLiteral("10.0.0.5"));
		issueRequest.approver = QStringLiteral("auto");
		return issueRequest;
	}

	std::optional<PkiAuthority::IssueResult> issueNew(const QString& name)
	{
		auto pki = authority();
		return pki.issue(issueRequest(IssueKind::New, {name}));
	}

	void setupCa()
	{
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("Test School"), QStringLiteral("Test Org")}).has_value());
	}

	PkiIssueLog storedLog()
	{
		const auto log = PkiIssueLog::parse(m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret)));
		return log.value_or(PkiIssueLog{});
	}

	static QJsonObject validLogEntry()
	{
		return QJsonObject{
			{QStringLiteral("sequence"), 1},
			{QStringLiteral("serial"), QStringLiteral("1a2b3c")},
			{QStringLiteral("issuer"), QString(64, QLatin1Char('a'))},
			{QStringLiteral("commonName"), QStringLiteral("pc01.school.example")},
			{QStringLiteral("dnsNames"), QJsonArray{QStringLiteral("pc01.school.example")}},
			{QStringLiteral("ipAddresses"), QJsonArray{QStringLiteral("10.0.0.5")}},
			{QStringLiteral("spki"), QString(64, QLatin1Char('b'))},
			{QStringLiteral("notBefore"), 1765000000},
			{QStringLiteral("notAfter"), 1828000000},
			{QStringLiteral("issuedAt"), 1765000300},
			{QStringLiteral("state"), QStringLiteral("issued")},
			{QStringLiteral("stateChangedAt"), 1765000300},
			{QStringLiteral("approver"), QStringLiteral("auto")},
			{QStringLiteral("nameSource"), QStringLiteral("directory")},
			{QStringLiteral("sourceAddress"), QStringLiteral("10.0.0.5")},
		};
	}

	static QByteArray logJson(const QJsonArray& entries)
	{
		return QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("entries"), entries}}).toJson();
	}

	// a SecretExport document built independently of SecretExport (format KAT): fixed salt and
	// nonce, small scrypt parameters, associated data "<kind> v1 scrypt N=1024 r=8 p=1"
	static QJsonObject handMadeDocument(const QString& kind, const QJsonObject& secrets)
	{
		const auto salt = QByteArray::fromHex("000102030405060708090a0b0c0d0e0f");
		const auto nonce = QByteArray::fromHex("a0a1a2a3a4a5a6a7a8a9aaab");
		Veyon::Crypto::PasswordKdf::ScryptParameters parameters;
		parameters.cost = 1024;
		parameters.blockSize = 8;
		parameters.parallelism = 1;
		const auto key = Veyon::Crypto::PasswordKdf::scrypt(QByteArray(Passphrase), salt, parameters,
															Veyon::Crypto::Aead::KeySize);
		const auto plaintext = SecureBuffer::fromByteArray(QJsonDocument(QJsonObject{{QStringLiteral("secrets"), secrets}})
															   .toJson(QJsonDocument::Compact));
		const auto associatedData = QStringLiteral("%1 v1 scrypt N=1024 r=8 p=1").arg(kind).toLatin1();
		const auto ciphertext = key.has_value() ? Veyon::Crypto::Aead::seal(Veyon::Crypto::Aead::Algorithm::Aes256Gcm, *key,
																			nonce, plaintext, associatedData) :
												  std::nullopt;
		return QJsonObject{
			{QStringLiteral("v"), 1},
			{QStringLiteral("kind"), kind},
			{QStringLiteral("kdf"), QStringLiteral("scrypt")},
			{QStringLiteral("kdfParams"), QJsonObject{{QStringLiteral("N"), 1024}, {QStringLiteral("r"), 8}, {QStringLiteral("p"), 1}}},
			{QStringLiteral("salt"), QString::fromLatin1(salt.toBase64())},
			{QStringLiteral("nonce"), QString::fromLatin1(nonce.toBase64())},
			{QStringLiteral("ct"), QString::fromLatin1(ciphertext.value_or(QByteArray{}).toBase64())},
		};
	}

private Q_SLOTS:
	void init()
	{
		m_storage.m_secrets.clear();
		m_storage.m_unreadable.clear();
		m_storage.m_failWrites = false;
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);
		m_now = QDateTime::fromString(QStringLiteral("2027-03-01T08:00:00Z"), Qt::ISODate);
	}

	void cleanup()
	{
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// 06-pki.md §11.1
	void createCa()
	{
		auto pki = authority();
		QVERIFY(PkiAuthority::isCaHost() == false);

		const auto caCertificate = pki.createCa({QStringLiteral("Test School"), QStringLiteral("Test Org")});
		QVERIFY(caCertificate.has_value());
		QVERIFY(PkiAuthority::isCaHost() == true);

		QCOMPARE(caCertificate->subjectCommonName(), QStringLiteral("Veyon CA Test School"));
		QVERIFY(caCertificate->subject().contains(QStringLiteral("O=Test Org")));
		QVERIFY(caCertificate->isCa());
		QCOMPARE(caCertificate->pathLengthConstraint(), 0);
		QVERIFY(caCertificate->hasKeyUsage(Certificate::KeyUsage::KeyCertSign));
		QVERIFY(caCertificate->hasKeyUsage(Certificate::KeyUsage::CrlSign));
		QVERIFY(caCertificate->hasKeyUsage(Certificate::KeyUsage::DigitalSignature) == false);
		QVERIFY(caCertificate->isSelfSigned());
		QCOMPARE(caCertificate->publicKey().algorithm(), KeyAlgorithm::EcP256);
		QCOMPARE(caCertificate->notBefore(), m_now.addSecs(-5 * 60));
		QCOMPARE(caCertificate->notAfter(), m_now.addDays(3650));

		const auto caKey = PrivateKey::fromPkcs8Der(m_storage.value(QLatin1String(PkiAuthority::CaKeySecret)));
		QVERIFY(caKey.has_value());
		QVERIFY(caKey->publicKey() == caCertificate->publicKey());
		const auto tokenKey = PrivateKey::fromPkcs8Der(m_storage.value(QLatin1String(PkiAuthority::TokenSigningKeySecret)));
		QVERIFY(tokenKey.has_value());
		QCOMPARE(tokenKey->algorithm(), KeyAlgorithm::Ed25519);

		QVERIFY(pki.caCertificate() == caCertificate);

		// never a second CA
		QVERIFY(pki.createCa({QStringLiteral("Other"), {}}).has_value() == false);
		QVERIFY(pki.caCertificate() == caCertificate);
	}

	// trust setup wizard / `tls ca create` (09-ui.md §3): backup made and verified before the CA is
	// stored, nothing stored before createCa(prepared)
	void preparedCa()
	{
		auto pki = authority();
		QVERIFY(pki.prepareCa({QStringLiteral(" "), {}}).has_value() == false);

		const auto prepared = pki.prepareCa({QStringLiteral("Test School"), QStringLiteral("Test Org")});
		QVERIFY(prepared.has_value());
		QVERIFY(m_storage.m_secrets.empty());
		QCOMPARE(prepared->certificate.subjectCommonName(), QStringLiteral("Veyon CA Test School"));
		QVERIFY(prepared->certificate.isCa());
		QVERIFY(prepared->certificate.publicKey() == prepared->key.publicKey());

		QVERIFY(pki.exportCaBackup(*prepared, QByteArray("short")).has_value() == false);
		const auto backup = pki.exportCaBackup(*prepared, QByteArray(Passphrase));
		QVERIFY(backup.has_value());
		QVERIFY(m_storage.m_secrets.empty());
		QVERIFY(pki.verifyCaBackup(*prepared, *backup, QByteArray(Passphrase)));
		QVERIFY(pki.verifyCaBackup(*prepared, *backup, QByteArray("wrong passphrase!")) == false);
		const auto other = pki.prepareCa({QStringLiteral("Other"), {}});
		QVERIFY(other.has_value());
		QVERIFY(pki.verifyCaBackup(*other, *backup, QByteArray(Passphrase)) == false);
		QVERIFY(m_storage.m_secrets.empty());

		m_now = m_now.addSecs(30);
		const auto caCertificate = pki.createCa(*prepared, m_now.toSecsSinceEpoch(), PkiState::Policy::Approve);
		QVERIFY(caCertificate.has_value());
		QVERIFY(*caCertificate == prepared->certificate);
		QVERIFY(PkiAuthority::isCaHost() == true);
		QVERIFY(pki.caCertificate() == caCertificate);
		QCOMPARE(pki.state()->caBackupVerifiedAt, m_now.toSecsSinceEpoch());
		QCOMPARE(pki.state()->policy, PkiState::Policy::Approve);
		QVERIFY(storedLog().isEmpty());

		// the backup restores exactly this CA
		QVERIFY(pki.verifyCaBackup(*backup, QByteArray(Passphrase)));

		// never a second CA, also not the same one again
		QVERIFY(pki.createCa(*other, 0, PkiState::Policy::Auto).has_value() == false);
		QVERIFY(pki.createCa(*prepared, 0, PkiState::Policy::Auto).has_value() == false);
		QVERIFY(pki.caCertificate() == caCertificate);
	}

	void preparedCaRejectsInvalidMaterial()
	{
		auto pki = authority();
		auto prepared = pki.prepareCa({QStringLiteral("School"), {}});
		QVERIFY(prepared.has_value());
		QVERIFY(pki.createCa(*prepared, -1, PkiState::Policy::Auto).has_value() == false);

		// key not matching the certificate
		auto otherKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(otherKey.has_value());
		PkiAuthority::PreparedCa mismatch{std::move(*otherKey), prepared->certificate};
		QVERIFY(pki.createCa(mismatch, 0, PkiState::Policy::Auto).has_value() == false);
		QVERIFY(m_storage.m_secrets.empty());

		// write failure: no CA
		m_storage.m_failWrites = true;
		QVERIFY(pki.createCa(*prepared, 0, PkiState::Policy::Auto).has_value() == false);
		m_storage.m_failWrites = false;
		QVERIFY(PkiAuthority::isCaHost() == false);
	}

	void createCaRejectsInvalidNames_data()
	{
		QTest::addColumn<QString>("name");
		QTest::addColumn<QString>("organization");
		QTest::newRow("empty") << QString() << QString();
		QTest::newRow("blank") << QStringLiteral("   ") << QString();
		QTest::newRow("too long") << QString(56, QLatin1Char('x')) << QString();
		QTest::newRow("control") << QStringLiteral("a\nb") << QString();
		QTest::newRow("organization control") << QStringLiteral("School") << QString(QStringLiteral("ab")).insert(1, QChar(0x202e));
	}

	void createCaRejectsInvalidNames()
	{
		QFETCH(QString, name);
		QFETCH(QString, organization);

		auto pki = authority();
		QVERIFY(pki.createCa({name, organization}).has_value() == false);
		QVERIFY(PkiAuthority::isCaHost() == false);
	}

	void createCaWithoutSecretStore()
	{
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlags());
		auto pki = authority();
		QVERIFY(PkiAuthority::isCaHost().has_value() == false);
		QVERIFY(pki.createCa({QStringLiteral("School"), {}}).has_value() == false);
		QVERIFY(m_storage.m_secrets.empty());
	}

	void createCaWriteFailureLeavesNoCa()
	{
		m_storage.m_failWrites = true;
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("School"), {}}).has_value() == false);
		m_storage.m_failWrites = false;
		QVERIFY(PkiAuthority::isCaHost() == false);
	}

	// the stored certificate must belong to the stored key
	void caMismatchFailsClosed()
	{
		setupCa();

		auto otherKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		Veyon::Crypto::CertificateAuthority::CaParameters parameters;
		parameters.commonName = QStringLiteral("Veyon CA Other");
		const auto otherCertificate = Veyon::Crypto::CertificateAuthority::createCaCertificate(*otherKey, parameters);
		QVERIFY(otherCertificate.has_value());
		m_storage.setValue(QLatin1String(PkiAuthority::CaCertificateSecret), otherCertificate->toPem());

		auto pki = authority();
		// caCertificate() doesn't read the key, checkCaKey() and issue() do
		QVERIFY(pki.caCertificate() == otherCertificate);
		QVERIFY(pki.checkCaKey() == false);
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc01.example")})).has_value() == false);
		QVERIFY(pki.exportCaBackup(QByteArray(Passphrase), false).has_value() == false);
	}

	// the CA certificate alone doesn't need the CA key
	void caCertificateWithoutKey()
	{
		setupCa();
		auto pki = authority();
		const auto caCertificate = pki.caCertificate();
		QVERIFY(caCertificate.has_value());
		QVERIFY(pki.checkCaKey());

		m_storage.m_unreadable.append(QLatin1String(PkiAuthority::CaKeySecret));
		QVERIFY(pki.caCertificate() == caCertificate);
		QVERIFY(pki.checkCaKey() == false);
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc01.example")})).has_value() == false);

		// no CA certificate (e.g. an end-entity certificate stored in its place)
		m_storage.m_unreadable.clear();
		m_storage.setValue(QLatin1String(PkiAuthority::CaCertificateSecret), issueNew(QStringLiteral("pc01.example"))->certificate.toPem());
		QVERIFY(pki.caCertificate().has_value() == false);
	}

	void noCa()
	{
		auto pki = authority();
		QVERIFY(pki.caCertificate().has_value() == false);
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc01.example")})).has_value() == false);
		QVERIFY(m_storage.m_secrets.empty());
	}

	// 06-pki.md §11.2
	void issueProfile()
	{
		setupCa();
		auto pki = authority();
		const auto caCertificate = pki.caCertificate();

		auto issueRequest = this->issueRequest(IssueKind::New, {QStringLiteral("PC01.School.Example."), QStringLiteral("pc01")},
											   {QHostAddress(QStringLiteral("10.0.0.5"))});
		issueRequest.request = request(QStringLiteral("evil.example"));
		issueRequest.nameSource = PkiIssueLogEntry::NameSource::Dns;
		const auto result = pki.issue(issueRequest);
		QVERIFY(result.has_value());

		const auto& certificate = result->certificate;
		QCOMPARE(certificate.subjectCommonName(), QStringLiteral("pc01.school.example"));
		QCOMPARE(certificate.dnsNames(), QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("pc01")}));
		QCOMPARE(certificate.ipAddresses(), QList<QHostAddress>{QHostAddress(QStringLiteral("10.0.0.5"))});
		QVERIFY(certificate.isCa() == false);
		QVERIFY(certificate.hasKeyUsage(Certificate::KeyUsage::DigitalSignature));
		QVERIFY(certificate.hasKeyUsage(Certificate::KeyUsage::KeyEncipherment) == false);
		QVERIFY(certificate.hasExtendedKeyUsage(Certificate::ExtendedKeyUsage::ServerAuth));
		QVERIFY(certificate.isSignedBy(caCertificate->publicKey()));
		QCOMPARE(certificate.publicKey(), issueRequest.request.publicKey());
		QCOMPARE(certificate.notBefore(), m_now.addSecs(-5 * 60));
		QCOMPARE(certificate.notAfter(), m_now.addDays(730));
		QCOMPARE(certificate.serialNumber().size(), qsizetype(16));

		const auto chain = Certificate::chainFromPem(result->chainPem);
		QVERIFY(chain.has_value());
		QCOMPARE(chain->size(), qsizetype(2));
		QCOMPARE(chain->at(0), certificate);
		QCOMPARE(chain->at(1), *caCertificate);

		const auto& entry = result->entry;
		QCOMPARE(entry.sequence, qint64(1));
		QCOMPARE(entry.serial, PkiIssueLog::normalizedSerial(certificate.serialNumberHex()));
		QCOMPARE(entry.issuer, QString::fromLatin1(caCertificate->spkiSha256().toHex()));
		QCOMPARE(entry.spki, QString::fromLatin1(certificate.spkiSha256().toHex()));
		QCOMPARE(entry.commonName, QStringLiteral("pc01.school.example"));
		QCOMPARE(entry.dnsNames, certificate.dnsNames());
		QCOMPARE(entry.ipAddresses, QStringList{QStringLiteral("10.0.0.5")});
		QCOMPARE(entry.notBefore, certificate.notBefore().toSecsSinceEpoch());
		QCOMPARE(entry.notAfter, certificate.notAfter().toSecsSinceEpoch());
		QCOMPARE(entry.issuedAt, m_now.toSecsSinceEpoch());
		QCOMPARE(entry.state, State::Issued);
		QCOMPARE(entry.approver, QStringLiteral("auto"));
		QCOMPARE(entry.nameSource, PkiIssueLogEntry::NameSource::Dns);
		QCOMPARE(entry.sourceAddress, QStringLiteral("10.0.0.5"));

		// persisted
		const auto log = storedLog();
		QCOMPARE(log.entries().size(), qsizetype(1));
		QCOMPARE(log.entries().constFirst().serial, entry.serial);
	}

	void issueRsaKey()
	{
		setupCa();
		auto pki = authority();
		auto issueRequest = this->issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		issueRequest.request = request(QStringLiteral("pc01.example"), KeyAlgorithm::Rsa);
		const auto result = pki.issue(issueRequest);
		QVERIFY(result.has_value());
		QVERIFY(result->certificate.hasKeyUsage(Certificate::KeyUsage::KeyEncipherment));
	}

	void issueRejectsInvalidRequests_data()
	{
		QTest::addColumn<QStringList>("dnsNames");
		QTest::addColumn<QStringList>("ipAddresses");
		QTest::addColumn<QString>("approver");
		QTest::addColumn<int>("validityDays");

		const QStringList name{QStringLiteral("pc01.example")};
		const auto auto_ = QStringLiteral("auto");
		QTest::newRow("no names") << QStringList() << QStringList() << auto_ << 730;
		QTest::newRow("underscore") << QStringList{QStringLiteral("pc_01.example")} << QStringList() << auto_ << 730;
		QTest::newRow("wildcard") << QStringList{QStringLiteral("*.example")} << QStringList() << auto_ << 730;
		QTest::newRow("IP as DNS name") << QStringList{QStringLiteral("10.0.0.1")} << QStringList() << auto_ << 730;
		QTest::newRow("empty label") << QStringList{QStringLiteral("pc01..example")} << QStringList() << auto_ << 730;
		QTest::newRow("IPv6 scope") << QStringList() << QStringList{QStringLiteral("fe80::1%eth0")} << auto_ << 730;
		QStringList tooMany;
		for (int i = 0; i < 33; ++i)
		{
			tooMany.append(QStringLiteral("pc%1.example").arg(i));
		}
		QTest::newRow("33 names") << tooMany << QStringList() << auto_ << 730;
		QTest::newRow("no approver") << name << QStringList() << QString() << 730;
		QTest::newRow("approver control") << name << QStringList() << QStringLiteral("admin\n") << 730;
		QTest::newRow("validity 29") << name << QStringList() << auto_ << 29;
		QTest::newRow("validity 1096") << name << QStringList() << auto_ << 1096;
	}

	void issueRejectsInvalidRequests()
	{
		QFETCH(QStringList, dnsNames);
		QFETCH(QStringList, ipAddresses);
		QFETCH(QString, approver);
		QFETCH(int, validityDays);

		setupCa();
		auto pki = authority();
		QList<QHostAddress> addresses;
		for (const auto& address : ipAddresses)
		{
			addresses.append(QHostAddress(address));
		}
		auto issueRequest = this->issueRequest(IssueKind::New, dnsNames, addresses);
		issueRequest.approver = approver;
		issueRequest.validityDays = validityDays;
		QVERIFY(pki.issue(issueRequest).has_value() == false);
		QVERIFY(storedLog().isEmpty());
	}

	void issueRejectsCaKey()
	{
		setupCa();
		const auto caKey = PrivateKey::fromPkcs8Der(m_storage.value(QLatin1String(PkiAuthority::CaKeySecret)));
		auto pki = authority();
		auto issueRequest = this->issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		issueRequest.request = CertificateRequest::create(*caKey, QStringLiteral("pc01.example")).value();
		QVERIFY(pki.issue(issueRequest).has_value() == false);
	}

	void issueValidityLimitedByCa()
	{
		auto pki = authority();
		PkiAuthority::CaParameters parameters{QStringLiteral("School"), {}};
		parameters.validityDays = 400;
		QVERIFY(pki.createCa(parameters).has_value());

		const auto result = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(result.has_value());
		QVERIFY(result->certificate.notAfter() <= pki.caCertificate()->notAfter());
		QCOMPARE(result->certificate.notAfter(), pki.caCertificate()->notAfter());

		// CA expired
		m_now = m_now.addDays(401);
		QVERIFY(issueNew(QStringLiteral("pc02.example")).has_value() == false);
	}

	// at most one valid issued certificate per name (06-pki.md §8: new vs replace)
	void issueNewConflicts()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(first.has_value());

		QVERIFY(issueNew(QStringLiteral("PC01.example")).has_value() == false);

		// shared IP address
		auto pki = authority();
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc02.example")},
									   {QHostAddress(QStringLiteral("10.0.0.7"))}))
					.has_value());
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc03.example")},
									   {QHostAddress(QStringLiteral("10.0.0.7"))}))
					.has_value() == false);

		// expired certificates don't count
		m_now = m_now.addDays(731);
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		QCOMPARE(storedLog().entries().size(), qsizetype(3));
	}

	// 06-pki.md §9 steps 2 and 6, T-PKI-05
	void renew()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(first.has_value());

		auto pki = authority();
		auto renewal = issueRequest(IssueKind::Renew, {QStringLiteral("pc01.example")});
		renewal.renewedSerial = first->entry.serial.toUpper();
		renewal.approver = QStringLiteral("renew");
		m_now = m_now.addDays(600);
		const auto second = pki.issue(renewal);
		QVERIFY(second.has_value());
		QCOMPARE(second->supersededSerials, QStringList{first->entry.serial});
		QVERIFY(second->revokedSerials.isEmpty());

		auto log = storedLog();
		QCOMPARE(log.entry(first->entry.serial)->state, State::Superseded);
		QCOMPARE(log.entry(first->entry.serial)->stateChangedAt, m_now.toSecsSinceEpoch());
		QCOMPARE(log.entry(second->entry.serial)->state, State::Issued);

		// a superseded serial can't renew (stolen old key can't fork an identity)
		renewal.request = request();
		QVERIFY(pki.issue(renewal).has_value() == false);

		// the current one can
		const auto key = PrivateKey::generate(KeyAlgorithm::EcP256);
		renewal.renewedSerial = second->entry.serial;
		renewal.request = CertificateRequest::create(*key, QStringLiteral("pc01.example")).value();
		const auto third = pki.issue(renewal);
		QVERIFY(third.has_value());

		// the same key again
		renewal.renewedSerial = third->entry.serial;
		renewal.request = CertificateRequest::create(*key, QStringLiteral("pc01.example")).value();
		QVERIFY(pki.issue(renewal).has_value() == false);

		QCOMPARE(storedLog().entries().size(), qsizetype(3));
	}

	void renewRejected_data()
	{
		QTest::addColumn<QString>("case_");
		QTest::newRow("unknown serial") << QStringLiteral("unknown");
		QTest::newRow("invalid serial") << QStringLiteral("invalid");
		QTest::newRow("revoked") << QStringLiteral("revoked");
		QTest::newRow("replaced") << QStringLiteral("replaced");
		QTest::newRow("other names") << QStringLiteral("names");
		QTest::newRow("additional name") << QStringLiteral("additional");
		QTest::newRow("same key") << QStringLiteral("key");
		QTest::newRow("name of other host") << QStringLiteral("conflict");
	}

	// superseded entries of a host removed by the admin
	void compactIssueLog()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		const auto other = issueNew(QStringLiteral("pc02.example"));
		QVERIFY(first.has_value() && other.has_value());

		auto pki = authority();
		auto renewal = issueRequest(IssueKind::Renew, {QStringLiteral("pc01.example")});
		renewal.approver = QStringLiteral("renew");
		QStringList serials{first->entry.serial};
		for (int i = 0; i < 5; ++i)
		{
			m_now = m_now.addDays(150);
			renewal.renewedSerial = serials.constLast();
			renewal.request = request();
			const auto renewed = pki.issue(renewal);
			QVERIFY(renewed.has_value());
			serials.append(renewed->entry.serial);
		}
		QCOMPARE(storedLog().entries().size(), qsizetype(7));
		QVERIFY(pki.revokeSerial(other->entry.serial).has_value());

		QVERIFY(pki.compactIssueLog(QStringLiteral("not a name!")).has_value() == false);
		QVERIFY(pki.compactIssueLog(QStringLiteral("010.0.0.5")).has_value() == false);

		// the first certificate (730 days) has expired, the other superseded ones are valid
		const auto compaction = pki.compactIssueLog(QStringLiteral("PC01.example."));
		QVERIFY(compaction.has_value());
		QCOMPARE(compaction->removedEntries, 5);
		QCOMPARE(compaction->unexpiredSerials, serials.mid(1, 4));

		// the current certificate of the host, and the revoked one of another host stay
		const auto log = storedLog();
		QCOMPARE(log.entries().size(), qsizetype(2));
		QCOMPARE(log.entry(serials.constLast())->state, State::Issued);
		QCOMPARE(log.entry(other->entry.serial)->state, State::Revoked);

		// the host still renews
		m_now = m_now.addDays(100);
		renewal.renewedSerial = serials.constLast();
		renewal.request = request();
		QVERIFY(pki.issue(renewal).has_value());

		QCOMPARE(pki.compactIssueLog(QStringLiteral("pc02.example"))->removedEntries, 0);
		QCOMPARE(pki.compactIssueLog(QStringLiteral("10.0.0.5"))->removedEntries, 0);
	}

	void renewRejected()
	{
		QFETCH(QString, case_);

		setupCa();
		auto pki = authority();
		auto firstRequest = issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		const auto first = pki.issue(firstRequest);
		QVERIFY(first.has_value());
		QVERIFY(issueNew(QStringLiteral("pc02.example")).has_value());

		auto renewal = issueRequest(IssueKind::Renew, {QStringLiteral("pc01.example")});
		renewal.renewedSerial = first->entry.serial;
		renewal.approver = QStringLiteral("renew");

		if (case_ == QLatin1String("unknown"))
		{
			renewal.renewedSerial = QStringLiteral("1234");
		}
		else if (case_ == QLatin1String("invalid"))
		{
			renewal.renewedSerial = QStringLiteral("xyz");
		}
		else if (case_ == QLatin1String("revoked"))
		{
			QVERIFY(pki.revokeSerial(first->entry.serial).has_value());
		}
		else if (case_ == QLatin1String("replaced"))
		{
			QVERIFY(pki.issue(issueRequest(IssueKind::Replace, {QStringLiteral("pc01.example")})).has_value());
		}
		else if (case_ == QLatin1String("names"))
		{
			renewal.dnsNames = QStringList{QStringLiteral("pc03.example")};
		}
		else if (case_ == QLatin1String("additional"))
		{
			renewal.dnsNames.append(QStringLiteral("pc03.example"));
		}
		else if (case_ == QLatin1String("key"))
		{
			renewal.request = firstRequest.request;
		}
		else if (case_ == QLatin1String("conflict"))
		{
			// an IP SAN another host holds a valid certificate for
			QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc04.example")},
										   {QHostAddress(QStringLiteral("10.0.0.9"))}))
						.has_value());
			renewal.ipAddresses = {QHostAddress(QStringLiteral("10.0.0.9"))};
		}

		const auto entriesBefore = storedLog().entries().size();
		QVERIFY(pki.issue(renewal).has_value() == false);
		QCOMPARE(storedLog().entries().size(), entriesBefore);
		if (case_ != QLatin1String("revoked") && case_ != QLatin1String("replaced"))
		{
			QCOMPARE(storedLog().entry(first->entry.serial)->state, State::Issued);
		}
	}

	// 06-pki.md §8: approving a replace revokes the earlier serials (T-PKI-20)
	void replace()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		auto pki = authority();
		auto renewal = issueRequest(IssueKind::Renew, {QStringLiteral("pc01.example")});
		renewal.renewedSerial = first->entry.serial;
		const auto second = pki.issue(renewal);
		QVERIFY(second.has_value());
		const auto other = issueNew(QStringLiteral("pc02.example"));
		QVERIFY(other.has_value());

		auto replacement = issueRequest(IssueKind::Replace, {QStringLiteral("pc01.example")});
		replacement.approver = QStringLiteral("admin");
		const auto third = pki.issue(replacement);
		QVERIFY(third.has_value());
		QCOMPARE(third->revokedSerials, QStringList({first->entry.serial, second->entry.serial}));

		const auto log = storedLog();
		QCOMPARE(log.entry(first->entry.serial)->state, State::Revoked);
		QCOMPARE(log.entry(second->entry.serial)->state, State::Revoked);
		QCOMPARE(log.entry(third->entry.serial)->state, State::Issued);
		QCOMPARE(log.entry(third->entry.serial)->approver, QStringLiteral("admin"));
		QCOMPARE(log.entry(other->entry.serial)->state, State::Issued);
	}

	void serialCollision()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(first.has_value());

		auto pki = authority();
		int calls = 0;
		pki.setCertificateIssuer([&](const Certificate& caCertificate, const PrivateKey& caKey,
									 const CertificateRequest& certificateRequest,
									 const Veyon::Crypto::CertificateAuthority::IssuanceProfile& profile) -> std::optional<Certificate> {
			++calls;
			if (calls == 1)
			{
				return first->certificate;
			}
			return Veyon::Crypto::CertificateAuthority::issue(caCertificate, caKey, certificateRequest, profile);
		});
		const auto second = pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc02.example")}));
		QVERIFY(second.has_value());
		QCOMPARE(calls, 2);
		QVERIFY(second->entry.serial != first->entry.serial);

		// never unique
		pki.setCertificateIssuer([&](const Certificate&, const PrivateKey&, const CertificateRequest&,
									 const Veyon::Crypto::CertificateAuthority::IssuanceProfile&) -> std::optional<Certificate> {
			return first->certificate;
		});
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc03.example")})).has_value() == false);
		QCOMPARE(storedLog().entries().size(), qsizetype(2));

		// a certificate for another key is never recorded or returned
		pki.setCertificateIssuer([&](const Certificate& caCertificate, const PrivateKey& caKey, const CertificateRequest&,
									 const Veyon::Crypto::CertificateAuthority::IssuanceProfile& profile) -> std::optional<Certificate> {
			return Veyon::Crypto::CertificateAuthority::issue(caCertificate, caKey, request(), profile);
		});
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc03.example")})).has_value() == false);
		QCOMPARE(storedLog().entries().size(), qsizetype(2));
	}

	// the certificate is only handed out if it is recorded
	void issueLogWriteFailure()
	{
		setupCa();
		m_storage.m_failWrites = true;
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value() == false);
		m_storage.m_failWrites = false;
		QVERIFY(storedLog().isEmpty());
	}

	// a damaged or unreadable issue log is never replaced by an empty one
	void damagedIssueLogFailsClosed_data()
	{
		QTest::addColumn<QByteArray>("content");
		QTest::addColumn<bool>("unreadable");
		QTest::newRow("garbage") << QByteArray("garbage") << false;
		QTest::newRow("empty") << QByteArray() << false;
		QTest::newRow("version 2") << QByteArray(R"({"v":2,"entries":[]})") << false;
		QTest::newRow("unreadable") << logJson({}) << true;
	}

	void damagedIssueLogFailsClosed()
	{
		QFETCH(QByteArray, content);
		QFETCH(bool, unreadable);

		setupCa();
		m_storage.setValue(QLatin1String(PkiAuthority::IssueLogSecret), content);
		if (unreadable)
		{
			m_storage.m_unreadable.append(QLatin1String(PkiAuthority::IssueLogSecret));
		}

		auto pki = authority();
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc01.example")})).has_value() == false);
		QVERIFY(pki.revokeHost(QStringLiteral("pc01.example")).has_value() == false);
		QVERIFY(pki.effectiveRevokedSerials({}).has_value() == false);
		QVERIFY(pki.isClockRolledBack());
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QVERIFY(pki.applyRetention().has_value() == false);
		QVERIFY(pki.exportCaBackup(QByteArray(Passphrase), true).has_value() == false);
		m_storage.m_unreadable.clear();
		QCOMPARE(m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret)), content);
	}

	// 06-pki.md §11.3
	void revoke()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		const auto second = issueNew(QStringLiteral("pc02.example"));
		auto pki = authority();
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc03.example")},
									   {QHostAddress(QStringLiteral("10.0.0.3"))}))
					.has_value());

		QVERIFY(pki.revokeSerial(QStringLiteral("00") + first->entry.serial.toUpper()) == QStringList{first->entry.serial});
		QCOMPARE(storedLog().entry(first->entry.serial)->state, State::Revoked);
		// already revoked
		QVERIFY(pki.revokeSerial(first->entry.serial) == QStringList{});
		// unknown and invalid serials
		QVERIFY(pki.revokeSerial(QStringLiteral("abcdef")).has_value() == false);
		QVERIFY(pki.revokeSerial(QStringLiteral("xyz")).has_value() == false);
		QVERIFY(pki.revokeSerial(QStringLiteral("0")).has_value() == false);

		QVERIFY(pki.revokeHost(QStringLiteral("PC02.example.")) == QStringList{second->entry.serial});
		QCOMPARE(pki.revokeHost(QStringLiteral("10.0.0.3"))->size(), qsizetype(1));
		QVERIFY(pki.revokeHost(QStringLiteral("unknown.example")) == QStringList{});
		QVERIFY(pki.revokeHost(QStringLiteral("not a name")).has_value() == false);
		// IP addresses in canonical form only
		QVERIFY(pki.revokeHost(QStringLiteral("010.0.0.3")).has_value() == false);
		QVERIFY(pki.revokeHost(QStringLiteral("167772163")).has_value() == false);

		const auto log = storedLog();
		for (const auto& entry : log.entries())
		{
			QCOMPARE(entry.state, State::Revoked);
		}
	}

	// 06-pki.md §3: revoked set = config ∪ issue log, so a re-applied old config can't un-revoke
	void effectiveRevokedSerials()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		const auto second = issueNew(QStringLiteral("pc02.example"));
		auto pki = authority();
		QVERIFY(pki.revokeSerial(first->entry.serial).has_value());
		QVERIFY(pki.revokeSerial(second->entry.serial).has_value());

		const QStringList configured{QStringLiteral("ff"), first->entry.serial.toUpper(), QStringLiteral("invalid")};
		const auto effective = pki.effectiveRevokedSerials(configured);
		QVERIFY(effective == configured + QStringList{second->entry.serial});

		QVERIFY(pki.effectiveRevokedSerials({}) == QStringList({first->entry.serial, second->entry.serial}));
	}

	void issueLogParserAcceptsValidLog()
	{
		auto second = validLogEntry();
		second[QStringLiteral("sequence")] = 5;
		second[QStringLiteral("serial")] = QStringLiteral("ff");
		second[QStringLiteral("dnsNames")] = QJsonArray{};
		second[QStringLiteral("ipAddresses")] = QJsonArray{QStringLiteral("2001:db8::1")};
		second[QStringLiteral("state")] = QStringLiteral("revoked");
		second[QStringLiteral("nameSource")] = QStringLiteral("ptr");
		second[QStringLiteral("sourceAddress")] = QString();
		second[QStringLiteral("approver")] = QStringLiteral("Dr. Müller");

		const auto log = PkiIssueLog::parse(logJson({validLogEntry(), second}));
		QVERIFY(log.has_value());
		QCOMPARE(log->entries().size(), qsizetype(2));
		const auto& entry = log->entries().constFirst();
		QCOMPARE(entry.sequence, qint64(1));
		QCOMPARE(entry.serial, QStringLiteral("1a2b3c"));
		QCOMPARE(entry.dnsNames, QStringList{QStringLiteral("pc01.school.example")});
		QCOMPARE(entry.notAfter, qint64(1828000000));
		QCOMPARE(entry.state, State::Issued);
		QCOMPARE(log->entries().constLast().state, State::Revoked);
		QCOMPARE(log->entries().constLast().nameSource, PkiIssueLogEntry::NameSource::ReverseDns);
		QCOMPARE(log->entries().constLast().approver, QStringLiteral("Dr. Müller"));

		// round trip
		const auto reparsed = PkiIssueLog::parse(log->toJson());
		QVERIFY(reparsed.has_value());
		QCOMPARE(reparsed->toJson(), log->toJson());

		QVERIFY(PkiIssueLog::parse(logJson({})).has_value());
	}

	void issueLogParserRejectsMalformedLog_data()
	{
		QTest::addColumn<QByteArray>("json");

		const auto withMember = [](const QString& key, const QJsonValue& value) {
			auto entry = validLogEntry();
			if (value.isUndefined())
			{
				entry.remove(key);
			}
			else
			{
				entry[key] = value;
			}
			return logJson({entry});
		};

		QTest::newRow("not JSON") << QByteArray("{");
		QTest::newRow("array") << QByteArray("[]");
		QTest::newRow("no version") << QByteArray(R"({"entries":[]})");
		QTest::newRow("version 2") << QByteArray(R"({"v":2,"entries":[]})");
		QTest::newRow("version string") << QByteArray(R"({"v":"1","entries":[]})");
		QTest::newRow("extra root member") << QByteArray(R"({"v":1,"entries":[],"x":1})");
		QTest::newRow("entries object") << QByteArray(R"({"v":1,"entries":{}})");
		QTest::newRow("missing member") << withMember(QStringLiteral("spki"), QJsonValue::Undefined);
		auto extra = validLogEntry();
		extra[QStringLiteral("certificate")] = QStringLiteral("AAAA");
		QTest::newRow("extra member") << logJson({extra});
		QTest::newRow("sequence 0") << withMember(QStringLiteral("sequence"), 0);
		QTest::newRow("sequence fraction") << withMember(QStringLiteral("sequence"), 1.5);
		QTest::newRow("sequence string") << withMember(QStringLiteral("sequence"), QStringLiteral("1"));
		QTest::newRow("serial upper case") << withMember(QStringLiteral("serial"), QStringLiteral("1A2B"));
		QTest::newRow("serial leading zero") << withMember(QStringLiteral("serial"), QStringLiteral("01a2"));
		QTest::newRow("serial zero") << withMember(QStringLiteral("serial"), QStringLiteral("0"));
		QTest::newRow("serial too long") << withMember(QStringLiteral("serial"), QString(41, QLatin1Char('f')));
		QTest::newRow("serial colons") << withMember(QStringLiteral("serial"), QStringLiteral("1a:2b"));
		QTest::newRow("issuer short") << withMember(QStringLiteral("issuer"), QString(63, QLatin1Char('a')));
		QTest::newRow("spki upper case") << withMember(QStringLiteral("spki"), QString(64, QLatin1Char('B')));
		QTest::newRow("common name empty") << withMember(QStringLiteral("commonName"), QString());
		QTest::newRow("common name control") << withMember(QStringLiteral("commonName"), QStringLiteral("a\u0007"));
		QTest::newRow("common name too long") << withMember(QStringLiteral("commonName"), QString(65, QLatin1Char('a')));
		QTest::newRow("DNS name upper case") << withMember(QStringLiteral("dnsNames"), QJsonArray{QStringLiteral("PC01.example")});
		QTest::newRow("DNS name trailing dot") << withMember(QStringLiteral("dnsNames"), QJsonArray{QStringLiteral("pc01.example.")});
		QTest::newRow("DNS name duplicate") << withMember(QStringLiteral("dnsNames"), QJsonArray{QStringLiteral("a.example"), QStringLiteral("a.example")});
		QTest::newRow("DNS name number") << withMember(QStringLiteral("dnsNames"), QJsonArray{1});
		QTest::newRow("DNS names string") << withMember(QStringLiteral("dnsNames"), QStringLiteral("pc01.example"));
		QTest::newRow("IP not canonical") << withMember(QStringLiteral("ipAddresses"), QJsonArray{QStringLiteral("2001:DB8::1")});
		QTest::newRow("IP scope") << withMember(QStringLiteral("ipAddresses"), QJsonArray{QStringLiteral("fe80::1%1")});
		QTest::newRow("IP invalid") << withMember(QStringLiteral("ipAddresses"), QJsonArray{QStringLiteral("10.0.0")});
		auto noNames = validLogEntry();
		noNames[QStringLiteral("dnsNames")] = QJsonArray{};
		noNames[QStringLiteral("ipAddresses")] = QJsonArray{};
		QTest::newRow("no names") << logJson({noNames});
		QJsonArray manyNames;
		for (int i = 0; i < 33; ++i)
		{
			manyNames.append(QStringLiteral("pc%1.example").arg(i));
		}
		QTest::newRow("33 names") << withMember(QStringLiteral("dnsNames"), manyNames);
		QTest::newRow("notBefore > notAfter") << withMember(QStringLiteral("notBefore"), 1828000001);
		QTest::newRow("time negative") << withMember(QStringLiteral("issuedAt"), -1);
		QTest::newRow("time too large") << withMember(QStringLiteral("notAfter"), 253402300800.0);
		QTest::newRow("state unknown") << withMember(QStringLiteral("state"), QStringLiteral("valid"));
		QTest::newRow("state case") << withMember(QStringLiteral("state"), QStringLiteral("Issued"));
		QTest::newRow("name source unknown") << withMember(QStringLiteral("nameSource"), QStringLiteral("csr"));
		QTest::newRow("approver empty") << withMember(QStringLiteral("approver"), QString());
		QTest::newRow("approver newline") << withMember(QStringLiteral("approver"), QStringLiteral("admin\nissued"));
		QTest::newRow("approver too long") << withMember(QStringLiteral("approver"), QString(257, QLatin1Char('a')));
		QTest::newRow("source address name") << withMember(QStringLiteral("sourceAddress"), QStringLiteral("pc01"));
		QTest::newRow("source address null") << withMember(QStringLiteral("sourceAddress"), QJsonValue::Null);

		auto duplicateSerial = validLogEntry();
		duplicateSerial[QStringLiteral("sequence")] = 2;
		QTest::newRow("duplicate serial") << logJson({validLogEntry(), duplicateSerial});
		auto sameSequence = validLogEntry();
		sameSequence[QStringLiteral("serial")] = QStringLiteral("ff");
		QTest::newRow("duplicate sequence") << logJson({validLogEntry(), sameSequence});
		auto lowerSequence = sameSequence;
		lowerSequence[QStringLiteral("sequence")] = 0.0;
		QTest::newRow("unsorted") << logJson({validLogEntry(), lowerSequence});

		QTest::newRow("oversized") << QByteArray(PkiIssueLog::MaximumEncodedSize + 1, ' ');
	}

	void issueLogParserRejectsMalformedLog()
	{
		QFETCH(QByteArray, json);
		QVERIFY(PkiIssueLog::parse(json).has_value() == false);
	}

	void issueLogLimit()
	{
		PkiIssueLog log;
		PkiIssueLogEntry entry;
		entry.dnsNames = QStringList{QStringLiteral("pc.example")};
		for (int i = 1; i <= PkiIssueLog::MaximumEntries; ++i)
		{
			entry.serial = QString::number(i, 16);
			QVERIFY(log.append(entry));
		}
		entry.serial = QStringLiteral("ffffff");
		QVERIFY(log.append(entry) == false);
		// duplicate serial
		PkiIssueLog smallLog;
		entry.serial = QStringLiteral("1");
		QVERIFY(smallLog.append(entry));
		QVERIFY(smallLog.append(entry) == false);
	}

	void normalization()
	{
		QCOMPARE(PkiIssueLog::normalizedSerial(QStringLiteral("00AbC")), QStringLiteral("abc"));
		QCOMPARE(PkiIssueLog::normalizedSerial(QStringLiteral("000")), QString());
		QCOMPARE(PkiIssueLog::normalizedSerial(QStringLiteral("ab:cd")), QString());
		QCOMPARE(PkiIssueLog::normalizedSerial(QString()), QString());
		QCOMPARE(PkiIssueLog::normalizedDnsName(QStringLiteral("PC01.Example.")), QStringLiteral("pc01.example"));
		QCOMPARE(PkiIssueLog::normalizedDnsName(QStringLiteral("pc01.example..")), QString());
		QCOMPARE(PkiIssueLog::normalizedDnsName(QStringLiteral("-pc.example")), QString());
		QCOMPARE(PkiIssueLog::normalizedDnsName(QStringLiteral("10.1.2.3")), QString());
		QCOMPARE(PkiIssueLog::normalizedIpAddress(QStringLiteral("2001:DB8:0::1")), QStringLiteral("2001:db8::1"));
		QCOMPARE(PkiIssueLog::normalizedIpAddress(QStringLiteral("pc01")), QString());
	}

	// 06-pki.md §3
	void state()
	{
		setupCa();
		auto pki = authority();
		QVERIFY(pki.state() == PkiState{});
		QCOMPARE(pki.state()->policy, PkiState::Policy::Auto);
		QCOMPARE(pki.state()->openUntil, qint64(0));
		QCOMPARE(pki.state()->tokenGeneration, qint64(1));

		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Closed;
			state.tokenGeneration = 2;
			return true;
		}));
		QCOMPARE(pki.state()->policy, PkiState::Policy::Closed);
		QCOMPARE(pki.state()->tokenGeneration, qint64(2));

		// aborted
		QVERIFY(pki.updateState([](PkiState& state) {
			state.tokenGeneration = 3;
			return false;
		}) == false);
		QCOMPARE(pki.state()->tokenGeneration, qint64(2));

		// damaged: fail closed
		m_storage.setValue(QLatin1String(PkiAuthority::StateSecret), QByteArray(R"({"policy":"Open"})"));
		QVERIFY(pki.state().has_value() == false);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QVERIFY(pki.updateState([](PkiState&) { return true; }) == false);
	}

	void stateParser_data()
	{
		QTest::addColumn<QByteArray>("json");
		QTest::addColumn<bool>("valid");
		QTest::newRow("empty object") << QByteArray("{}") << true;
		QTest::newRow("complete") << QByteArray(R"({"policy":"Approve","openUntil":1800000000,"tokenGeneration":7,"caBackupVerifiedAt":1,"issueLogIncompleteSince":0})") << true;
		QTest::newRow("unknown member") << QByteArray(R"({"future":true})") << true;
		QTest::newRow("not JSON") << QByteArray("x") << false;
		QTest::newRow("array") << QByteArray("[]") << false;
		QTest::newRow("policy case") << QByteArray(R"({"policy":"auto"})") << false;
		QTest::newRow("policy number") << QByteArray(R"({"policy":1})") << false;
		QTest::newRow("generation 0") << QByteArray(R"({"tokenGeneration":0})") << false;
		QTest::newRow("generation string") << QByteArray(R"({"tokenGeneration":"2"})") << false;
		QTest::newRow("openUntil negative") << QByteArray(R"({"openUntil":-1})") << false;
		QTest::newRow("openUntil fraction") << QByteArray(R"({"openUntil":1.5})") << false;
		QTest::newRow("openUntil null") << QByteArray(R"({"openUntil":null})") << false;
		QTest::newRow("oversized") << QByteArray(PkiState::MaximumEncodedSize + 1, ' ') << false;
		const auto alarm = [](const char* members) -> QByteArray {
			return QByteArray(R"({"keyTheftAlarms":[{)") + members + "}]}";
		};
		const auto valid = R"("names":["pc01.school.example","10.0.0.5"],"serial":"1f","currentSerial":"20","sourceAddress":"10.0.0.9","time":5,"lastTime":6,"count":2)";
		QTest::newRow("key-theft alarm") << alarm(valid) << true;
		QTest::newRow("key-theft alarm without current serial")
			<< alarm(R"("names":[],"serial":"1f","currentSerial":"","sourceAddress":"fd00::1","time":5,"lastTime":5,"count":1)") << true;
		QTest::newRow("key-theft alarm empty serial")
			<< alarm(R"("names":[],"serial":"","currentSerial":"","sourceAddress":"10.0.0.9","time":5,"lastTime":5,"count":1)") << false;
		QTest::newRow("key-theft alarm serial not normalised")
			<< alarm(R"("names":[],"serial":"01F","currentSerial":"","sourceAddress":"10.0.0.9","time":5,"lastTime":5,"count":1)") << false;
		QTest::newRow("key-theft alarm invalid address")
			<< alarm(R"("names":[],"serial":"1f","currentSerial":"","sourceAddress":"pc01","time":5,"lastTime":5,"count":1)") << false;
		QTest::newRow("key-theft alarm invalid name")
			<< alarm(R"("names":["PC 01"],"serial":"1f","currentSerial":"","sourceAddress":"10.0.0.9","time":5,"lastTime":5,"count":1)") << false;
		QTest::newRow("key-theft alarm lastTime before time")
			<< alarm(R"("names":[],"serial":"1f","currentSerial":"","sourceAddress":"10.0.0.9","time":5,"lastTime":4,"count":1)") << false;
		QTest::newRow("key-theft alarm count 0")
			<< alarm(R"("names":[],"serial":"1f","currentSerial":"","sourceAddress":"10.0.0.9","time":5,"lastTime":5,"count":0)") << false;
		QTest::newRow("key-theft alarm without time")
			<< alarm(R"("names":[],"serial":"1f","currentSerial":"","sourceAddress":"10.0.0.9","lastTime":5,"count":1)") << false;
		QTest::newRow("key-theft alarms not an array") << QByteArray(R"({"keyTheftAlarms":{}})") << false;
		QTest::newRow("key-theft alarms duplicate serial")
			<< QByteArray(QByteArray(R"({"keyTheftAlarms":[{)") + valid + "},{" + valid + "}]}") << false;
	}

	// alarms are kept until acknowledged; repeats update their alarm, the oldest one gives way
	void keyTheftAlarms()
	{
		setupCa();
		auto pki = authority();
		QCOMPARE(pki.keyTheftAlarms()->size(), 0);

		QVERIFY(pki.raiseKeyTheftAlarm({QStringLiteral("PC01.school.example."), QStringLiteral("10.0.0.5")}, QStringLiteral("01F"),
									   QStringLiteral("20"), QHostAddress(QStringLiteral("10.0.0.9"))));
		const auto firstTime = m_now.toSecsSinceEpoch();
		m_now = m_now.addSecs(60);
		QVERIFY(pki.raiseKeyTheftAlarm({QStringLiteral("pc01.school.example")}, QStringLiteral("1f"), QStringLiteral("20"),
									   QHostAddress(QStringLiteral("10.0.0.10"))));
		auto alarms = *pki.keyTheftAlarms();
		QCOMPARE(alarms.size(), 1);
		QCOMPARE(alarms.constFirst().names, QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.5")}));
		QCOMPARE(alarms.constFirst().serial, QStringLiteral("1f"));
		QCOMPARE(alarms.constFirst().currentSerial, QStringLiteral("20"));
		QCOMPARE(alarms.constFirst().sourceAddress, QStringLiteral("10.0.0.9"));
		QCOMPARE(alarms.constFirst().time, firstTime);
		QCOMPARE(alarms.constFirst().lastTime, firstTime + 60);
		QCOMPARE(alarms.constFirst().count, 2);
		// attempts written in a batch
		QVERIFY(pki.raiseKeyTheftAlarm({}, QStringLiteral("1f"), {}, QHostAddress(QStringLiteral("10.0.0.10")), 3));
		QCOMPARE(pki.keyTheftAlarms()->constFirst().count, 5);

		for (int i = 0; i < PkiState::MaximumKeyTheftAlarms; ++i)
		{
			QVERIFY(pki.raiseKeyTheftAlarm({}, QString::number(0x100 + i, 16), {}, QHostAddress(QStringLiteral("10.0.0.9"))));
		}
		alarms = *pki.keyTheftAlarms();
		QCOMPARE(alarms.size(), PkiState::MaximumKeyTheftAlarms);
		QCOMPARE(alarms.constFirst().serial, QStringLiteral("100"));
		QVERIFY(PkiState::parse(pki.state()->toJson()).has_value());

		QVERIFY(pki.acknowledgeKeyTheftAlarm(QStringLiteral("0100")));
		QCOMPARE(pki.keyTheftAlarms()->size(), PkiState::MaximumKeyTheftAlarms - 1);
		QVERIFY(pki.acknowledgeKeyTheftAlarm(QStringLiteral("100")) == false);
		QVERIFY(pki.raiseKeyTheftAlarm({}, {}, {}, QHostAddress(QStringLiteral("10.0.0.9"))) == false);
	}

	void stateParser()
	{
		QFETCH(QByteArray, json);
		QFETCH(bool, valid);
		const auto state = PkiState::parse(json);
		QCOMPARE(state.has_value(), valid);
		if (valid)
		{
			QVERIFY(PkiState::parse(state->toJson()) == state);
		}
	}

	// 06-pki.md §3: an expired window is persisted as closed
	void enrollmentWindow()
	{
		setupCa();
		auto pki = authority();
		QVERIFY(pki.isEnrollmentWindowOpen() == false);

		const auto openUntil = m_now.addSecs(3600).toSecsSinceEpoch();
		QVERIFY(pki.updateState([openUntil](PkiState& state) {
			state.openUntil = openUntil;
			return true;
		}));
		QVERIFY(pki.isEnrollmentWindowOpen() == true);
		QCOMPARE(pki.state()->openUntil, openUntil);

		m_now = m_now.addSecs(3600);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QCOMPARE(pki.state()->openUntil, qint64(0));

		// a clock set back can't reopen it
		m_now = m_now.addSecs(-1800);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
	}

	// opening or closing a window invalidates the tokens of earlier windows
	void enrollmentWindowTokens()
	{
		setupCa();
		auto pki = authority();
		const auto verify = [&](const QByteArray& token) {
			const auto key = pki.tokenVerificationKey();
			const auto ca = pki.caCertificate();
			const auto state = pki.state();
			return key.has_value() && ca.has_value() && state.has_value() &&
				PkiEnrollmentToken::verify(token, *key, *ca, state->tokenGeneration, m_now.toSecsSinceEpoch())
					.has_value();
		};

		QVERIFY(pki.openEnrollmentWindow(0).has_value() == false);
		QVERIFY(pki.openEnrollmentWindow(PkiAuthority::MaximumEnrollmentWindowSeconds + 1).has_value() == false);
		QCOMPARE(pki.state()->tokenGeneration, qint64(1));

		const auto first = pki.openEnrollmentWindow(Day);
		QVERIFY(first.has_value());
		QVERIFY(pki.isEnrollmentWindowOpen());
		QCOMPARE(pki.state()->openUntil, m_now.toSecsSinceEpoch() + Day);
		QCOMPARE(pki.state()->tokenGeneration, qint64(2));
		QVERIFY(verify(*first));
		// a token of the same window is still valid
		QVERIFY(verify(*pki.createEnrollmentToken()));

		// a new window, e.g. a shorter one: the earlier token is invalid
		const auto second = pki.openEnrollmentWindow(3600);
		QVERIFY(second.has_value());
		QCOMPARE(pki.state()->openUntil, m_now.toSecsSinceEpoch() + 3600);
		QVERIFY(verify(*first) == false);
		QVERIFY(verify(*second));

		// closed and reopened before the earlier window would have expired
		QVERIFY(pki.closeEnrollmentWindow());
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QVERIFY(verify(*second) == false);
		const auto generation = pki.state()->tokenGeneration;
		const auto third = pki.openEnrollmentWindow(Day);
		QVERIFY(verify(*second) == false);
		QVERIFY(verify(*third));
		QCOMPARE(pki.state()->tokenGeneration, generation + 1);

		// an expired window doesn't change the generation
		m_now = m_now.addSecs(Day);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QCOMPARE(pki.state()->tokenGeneration, generation + 1);

		// a window changed through updateState() doesn't keep the tokens either
		const auto fourth = pki.openEnrollmentWindow(Day);
		QVERIFY(fourth.has_value() && verify(*fourth));
		QVERIFY(pki.updateState([this](PkiState& state) {
			state.openUntil = m_now.toSecsSinceEpoch() + 2 * Day;
			return true;
		}));
		QCOMPARE(pki.state()->tokenGeneration, generation + 3);
		QVERIFY(verify(*fourth) == false);
		// other changes keep them
		const auto fifth = pki.createEnrollmentToken();
		QVERIFY(fifth.has_value() && verify(*fifth));
		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Approve;
			return true;
		}));
		QVERIFY(verify(*fifth));
		QVERIFY(pki.closeEnrollmentWindow());

		// not while the clock is rolled back
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		m_now = m_now.addSecs(-Day);
		QVERIFY(pki.openEnrollmentWindow(Day).has_value() == false);
		QCOMPARE(pki.state()->openUntil, qint64(0));
	}

	// 06-pki.md §3, T-PKI-18
	void clockRollback()
	{
		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		auto pki = authority();
		const auto issueTime = m_now;
		QVERIFY(pki.updateState([this](PkiState& state) {
			state.openUntil = m_now.addDays(1).toSecsSinceEpoch();
			return true;
		}));

		m_now = issueTime.addSecs(-5 * 60);
		QVERIFY(pki.isClockRolledBack() == false);
		QVERIFY(pki.isEnrollmentWindowOpen() == true);

		m_now = issueTime.addSecs(-5 * 60 - 1);
		QVERIFY(pki.isClockRolledBack() == true);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		// not persisted: the window is open again once the clock is right
		m_now = issueTime;
		QVERIFY(pki.isEnrollmentWindowOpen() == true);
	}

	// 06-pki.md §3: entries 180 days after notAfter (expired issued ones as well)
	void retention()
	{
		setupCa();
		auto pki = authority();
		const auto firstRequest = issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		const auto first = pki.issue(firstRequest);
		QVERIFY(first.has_value());
		auto renewal = issueRequest(IssueKind::Renew, {QStringLiteral("pc01.example")});
		renewal.renewedSerial = first->entry.serial;
		const auto second = pki.issue(renewal);
		QVERIFY(second.has_value());

		const auto notAfter = QDateTime::fromSecsSinceEpoch(first->entry.notAfter).toUTC();
		m_now = m_now.addDays(700);
		const auto kept = issueNew(QStringLiteral("pc02.example"));
		QVERIFY(kept.has_value());

		m_now = notAfter.addDays(180);
		QVERIFY(pki.applyRetention() == 0);
		m_now = m_now.addSecs(1);
		QVERIFY(pki.applyRetention() == 2);

		const auto log = storedLog();
		QVERIFY(log.entry(first->entry.serial) == nullptr);
		QVERIFY(log.entry(second->entry.serial) == nullptr);
		// not expired
		QVERIFY(log.entry(kept->entry.serial) != nullptr);
		QVERIFY(pki.applyRetention() == 0);

		// entries due for removal don't block a key during issuance (review N2)
		auto reuse = issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		reuse.request = firstRequest.request;
		QVERIFY(pki.issue(reuse).has_value());
	}

	// a clock far ahead doesn't wipe the issue log (review N3)
	void retentionClockJump()
	{
		setupCa();
		const auto first = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(first.has_value());
		auto pki = authority();
		QVERIFY(pki.revokeSerial(first->entry.serial).has_value());

		m_now = m_now.addDays(3 * 365);
		QVERIFY(pki.applyRetention() == 0);
		QVERIFY(issueNew(QStringLiteral("pc02.example")).has_value());
		QVERIFY(storedLog().entry(first->entry.serial) != nullptr);
	}

	// an empty issue log left on the host doesn't hide the log of the backup (review N1)
	void importOverEmptyIssueLog()
	{
		setupCa();
		const auto issued = issueNew(QStringLiteral("pc01.example"));
		QVERIFY(issued.has_value());
		auto pki = authority();
		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), true);
		QVERIFY(backup.has_value());

		m_storage.m_secrets.clear();
		setupCa();
		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::CaKeySecret)));
		QVERIFY(storedLog().isEmpty());

		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)));
		QVERIFY(storedLog().entry(issued->entry.serial) != nullptr);
		QCOMPARE(pki.state()->issueLogIncompleteSince, qint64(0));
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value() == false);
	}

	// createCa() starts with an empty issue log and a fresh state (review F1)
	void createCaWithLeftovers()
	{
		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		auto pki = authority();
		QVERIFY(pki.updateState([this](PkiState& state) {
			state.policy = PkiState::Policy::Closed;
			state.openUntil = m_now.addDays(1).toSecsSinceEpoch();
			state.caBackupVerifiedAt = m_now.toSecsSinceEpoch();
			state.tokenGeneration = 5;
			return true;
		}));
		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::CaKeySecret)));

		// the issue log of the earlier CA must be archived first
		QVERIFY(pki.createCa({QStringLiteral("New"), {}}).has_value() == false);
		QVERIFY(PkiAuthority::isCaHost() == false);

		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::IssueLogSecret)));
		QVERIFY(pki.createCa({QStringLiteral("New"), {}}).has_value());
		QVERIFY(storedLog().isEmpty());
		const auto state = pki.state();
		QVERIFY(state.has_value());
		QVERIFY(state->policy == PkiState::Policy::Auto);
		QCOMPARE(state->openUntil, qint64(0));
		QCOMPARE(state->caBackupVerifiedAt, qint64(0));
		QCOMPARE(state->tokenGeneration, qint64(6));
	}

	// a missing issue log or state of a CA host is never read as empty (review F3)
	void missingStateOfCaHostFailsClosed_data()
	{
		QTest::addColumn<QString>("secret");
		QTest::newRow("issue log") << QString::fromLatin1(PkiAuthority::IssueLogSecret);
		QTest::newRow("state") << QString::fromLatin1(PkiAuthority::StateSecret);
	}

	void missingStateOfCaHostFailsClosed()
	{
		QFETCH(QString, secret);

		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		auto pki = authority();
		QVERIFY(pki.revokeHost(QStringLiteral("pc01.example")).has_value());
		QVERIFY(SecretStore::remove(secret));

		const auto issueLogMissing = secret == QLatin1String(PkiAuthority::IssueLogSecret);
		QCOMPARE(pki.issueLog().has_value(), issueLogMissing == false);
		QCOMPARE(pki.state().has_value(), issueLogMissing);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		if (issueLogMissing)
		{
			QVERIFY(pki.effectiveRevokedSerials({}).has_value() == false);
			QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value() == false);
			QVERIFY(pki.isClockRolledBack());
		}
		else
		{
			QVERIFY(pki.updateState([](PkiState&) { return true; }) == false);
		}
		QVERIFY(m_storage.m_secrets.find(secret) == m_storage.m_secrets.end());
	}

	// a revoked host comes back only through Replace, a key is certified once (review F5)
	void revokedHostAndKeyReuse()
	{
		setupCa();
		auto pki = authority();
		auto firstRequest = issueRequest(IssueKind::New, {QStringLiteral("pc01.example")});
		const auto first = pki.issue(firstRequest);
		QVERIFY(first.has_value());
		QVERIFY(pki.revokeSerial(first->entry.serial).has_value());

		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value() == false);
		QVERIFY(issueNew(QStringLiteral("PC01.example")).has_value() == false);

		// the revoked key, also for other names and as replacement
		auto otherName = issueRequest(IssueKind::New, {QStringLiteral("pc02.example")});
		otherName.request = firstRequest.request;
		QVERIFY(pki.issue(otherName).has_value() == false);
		auto replacement = issueRequest(IssueKind::Replace, {QStringLiteral("pc01.example")});
		replacement.request = firstRequest.request;
		QVERIFY(pki.issue(replacement).has_value() == false);

		replacement.request = request();
		QVERIFY(pki.issue(replacement).has_value());

		// an issued key for a second name
		auto secondName = issueRequest(IssueKind::New, {QStringLiteral("pc03.example")});
		secondName.request = replacement.request;
		QVERIFY(pki.issue(secondName).has_value() == false);

		// expired revocations don't block
		m_now = m_now.addDays(731);
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
	}

	// names longer than the 64 characters of a CN (review F6)
	void longDnsName()
	{
		setupCa();
		const QString longName = QString(60, QLatin1Char('a')) + QStringLiteral(".school.example");
		auto pki = authority();
		const auto result = pki.issue(issueRequest(IssueKind::New, {longName}));
		QVERIFY(result.has_value());
		QCOMPARE(result->certificate.subjectCommonName(), QString(60, QLatin1Char('a')));
		QCOMPARE(result->certificate.dnsNames(), QStringList{longName});

		const auto withShortName =
			pki.issue(issueRequest(IssueKind::New, {QStringLiteral("b") + longName, QStringLiteral("pc02")}));
		QVERIFY(withShortName.has_value());
		QCOMPARE(withShortName->certificate.subjectCommonName(), QStringLiteral("pc02"));
	}

	// nothing the parser would refuse is stored (review F8)
	void invalidStateNotWritten()
	{
		setupCa();
		auto pki = authority();
		QVERIFY(pki.updateState([](PkiState& state) {
			state.tokenGeneration = 0;
			return true;
		}) == false);
		QVERIFY(pki.updateState([](PkiState& state) {
			state.openUntil = -1;
			return true;
		}) == false);
		QVERIFY(pki.state().has_value());
		QCOMPARE(pki.state()->tokenGeneration, qint64(1));
	}

	// a stored issue log of another CA is never combined with a restored CA (review F2)
	void importWithIssueLogOfOtherCa()
	{
		setupCa();
		auto pki = authority();
		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), true);
		QVERIFY(backup.has_value());

		m_storage.m_secrets.clear();
		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		const auto otherLog = m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret));
		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::CaKeySecret)));

		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)) == false);
		QVERIFY(PkiAuthority::isCaHost() == false);
		QCOMPARE(m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret)), otherLog);

		// restored from the backup's own log once the other one is archived
		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::IssueLogSecret)));
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)));
		QVERIFY(storedLog().isEmpty());
		QCOMPARE(pki.state()->issueLogIncompleteSince, qint64(0));
		// the state of the other CA left on this host: policy kept, token generation incremented
		QCOMPARE(pki.state()->tokenGeneration, qint64(2));
	}

	// 06-pki.md §11.1 the CA host's own certificate
	void localHostCertificate()
	{
		setupCa();
		auto pki = authority();
		QVERIFY(pki.issueLocalHostCertificate(730, QStringList{QStringLiteral("ca.school.example")}).has_value() == false);

		const auto hostKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(SecretStore::write(QLatin1String(PkiAuthority::HostKeySecret), *hostKey->toPkcs8Der()));

		const auto first = pki.issueLocalHostCertificate(730, QStringList{QStringLiteral("ca.school.example"), QStringLiteral("ca")});
		QVERIFY(first.has_value());
		QVERIFY(first->certificate.publicKey() == hostKey->publicKey());
		QCOMPARE(first->certificate.dnsNames(), QStringList({QStringLiteral("ca.school.example"), QStringLiteral("ca")}));
		QCOMPARE(first->entry.approver, QStringLiteral("local"));
		QCOMPARE(first->entry.nameSource, PkiIssueLogEntry::NameSource::Local);
		QCOMPARE(first->entry.sourceAddress, QString());

		const auto second = pki.issueLocalHostCertificate(730, QStringList{QStringLiteral("ca.school.example")});
		QVERIFY(second.has_value());
		QCOMPARE(second->supersededSerials, QStringList{first->entry.serial});

		QVERIFY(pki.issueLocalHostCertificate(730, QStringList{}).has_value() == false);

		// a valid certificate of another host for one of the names is not taken over
		const auto other = issueNew(QStringLiteral("ca-alias.school.example"));
		QVERIFY(other.has_value());
		QVERIFY(pki.issueLocalHostCertificate(730, QStringList{QStringLiteral("ca.school.example"), QStringLiteral("ca-alias.school.example")})
					.has_value() == false);
		QCOMPARE(storedLog().entry(other->entry.serial)->state, State::Issued);
		QCOMPARE(storedLog().entry(second->entry.serial)->state, State::Issued);

		// once revoked, or expired
		QVERIFY(pki.revokeSerial(other->entry.serial).has_value());
		QVERIFY(pki.issueLocalHostCertificate(730, QStringList{QStringLiteral("ca.school.example"), QStringLiteral("ca-alias.school.example")})
					.has_value());
		const auto expiring = issueNew(QStringLiteral("ca-other.school.example"));
		QVERIFY(expiring.has_value());
		m_now = expiring->certificate.notAfter().addSecs(1);
		QVERIFY(pki.issueLocalHostCertificate(30, QStringList{QStringLiteral("ca-other.school.example")}).has_value());
	}

	// 06-pki.md §11.1 forced backup
	void backupRoundTrip()
	{
		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		auto pki = authority();
		const auto caCertificate = pki.caCertificate();

		// too short
		QVERIFY(pki.exportCaBackup(QByteArray("short"), false).has_value() == false);

		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), true);
		QVERIFY(backup.has_value());
		QCOMPARE(backup->value(QStringLiteral("kind")).toString(), QStringLiteral("veyon-ca-key"));
		QCOMPARE(backup->value(QStringLiteral("kdf")).toString(), QStringLiteral("scrypt"));
		// no plaintext key material in the document
		const auto caKeyDer = m_storage.value(QLatin1String(PkiAuthority::CaKeySecret));
		const auto documentJson = QJsonDocument(*backup).toJson();
		QVERIFY(documentJson.contains(caKeyDer.toBase64()) == false);
		QVERIFY(documentJson.contains(caKeyDer.mid(32, 16).toBase64()) == false);

		QCOMPARE(pki.state()->caBackupVerifiedAt, qint64(0));
		m_now = m_now.addSecs(10);
		QVERIFY(pki.verifyCaBackup(*backup, QByteArray(Passphrase)));
		QCOMPARE(pki.state()->caBackupVerifiedAt, m_now.toSecsSinceEpoch());

		QVERIFY(pki.verifyCaBackup(*backup, QByteArray("wrong passphrase!")) == false);

		// restore on a new host
		m_storage.m_secrets.clear();
		QVERIFY(PkiAuthority::isCaHost() == false);
		QVERIFY(pki.importCaBackup(*backup, QByteArray("wrong passphrase!")) == false);
		QVERIFY(PkiAuthority::isCaHost() == false);
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)));
		QVERIFY(pki.caCertificate() == caCertificate);
		QCOMPARE(storedLog().entries().size(), qsizetype(1));
		QCOMPARE(pki.state()->issueLogIncompleteSince, qint64(0));
		const auto tokenKey = PrivateKey::fromPkcs8Der(m_storage.value(QLatin1String(PkiAuthority::TokenSigningKeySecret)));
		QVERIFY(tokenKey.has_value());

		// the log of the backup counts: pc01 still has a valid certificate
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value() == false);
		QVERIFY(issueNew(QStringLiteral("pc02.example")).has_value());

		// never over an existing CA
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)) == false);
		QCOMPARE(storedLog().entries().size(), qsizetype(2));
	}

	void backupWithoutIssueLog()
	{
		setupCa();
		QVERIFY(issueNew(QStringLiteral("pc01.example")).has_value());
		auto pki = authority();
		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), false);
		QVERIFY(backup.has_value());

		// host keeps its issue log (e.g. CA key removed by mistake): it is kept
		const auto log = m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret));
		QVERIFY(SecretStore::remove(QLatin1String(PkiAuthority::CaKeySecret)));
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)));
		QCOMPARE(m_storage.value(QLatin1String(PkiAuthority::IssueLogSecret)), log);
		QCOMPARE(pki.state()->issueLogIncompleteSince, qint64(0));

		// new host: no issue log at all
		m_storage.m_secrets.clear();
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)));
		QCOMPARE(pki.state()->issueLogIncompleteSince, m_now.toSecsSinceEpoch());
		QVERIFY(storedLog().isEmpty());
	}

	void backupOfOtherCa()
	{
		setupCa();
		auto pki = authority();
		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), false);
		m_storage.m_secrets.clear();
		setupCa();
		QVERIFY(pki.verifyCaBackup(*backup, QByteArray(Passphrase)) == false);
		QCOMPARE(pki.state()->caBackupVerifiedAt, qint64(0));
	}

	void backupTampered_data()
	{
		QTest::addColumn<QString>("member");
		QTest::addColumn<QJsonValue>("value");
		QTest::newRow("kind secrets") << QStringLiteral("kind") << QJsonValue(QStringLiteral("veyon-secrets"));
		QTest::newRow("kdf params") << QStringLiteral("kdfParams")
									<< QJsonValue(QJsonObject{{QStringLiteral("N"), 16384}, {QStringLiteral("r"), 8}, {QStringLiteral("p"), 1}});
		QTest::newRow("salt") << QStringLiteral("salt") << QJsonValue(QStringLiteral("AAAAAAAAAAAAAAAAAAAAAA=="));
		QTest::newRow("version") << QStringLiteral("v") << QJsonValue(2);
		QTest::newRow("no ct") << QStringLiteral("ct") << QJsonValue(QJsonValue::Undefined);
	}

	void backupTampered()
	{
		QFETCH(QString, member);
		QFETCH(QJsonValue, value);

		setupCa();
		auto pki = authority();
		auto backup = pki.exportCaBackup(QByteArray(Passphrase), false);
		QVERIFY(backup.has_value());
		if (value.isUndefined())
		{
			backup->remove(member);
		}
		else
		{
			(*backup)[member] = value;
		}
		QVERIFY(pki.verifyCaBackup(*backup, QByteArray(Passphrase)) == false);
		m_storage.m_secrets.clear();
		QVERIFY(pki.importCaBackup(*backup, QByteArray(Passphrase)) == false);
		QVERIFY(m_storage.m_secrets.empty());
	}

	void backupCiphertextModified()
	{
		setupCa();
		auto pki = authority();
		auto backup = pki.exportCaBackup(QByteArray(Passphrase), false);
		auto ciphertext = QByteArray::fromBase64(backup->value(QStringLiteral("ct")).toString().toLatin1());
		ciphertext[ciphertext.size() / 2] = char(ciphertext.at(ciphertext.size() / 2) ^ 1);
		(*backup)[QStringLiteral("ct")] = QString::fromLatin1(ciphertext.toBase64());
		QVERIFY(pki.verifyCaBackup(*backup, QByteArray(Passphrase)) == false);
	}

	// the kinds are never interchangeable
	void backupKindSeparation()
	{
		setupCa();
		auto pki = authority();
		const auto backup = pki.exportCaBackup(QByteArray(Passphrase), false);
		QVERIFY(SecretExport::decrypt(*backup, QByteArray(Passphrase)).has_value() == false);
		QVERIFY(SecretExport::decrypt(*backup, QByteArray(Passphrase), SecretExport::Kind::CaKey).has_value());

		SecretExport::Secrets secrets;
		secrets.emplace(QLatin1String(PkiAuthority::CaKeySecret), SecureBuffer::fromByteArray(m_storage.value(QLatin1String(PkiAuthority::CaKeySecret))));
		secrets.emplace(QLatin1String(PkiAuthority::CaCertificateSecret), SecureBuffer::fromByteArray(m_storage.value(QLatin1String(PkiAuthority::CaCertificateSecret))));
		const auto secretsDocument = SecretExport::encrypt(secrets, QByteArray(Passphrase));
		QVERIFY(secretsDocument.has_value());
		m_storage.m_secrets.clear();
		QVERIFY(pki.importCaBackup(*secretsDocument, QByteArray(Passphrase)) == false);
		// relabelling doesn't help: the kind is part of the associated data
		auto relabelled = *secretsDocument;
		relabelled[QStringLiteral("kind")] = QStringLiteral("veyon-ca-key");
		QVERIFY(pki.importCaBackup(relabelled, QByteArray(Passphrase)) == false);
	}

	// format KAT: a document built independently of SecretExport
	void backupFormat()
	{
		setupCa();
		auto pki = authority();
		const auto caCertificate = pki.caCertificate();
		const QJsonObject secrets{
			{QLatin1String(PkiAuthority::CaKeySecret), QString::fromLatin1(m_storage.value(QLatin1String(PkiAuthority::CaKeySecret)).toBase64())},
			{QLatin1String(PkiAuthority::CaCertificateSecret), QString::fromLatin1(caCertificate->toPem().toBase64())},
		};

		const auto document = handMadeDocument(QStringLiteral("veyon-ca-key"), secrets);
		QVERIFY(pki.verifyCaBackup(document, QByteArray(Passphrase)));
		m_storage.m_secrets.clear();
		QVERIFY(pki.importCaBackup(document, QByteArray(Passphrase)));
		QVERIFY(pki.caCertificate() == caCertificate);

		// configuration exports keep their associated data ("veyon-secrets v1 ...")
		const auto secretsDocument = handMadeDocument(QStringLiteral("veyon-secrets"),
													  QJsonObject{{QStringLiteral("ldap/bindPassword"), QStringLiteral("c2VjcmV0")}});
		const auto decrypted = SecretExport::decrypt(secretsDocument, QByteArray(Passphrase));
		QVERIFY(decrypted.has_value());
		QCOMPARE(decrypted->at(QStringLiteral("ldap/bindPassword")).toUnprotectedByteArray(), QByteArray("secret"));
	}

	void backupContentValidation_data()
	{
		QTest::addColumn<QString>("case_");
		QTest::newRow("no certificate") << QStringLiteral("noCertificate");
		QTest::newRow("no key") << QStringLiteral("noKey");
		QTest::newRow("extra secret") << QStringLiteral("extra");
		QTest::newRow("other key") << QStringLiteral("otherKey");
		QTest::newRow("end-entity certificate") << QStringLiteral("endEntity");
		QTest::newRow("Ed25519 key") << QStringLiteral("ed25519");
		QTest::newRow("damaged issue log") << QStringLiteral("issueLog");
	}

	void backupContentValidation()
	{
		QFETCH(QString, case_);

		setupCa();
		auto pki = authority();
		const auto issued = issueNew(QStringLiteral("pc01.example"));
		const auto caKeyDer = m_storage.value(QLatin1String(PkiAuthority::CaKeySecret));
		const auto caCertificatePem = pki.caCertificate()->toPem();

		QJsonObject secrets{
			{QLatin1String(PkiAuthority::CaKeySecret), QString::fromLatin1(caKeyDer.toBase64())},
			{QLatin1String(PkiAuthority::CaCertificateSecret), QString::fromLatin1(caCertificatePem.toBase64())},
		};
		const auto setSecret = [&secrets](const char* key, const QByteArray& value) {
			secrets[QLatin1String(key)] = QString::fromLatin1(value.toBase64());
		};

		if (case_ == QLatin1String("noCertificate"))
		{
			secrets.remove(QLatin1String(PkiAuthority::CaCertificateSecret));
		}
		else if (case_ == QLatin1String("noKey"))
		{
			secrets.remove(QLatin1String(PkiAuthority::CaKeySecret));
		}
		else if (case_ == QLatin1String("extra"))
		{
			setSecret(PkiAuthority::TokenSigningKeySecret, m_storage.value(QLatin1String(PkiAuthority::TokenSigningKeySecret)));
		}
		else if (case_ == QLatin1String("otherKey"))
		{
			setSecret(PkiAuthority::CaKeySecret, PrivateKey::generate(KeyAlgorithm::EcP256)->toPkcs8Der()->toUnprotectedByteArray());
		}
		else if (case_ == QLatin1String("endEntity"))
		{
			setSecret(PkiAuthority::CaCertificateSecret, issued->certificate.toPem());
		}
		else if (case_ == QLatin1String("ed25519"))
		{
			setSecret(PkiAuthority::CaKeySecret, PrivateKey::generate(KeyAlgorithm::Ed25519)->toPkcs8Der()->toUnprotectedByteArray());
		}
		else if (case_ == QLatin1String("issueLog"))
		{
			setSecret(PkiAuthority::IssueLogSecret, QByteArray(R"({"v":1})"));
		}

		const auto document = handMadeDocument(QStringLiteral("veyon-ca-key"), secrets);
		QVERIFY(pki.verifyCaBackup(document, QByteArray(Passphrase)) == false);
		m_storage.m_secrets.clear();
		QVERIFY(pki.importCaBackup(document, QByteArray(Passphrase)) == false);
		QVERIFY(m_storage.m_secrets.empty());
	}

	// SecretExport: the plaintext limit is checked before the conversion to a SecureBuffer
	void secretExportSizeLimit()
	{
		SecretExport::Secrets secrets;
		secrets.emplace(QStringLiteral("ldap/bindPassword"), SecureBuffer(SecretExport::MaximumPlaintextSize));
		QVERIFY(SecretExport::encrypt(secrets, QByteArray(Passphrase)).has_value() == false);
	}

	// read-modify-write sequences of several threads don't lose updates
	void concurrentIssuing()
	{
		setupCa();
		static constexpr int Threads = 4;
		static constexpr int CertificatesPerThread = 5;

		std::vector<std::thread> threads;
		std::atomic<int> failures{0};
		for (int thread = 0; thread < Threads; ++thread)
		{
			threads.emplace_back([this, thread, &failures]() {
				auto pki = authority();
				for (int i = 0; i < CertificatesPerThread; ++i)
				{
					auto issueRequest = this->issueRequest(IssueKind::New, {QStringLiteral("pc%1-%2.example").arg(thread).arg(i)});
					if (pki.issue(issueRequest).has_value() == false)
					{
						++failures;
					}
				}
			});
		}
		for (auto& thread : threads)
		{
			thread.join();
		}

		QCOMPARE(failures.load(), 0);
		QCOMPARE(storedLog().entries().size(), qsizetype(Threads * CertificatesPerThread));
	}

#if defined(Q_OS_UNIX)
	// the lock file of the Unix backend serialises processes (here: a lock held by another QLockFile)
	void scopeLockFile()
	{
		QTemporaryDir directory;
		UnixSecretStorage storage(directory.filePath(QStringLiteral("secrets.d")), geteuid());
		QVERIFY(storage.prepareStorage());
		SecretStore::setTestBackend(&storage, VeyonCore::InitializationFlag::SecretStore);

		const auto lockFilePath = storage.lockFilePath(QStringLiteral("pki"));
		QVERIFY(lockFilePath.has_value());
		QCOMPARE(*lockFilePath, directory.filePath(QStringLiteral("secrets.d/.pki.lock")));

		{
			auto lock = SecretStore::lockScope(QStringLiteral("pki"), 100);
			QVERIFY(lock != nullptr);
			QVERIFY(QFile::exists(*lockFilePath));
			// never listed as a secret
			QVERIFY(SecretStore::keys().isEmpty());
		}
		QVERIFY(QFile::exists(*lockFilePath) == false);

		QLockFile otherProcessLock(*lockFilePath);
		QVERIFY(otherProcessLock.tryLock(0));
		QVERIFY(SecretStore::lockScope(QStringLiteral("pki"), 100) == nullptr);
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("School"), {}}).has_value() == false);
		otherProcessLock.unlock();

		QVERIFY(pki.createCa({QStringLiteral("School"), {}}).has_value());
		QVERIFY(pki.issue(issueRequest(IssueKind::New, {QStringLiteral("pc01.example")})).has_value());
		QVERIFY(SecretStore::keys().contains(QLatin1String(PkiAuthority::IssueLogSecret)));
		QVERIFY(QFile::exists(directory.filePath(QStringLiteral("secrets.d/pki__issueLog"))));

		// an untrusted directory: no lock
		QVERIFY(QFile::setPermissions(directory.filePath(QStringLiteral("secrets.d")),
									  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadOther | QFile::ExeOther));
		QVERIFY(storage.lockFilePath(QStringLiteral("pki")).has_value() == false);
		QVERIFY(SecretStore::lockScope(QStringLiteral("pki"), 100) == nullptr);
	}
#endif

	void scopeLockValidation()
	{
		QVERIFY(SecretStore::lockScope(QStringLiteral("Pki"), 100) == nullptr);
		QVERIFY(SecretStore::lockScope(QString(), 100) == nullptr);
		QVERIFY(SecretStore::lockScope(QStringLiteral("pki/x"), 100) == nullptr);
		{
			auto lock = SecretStore::lockScope(QStringLiteral("pki"), 100);
			QVERIFY(lock != nullptr);
			// no nesting, also not with another scope
			QVERIFY(SecretStore::lockScope(QStringLiteral("pki"), 100) == nullptr);
			QVERIFY(SecretStore::lockScope(QStringLiteral("tls"), 100) == nullptr);
			// held by this thread: other threads wait and time out
			std::unique_ptr<SecretStore::ScopeLock> otherLock;
			std::thread([&otherLock]() { otherLock = SecretStore::lockScope(QStringLiteral("pki"), 50); }).join();
			QVERIFY(otherLock == nullptr);
		}
		QVERIFY(SecretStore::lockScope(QStringLiteral("pki"), 100) != nullptr);

		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlags());
		QVERIFY(SecretStore::lockScope(QStringLiteral("pki"), 100) == nullptr);
	}
};


QTEST_GUILESS_MAIN(PkiAuthorityTest)
#include "PkiAuthorityTest.moc"
