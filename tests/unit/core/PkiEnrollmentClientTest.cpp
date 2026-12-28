// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QTemporaryDir>
#include <QtTest>

#include "CertificateDirectoryTestEnvironment.h"
#include "CertificateRequest.h"
#include "Configuration/JsonStore.h"
#include "MemorySecretStorage.h"
#include "PkiTestCertificates.h"
#include "TlsHostCredentialInstaller.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "pki/PkiEnrollmentClient.h"

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::Internal::Access;
using Protocol = PkiEnrollmentProtocol;
using State = PkiEnrollmentClientState;
using Error = PkiEnrollmentHttpClient::Error;

static constexpr qint64 Day = 24 * 60 * 60;
static const auto Token = QByteArrayLiteral("aaaa.bbbb.cccc");
static const auto HostName = QStringLiteral("pc01.school.example");

// copies: a reference to a static data member of the exported PkiEnrollmentProtocol (e.g. by the
// comparison operators of QByteArray) would need an import of it on Windows
static const char* const EnrollPath = PkiEnrollmentProtocol::EnrollPath;
static const char* const RenewPath = PkiEnrollmentProtocol::RenewPath;
static const char* const ChallengePath = PkiEnrollmentProtocol::ChallengePath;
static const char* const RequestsPathPrefix = PkiEnrollmentProtocol::RequestsPathPrefix;


// enrollment server of the tests: a CA that answers as configured and records the requests
class FakeServer : public PkiEnrollmentClient::Transport
{
public:
	enum class Mode {
		Issue,
		Pending,
		Deny,
		Expire,
		Error, // errorStatus/errorCode
		TransportError,
		WrongKey, // a valid chain for another key
		OtherCa,  // a chain of another CA
	};

	struct Received
	{
		QByteArray method;
		QByteArray path;
		QByteArray body;
	};

	FakeServer(const PrivateKey& caKey, const Certificate& caCertificate, const QDateTime* now) :
		m_caKey(caKey),
		m_caCertificate(caCertificate),
		m_now(now)
	{
	}

	PkiEnrollmentHttpClient::Result exchange(const VeyonConfiguration& configuration, const PkiEnrollmentHttpClient::Url& url,
											 const PkiEnrollmentHttpClient::Request& request) override
	{
		Q_UNUSED(configuration)
		Q_UNUSED(url)

		received.append({request.method, request.path, request.body});

		PkiEnrollmentHttpClient::Result result;
		if (mode == Mode::TransportError)
		{
			result.error = Error::Unreachable;
			result.errorString = QStringLiteral("connection refused");
			return result;
		}

		if (request.method == "GET" && request.path == ChallengePath)
		{
			nonce = QByteArray(Protocol::NonceSize, 'n');
			nonce[0] = char(received.size());
			return response(200, Protocol::ChallengeResponse{nonce}.toJson());
		}

		if (mode == Mode::Error)
		{
			auto errorResponse = response(errorStatus, errorCode.has_value() ? Protocol::errorDocument(*errorCode, QStringLiteral("test")) : QByteArray{});
			errorResponse.response.retryAfterSeconds = retryAfter;
			return errorResponse;
		}

		Protocol::Endpoint endpoint = Protocol::Endpoint::Enroll;
		QByteArray csrPem;
		if (request.path == EnrollPath)
		{
			const auto enrollRequest = Protocol::EnrollRequest::fromJson(*Protocol::parseJsonObject(request.body, 1 << 20));
			if (enrollRequest.has_value() == false)
			{
				return response(400, Protocol::errorDocument(Protocol::ErrorCode::BadRequest, {}));
			}
			lastToken = enrollRequest->token;
			lastHostName = enrollRequest->hostname;
			csrPem = enrollRequest->csr;
		}
		else if (request.path == RenewPath)
		{
			endpoint = Protocol::Endpoint::Renew;
			const auto renewRequest = Protocol::RenewRequest::fromJson(*Protocol::parseJsonObject(request.body, 1 << 20));
			if (renewRequest.has_value() == false)
			{
				return response(400, Protocol::errorDocument(Protocol::ErrorCode::BadRequest, {}));
			}
			const auto current = Certificate::fromPem(renewRequest->certificate);
			const auto csr = CertificateRequest::fromPem(renewRequest->csr);
			const auto message = Protocol::renewalSignatureMessage(renewRequest->nonce, csr->toDer(), current->toDer());
			renewalSignatureValid = renewRequest->nonce == nonce && current.has_value() && message.has_value() &&
				current->publicKey().verify(*message, renewRequest->signature);
			renewedSerial = TlsClientPolicy::normalizedSerialNumber(current->serialNumberHex());
			csrPem = renewRequest->csr;
		}
		else if (request.method == "GET" && request.path.startsWith(RequestsPathPrefix))
		{
			endpoint = Protocol::Endpoint::Request;
			const auto id = QString::fromLatin1(request.path.mid(qsizetype(strlen(RequestsPathPrefix))));
			if (m_pending.contains(id) == false)
			{
				return response(404, Protocol::errorDocument(Protocol::ErrorCode::NotFound, {}));
			}
			if (pollResult == Mode::Pending)
			{
				return issuance(endpoint, Protocol::State::Pending, {});
			}
			csrPem = m_pending.value(id);
			if (pollResult == Mode::Deny)
			{
				return issuance(endpoint, Protocol::State::Denied, {});
			}
			if (pollResult == Mode::Expire)
			{
				return issuance(endpoint, Protocol::State::Expired, {});
			}
		}
		else
		{
			return response(404, Protocol::errorDocument(Protocol::ErrorCode::NotFound, {}));
		}

		const auto csr = CertificateRequest::fromPem(csrPem);
		if (csr.has_value() == false)
		{
			return response(400, Protocol::errorDocument(Protocol::ErrorCode::BadRequest, {}));
		}
		requestedKeys.append(csr->publicKey());

		switch (endpoint == Protocol::Endpoint::Request ? Mode::Issue : mode)
		{
		case Mode::Pending:
		{
			const auto id = QString::fromLatin1(QByteArray(32, 'a' + char(m_pending.size() % 6)).toHex().left(32));
			m_pending.insert(id, csrPem);
			lastPendingId = id;
			return issuance(endpoint, Protocol::State::Pending, {}, id);
		}
		case Mode::Deny:
			return issuance(endpoint, Protocol::State::Denied, {});
		case Mode::Expire:
			return issuance(endpoint, Protocol::State::Expired, {});
		case Mode::WrongKey:
		{
			const auto otherKey = PkiTestCertificates::generateKey();
			return issuance(endpoint, Protocol::State::Issued, issue(otherKey.publicKey(), m_caKey, m_caCertificate));
		}
		case Mode::OtherCa:
		{
			const auto otherCaKey = PkiTestCertificates::generateKey();
			const auto otherCa = PkiTestCertificates::createCa(otherCaKey, QStringLiteral("Other CA"), *m_now);
			return issuance(endpoint, Protocol::State::Issued, issue(csr->publicKey(), otherCaKey, otherCa));
		}
		default:
			break;
		}

		return issuance(endpoint, Protocol::State::Issued, issue(csr->publicKey(), m_caKey, m_caCertificate));
	}

	QByteArray issue(const Veyon::Crypto::PublicKey& key, const PrivateKey& caKey, const Certificate& caCertificate)
	{
		PkiTestCertificates::Specification specification;
		specification.commonName = HostName;
		specification.subjectAltNames = subjectAltNames;
		specification.serialNumber = ++m_serial;
		specification.notBeforeOffsetSeconds = -5 * 60;
		specification.notAfterOffsetSeconds = validityDays * Day;
		const auto certificate = PkiTestCertificates::createWithNativeKeys(
			Access::nativeHandle(key), specification, Access::nativeHandle(caKey),
			caCertificate.subjectCommonName(), *m_now);
		lastIssued = certificate;
		return certificate.toPem() + caCertificate.toPem();
	}

	static PkiEnrollmentHttpClient::Result response(int status, const QByteArray& body)
	{
		PkiEnrollmentHttpClient::Result result;
		result.response.statusCode = status;
		result.response.contentType = "application/json";
		result.response.body = body;
		return result;
	}

	static PkiEnrollmentHttpClient::Result issuance(Protocol::Endpoint endpoint, Protocol::State state,
													const QByteArray& chain, const QString& id = {})
	{
		Protocol::IssuanceResponse issuanceResponse;
		issuanceResponse.state = state;
		issuanceResponse.certificateChain = chain;
		issuanceResponse.id = id;
		return response(200, issuanceResponse.toJson(endpoint));
	}

	void forgetRequests()
	{
		m_pending.clear();
	}

	int count(const QByteArray& method, const char* path) const
	{
		return int(std::count_if(received.cbegin(), received.cend(), [&](const Received& entry) {
			return entry.method == method && entry.path.startsWith(path);
		}));
	}

	Mode mode = Mode::Issue;
	Mode pollResult = Mode::Issue;
	int errorStatus = 400;
	std::optional<Protocol::ErrorCode> errorCode = {};
	std::optional<int> retryAfter = {};
	int validityDays = 730;
	QString subjectAltNames = QStringLiteral("DNS:") + HostName; // of issued certificates

	QList<Received> received;
	QList<Veyon::Crypto::PublicKey> requestedKeys;
	QByteArray lastToken;
	QString lastHostName;
	QString lastPendingId;
	QByteArray nonce;
	bool renewalSignatureValid = false;
	QString renewedSerial;
	Certificate lastIssued;

private:
	const PrivateKey& m_caKey;
	const Certificate& m_caCertificate;
	const QDateTime* m_now;
	QHash<QString, QByteArray> m_pending;
	long m_serial = 100;
};



// PkiAuthority of the CA host
class FakeLocalAuthority : public PkiEnrollmentClient::LocalAuthority
{
public:
	FakeLocalAuthority(const PrivateKey& caKey, const Certificate& caCertificate, const QDateTime* now) :
		m_caKey(caKey),
		m_caCertificate(caCertificate),
		m_now(now)
	{
	}

	std::optional<bool> isCaHost() override
	{
		return caHost;
	}

	std::optional<Certificate> caCertificate() override
	{
		return m_caCertificate;
	}

	std::optional<QStringList> revokedSerials(const QStringList& configured) override
	{
		return configured + revoked;
	}

	std::optional<QByteArray> issueLocalHostCertificate(const VeyonConfiguration& configuration, const PrivateKey* key) override
	{
		Q_UNUSED(configuration)
		const auto der = key ? key->toPkcs8Der() : SecretStore::read(TlsHostCredentials::PrivateKeySecret);
		const auto subjectKey = der.has_value() ? PrivateKey::fromPkcs8Der(*der) : std::nullopt;
		if (subjectKey.has_value() == false || (key == nullptr && refuseCurrentKey))
		{
			return std::nullopt;
		}
		++issued;
		withNextKey += key ? 1 : 0;

		PkiTestCertificates::Specification specification;
		specification.subjectAltNames = QStringLiteral("DNS:") + HostName;
		specification.serialNumber = 500 + issued;
		const auto certificate = PkiTestCertificates::create(*subjectKey, specification, m_caKey,
															 m_caCertificate.subjectCommonName(), *m_now);
		return certificate.toPem() + m_caCertificate.toPem();
	}

	QString lastError() const override
	{
		return QStringLiteral("test");
	}

	std::optional<bool> caHost = true;
	bool refuseCurrentKey = false;
	QStringList revoked;
	int issued = 0;
	int withNextKey = 0;

private:
	const PrivateKey& m_caKey;
	const Certificate& m_caCertificate;
	const QDateTime* m_now;
};



class PkiEnrollmentClientTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QTemporaryDir m_directory;
	std::unique_ptr<Configuration::JsonStore> m_store;
	std::unique_ptr<VeyonConfiguration> m_configuration;
	QDateTime m_now;
	PrivateKey m_caKey;
	Certificate m_caCertificate;
	std::unique_ptr<FakeServer> m_server;
	double m_random = 0.5;
	int m_testNumber = 0;
	int m_installedCount = 0;
	bool m_filesWritable = false;
	TlsDefaultHostCertificate::HostIdentity m_hostIdentity;
	QString m_hostName;
	qint64 m_monotonicOffset = 0; // monotonic clock = m_now + offset (ms)

	PkiEnrollmentClient client(PkiEnrollmentClient::LocalAuthority* localAuthority = nullptr)
	{
		return PkiEnrollmentClient({m_server.get(), localAuthority, [this]() { return m_now; },
									[this]() { return m_random; }, [this]() { return m_hostName; },
									[this]() { ++m_installedCount; }, [this]() { return m_hostIdentity; },
									[this]() { return m_now.toMSecsSinceEpoch() + m_monotonicOffset; }});
	}

	VeyonConfiguration& config()
	{
		return *m_configuration;
	}

	QString certificateFile() const
	{
		return m_directory.filePath(QStringLiteral("t%1/host.pem").arg(m_testNumber));
	}

	void configureEnrollment(bool withToken = true)
	{
		config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		config().setTlsEnrollmentUrl(QStringLiteral("https://ca.school.example"));
		if (withToken)
		{
			QVERIFY(SecretStore::write(QStringLiteral("tls/enrollmentToken"), Veyon::Crypto::SecureBuffer::fromByteArray(Token)));
		}
	}

	std::optional<PrivateKey> secretKey(const QString& name)
	{
		const auto der = SecretStore::read(name);
		return der.has_value() ? PrivateKey::fromPkcs8Der(*der) : std::nullopt;
	}

	PrivateKey installCurrentKey()
	{
		auto key = PkiTestCertificates::generateKey();
		[&]() { QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *key.toPkcs8Der())); }();
		return key;
	}

	static bool writeFile(const QString& path, const QByteArray& data)
	{
		QFile file(path);
		return file.open(QFile::WriteOnly | QFile::Truncate) && file.write(data) == data.size();
	}

	static QByteArray readFile(const QString& path)
	{
		QFile file(path);
		return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray{};
	}

	QByteArray certificateFileContent() const
	{
		QFile file(certificateFile());
		return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray{};
	}

	std::optional<Certificate> installedLeaf() const
	{
		const auto chain = Certificate::chainFromPem(certificateFileContent());
		return chain.has_value() && chain->isEmpty() == false ? std::optional<Certificate>(chain->constFirst()) : std::nullopt;
	}

	// enrolls once with the fake server (mode Issue)
	void enrollOnce(PkiEnrollmentClient& enrollmentClient)
	{
		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		QVERIFY(installedLeaf().has_value());
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_directory.isValid());
		m_caKey = PkiTestCertificates::generateKey();
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Test CA"),
														QDateTime::currentDateTimeUtc().addYears(-1));
		QVERIFY(m_caCertificate.isNull() == false);

		// the certificate directory checks (TlsDefaultHostCertificate::withCertificateFile()) refuse
		// the temporary directory in known test environments only (CertificateDirectoryTestEnvironment)
		CertificateDirectoryTestEnvironment::prepare();
		m_filesWritable = State{}.save(m_directory.filePath(QStringLiteral("probe.json")));
		QVERIFY2(m_filesWritable || CertificateDirectoryTestEnvironment::refusesTemporaryDirectories(),
				 "the certificate directory checks refuse the temporary directory");
	}

	void init()
	{
		static const QStringList testsWithoutFiles{QStringLiteral("acceptableChain"), QStringLiteral("stateRoundTrip"),
												   QStringLiteral("serverPolicy"), QStringLiteral("certificateForHost")};
		if (m_filesWritable == false && testsWithoutFiles.contains(QLatin1String(QTest::currentTestFunction())) == false)
		{
			QSKIP("the certificate directory checks refuse the temporary directory (untrusted root directory)");
		}

		m_storage.m_secrets.clear();
		m_storage.m_unreadable.clear();
		m_storage.m_failWrites = false;
		m_storage.m_failWritesOf.clear();
		m_storage.m_failWritesOnce.clear();
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);

		++m_testNumber;
		QVERIFY(QDir().mkpath(QFileInfo(certificateFile()).path()));
		m_store = std::make_unique<Configuration::JsonStore>(
			Configuration::Store::Scope::System, m_directory.filePath(QStringLiteral("config%1.json").arg(m_testNumber)));
		m_configuration = std::make_unique<VeyonConfiguration>(m_store.get());
		config().setTlsHostCertificateFile(certificateFile());

		m_now = QDateTime::currentDateTimeUtc();
		m_random = 0.5;
		m_installedCount = 0;
		m_hostIdentity = {QStringLiteral("pc01"), HostName, {QHostAddress(QStringLiteral("10.0.0.5"))}};
		m_hostName = HostName;
		m_monotonicOffset = 0;
		m_server = std::make_unique<FakeServer>(m_caKey, m_caCertificate, &m_now);
	}

	void cleanup()
	{
		m_server.reset();
		m_configuration.reset();
		m_store.reset();
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// --- activation ---

	void inactiveWithoutUrlOrCa()
	{
		auto enrollmentClient = client();
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::InactiveCheckSeconds);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Inactive);

		config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::InactiveCheckSeconds);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Inactive);

		config().setTlsEnrollmentUrl(QStringLiteral("http://ca.school.example"));
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Inactive);

		config().setTlsCaCertificate(QStringLiteral("garbage"));
		config().setTlsEnrollmentUrl(QStringLiteral("https://ca.school.example"));
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Inactive);
		QVERIFY(m_server->received.isEmpty());

		// a host that never enrolled gets no state file (no directory just for it)
		QCOMPARE(QFileInfo(State::filePath(config())).path(), QFileInfo(certificateFile()).path());
		QVERIFY(QFile::exists(State::filePath(config())) == false);
	}

	void inactiveDoesNotRewriteState()
	{
		// once a state file exists, idle steps leave it alone
		configureEnrollment();
		auto enrollmentClient = client();
		enrollmentClient.step(config(), true);
		QVERIFY(QFile::exists(State::filePath(config())));
		config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		enrollmentClient.step(config());
		const auto modified = QFileInfo(State::filePath(config())).lastModified();
		const auto content = readFile(State::filePath(config()));
		for (int i = 0; i < 5; ++i)
		{
			m_now = m_now.addSecs(60);
			QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::InactiveCheckSeconds);
		}
		QCOMPARE(readFile(State::filePath(config())), content);
		QCOMPARE(QFileInfo(State::filePath(config())).lastModified(), modified);
	}

	void inactiveWithTlsDisabled()
	{
		configureEnrollment();
		config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		auto enrollmentClient = client();
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Inactive);
		QVERIFY(m_server->received.isEmpty());
	}

	// --- enrollment ---

	void enrollIssued()
	{
		configureEnrollment();
		const auto oldKey = installCurrentKey();
		auto enrollmentClient = client();

		QCOMPARE(enrollmentClient.step(config()), 1);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(m_server->lastToken, Token);
		QCOMPARE(m_server->lastHostName, HostName);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		// running servers are notified once
		QCOMPARE(m_installedCount, 1);

		// a new key, now tls/hostKey; tls/hostKey.next is gone
		const auto key = secretKey(TlsHostCredentials::PrivateKeySecret);
		QVERIFY(key.has_value());
		QVERIFY(key->publicKey() != oldKey.publicKey());
		QVERIFY(key->publicKey() == m_server->requestedKeys.constFirst());
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		QCOMPARE(installedLeaf()->publicKey(), key->publicKey());
		QVERIFY(QFile::exists(TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile())) == false);
		QCOMPARE(TlsHostCredentials::status(config(), m_now).error, TlsHostCredentials::Error::None);

		// enrolled: no further requests until the renewal is due (the new certificate is classified
		// in the next step, a second later)
		m_now = m_now.addSecs(1);
		const auto delay = enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(delay, PkiEnrollmentClient::EnrolledCheckSeconds);
		QCOMPARE(m_server->received.size(), 1);
		QCOMPARE(m_installedCount, 1);
	}

	void enrollPendingThenIssued()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;

		const auto delay = enrollmentClient.step(config());
		QCOMPARE(delay, PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		QCOMPARE(enrollmentClient.state().pendingId, m_server->lastPendingId);
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());

		// not due yet
		m_now = m_now.addSecs(30);
		enrollmentClient.step(config());
		QCOMPARE(m_server->received.size(), 1);

		// still pending: the delay doubles
		m_now = m_now.addSecs(30);
		QCOMPARE(enrollmentClient.step(config()), 2 * PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 1);

		// a new instance (service restart) continues with the stored request
		auto restarted = client();
		m_server->pollResult = FakeServer::Mode::Issue;
		restarted.step(config(), true);
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 2);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(restarted.state().phase, State::Phase::Enrolled);
		QVERIFY(restarted.state().pendingId.isEmpty());
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), nextKey->publicKey());
	}

	// the request id allows fetching the result: kept in the SecretStore, not in the public state file
	void pendingIdInSecretStore()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		enrollmentClient.step(config());
		const auto pendingId = m_server->lastPendingId;
		QCOMPARE(enrollmentClient.state().pendingId, pendingId);

		const auto fileContent = readFile(State::filePath(config()));
		QVERIFY(fileContent.contains(pendingId.toLatin1()) == false);
		QVERIFY(fileContent.contains(pendingId.left(State::PendingReferenceSize).toLatin1()));
		const auto stored = SecretStore::read(State::requestIdSecret());
		QVERIFY(stored.has_value());
		QCOMPARE(stored->toUnprotectedByteArray(), pendingId.toLatin1());
		const auto fromFile = State::load(State::filePath(config()));
		QVERIFY(fromFile.has_value());
		QVERIFY(fromFile->isPending());
		QVERIFY(fromFile->pendingId.isEmpty());
		QCOMPARE(fromFile->pendingReference, pendingId.left(State::PendingReferenceSize));

		// a new instance polls with the id from the SecretStore
		auto restarted = client();
		restarted.step(config(), true);
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 1);
		QCOMPARE(m_server->received.constLast().path, Protocol::requestPath(pendingId).toLatin1());
		QCOMPARE(restarted.state().pendingId, pendingId);

		// the SecretStore can't be read right now: retried later, the request is kept
		m_storage.m_unreadable = QStringList{State::requestIdSecret()};
		auto unreadable = client();
		unreadable.step(config(), true);
		QCOMPARE(unreadable.state().lastResult, State::Result::LocalError);
		QCOMPARE(m_server->received.size(), 2);
		m_storage.m_unreadable.clear();
		QVERIFY(SecretStore::read(State::requestIdSecret()).has_value());

		// the id is gone: the request is sent again with the same key
		QVERIFY(SecretStore::remove(State::requestIdSecret()));
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		auto withoutId = client();
		withoutId.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QCOMPARE(m_server->requestedKeys.constLast(), nextKey->publicKey());
		QCOMPARE(withoutId.state().pendingId, m_server->lastPendingId);
		QCOMPARE(SecretStore::read(State::requestIdSecret())->toUnprotectedByteArray(), m_server->lastPendingId.toLatin1());

		// done: the entry is removed
		m_server->pollResult = FakeServer::Mode::Issue;
		withoutId.step(config(), true);
		QCOMPARE(withoutId.state().phase, State::Phase::Enrolled);
		QCOMPARE(SecretStore::exists(State::requestIdSecret()).value_or(true), false);
	}

	// enrollment.json of an earlier version with the full request id
	void pendingIdMigration()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		enrollmentClient.step(config());
		const auto pendingId = m_server->lastPendingId;

		auto legacy = readFile(State::filePath(config()));
		const QByteArray reference = QByteArray("\"") + pendingId.left(State::PendingReferenceSize).toLatin1() + '"';
		QVERIFY(legacy.contains(reference));
		legacy.replace(reference, QByteArray(QByteArray("\"") + pendingId.toLatin1() + '"'));
		legacy.replace("\"pendingRef\"", "\"pendingId\"");
		QVERIFY(writeFile(State::filePath(config()), legacy));
		QVERIFY(SecretStore::remove(State::requestIdSecret()));

		auto restarted = client();
		restarted.step(config(), true);
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 1);
		QCOMPARE(m_server->received.constLast().path, Protocol::requestPath(pendingId).toLatin1());
		QCOMPARE(SecretStore::read(State::requestIdSecret())->toUnprotectedByteArray(), pendingId.toLatin1());
		QVERIFY(readFile(State::filePath(config())).contains(pendingId.toLatin1()) == false);
	}

	void enrollPendingRequestRemoved()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		enrollmentClient.step(config());
		const auto firstKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(firstKey.has_value());

		// the server lost the request (404): like denied, a new key next time
		m_server->forgetRequests();
		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::NotFound);
		QVERIFY(enrollmentClient.state().pendingId.isEmpty());
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Denied);

		enrollmentClient.step(config(), true);
		QVERIFY(m_server->requestedKeys.constLast() != firstKey->publicKey());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	void enrollDenied_data()
	{
		QTest::addColumn<bool>("pending");
		QTest::addColumn<int>("mode");
		QTest::newRow("denied") << false << int(FakeServer::Mode::Deny);
		QTest::newRow("pending-denied") << true << int(FakeServer::Mode::Deny);
		QTest::newRow("pending-expired") << true << int(FakeServer::Mode::Expire);
	}

	void enrollDenied()
	{
		QFETCH(bool, pending);
		QFETCH(int, mode);

		configureEnrollment();
		auto enrollmentClient = client();
		if (pending)
		{
			m_server->mode = FakeServer::Mode::Pending;
			m_server->pollResult = FakeServer::Mode(mode);
			enrollmentClient.step(config());
		}
		else
		{
			m_server->mode = FakeServer::Mode(mode);
		}

		QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::DeniedBackoffMinimumSeconds);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Denied);
		QVERIFY(enrollmentClient.state().pendingId.isEmpty());
		// the CA certifies a key only once: the next request comes with a new key
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		const auto deniedKey = m_server->requestedKeys.constLast();

		// "expired" is valid for GET /requests/<id> only
		m_server->mode = FakeServer::Mode::Deny;
		m_now = m_now.addSecs(PkiEnrollmentClient::DeniedBackoffMinimumSeconds);
		QCOMPARE(enrollmentClient.step(config()), 2 * PkiEnrollmentClient::DeniedBackoffMinimumSeconds);
		QVERIFY(m_server->requestedKeys.constLast() != deniedKey);

		QCOMPARE(m_installedCount, 0);

		// a new trust bundle (here: URL) is tried right away
		const auto requests = m_server->received.size();
		config().setTlsEnrollmentUrl(QStringLiteral("https://ca2.school.example"));
		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config());
		QCOMPARE(m_server->received.size(), requests + 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	void enrollClosedKeepsKey_data()
	{
		QTest::addColumn<int>("status");
		QTest::addColumn<int>("code");
		QTest::addColumn<int>("result");
		QTest::newRow("invalid-token") << 401 << int(Protocol::ErrorCode::InvalidToken) << int(State::Result::InvalidToken);
		QTest::newRow("enrollment-closed") << 403 << int(Protocol::ErrorCode::EnrollmentClosed) << int(State::Result::EnrollmentClosed);
		QTest::newRow("bad-request") << 400 << int(Protocol::ErrorCode::BadRequest) << int(State::Result::BadRequest);
		QTest::newRow("forbidden") << 403 << int(Protocol::ErrorCode::Forbidden) << int(State::Result::BadRequest);
		QTest::newRow("bare-413") << 413 << -1 << int(State::Result::BadRequest);
	}

	void enrollClosedKeepsKey()
	{
		QFETCH(int, status);
		QFETCH(int, code);
		QFETCH(int, result);

		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = status;
		if (code >= 0)
		{
			m_server->errorCode = Protocol::ErrorCode(code);
		}

		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(int(enrollmentClient.state().lastResult), result);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Closed);

		// doubling up to 1 h
		qint64 delay = 0;
		for (int i = 0; i < 10; ++i)
		{
			delay = enrollmentClient.step(config(), true);
		}
		QCOMPARE(delay, PkiEnrollmentClient::ClosedBackoffMaximumSeconds);

		// the uncertified next key is kept for the next attempt
		QCOMPARE(m_server->requestedKeys.size(), 0);
		m_server->mode = FakeServer::Mode::Issue;
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->requestedKeys.constFirst(), nextKey->publicKey());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	void enrollWithoutToken()
	{
		configureEnrollment(false);
		auto enrollmentClient = client();
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::NoToken);
		QVERIFY(m_server->received.isEmpty());

		QVERIFY(SecretStore::write(QStringLiteral("tls/enrollmentToken"), Veyon::Crypto::SecureBuffer::fromByteArray(QByteArrayLiteral("no token"))));
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::NoToken);
		QVERIFY(m_server->received.isEmpty());

		// the token is part of the configuration hash: a valid one is used right away
		QVERIFY(SecretStore::write(QStringLiteral("tls/enrollmentToken"), Veyon::Crypto::SecureBuffer::fromByteArray(Token)));
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(enrollmentClient.state().configurationHash.size(), 32);
		QVERIFY(enrollmentClient.state().configurationHash.contains(QString::fromLatin1(Token)) == false);
	}

	void networkErrorsAndRetryAfter()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::TransportError;

		QCOMPARE(enrollmentClient.step(config()), 60);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Unreachable);
		QCOMPARE(enrollmentClient.step(config(), true), 120);
		QCOMPARE(enrollmentClient.step(config(), true), 240);
		for (int i = 0; i < 10; ++i)
		{
			(void)enrollmentClient.step(config(), true);
		}
		QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::NetworkBackoffMaximumSeconds);

		// jitter ±20 %
		m_random = 0.0;
		QCOMPARE(enrollmentClient.step(config(), true), qint64(PkiEnrollmentClient::NetworkBackoffMaximumSeconds * 0.8));
		m_random = 1.0;
		QCOMPARE(enrollmentClient.step(config(), true), qint64(PkiEnrollmentClient::NetworkBackoffMaximumSeconds * 1.2));
		m_random = 0.5;

		// server errors
		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = 500;
		m_server->errorCode = Protocol::ErrorCode::Internal;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::ServerError);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Network);

		// 429 with Retry-After, clamped, jitter only upwards, the backoff stays
		m_server->errorStatus = 429;
		m_server->errorCode = Protocol::ErrorCode::RateLimited;
		m_server->retryAfter = 300;
		m_random = 0.0;
		QCOMPARE(enrollmentClient.step(config(), true), 300);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::RateLimited);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Network);
		m_random = 1.0;
		QCOMPARE(enrollmentClient.step(config(), true), 360);
		m_random = 0.0;
		m_server->retryAfter = 1;
		QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::MinimumRetryAfterSeconds);
		m_server->retryAfter = 999999999;
		QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::MaximumRetryAfterSeconds);
		m_random = 0.5;

		// "expired" is no answer of POST /enroll
		m_server->errorCode.reset();
		m_server->retryAfter.reset();
		m_server->mode = FakeServer::Mode::Expire;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::InvalidResponse);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Network);
		m_server->mode = FakeServer::Mode::Error;

		// unexpected status codes
		m_server->retryAfter.reset();
		m_server->errorCode.reset();
		m_server->errorStatus = 302;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::InvalidResponse);
	}

	void refusesUnacceptableChains_data()
	{
		QTest::addColumn<int>("mode");
		QTest::newRow("other-key") << int(FakeServer::Mode::WrongKey);
		QTest::newRow("other-ca") << int(FakeServer::Mode::OtherCa);
	}

	void refusesUnacceptableChains()
	{
		QFETCH(int, mode);

		configureEnrollment();
		const auto currentKey = installCurrentKey();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode(mode);

		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::InvalidCertificate);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Network);
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), currentKey.publicKey());
		QVERIFY(certificateFileContent().isEmpty());
		QVERIFY(QFile::exists(TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile())) == false);
	}

	void refusesRevokedChain()
	{
		configureEnrollment();
		config().setTlsRevokedSerials({QStringLiteral("65")}); // serial 101 of the fake server
		auto enrollmentClient = client();
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::InvalidCertificate);
		QVERIFY(certificateFileContent().isEmpty());
	}

	// one step at a time per computer (WP11f review L11): a step of another process blocks the step
	void stepLockOfAnotherProcess()
	{
		configureEnrollment();
		installCurrentKey();
		const auto stateFilePath = State::filePath(config());
		QVERIFY(QDir().mkpath(QFileInfo(stateFilePath).absolutePath()));

		auto dependencies = PkiEnrollmentClient::Dependencies{m_server.get(), nullptr, [this]() { return m_now; },
															  [this]() { return m_random; }, []() { return HostName; },
															  [this]() { ++m_installedCount; }};
		dependencies.stepLockTimeoutMs = 0;
		PkiEnrollmentClient enrollmentClient(dependencies);

		{
			QLockFile otherProcess(stateFilePath + QStringLiteral(".lock"));
			QVERIFY(otherProcess.tryLock(0));
			QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::BusyRetrySeconds);
			QVERIFY(enrollmentClient.wasBusy());
			QVERIFY(m_server->received.isEmpty());
			QVERIFY(QFile::exists(stateFilePath) == false);
		}

		enrollmentClient.step(config(), true);
		QVERIFY(enrollmentClient.wasBusy() == false);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		// released after the step
		QLockFile afterwards(stateFilePath + QStringLiteral(".lock"));
		QVERIFY(afterwards.tryLock(0));
	}

	// a lock file without readable owner (crash while it was written) blocks only for a while
	void abandonedStepLock()
	{
		configureEnrollment();
		installCurrentKey();
		const auto stateFilePath = State::filePath(config());
		QVERIFY(QDir().mkpath(QFileInfo(stateFilePath).absolutePath()));
		const QString lockFilePath = stateFilePath + QStringLiteral(".lock");
		{
			QFile lockFile(lockFilePath);
			QVERIFY(lockFile.open(QFile::WriteOnly));
		}

		auto dependencies = PkiEnrollmentClient::Dependencies{m_server.get(), nullptr, [this]() { return m_now; },
															  [this]() { return m_random; }, []() { return HostName; },
															  [this]() { ++m_installedCount; }};
		dependencies.stepLockTimeoutMs = 0;
		PkiEnrollmentClient enrollmentClient(dependencies);

		// recent: possibly being written right now
		enrollmentClient.step(config(), true);
		QVERIFY(enrollmentClient.wasBusy());
		QVERIFY(m_server->received.isEmpty());

		{
			QFile lockFile(lockFilePath);
			QVERIFY(lockFile.open(QFile::ReadWrite));
			QVERIFY(lockFile.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-2 * PkiEnrollmentClient::AbandonedLockSeconds),
										 QFileDevice::FileModificationTime));
		}
		enrollmentClient.step(config(), true);
		QVERIFY(enrollmentClient.wasBusy() == false);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
	}

	void corruptStateFile()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::TransportError;
		enrollmentClient.step(config());

		QFile file(State::filePath(config()));
		QVERIFY(file.open(QFile::WriteOnly | QFile::Truncate));
		file.write("{\"v\":2}");
		file.close();

		// starts over
		m_server->mode = FakeServer::Mode::Issue;
		auto restarted = client();
		restarted.step(config());
		QCOMPARE(restarted.state().phase, State::Phase::Enrolled);
		QVERIFY(State::load(State::filePath(config())).has_value());
	}

	// --- renewal ---

	void renewal()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->validityDays = 365;
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();
		const auto firstKey = secretKey(TlsHostCredentials::PrivateKeySecret);

		// due at notAfter - 180 days
		const auto renewal = PkiEnrollmentClient::renewalTime(first, 180);
		QCOMPARE(renewal, first.notAfter().addDays(-180));
		m_now = renewal.addSecs(-10);
		QCOMPARE(enrollmentClient.step(config()), 10);
		QCOMPARE(m_server->received.size(), 1);

		m_now = renewal;
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("GET", ChallengePath), 1);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QVERIFY(m_server->renewalSignatureValid);
		QCOMPARE(m_server->renewedSerial, TlsClientPolicy::normalizedSerialNumber(first.serialNumberHex()));
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);

		const auto second = *installedLeaf();
		QVERIFY(second.serialNumberHex() != first.serialNumberHex());
		QVERIFY(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey() != firstKey->publicKey());
		QVERIFY(PkiEnrollmentClient::renewalTime(second, 180) > m_now);
	}

	void renewalBeforeDaysClamped()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		// shorter than RenewBeforeDays: renewal at half of the lifetime, not right after issuance
		m_server->validityDays = 30;
		enrollOnce(enrollmentClient);
		const auto leaf = *installedLeaf();
		const auto renewal = PkiEnrollmentClient::renewalTime(leaf, 180);
		QCOMPARE(renewal, leaf.notAfter().addSecs(-leaf.notBefore().secsTo(leaf.notAfter()) / 2));

		m_now = m_now.addSecs(1);
		const auto delay = enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(delay, PkiEnrollmentClient::EnrolledCheckSeconds);

		// TLS/Enrollment/RenewBeforeDays is clamped to 7..365
		config().setTlsEnrollmentRenewBeforeDays(1);
		m_server->validityDays = 365;
		enrollmentClient.step(config(), true);
		m_now = installedLeaf()->notAfter().addDays(-8);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		m_now = installedLeaf()->notAfter().addDays(-7);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 1);
	}

	void renewalDeniedEnrolls()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		// the first refusal may be transient (e.g. nonce lost by a restart of the CA's service):
		// renewed once more with a fresh challenge
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QCOMPARE(enrollmentClient.state().renewalDenials, 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Renewing);
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		QCOMPARE(enrollmentClient.step(config()), 1);
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QCOMPARE(m_server->count("GET", ChallengePath), 2);
		QCOMPARE(enrollmentClient.state().renewalDeniedSerial, TlsClientPolicy::normalizedSerialNumber(first.serialNumberHex()));
		// the current certificate stays installed
		QCOMPARE(installedLeaf()->serialNumberHex(), first.serialNumberHex());

		// enrolls instead (with the token)
		m_server->mode = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(1);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
		QVERIFY(enrollmentClient.state().renewalDeniedSerial.isEmpty());
		QCOMPARE(enrollmentClient.state().renewalDenials, 0);
	}

	void renewalDeniedOnceRenews()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		m_server->mode = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
		QCOMPARE(enrollmentClient.state().renewalDenials, 0);
		QVERIFY(enrollmentClient.state().renewalDeniedSerial.isEmpty());
	}

	void renewalDeniedTwiceIsRetriedLater()
	{
		// the enrollment fallback gets nowhere (the token of the bundle doesn't work any more): the
		// renewal is tried again a day after the second refusal, and again a day after the next one
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QCOMPARE(enrollmentClient.state().renewalDenials, State::MaximumRenewalDenials);
		const auto deniedAt = m_now.toSecsSinceEpoch();
		QCOMPARE(enrollmentClient.state().renewalDeniedAt, deniedAt);

		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = 401;
		m_server->errorCode = Protocol::ErrorCode::InvalidToken;
		for (int i = 0; i < 5; ++i)
		{
			m_now = m_now.addSecs(60 * 60);
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QCOMPARE(m_server->count("POST", EnrollPath), 6);

		// survives a restart of the service
		auto restartedClient = client();
		m_now = m_now.addSecs(deniedAt + PkiEnrollmentClient::RenewalDenialRetrySeconds - 1 - m_now.toSecsSinceEpoch());
		restartedClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 2);

		// refused again: one attempt, then enrolling for another day
		m_server->mode = FakeServer::Mode::Deny;
		m_now = m_now.addSecs(1);
		restartedClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 3);
		QCOMPARE(restartedClient.state().renewalDeniedAt, m_now.toSecsSinceEpoch());
		m_now = m_now.addSecs(60 * 60);
		restartedClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 3);

		// what the server refused the renewal for is over
		m_server->mode = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(PkiEnrollmentClient::RenewalDenialRetrySeconds);
		const auto enrollments = m_server->count("POST", EnrollPath);
		restartedClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 4);
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
		QCOMPARE(restartedClient.state().renewalDenials, 0);
		QCOMPARE(restartedClient.state().renewalDeniedAt, 0);
	}

	void retriedRenewalPendingIsPolled()
	{
		// the renewal tried again a day later needs an approval (e.g. the CA was restored without its
		// issue log meanwhile): the request and its key are kept and polled, nothing else is sent
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().renewalDenials, State::MaximumRenewalDenials);

		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		m_now = m_now.addSecs(PkiEnrollmentClient::RenewalDenialRetrySeconds);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 3);
		QVERIFY(enrollmentClient.state().isPending());
		QVERIFY(enrollmentClient.state().pendingRenewal);
		const auto reference = enrollmentClient.state().pendingReference;
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());
		const auto enrollments = m_server->count("POST", EnrollPath);
		const auto requests = m_server->received.size();

		for (int i = 0; i < 3; ++i)
		{
			m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
			enrollmentClient.step(config());
			QCOMPARE(m_server->received.size(), requests + i + 1);
			QCOMPARE(m_server->received.constLast().method, QByteArray("GET"));
			QCOMPARE(enrollmentClient.state().pendingReference, reference);
			QCOMPARE(secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret)->publicKey(), nextKey->publicKey());
		}
		QCOMPARE(m_server->count("POST", RenewPath), 3);
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);

		// also after a restart of the service
		auto restartedClient = client();
		m_server->pollResult = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
		restartedClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 3);
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
		QCOMPARE(restartedClient.state().renewalDenials, 0);
	}

	void renewalRetryWaitsForEnrollmentAnswer()
	{
		// the answer to the last enrollment request got lost: the server may have recorded it for the
		// next key, so the renewal is not tried with that key before an enrollment attempt was answered
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		enrollmentClient.step(config());
		const auto challenges = m_server->count("GET", ChallengePath);

		m_server->mode = FakeServer::Mode::TransportError;
		m_now = m_now.addSecs(1);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());

		QVERIFY(enrollmentClient.state().enrollmentUnanswered);

		// kept across a restart of the service
		m_now = m_now.addSecs(PkiEnrollmentClient::RenewalDenialRetrySeconds);
		{
			auto restartedClient = client();
			restartedClient.step(config(), true);
			QVERIFY(restartedClient.state().enrollmentUnanswered);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 3);
		QCOMPARE(m_server->count("GET", ChallengePath), challenges);
		QCOMPARE(secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret)->publicKey(), nextKey->publicKey());

		// an internal error of the server is no answer either
		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = 500;
		m_server->errorCode = Protocol::ErrorCode::Internal;
		m_now = m_now.addSecs(60 * 60);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 4);
		QCOMPARE(m_server->count("GET", ChallengePath), challenges);
		QVERIFY(enrollmentClient.state().enrollmentUnanswered);

		// answered (the token doesn't work any more): the renewal is tried again
		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = 401;
		m_server->errorCode = Protocol::ErrorCode::InvalidToken;
		m_now = m_now.addSecs(60 * 60);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 5);
		QCOMPARE(m_server->count("GET", ChallengePath), challenges);
		QVERIFY(enrollmentClient.state().enrollmentUnanswered == false);
		m_server->mode = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(60 * 60);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 5);
		QCOMPARE(m_server->count("GET", ChallengePath), challenges + 1);
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
	}

	void renewalDeniedTwiceKeepsPendingEnrollment()
	{
		// the enrollment fallback has a pending request: no renewal attempt gives it up
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		m_now = m_now.addSecs(PkiEnrollmentClient::NetworkBackoffMinimumSeconds);
		enrollmentClient.step(config());

		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		m_now = m_now.addSecs(1);
		enrollmentClient.step(config());
		QVERIFY(enrollmentClient.state().isPending());
		const auto reference = enrollmentClient.state().pendingReference;

		m_now = m_now.addSecs(2 * PkiEnrollmentClient::RenewalDenialRetrySeconds);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 2);
		QCOMPARE(enrollmentClient.state().pendingReference, reference);
	}

	void pendingRenewalDeniedEnrolls()
	{
		// an administrator denied the pending renewal: final, enrolls right away
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();

		m_now = PkiEnrollmentClient::renewalTime(first, 180);
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Deny;
		enrollmentClient.step(config());
		QVERIFY(enrollmentClient.state().pendingRenewal);
		m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
		QCOMPARE(enrollmentClient.step(config()), 1);
		QCOMPARE(enrollmentClient.state().renewalDenials, State::MaximumRenewalDenials);
		// final: not tried again later
		QCOMPARE(enrollmentClient.state().renewalDeniedAt, 0);

		m_server->mode = FakeServer::Mode::Error;
		m_server->errorStatus = 401;
		m_server->errorCode = Protocol::ErrorCode::InvalidToken;
		m_now = m_now.addSecs(2 * PkiEnrollmentClient::RenewalDenialRetrySeconds);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 1);

		m_server->mode = FakeServer::Mode::Issue;
		m_now = m_now.addSecs(1);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QCOMPARE(m_server->count("POST", EnrollPath), 3);
	}

	void unreadableTokenKeepsPendingRequest()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		enrollmentClient.step(config());
		const auto pendingId = enrollmentClient.state().pendingId;
		QVERIFY(pendingId.isEmpty() == false);

		m_storage.m_unreadable = QStringList{QStringLiteral("tls/enrollmentToken")};
		m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
		enrollmentClient.step(config());
		m_storage.m_unreadable.clear();
		m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
		enrollmentClient.step(config());
		QCOMPARE(enrollmentClient.state().pendingId, pendingId);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 2);
	}

	void trustBundleChangeDropsPendingRequest()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::Pending;
		enrollmentClient.step(config());
		QVERIFY(enrollmentClient.state().pendingId.isEmpty() == false);
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());

		// another enrollment server: a new request there right away, with a new key
		m_server->forgetRequests();
		config().setTlsEnrollmentUrl(QStringLiteral("https://ca2.school.example"));
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("GET", RequestsPathPrefix), 0);
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Pending);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Pending);
		QVERIFY(secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret)->publicKey() != nextKey->publicKey());
	}

	void expiredCertificate()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->validityDays = 30;
		enrollOnce(enrollmentClient);
		const auto leaf = *installedLeaf();

		// expired, within the grace period: renewal
		m_now = leaf.notAfter().addDays(10);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", RenewPath), 1);

		// beyond it: enrollment
		enrollOnce(enrollmentClient);
		const auto second = *installedLeaf();
		m_now = second.notAfter().addSecs(PkiEnrollmentClient::RenewalGraceSeconds + 1);
		const auto enrollments = m_server->count("POST", EnrollPath);
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments + 1);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
	}

	void clockSkew()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);

		// the clock went back: the time of the next step is too far away to be real
		m_now = installedLeaf()->notBefore().addDays(-2);
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::ClockSkewCheckSeconds);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::ClockSkew);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(m_server->received.size(), 1);

		// within the tolerance
		m_now = installedLeaf()->notBefore().addSecs(-PkiEnrollmentClient::ClockToleranceSeconds + 60);
		QCOMPARE(enrollmentClient.step(config(), true), PkiEnrollmentClient::EnrolledCheckSeconds);
		QCOMPARE(m_server->received.size(), 1);
	}

	void foreignCertificateReplaced()
	{
		// a certificate of another CA (e.g. after a CA change) is replaced by enrollment
		configureEnrollment();
		auto enrollmentClient = client();
		m_server->mode = FakeServer::Mode::OtherCa;
		const auto key = installCurrentKey();
		const auto otherCaKey = PkiTestCertificates::generateKey();
		const auto otherCa = PkiTestCertificates::createCa(otherCaKey, QStringLiteral("Other CA"), m_now);
		QVERIFY(writeFile(certificateFile(),
						  m_server->issue(key.publicKey(), otherCaKey, otherCa)));

		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config());
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	// a computer cloned from a disk image of an enrolled one, or renamed, doesn't keep its certificate
	void certificateOfAnotherHost()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto first = *installedLeaf();
		const auto firstKey = secretKey(TlsHostCredentials::PrivateKeySecret);

		QCOMPARE(enrollmentClient.state().installedSerial, TlsClientPolicy::normalizedSerialNumber(first.serialNumberHex()));
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);

		// still the same computer: the host name without or with another domain
		m_hostName = QStringLiteral("PC01");
		m_hostIdentity = {QStringLiteral("pc01"), {}, {}};
		enrollmentClient.step(config(), true);
		m_hostName = QStringLiteral("pc01.other.example");
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);

		// a clone (or the computer renamed): enrolls with a new key once the new name has lasted
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {QHostAddress(QStringLiteral("10.0.0.6"))}};
		m_server->mode = FakeServer::Mode::Pending;
		stepUntilForeign(enrollmentClient);
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		// shown until an enrollment succeeds, also from the file
		QCOMPARE(enrollmentClient.state().foreignCertificate, true);
		QCOMPARE(State::load(State::filePath(config()))->foreignCertificate, true);
		// not shown any more once the certificate isn't usable anyway
		const auto foreignChain = certificateFileContent();
		QVERIFY(writeFile(certificateFile(), QByteArrayLiteral("garbage")));
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);
		QVERIFY(writeFile(certificateFile(), foreignChain));

		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config(), true);
		QVERIFY(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey() != firstKey->publicKey());
		QVERIFY(installedLeaf()->serialNumberHex() != first.serialNumberHex());
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);
		QCOMPARE(enrollmentClient.state().installedHostName, QStringLiteral("pc02.school.example"));

		// the names of the certificate (still those of pc01) don't matter for a certificate it installed
		const auto enrollments = m_server->count("POST", EnrollPath);
		m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
		enrollmentClient.step(config(), true);
		m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	// a host name that is wrong for a while (DHCP sets it after the service has started, a stale cached
	// FQDN, a short-lived change) doesn't replace the certificate and isn't recorded
	void transientHostName()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto serial = installedLeaf()->serialNumberHex();

		// "localhost" at the start of the service: no decision, for any time
		m_hostName = QStringLiteral("localhost.localdomain");
		m_hostIdentity = {QStringLiteral("localhost"), QStringLiteral("localhost.localdomain"), {}};
		for (int i = 0; i < 2 * PkiEnrollmentClient::ForeignCertificateSteps; ++i)
		{
			m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);

		// a stale FQDN, but the current host name fits
		m_hostName = QStringLiteral("debian.school.example");
		m_hostIdentity = {QStringLiteral("pc01"), QStringLiteral("debian.school.example"), {}};
		for (int i = 0; i < 2 * PkiEnrollmentClient::ForeignCertificateSteps; ++i)
		{
			m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);

		// another name for less than the steps and time
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
		for (int i = 0; i < PkiEnrollmentClient::ForeignCertificateSteps - 1; ++i)
		{
			m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
			enrollmentClient.step(config(), true);
		}
		m_hostName = HostName;
		m_hostIdentity = {QStringLiteral("pc01"), HostName, {}};
		enrollmentClient.step(config(), true);
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(installedLeaf()->serialNumberHex(), serial);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
	}

	// installed while the host name is unknown: not recorded under it, checked by its names
	void installedWithUnknownHostName()
	{
		configureEnrollment();
		m_hostName = QStringLiteral("localhost");
		m_hostIdentity = {QStringLiteral("localhost"), QStringLiteral("localhost"), {QHostAddress(QStringLiteral("10.0.0.5"))}};
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		QVERIFY(enrollmentClient.state().installedSerial.isEmpty() == false);
		QVERIFY(enrollmentClient.state().installedHostName.isEmpty());

		// recorded once the name is known and the certificate names it
		m_hostName = HostName;
		m_hostIdentity = {QStringLiteral("pc01"), HostName, {}};
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
	}

	// the server takes the names from the directory and the source address: none of them needs to be
	// a name or address of this computer
	void installedCertificateWithOtherNames_data()
	{
		QTest::addColumn<QString>("subjectAltNames");
		QTest::newRow("nat") << QStringLiteral("IP:192.0.2.7");
		QTest::newRow("display name") << QStringLiteral("DNS:room-12-teacher,IP:192.0.2.7");
		QTest::newRow("edited on approval") << QStringLiteral("DNS:alias.school.example");
		QTest::newRow("address lost for a moment") << QStringLiteral("IP:10.0.0.5");
	}

	void installedCertificateWithOtherNames()
	{
		QFETCH(QString, subjectAltNames);
		configureEnrollment();
		m_server->subjectAltNames = subjectAltNames;
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		const auto serial = installedLeaf()->serialNumberHex();

		m_hostIdentity.ipAddresses.clear();
		for (int i = 0; i < 2 * PkiEnrollmentClient::ForeignCertificateSteps; ++i)
		{
			m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		QCOMPARE(installedLeaf()->serialNumberHex(), serial);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);

		// also a new instance (service restart) with the state file only
		auto restarted = client();
		restarted.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
	}

	// a clone (or renamed host) waiting for the approval of its request: after a restart still
	// foreign at once, the request is polled and kept, also while the host name is unknown
	void foreignAfterRestart()
	{
		configureEnrollment();
		{
			auto enrollmentClient = client();
			enrollOnce(enrollmentClient);
			m_hostName = QStringLiteral("pc02.school.example");
			m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
			m_server->mode = FakeServer::Mode::Pending;
			m_server->pollResult = FakeServer::Mode::Pending;
			stepUntilForeign(enrollmentClient);
			QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		}
		const auto enrollments = m_server->count("POST", EnrollPath);
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());

		auto restarted = client();
		const auto polls = m_server->count("GET", "/api/v1/pki/requests/");
		restarted.step(config(), true);
		QCOMPARE(restarted.state().foreignCertificate, true);
		QCOMPARE(restarted.state().phase, State::Phase::Pending);
		QCOMPARE(m_server->count("GET", "/api/v1/pki/requests/"), polls + 1);
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);

		// host name unknown after the next restart: no decision, the request and its key are kept
		m_hostName = QStringLiteral("localhost");
		m_hostIdentity = {QStringLiteral("localhost"), {}, {}};
		auto again = client();
		again.step(config(), true);
		QVERIFY(again.state().isPending());
		QCOMPARE(secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret)->publicKey(), nextKey->publicKey());

		// the name back: still the same request
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
		again.step(config(), true);
		QVERIFY(again.state().isPending());
		QCOMPARE(m_server->count("POST", EnrollPath), enrollments);
	}

	// a new mismatch within the debounce keeps a pending request (e.g. a renewal request)
	// and the period is measured with a monotonic clock: setting the clock doesn't shorten it
	void foreignDebounceMonotonic()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
		for (int i = 0; i < 2 * PkiEnrollmentClient::ForeignCertificateSteps; ++i)
		{
			m_now = m_now.addSecs(2 * PkiEnrollmentClient::ForeignCertificateSeconds);
			m_monotonicOffset -= 2 * PkiEnrollmentClient::ForeignCertificateSeconds * 1000;
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);
	}

	// a computer that runs for less than the period at a time (booted for one lesson) decides as
	// well: while the mismatch is undecided, steps are due every 15 minutes and the uptime is summed
	// over restarts; the host name counts by its first label (the domain arriving later doesn't
	// start it again), a matching host name or another one in between starts it again
	void foreignDecidedAcrossRestarts()
	{
		configureEnrollment();
		{
			auto enrollmentClient = client();
			enrollOnce(enrollmentClient);
		}
		const auto originalSerial = State::load(State::filePath(config()))->installedSerial;
		m_server->mode = FakeServer::Mode::Pending;
		// one lesson: the service steps whenever a step is due, for 20 minutes; the next lesson
		// starts after the scheduled time of the next step
		const auto lesson = [this](const QString& hostName) {
			m_hostName = hostName;
			m_hostIdentity = {hostName.section(QLatin1Char('.'), 0, 0), {}, {}};
			const auto end = m_now.addSecs(20 * 60);
			auto enrollmentClient = client();
			for (;;)
			{
				const auto delay = std::max<qint64>(1, enrollmentClient.step(config()));
				if (m_now.addSecs(delay) > end)
				{
					break;
				}
				m_now = m_now.addSecs(delay);
			}
			const auto state = enrollmentClient.state();
			m_now = std::max(end, m_now.addSecs(state.nextAttempt - m_now.toSecsSinceEpoch())).addSecs(60 * 60);
			return state;
		};

		// the original name: an enrolled computer is checked every 6 hours only
		auto state = lesson(HostName);
		QVERIFY(state.mismatchSerial.isEmpty());

		// another name, also in another form (FQDN once DHCP has set the domain): steps at 0 and
		// 15 minutes of each lesson
		const QStringList forms{QStringLiteral("pc02"), QStringLiteral("pc02.lan"), QStringLiteral("PC02.school.example")};
		for (int i = 0; i < 3; ++i)
		{
			state = lesson(forms[i]);
			QCOMPARE(state.foreignCertificate, false);
			QCOMPARE(state.mismatchSeconds, (i + 1) * PkiEnrollmentClient::MismatchCheckSeconds);
			QCOMPARE(state.mismatchHostName, QStringLiteral("pc02"));
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);

		// the original name for a moment: starts again
		QVERIFY(lesson(HostName).mismatchSerial.isEmpty());
		QVERIFY(State::load(State::filePath(config()))->mismatchSerial.isEmpty());

		// yet another name: starts again as well
		QCOMPARE(lesson(QStringLiteral("pc03")).mismatchSeconds, PkiEnrollmentClient::MismatchCheckSeconds);
		for (int i = 0; i < 3; ++i)
		{
			QCOMPARE(lesson(QStringLiteral("pc02")).mismatchSeconds, (i + 1) * PkiEnrollmentClient::MismatchCheckSeconds);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 1);

		// the hour completed: replaced by an enrollment (approved within the lesson)
		state = lesson(QStringLiteral("pc02"));
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QVERIFY(state.mismatchSerial.isEmpty());
		QVERIFY(state.installedSerial != originalSerial);
		QCOMPARE(state.installedHostName, QStringLiteral("pc02"));
	}

	// a pending request is still polled while the host name is unknown (no decision whether the
	// certificate is another computer's), so it doesn't expire at the server
	void pendingPolledWhileUndecided()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		m_server->mode = FakeServer::Mode::Pending;
		m_server->pollResult = FakeServer::Mode::Pending;
		m_now = installedLeaf()->notAfter().addDays(-30);
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);

		m_hostName = QStringLiteral("localhost");
		m_hostIdentity = {QStringLiteral("localhost"), {}, {}};
		const auto polls = m_server->count("GET", "/api/v1/pki/requests/");
		for (int i = 0; i < 3; ++i)
		{
			m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
			enrollmentClient.step(config(), true);
			QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		}
		QCOMPARE(m_server->count("GET", "/api/v1/pki/requests/"), polls + 3);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);

		// approved: recorded under the host name the renewed certificate was installed under
		m_server->pollResult = FakeServer::Mode::Issue;
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		QCOMPARE(enrollmentClient.state().installedSerial, TlsClientPolicy::normalizedSerialNumber(m_server->lastIssued.serialNumberHex()));
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);
	}

	// a clone whose certificate is due for renewal: not renewed while the mismatch of the host name
	// hasn't lasted long enough (it would supersede the certificate of the computer it was cloned
	// from), replaced by an enrollment once it has
	void cloneNotRenewedWhileUndecided()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		m_now = installedLeaf()->notAfter().addDays(-30);
		m_hostName = QStringLiteral("pc02.school.example");
		m_hostIdentity = {QStringLiteral("pc02"), QStringLiteral("pc02.school.example"), {}};
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QVERIFY(enrollmentClient.state().nextAttempt <= m_now.toSecsSinceEpoch() + PkiEnrollmentClient::NetworkBackoffMaximumSeconds);

		stepUntilForeign(enrollmentClient);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		QCOMPARE(m_server->count("POST", EnrollPath), 2);
		QCOMPARE(enrollmentClient.state().installedHostName, QStringLiteral("pc02.school.example"));
	}

	// an unknown host name (e.g. "localhost" for good) doesn't hold up the renewal of a recorded
	// certificate; the renewed one keeps the recorded host name
	void renewalWithUnknownHostName()
	{
		configureEnrollment();
		auto enrollmentClient = client();
		enrollOnce(enrollmentClient);
		m_now = installedLeaf()->notAfter().addDays(-30);
		m_hostName = QStringLiteral("localhost");
		m_hostIdentity = {QStringLiteral("localhost"), {}, {}};
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 1);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		QCOMPARE(enrollmentClient.state().installedSerial, TlsClientPolicy::normalizedSerialNumber(m_server->lastIssued.serialNumberHex()));
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);
	}

	// a certificate without record that doesn't name this computer isn't renewed before it is
	// decided whether it is another computer's
	void unrecordedCertificateNotRenewedWhileUndecided()
	{
		configureEnrollment();
		const auto key = installCurrentKey();
		m_server->subjectAltNames = QStringLiteral("DNS:pc02.school.example,IP:10.0.0.6");
		QVERIFY(writeFile(certificateFile(), m_server->issue(key.publicKey(), m_caKey, m_caCertificate)));
		m_now = installedLeaf()->notAfter().addDays(-30);
		auto enrollmentClient = client();
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
		QCOMPARE(m_server->count("POST", EnrollPath), 0);
		QVERIFY(enrollmentClient.state().nextAttempt <= m_now.toSecsSinceEpoch() + PkiEnrollmentClient::NetworkBackoffMaximumSeconds);
		QVERIFY(enrollmentClient.state().installedSerial.isEmpty());

		// decided: another computer's, replaced by an enrollment
		m_server->mode = FakeServer::Mode::Issue;
		stepUntilForeign(enrollmentClient);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QCOMPARE(m_server->count("POST", RenewPath), 0);
	}

	void stepUntilForeign(PkiEnrollmentClient& enrollmentClient)
	{
		const auto enrollments = m_server->count("POST", EnrollPath);
		for (int i = 0; i < PkiEnrollmentClient::ForeignCertificateSteps - 1; ++i)
		{
			enrollmentClient.step(config(), true);
			QCOMPARE(m_server->count("POST", EnrollPath), enrollments);
		}
		m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
		enrollmentClient.step(config(), true);
	}

	// installed before the installation was recorded (an earlier version): its names decide, but only
	// once they haven't fit for some steps and some time
	void unrecordedCertificate()
	{
		configureEnrollment();
		const auto key = installCurrentKey();

		// names of this computer: recorded under the current host name
		{
			QVERIFY(writeFile(certificateFile(), m_server->issue(key.publicKey(), m_caKey, m_caCertificate)));
			auto enrollmentClient = client();
			enrollmentClient.step(config(), true);
			QCOMPARE(m_server->count("POST", EnrollPath), 0);
			QCOMPARE(enrollmentClient.state().installedSerial, TlsClientPolicy::normalizedSerialNumber(m_server->lastIssued.serialNumberHex()));
			QCOMPARE(enrollmentClient.state().installedHostName, HostName);
			// not installed by this client: shown with its time of issue
			QCOMPARE(enrollmentClient.state().installedAt, m_server->lastIssued.notBefore().toSecsSinceEpoch());
		}

		// names of another computer
		m_server->subjectAltNames = QStringLiteral("DNS:pc02.school.example,IP:10.0.0.6");
		QVERIFY(writeFile(certificateFile(), m_server->issue(key.publicKey(), m_caKey, m_caCertificate)));
		auto enrollmentClient = client();
		for (int i = 0; i < 2 * PkiEnrollmentClient::ForeignCertificateSteps; ++i)
		{
			m_now = m_now.addSecs(60);
			enrollmentClient.step(config(), true);
		}
		QCOMPARE(m_server->count("POST", EnrollPath), 0);
		QCOMPARE(enrollmentClient.state().foreignCertificate, false);

		m_now = m_now.addSecs(PkiEnrollmentClient::ForeignCertificateSeconds);
		m_server->mode = FakeServer::Mode::Issue;
		enrollmentClient.step(config(), true);
		QCOMPARE(m_server->count("POST", EnrollPath), 1);
		QVERIFY(installedLeaf()->publicKey() != key.publicKey());
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);
	}

	void certificateForHost()
	{
		const auto key = PkiTestCertificates::generateKey();
		const auto certificate = [&](const QString& subjectAltNames) {
			PkiTestCertificates::Specification specification;
			specification.subjectAltNames = subjectAltNames;
			return PkiTestCertificates::create(key, specification, m_caKey, m_caCertificate.subjectCommonName(),
											   QDateTime::currentDateTimeUtc());
		};
		using Identity = TlsDefaultHostCertificate::HostIdentity;
		const Identity identity{QStringLiteral("PC01"), QStringLiteral("pc01.School.Example."), {QHostAddress(QStringLiteral("10.0.0.5")), QHostAddress(QStringLiteral("fd00::5"))}};

		const auto matches = [&](const QString& subjectAltNames, const Identity& hostIdentity) {
			return PkiEnrollmentClient::isCertificateForHost(certificate(subjectAltNames), hostIdentity);
		};
		QVERIFY(matches(QStringLiteral("DNS:pc01.school.example"), identity));
		QVERIFY(matches(QStringLiteral("DNS:pc01"), identity));
		QVERIFY(matches(QStringLiteral("DNS:other.school.example,DNS:pc01"), identity));
		QVERIFY(matches(QStringLiteral("IP:10.0.0.5"), identity));
		QVERIFY(matches(QStringLiteral("IP:fd00::5"), identity));
		// first label only against a name without domain
		QVERIFY(matches(QStringLiteral("DNS:pc01.other.example"), Identity{QStringLiteral("pc01"), {}, {}}));
		QVERIFY(matches(QStringLiteral("DNS:pc01"), Identity{{}, QStringLiteral("pc01.school.example"), {}}));
		QVERIFY(matches(QStringLiteral("DNS:pc01.other.example"), Identity{{}, QStringLiteral("pc01.school.example"), {}}) ==
				false);
		QVERIFY(matches(QStringLiteral("DNS:pc02.school.example"), identity) == false);
		QVERIFY(matches(QStringLiteral("DNS:pc011"), identity) == false);
		QVERIFY(matches(QStringLiteral("IP:10.0.0.6"), identity) == false);
		QVERIFY(matches(QStringLiteral("DNS:pc02,IP:10.0.0.6"), identity) == false);
		// unknown identity
		QVERIFY(matches(QStringLiteral("DNS:pc02"), Identity{}));
	}

	// --- CA host ---

	void caHostLocalIssuance()
	{
		config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		const auto currentKey = installCurrentKey();
		FakeLocalAuthority authority(m_caKey, m_caCertificate, &m_now);
		auto enrollmentClient = client(&authority);

		// a new key like on every host (maintainer decision Q1)
		QCOMPARE(enrollmentClient.step(config()), 1);
		QCOMPARE(authority.issued, 1);
		QCOMPARE(authority.withNextKey, 1);
		const auto firstKey = secretKey(TlsHostCredentials::PrivateKeySecret);
		QVERIFY(firstKey->publicKey() != currentKey.publicKey());
		QCOMPARE(installedLeaf()->publicKey(), firstKey->publicKey());
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		QVERIFY(m_server->received.isEmpty());

		enrollmentClient.step(config());
		QCOMPARE(authority.issued, 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		// the status shows when the local CA issued it, without any answer of an enrollment server
		QCOMPARE(enrollmentClient.state().installedAt, m_now.toSecsSinceEpoch());
		QCOMPARE(enrollmentClient.state().lastContact, 0);

		// revoked: a new certificate for a new key
		authority.revoked = QStringList{TlsClientPolicy::normalizedSerialNumber(installedLeaf()->serialNumberHex())};
		enrollmentClient.step(config(), true);
		QCOMPARE(authority.issued, 2);
		QCOMPARE(authority.withNextKey, 2);
		QVERIFY(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey() != firstKey->publicKey());
		QCOMPARE(installedLeaf()->publicKey(), secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey());
	}

	void caHostInstallFailureIssuesOnce()
	{
		// a local error during the installation doesn't issue another certificate (issue log)
		config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		const auto currentKey = installCurrentKey();
		FakeLocalAuthority authority(m_caKey, m_caCertificate, &m_now);
		auto enrollmentClient = client(&authority);

		m_storage.m_failWritesOf = QStringList{TlsHostCredentials::PrivateKeySecret};
		const auto delay = enrollmentClient.step(config());
		QCOMPARE(authority.issued, 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Failed);
		QCOMPARE(enrollmentClient.state().backoff, State::Backoff::Denied);
		QCOMPARE(delay, PkiEnrollmentClient::DeniedBackoffMinimumSeconds);
		// the pair still matches (the switch-over is completed once the key can be written)
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), currentKey.publicKey());
		QVERIFY(installedLeaf().has_value() == false || installedLeaf()->publicKey() == currentKey.publicKey());

		for (int i = 0; i < 3; ++i)
		{
			m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
			enrollmentClient.step(config());
		}
		QCOMPARE(authority.issued, 1);

		// the chain issued first is installed once possible (by recover())
		m_storage.m_failWritesOf.clear();
		m_now = m_now.addSecs(enrollmentClient.state().nextAttempt - m_now.toSecsSinceEpoch());
		QCOMPARE(enrollmentClient.step(config()), PkiEnrollmentClient::EnrolledCheckSeconds);
		QCOMPARE(authority.issued, 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(installedLeaf()->publicKey(), secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey());
	}

	void caHostInstallCompletedByRecovery()
	{
		// step (b) fails once, recover() completes it within the same attempt: installed
		config().setTlsCaCertificate(QString::fromLatin1(m_caCertificate.toPem()));
		installCurrentKey();
		FakeLocalAuthority authority(m_caKey, m_caCertificate, &m_now);
		auto enrollmentClient = client(&authority);
		m_storage.m_failWritesOnce = QStringList{TlsHostCredentials::PrivateKeySecret};
		QCOMPARE(enrollmentClient.step(config()), 1);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Enrolled);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::Issued);
		QCOMPARE(authority.issued, 1);
		QCOMPARE(installedLeaf()->publicKey(), secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey());
	}

	// an installation interrupted after the key switch is completed by the next step: running servers
	// are notified
	void recoveredInstallationNotifies()
	{
		configureEnrollment();
		installCurrentKey();
		const auto nextKey = PkiTestCertificates::generateKey();
		QVERIFY(SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *nextKey.toPkcs8Der()));
		QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *nextKey.toPkcs8Der()));
		// names of another computer (a clone of an image captured during an installation)
		m_server->subjectAltNames = QStringLiteral("DNS:pc09.school.example");
		const auto chain = m_server->issue(nextKey.publicKey(), m_caKey, m_caCertificate);
		QVERIFY(writeFile(TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile()), chain));

		m_server->mode = FakeServer::Mode::Pending;
		auto enrollmentClient = client();
		enrollmentClient.step(config());
		QCOMPARE(certificateFileContent(), chain);
		QCOMPARE(m_installedCount, 1);
		QVERIFY(m_server->received.isEmpty());
		// not requested by this client (e.g. an image captured during an installation): no record
		QVERIFY(enrollmentClient.state().installedSerial.isEmpty());
	}

	// an installation of a requested certificate, interrupted and completed at service start (before
	// the enrollment client runs): recorded under the host name of the request
	void recoveredRequestedInstallationRecorded()
	{
		configureEnrollment();
		installCurrentKey();
		m_server->mode = FakeServer::Mode::Pending;
		{
			auto enrollmentClient = client();
			enrollmentClient.step(config());
			QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		}
		const auto nextKey = secretKey(TlsHostCredentialInstaller::NextPrivateKeySecret);
		QVERIFY(nextKey.has_value());

		// interrupted after the certificate file and the key were written, completed by the service
		const auto chain = m_server->issue(nextKey->publicKey(), m_caKey, m_caCertificate);
		QVERIFY(writeFile(TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile()), chain));
		QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *nextKey->toPkcs8Der()));
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Completed);
		QCOMPARE(certificateFileContent(), chain);

		m_hostName = QStringLiteral("localhost");
		m_hostIdentity = {QStringLiteral("localhost"), {}, {}};
		auto enrollmentClient = client();
		enrollmentClient.step(config(), true);
		QCOMPARE(enrollmentClient.state().installedSerial, TlsClientPolicy::normalizedSerialNumber(m_server->lastIssued.serialNumberHex()));
		QCOMPARE(enrollmentClient.state().installedHostName, HostName);
		QVERIFY(enrollmentClient.state().requestedKey.isEmpty());
	}

	// removed leftovers (recover() reports them as completed too) leave the servers alone: they
	// reload once only
	void recoveredLeftoversDontNotify()
	{
		configureEnrollment();
		installCurrentKey();
		const auto foreign = m_server->issue(PkiTestCertificates::generateKey().publicKey(), m_caKey, m_caCertificate);
		const auto nextFile = TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile());
		QVERIFY(writeFile(nextFile, foreign));

		m_server->mode = FakeServer::Mode::Pending;
		auto enrollmentClient = client();
		enrollmentClient.step(config());
		QVERIFY(QFile::exists(nextFile) == false);
		QCOMPARE(m_installedCount, 0);
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Pending);
		QVERIFY(enrollmentClient.state().installedSerial.isEmpty());
	}

	void caHostUnknown()
	{
		// SecretStore state unknown: fail closed, the CA host never enrolls at another server
		configureEnrollment();
		FakeLocalAuthority authority(m_caKey, m_caCertificate, &m_now);
		authority.caHost.reset();
		auto enrollmentClient = client(&authority);
		enrollmentClient.step(config());
		QCOMPARE(authority.issued, 0);
		QVERIFY(m_server->received.isEmpty());
		QCOMPARE(enrollmentClient.state().phase, State::Phase::Failed);
		QCOMPARE(enrollmentClient.state().lastResult, State::Result::LocalError);
	}

	// --- server verification policy ---

	void serverPolicy()
	{
		configureEnrollment();
		config().setTlsClientMode(VeyonCore::TlsClientMode::Prefer);
		config().setTlsPinnedFingerprints({QStringLiteral("ca.school.example=sha256:") + QString(QLatin1Char('a')).repeated(64)});
		config().setTlsIpTargetPolicy(VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname);

		// Strict (default): CA path only, no pins, no ephemeral key, IP URLs need an IP SAN
		auto policy = PkiEnrollmentHttpClient::serverPolicy(config());
		QCOMPARE(policy.mode, VeyonCore::TlsClientMode::Required);
		QVERIFY(policy.pins.isEmpty());
		QCOMPARE(policy.acceptEphemeralHostKey, false);
		QCOMPARE(policy.ipTargetPolicy, VeyonCore::TlsIpTargetPolicy::RequireIpSan);
		QVERIFY(policy.hasCaCertificates());

		// fallback: TLS/IpTargetPolicy applies, the rest stays strict
		config().setTlsEnrollmentServerNameCheck(VeyonCore::TlsEnrollmentServerNameCheck::IpTargetPolicy);
		policy = PkiEnrollmentHttpClient::serverPolicy(config());
		QCOMPARE(policy.mode, VeyonCore::TlsClientMode::Required);
		QVERIFY(policy.pins.isEmpty());
		QCOMPARE(policy.acceptEphemeralHostKey, false);
		QCOMPARE(policy.ipTargetPolicy, VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname);
	}

	// --- chain checks ---

	void acceptableChain()
	{
		const auto key = PkiTestCertificates::generateKey();
		TlsClientPolicy policy;
		policy.caCertificates = {m_caCertificate};
		const auto chain = m_server->issue(key.publicKey(), m_caKey, m_caCertificate);
		QString reason;
		QVERIFY2(PkiEnrollmentClient::isAcceptableChain(chain, key.publicKey(), policy, m_now, &reason), qUtf8Printable(reason));

		// the leaf alone (CA certificate configured)
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(m_server->lastIssued.toPem(), key.publicKey(), policy, m_now));

		QVERIFY(PkiEnrollmentClient::isAcceptableChain(chain, PkiTestCertificates::generateKey().publicKey(), policy, m_now) == false);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(chain, key.publicKey(), policy, m_now.addYears(5)) == false);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(QByteArrayLiteral("garbage"), key.publicKey(), policy, m_now) == false);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(m_caCertificate.toPem(), m_caKey.publicKey(), policy, m_now) == false);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(chain, key.publicKey(), TlsClientPolicy{}, m_now) == false);

		// pins don't replace the CA
		auto pinned = TlsClientPolicy{};
		pinned.pins = {TlsPin{{}, m_server->lastIssued.spkiSha256()}};
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(chain, key.publicKey(), pinned, m_now) == false);

		auto revoked = policy;
		revoked.revokedSerials = QStringList{TlsClientPolicy::normalizedSerialNumber(m_server->lastIssued.serialNumberHex())};
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(chain, key.publicKey(), revoked, m_now) == false);

		// no serverAuth
		PkiTestCertificates::Specification specification;
		specification.subjectAltNames = QStringLiteral("DNS:pc01.school.example");
		specification.extendedKeyUsage = QStringLiteral("clientAuth");
		const auto clientCertificate = PkiTestCertificates::create(key, specification, m_caKey, QStringLiteral("Test CA"), m_now);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(clientCertificate.toPem(), key.publicKey(), policy, m_now) == false);

		// no subjectAltName
		specification.extendedKeyUsage = QStringLiteral("serverAuth");
		specification.subjectAltNames.clear();
		const auto noSan = PkiTestCertificates::create(key, specification, m_caKey, QStringLiteral("Test CA"), m_now);
		QVERIFY(PkiEnrollmentClient::isAcceptableChain(noSan.toPem(), key.publicKey(), policy, m_now) == false);
	}

	// --- TlsHostCredentialInstaller ---

	void installerInstallsNextKey()
	{
		const auto currentKey = installCurrentKey();
		const auto nextKey = PkiTestCertificates::generateKey();
		QVERIFY(SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *nextKey.toPkcs8Der()));
		const auto chain = m_server->issue(nextKey.publicKey(), m_caKey, m_caCertificate);

		const auto lock = TlsHostCredentialInstaller::lock();
		QVERIFY(lock != nullptr);
		// nested locks are refused
		QVERIFY(TlsHostCredentialInstaller::lock(100) == nullptr);

		// a chain for another key changes nothing
		const auto otherChain = m_server->issue(currentKey.publicKey(), m_caKey, m_caCertificate);
		QCOMPARE(TlsHostCredentialInstaller::installNextKey(config(), otherChain), TlsHostCredentialInstaller::Result::KeyMismatch);
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), currentKey.publicKey());
		QVERIFY(certificateFileContent().isEmpty());

		QCOMPARE(TlsHostCredentialInstaller::installNextKey(config(), chain), TlsHostCredentialInstaller::Result::Installed);
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), nextKey.publicKey());
		QCOMPARE(certificateFileContent(), chain);
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		QVERIFY(QFile::exists(TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile())) == false);
#ifndef Q_OS_WIN
		QCOMPARE(QFileInfo(certificateFile()).permissions() & (QFile::WriteGroup | QFile::WriteOther), QFile::Permissions{});
#endif

		// for the current key
		const auto renewed = m_server->issue(nextKey.publicKey(), m_caKey, m_caCertificate);
		QCOMPARE(TlsHostCredentialInstaller::installForCurrentKey(config(), renewed), TlsHostCredentialInstaller::Result::Installed);
		QCOMPARE(certificateFileContent(), renewed);
		QCOMPARE(TlsHostCredentialInstaller::installForCurrentKey(config(), otherChain),
				 TlsHostCredentialInstaller::Result::KeyMismatch);
	}

	void installerRecovery_data()
	{
		QTest::addColumn<int>("crashAfter"); // the step of TlsHostCredentialInstaller after which it was interrupted
		QTest::newRow("next-file-written") << 1;
		QTest::newRow("key-written") << 2;
		QTest::newRow("certificate-written") << 3;
	}

	void installerRecovery()
	{
		QFETCH(int, crashAfter);

		const auto oldKey = installCurrentKey();
		const auto oldChain = m_server->issue(oldKey.publicKey(), m_caKey, m_caCertificate);
		QVERIFY(writeFile(certificateFile(), oldChain));

		const auto nextKey = PkiTestCertificates::generateKey();
		QVERIFY(SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *nextKey.toPkcs8Der()));
		const auto chain = m_server->issue(nextKey.publicKey(), m_caKey, m_caCertificate);
		const auto nextFile = TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile());

		QVERIFY(writeFile(nextFile, chain));
		if (crashAfter >= 2)
		{
			QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *nextKey.toPkcs8Der()));
		}
		if (crashAfter >= 3)
		{
			QVERIFY(writeFile(certificateFile(), chain));
		}

		const auto lock = TlsHostCredentialInstaller::lock();
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Completed);
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), nextKey.publicKey());
		QCOMPARE(certificateFileContent(), chain);
		QVERIFY(QFile::exists(nextFile) == false);
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(true), false);
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Nothing);
	}

	void installerRemovesStaleNextFile()
	{
		const auto key = installCurrentKey();
		const auto chain = m_server->issue(key.publicKey(), m_caKey, m_caCertificate);
		QVERIFY(writeFile(certificateFile(), chain));
		const auto nextFile = TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile());
		const auto foreign = m_server->issue(PkiTestCertificates::generateKey().publicKey(), m_caKey, m_caCertificate);
		QVERIFY(writeFile(nextFile, foreign));
		const auto nextKey = PkiTestCertificates::generateKey();
		QVERIFY(SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *nextKey.toPkcs8Der()));

		const auto lock = TlsHostCredentialInstaller::lock();
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Completed);
		QVERIFY(QFile::exists(nextFile) == false);
		QCOMPARE(certificateFileContent(), chain);
		QCOMPARE(secretKey(TlsHostCredentials::PrivateKeySecret)->publicKey(), key.publicKey());
		// an uncertified next key stays for the pending request
		QCOMPARE(SecretStore::exists(TlsHostCredentialInstaller::NextPrivateKeySecret).value_or(false), true);
	}

	void installerRecoveryWaitsForUnreadableKeys()
	{
		// interrupted after step 2 while the next key can't be read right now: nothing is removed
		const auto oldKey = installCurrentKey();
		QVERIFY(writeFile(certificateFile(), m_server->issue(oldKey.publicKey(), m_caKey, m_caCertificate)));
		const auto nextKey = PkiTestCertificates::generateKey();
		QVERIFY(SecretStore::write(TlsHostCredentialInstaller::NextPrivateKeySecret, *nextKey.toPkcs8Der()));
		QVERIFY(SecretStore::write(TlsHostCredentials::PrivateKeySecret, *nextKey.toPkcs8Der()));
		const auto chain = m_server->issue(nextKey.publicKey(), m_caKey, m_caCertificate);
		const auto nextFile = TlsHostCredentialInstaller::nextCertificateFilePath(certificateFile());
		QVERIFY(writeFile(nextFile, chain));

		const auto lock = TlsHostCredentialInstaller::lock();
		m_storage.m_unreadable = QStringList{TlsHostCredentials::PrivateKeySecret, TlsHostCredentialInstaller::NextPrivateKeySecret};
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Failed);
		QVERIFY(QFile::exists(nextFile));

		m_storage.m_unreadable.clear();
		QCOMPARE(TlsHostCredentialInstaller::recover(config()), TlsHostCredentialInstaller::Recovery::Completed);
		QCOMPARE(certificateFileContent(), chain);
		QVERIFY(QFile::exists(nextFile) == false);
	}

	void hostCredentialsLoadWaitsForInstaller()
	{
		const auto key = installCurrentKey();
		QVERIFY(writeFile(certificateFile(),
						  m_server->issue(key.publicKey(), m_caKey, m_caCertificate)));

		// load() takes the same lock; in another thread while this one holds it, it waits
		auto lock = TlsHostCredentialInstaller::lock();
		std::optional<TlsHostCredentials::Encoded> loaded;
		auto* thread = QThread::create([&]() { loaded = TlsHostCredentials::load(config()); });
		thread->start();
		QVERIFY(thread->wait(200) == false);
		lock.reset();
		QVERIFY(thread->wait(10000));
		delete thread;
		QVERIFY(loaded.has_value());
	}

	// --- state file ---

	void stateRoundTrip()
	{
		State state;
		state.phase = State::Phase::Pending;
		state.since = 1798761600;
		state.lastAttempt = 1798761601;
		state.lastContact = 1798761602;
		state.lastResult = State::Result::Pending;
		state.lastError = QStringLiteral("text");
		state.nextAttempt = 1798761700;
		state.backoff = State::Backoff::Pending;
		state.attempt = 3;
		state.pendingId = QStringLiteral("0123456789abcdef0123456789abcdef");
		state.pendingSince = 1798761600;
		state.pendingRenewal = true;
		state.renewalDeniedSerial = QStringLiteral("65");
		state.configurationHash = QStringLiteral("00112233445566778899aabbccddeeff");
		state.installedSerial = QStringLiteral("1f");
		state.installedHostName = QStringLiteral("pc01.school.example");
		state.installedAt = 1798761650;
		state.foreignCertificate = true;
		state.foreignSerial = QStringLiteral("1f");
		state.mismatchSerial = QStringLiteral("20");
		state.mismatchHostName = QStringLiteral("pc02.school.example");
		state.mismatchSeconds = 1200;
		state.mismatchSteps = 2;
		state.requestedKey = QString(64, QLatin1Char('a'));
		state.requestedHostName = QStringLiteral("pc01.school.example");

		const auto parsed = State::fromJson(state.toJson());
		QVERIFY(parsed.has_value());
		QCOMPARE(parsed->toJson(), state.toJson());
		// the request id stays out of the file, its first digits show that a request is pending
		QVERIFY(state.toJson().contains("0123456789abcdef0123456789abcdef") == false);
		QVERIFY(parsed->pendingId.isEmpty());
		QCOMPARE(parsed->pendingReference, QStringLiteral("01234567"));
		QCOMPARE(parsed->installedAt, state.installedAt);
		QVERIFY(parsed->isPending());

		// the file of an earlier version
		auto legacy = state.toJson();
		legacy.replace("\"pendingRef\": \"01234567\"", "\"pendingId\": \"0123456789abcdef0123456789abcdef\"");
		const auto legacyState = State::fromJson(legacy);
		QVERIFY(legacyState.has_value());
		QCOMPARE(legacyState->pendingId, state.pendingId);
		QCOMPARE(legacyState->pendingReference, QStringLiteral("01234567"));
		QCOMPARE(legacyState->toJson(), state.toJson());

		QVERIFY(State::fromJson("{}").has_value() == false);
		QVERIFY(State::fromJson("[]").has_value() == false);
		QVERIFY(State::fromJson(QByteArray(State::MaximumSize + 1, ' ')).has_value() == false);
		auto json = state.toJson();
		json.replace("\"01234567\"", "\"../x\"");
		QVERIFY(State::fromJson(json).has_value() == false);
		legacy.replace("\"0123456789abcdef0123456789abcdef\"", "\"../x\"");
		QVERIFY(State::fromJson(legacy).has_value() == false);
		json = state.toJson();
		json.replace("\"01234567\"", "\"0123\"");
		QVERIFY(State::fromJson(json).has_value() == false);

		// the host name mismatch
		QCOMPARE(parsed->mismatchSerial, QStringLiteral("20"));
		QCOMPARE(parsed->mismatchHostName, QStringLiteral("pc02.school.example"));
		QCOMPARE(parsed->mismatchSeconds, 1200);
		QCOMPARE(parsed->mismatchSteps, 2);
		for (const auto& [from, to] : {std::pair{"\"seconds\": 1200", "\"seconds\": -1"}, std::pair{"\"seconds\": 1200", "\"seconds\": 1.5"},
									   std::pair{"\"steps\": 2", "\"steps\": 1001"}, std::pair{"\"serial\": \"20\"", "\"serial\": \"XY\""},
									   std::pair{"\"steps\": 2", "\"steps\": \"2\""}})
		{
			json = state.toJson();
			QVERIFY(json.contains(from));
			json.replace(from, to);
			QVERIFY2(State::fromJson(json).has_value() == false, to);
		}
	}
};


QTEST_GUILESS_MAIN(PkiEnrollmentClientTest)
#include "PkiEnrollmentClientTest.moc"
