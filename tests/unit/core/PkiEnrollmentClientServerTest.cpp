// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "CertificateDirectoryTestEnvironment.h"
#include "Configuration/JsonStore.h"
#include "MemorySecretStorage.h"
#include "PkiAuthority.h"
#include "PkiEnrollmentServer.h"
#include "PkiNameBinding.h"
#include "TlsHostCredentialInstaller.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "pki/PkiEnrollmentClient.h"

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using State = PkiEnrollmentClientState;

static constexpr qint64 Day = 24 * 60 * 60;


class DirectoryResolver : public PkiNameResolver
{
public:
	std::optional<DirectoryObjectList> hosts() override
	{
		return objects;
	}

	std::optional<QList<QHostAddress>> lookupHost(const QString& name) override
	{
		Q_UNUSED(name)
		return std::nullopt;
	}

	QString lookupAddress(const QHostAddress& address) override
	{
		Q_UNUSED(address)
		return {};
	}

	DirectoryObjectList objects;
};



// PkiAuthority of the CA host (as PkiLocalAuthority, with the clock of the test)
class AuthorityAdapter : public PkiEnrollmentClient::LocalAuthority
{
public:
	explicit AuthorityAdapter(PkiAuthority& authority) :
		m_authority(authority)
	{
	}

	std::optional<bool> isCaHost() override
	{
		return PkiAuthority::isCaHost();
	}

	std::optional<Certificate> caCertificate() override
	{
		return m_authority.caCertificate();
	}

	std::optional<QStringList> revokedSerials(const QStringList& configured) override
	{
		return m_authority.effectiveRevokedSerials(configured);
	}

	std::optional<QByteArray> issueLocalHostCertificate(const VeyonConfiguration& configuration, const PrivateKey* key) override
	{
		Q_UNUSED(configuration)
		const auto result = m_authority.issueLocalHostCertificate(PkiAuthority::DefaultValidityDays, std::nullopt, key);
		return result.has_value() ? std::optional<QByteArray>(result->chainPem) : std::nullopt;
	}

	QString lastError() const override
	{
		return m_authority.lastError();
	}

private:
	PkiAuthority& m_authority;
};



// PkiEnrollmentClient with PkiEnrollmentHttpTransport against PkiEnrollmentServer and PkiAuthority
// (WP11d) on the loopback interface, with every HTTP transport of the server (WP11h)
class PkiEnrollmentClientServerTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QTemporaryDir m_directory;
	DirectoryResolver m_resolver;
	PkiEnrollmentHandler::Settings m_settings;
	QDateTime m_serverTime;
	qint64 m_clientOffset = 0;
	TlsDefaultHostCertificate::HostIdentity m_hostIdentity;
	std::unique_ptr<Configuration::JsonStore> m_store;
	std::unique_ptr<VeyonConfiguration> m_configuration;
	std::unique_ptr<PkiEnrollmentServer> m_server;
	PkiEnrollmentHttpTransport m_transport;
	int m_testNumber = 0;
	bool m_filesWritable = false;

	PkiAuthority authority()
	{
		return PkiAuthority([this]() { return m_serverTime; });
	}

	PkiEnrollmentClient client(PkiEnrollmentClient::LocalAuthority* localAuthority = nullptr)
	{
		return PkiEnrollmentClient({&m_transport, localAuthority, [this]() { return m_serverTime.addSecs(m_clientOffset); }, []() { return 0.5; }, []() { return QStringLiteral("pc01"); }, {}, [this]() { return m_hostIdentity; }});
	}

	QString certificateFile() const
	{
		return m_directory.filePath(QStringLiteral("t%1/host.pem").arg(m_testNumber));
	}

	std::optional<Certificate> installedLeaf() const
	{
		QFile file(certificateFile());
		const auto chain = file.open(QFile::ReadOnly) ? Certificate::chainFromPem(file.readAll()) : std::nullopt;
		return chain.has_value() && chain->isEmpty() == false ? std::optional<Certificate>(chain->constFirst()) : std::nullopt;
	}

	std::optional<PrivateKey> hostKey()
	{
		const auto der = SecretStore::read(TlsHostCredentials::PrivateKeySecret);
		return der.has_value() ? PrivateKey::fromPkcs8Der(*der) : std::nullopt;
	}

	// CA, enrollment server on 127.0.0.1 and the configuration of a host with the trust bundle
	void setup(PkiState::Policy policy)
	{
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("Test School"), QStringLiteral("Test Org")}).has_value());
		QVERIFY(pki.updateState([&](PkiState& state) {
			state.policy = policy;
			state.openUntil = m_serverTime.toSecsSinceEpoch() + Day;
			return true;
		}));

		const auto serverKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		PkiAuthority::IssueRequest request;
		request.kind = PkiAuthority::IssueKind::New;
		request.request = CertificateRequest::create(*serverKey, QStringLiteral("x")).value_or(CertificateRequest{});
		// a DNS name only: an IP SAN 127.0.0.1 would conflict with the host's address
		request.dnsNames = QStringList{QStringLiteral("localhost")};
		request.sourceAddress = QHostAddress::LocalHost;
		request.approver = QStringLiteral("admin");
		const auto serverCertificate = pki.issue(request);
		QVERIFY(serverCertificate.has_value());

		QFETCH_GLOBAL(PkiEnrollmentServer::Transport, transport);
		m_server = std::make_unique<PkiEnrollmentServer>(m_resolver, m_settings, [this]() { return m_serverTime; });
		QVERIFY(m_server->start(QHostAddress::LocalHost, 0, QSslCertificate::fromData(serverCertificate->chainPem, QSsl::Pem),
								QSslKey(serverKey->toPkcs8Pem()->toUnprotectedByteArray(), QSsl::Ec, QSsl::Pem), transport));

		m_configuration->setTlsCaCertificate(QString::fromLatin1(pki.caCertificate()->toPem()));
		m_configuration->setTlsEnrollmentUrl(QStringLiteral("https://localhost:%1").arg(m_server->serverPort()));
		const auto token = pki.createEnrollmentToken();
		QVERIFY(token.has_value());
		QVERIFY(SecretStore::write(QStringLiteral("tls/enrollmentToken"), Veyon::Crypto::SecureBuffer::fromByteArray(*token)));

		// the host is known to the directory with its (loopback) address
		DirectoryObject host(DirectoryObject::Type::Host, QStringLiteral("pc01"), QStringLiteral("127.0.0.1"), {}, {},
							 QUuid::createUuid());
		host.setDnsHostName(QStringLiteral("pc01.school.example"));
		m_resolver.objects = {host};
	}

private Q_SLOTS:
	// every test against every HTTP transport of this build (WP11h)
	void initTestCase_data()
	{
		QTest::addColumn<PkiEnrollmentServer::Transport>("transport");
		QTest::newRow("minimal") << PkiEnrollmentServer::Transport::Minimal;
		if (PkiEnrollmentServer::isTransportAvailable(PkiEnrollmentServer::Transport::HttpServer))
		{
			QTest::newRow("qhttpserver") << PkiEnrollmentServer::Transport::HttpServer;
		}
	}

	void initTestCase()
	{
		QVERIFY(m_directory.isValid());
		// see PkiEnrollmentClientTest
		CertificateDirectoryTestEnvironment::prepare();
		if (State{}.save(m_directory.filePath(QStringLiteral("probe.json"))) == false)
		{
			QVERIFY2(CertificateDirectoryTestEnvironment::refusesTemporaryDirectories(),
					 "the certificate directory checks refuse the temporary directory");
			QSKIP("the certificate directory checks refuse the temporary directory (untrusted root directory)");
		}
	}

	void init()
	{
		m_storage.m_secrets.clear();
		m_storage.m_unreadable.clear();
		m_storage.m_failWrites = false;
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);

		++m_testNumber;
		QVERIFY(QDir().mkpath(QFileInfo(certificateFile()).path()));
		m_store = std::make_unique<Configuration::JsonStore>(
			Configuration::Store::Scope::System, m_directory.filePath(QStringLiteral("config%1.json").arg(m_testNumber)));
		m_configuration = std::make_unique<VeyonConfiguration>(m_store.get());
		m_configuration->setTlsHostCertificateFile(certificateFile());

		// the TLS handshake checks the server certificate against the real time
		m_serverTime = QDateTime::currentDateTimeUtc();
		m_clientOffset = 0;
		m_hostIdentity = {QStringLiteral("pc01"), QStringLiteral("pc01.school.example"), {}};
		m_settings = {};
		// the client connects through loopback, which the server refuses for requests of the CA host
		m_settings.isLocalAddress = [](const QHostAddress&) { return false; };
		m_resolver = {};
	}

	void cleanup()
	{
		if (m_server)
		{
			m_server->stop();
			m_server.reset();
		}
		m_configuration.reset();
		m_store.reset();
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	void enrollAutoAndRenew()
	{
		m_settings.validityDays = 60;
		setup(PkiState::Policy::Auto);
		auto enrollmentClient = client();

		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastError, QString());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		const auto leaf = installedLeaf();
		QVERIFY(leaf.has_value());
		QCOMPARE(leaf->dnsNames().constFirst(), QStringLiteral("pc01.school.example"));
		QCOMPARE(leaf->publicKey(), hostKey()->publicKey());
		QCOMPARE(TlsHostCredentials::status(*m_configuration, m_serverTime).error, TlsHostCredentials::Error::None);
		const auto loaded = TlsHostCredentials::load(*m_configuration);
		QVERIFY(loaded.has_value());

		auto pki = authority();
		QCOMPARE(pki.issueLog()->entries().size(), 2); // server certificate + host

		// enrolled (classified a second later)
		m_clientOffset = 1;
		QCOMPARE(enrollmentClient.step(*m_configuration), PkiEnrollmentClient::EnrolledCheckSeconds);

		// renewal at half of the 60 days (RenewBeforeDays 180)
		m_clientOffset = 0;
		m_serverTime = m_serverTime.addSecs(31 * Day);
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastError, QString());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		const auto renewed = installedLeaf();
		QVERIFY(renewed->serialNumberHex() != leaf->serialNumberHex());
		QCOMPARE(renewed->publicKey(), hostKey()->publicKey());
		QVERIFY(renewed->publicKey() != leaf->publicKey());
		QCOMPARE(pki.issueLog()->entries().constLast().approver, QStringLiteral("renew"));
	}

	void enrollApprove()
	{
		setup(PkiState::Policy::Approve);
		m_resolver.objects.clear(); // unknown host
		auto enrollmentClient = client();

		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		QVERIFY(enrollmentClient.state().pendingId.size() == 32);

		enrollmentClient.step(*m_configuration, true);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);

		auto pki = authority();
		QVERIFY(pki.approveRequest(1, QStringLiteral("admin")).has_value());
		enrollmentClient.step(*m_configuration, true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		QVERIFY(installedLeaf().has_value());
	}

	void enrollDenied()
	{
		setup(PkiState::Policy::Approve);
		m_resolver.objects.clear();
		auto enrollmentClient = client();
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);

		auto pki = authority();
		QVERIFY(pki.denyRequest(1, QStringLiteral("admin")));
		enrollmentClient.step(*m_configuration, true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Denied);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Denied);
		QVERIFY(installedLeaf().has_value() == false);
	}

	void enrollmentClosedAndInvalidToken()
	{
		setup(PkiState::Policy::Auto);
		auto pki = authority();
		// enrollment closed by the policy (closing the window would also invalidate the token)
		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Closed;
			return true;
		}));
		auto enrollmentClient = client();
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::EnrollmentClosed);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Closed);

		QVERIFY(SecretStore::write(QStringLiteral("tls/enrollmentToken"), Veyon::Crypto::SecureBuffer::fromByteArray(QByteArrayLiteral("aaaa.bbbb.cccc"))));
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::InvalidToken);
	}

	void serverNameMismatch()
	{
		setup(PkiState::Policy::Auto);
		// the certificate of the server has no IP SAN (TLS/Enrollment/ServerNameCheck Strict)
		m_configuration->setTlsEnrollmentUrl(QStringLiteral("https://127.0.0.1:%1").arg(m_server->serverPort()));
		auto enrollmentClient = client();
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Verification);
		QVERIFY(installedLeaf().has_value() == false);
		QCOMPARE(authority().issueLog()->entries().size(), 1);
	}

	void caHost()
	{
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("Test School"), QStringLiteral("Test Org")}).has_value());
		m_configuration->setTlsCaCertificate(QString::fromLatin1(pki.caCertificate()->toPem()));
		// the default self-signed pair of the CA host
		const auto key = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *key->toPkcs8Der()));

		// the local certificate names this computer (PkiAuthority::localHostNames())
		m_hostIdentity = TlsDefaultHostCertificate::currentHostIdentity();
		AuthorityAdapter adapter(pki);
		auto enrollmentClient = client(&adapter);
		enrollmentClient.step(*m_configuration);
		QCOMPARE(enrollmentClient.state().lastError, QString());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		// with a new key (maintainer decision Q1)
		QVERIFY(installedLeaf()->publicKey() != key->publicKey());
		QCOMPARE(installedLeaf()->publicKey(), PrivateKey::fromPkcs8Der(*SecretStore::read(TlsHostCredentials::PrivateKeySecret))->publicKey());
		QVERIFY(installedLeaf()->isSignedBy(pki.caCertificate()->publicKey()));

		m_clientOffset = 1;
		QCOMPARE(enrollmentClient.step(*m_configuration), PkiEnrollmentClient::EnrolledCheckSeconds);
		QCOMPARE(pki.issueLog()->entries().size(), 1);
	}
};


QTEST_GUILESS_MAIN(PkiEnrollmentClientServerTest)
#include "PkiEnrollmentClientServerTest.moc"
