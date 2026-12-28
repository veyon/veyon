// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QSslSocket>
#include <QtTest>

#include "MemorySecretStorage.h"
#include "PkiEnrollmentHandler.h"
#include "PkiEnrollmentHttpServerProtocol.h"
#include "PkiEnrollmentServer.h"
#include "PkiEnrollmentToken.h"
#include "PkiNameBinding.h"
#include "PkiRequestStore.h"
#include "pki/PkiEnrollmentClient.h"
#include "pki/PkiEnrollmentHttpClient.h"

#include <atomic>

using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::KeyAlgorithm;
using Veyon::Crypto::PrivateKey;
using Protocol = PkiEnrollmentProtocol;

static constexpr qint64 Day = 24 * 60 * 60;


// directory and DNS of the tests
class FakeResolver : public PkiNameResolver
{
public:
	std::optional<DirectoryObjectList> hosts() override
	{
		++directoryQueries;
		if (delayMs > 0)
		{
			QThread::msleep(delayMs);
		}
		++completedQueries;
		if (directoryAvailable == false)
		{
			return std::nullopt;
		}
		return objects;
	}

	std::optional<QList<QHostAddress>> lookupHost(const QString& name) override
	{
		const auto it = dns.constFind(name);
		if (it == dns.constEnd())
		{
			return std::nullopt;
		}
		return *it;
	}

	QString lookupAddress(const QHostAddress& address) override
	{
		return ptr.value(address.toString());
	}

	DirectoryObject& addHost(const QString& name, const QString& hostAddress, bool authoritative = true)
	{
		DirectoryObject object(DirectoryObject::Type::Host, name, hostAddress, {}, {}, QUuid::createUuid());
		object.setAddressAuthoritative(authoritative);
		objects.append(object);
		return objects.last();
	}

	void reset()
	{
		objects.clear();
		dns.clear();
		ptr.clear();
		directoryAvailable = true;
		directoryQueries = 0;
		completedQueries = 0;
		delayMs = 0;
	}

	// restored by reset()
	DirectoryObjectList objects;
	QHash<QString, QList<QHostAddress>> dns;
	QHash<QString, QString> ptr;
	bool directoryAvailable = true;
	// counted in the worker threads of the server
	std::atomic<int> directoryQueries = 0;
	std::atomic<int> completedQueries = 0;
	std::atomic<int> delayMs = 0;
};



class PkiEnrollmentServerTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QDateTime m_now;
	qint64 m_monotonicOffset = 0;
	FakeResolver m_resolver;
	PkiEnrollmentHandler::Settings m_settings;

	PkiAuthority authority()
	{
		return PkiAuthority([this]() { return m_now; });
	}

	PkiEnrollmentHandler::Clock clock()
	{
		return [this]() { return m_now; };
	}

	struct ServerCredentials
	{
		QList<QSslCertificate> chain;
		QSslKey key;
	};

	// TLS credentials for 127.0.0.1 (the TLS peer checks them against the real time: m_now must be
	// set to it before)
	std::optional<ServerCredentials> serverCredentials()
	{
		setupCa(PkiState::Policy::Approve);
		const auto serverKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto serverCertificate = issueFor(*serverKey, {QStringLiteral("localhost")}, {address("127.0.0.1")});
		if (serverCertificate.has_value() == false)
		{
			return std::nullopt;
		}
		return ServerCredentials{QSslCertificate::fromData(serverCertificate->chainPem, QSsl::Pem),
								 QSslKey(serverKey->toPkcs8Pem()->toUnprotectedByteArray(), QSsl::Ec, QSsl::Pem)};
	}

	// like connectTo(), but returns as soon as the server refuses the connection, and with a
	// selectable protocol
	static bool connectEncrypted(QSslSocket& socket, const QSslCertificate& caCertificate, quint16 port,
								 QSsl::SslProtocol protocol = QSsl::TlsV1_3OrLater)
	{
		auto configuration = QSslConfiguration::defaultConfiguration();
		configuration.setCaCertificates({caCertificate});
		configuration.setProtocol(protocol);
		socket.setSslConfiguration(configuration);
		socket.connectToHostEncrypted(QStringLiteral("127.0.0.1"), port);
		(void)QTest::qWaitFor([&socket]() { return socket.isEncrypted() || socket.state() == QAbstractSocket::UnconnectedState; },
							  10000);
		return socket.isEncrypted();
	}

	// sends GET /status on the connection; the HTTP status of the answer, 0 if the connection was
	// closed without one
	static int sendStatusRequest(QSslSocket& socket)
	{
		if (socket.state() != QAbstractSocket::ConnectedState)
		{
			return 0;
		}
		socket.write(get(Protocol::StatusPath));
		QByteArray received;
		const auto response = readResponse(socket, received);
		return response.has_value() ? response->statusCode : 0;
	}

	// follows m_now unless m_monotonicOffset compensates a change of the clock (ms)
	PkiEnrollmentHandler::MonotonicClock monotonicClock()
	{
		return [this]() { return m_now.toMSecsSinceEpoch() + m_monotonicOffset; };
	}

	static QHostAddress address(const char* text)
	{
		return QHostAddress(QString::fromLatin1(text));
	}

	static QByteArray vector(const QString& name)
	{
		QFile file(QStringLiteral(":/pki-enrollment/") + name);
		return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray{};
	}

	void setupCa(PkiState::Policy policy = PkiState::Policy::Auto, bool open = true)
	{
		auto pki = authority();
		QVERIFY(pki.createCa({QStringLiteral("Test School"), QStringLiteral("Test Org")}).has_value());
		QVERIFY(pki.updateState([&](PkiState& state) {
			state.policy = policy;
			state.openUntil = open ? m_now.toSecsSinceEpoch() + Day : 0;
			return true;
		}));
	}

	QByteArray token()
	{
		auto pki = authority();
		return pki.createEnrollmentToken().value_or(QByteArray{});
	}

	struct Key
	{
		PrivateKey key;
		CertificateRequest csr;
	};

	static Key newKey(KeyAlgorithm algorithm = KeyAlgorithm::EcP256, int rsaBits = PrivateKey::DefaultRsaBits)
	{
		auto key = PrivateKey::generate(algorithm, rsaBits);
		if (key.has_value() == false)
		{
			return {};
		}
		auto csr = CertificateRequest::create(*key, QStringLiteral("ignored"));
		return {std::move(*key), csr.value_or(CertificateRequest{})};
	}

	static QByteArray enrollBody(const QByteArray& token, const QString& hostname, const CertificateRequest& csr)
	{
		return Protocol::EnrollRequest{token, hostname, csr.toPem()}.toJson();
	}

	static std::optional<Protocol::IssuanceResponse> issuance(const PkiEnrollmentHandler::Response& response,
															  Protocol::Endpoint endpoint)
	{
		if (response.status != 200)
		{
			return std::nullopt;
		}
		const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
		return object.has_value() ? Protocol::IssuanceResponse::fromJson(*object, endpoint) : std::nullopt;
	}

	static QString errorCode(const PkiEnrollmentHandler::Response& response)
	{
		const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
		const auto code = object.has_value() ? Protocol::parseErrorDocument(*object) : std::nullopt;
		return code.has_value() ? Protocol::errorCodeName(*code) : QString{};
	}

	// a known host: pc01.school.example at 10.0.0.5 (static address in the directory)
	void addKnownHost()
	{
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.0.5")).setDnsHostName(QStringLiteral("pc01.school.example"));
	}

	PkiRequest storedRequest(int number)
	{
		auto pki = authority();
		auto store = pki.requestStore();
		const auto* request = store.has_value() ? store->requestByNumber(number) : nullptr;
		return request ? *request : PkiRequest{};
	}

	std::optional<PkiRequestStore> store()
	{
		auto pki = authority();
		return pki.requestStore();
	}

	// renewal request signed with the current key
	static QByteArray renewBody(const QByteArray& nonce, const Certificate& certificate, const PrivateKey& currentKey,
								const CertificateRequest& csr)
	{
		const auto message = Protocol::renewalSignatureMessage(nonce, csr.toDer(), certificate.toDer());
		const auto signature = message.has_value() ? currentKey.sign(*message) : std::nullopt;
		return Protocol::RenewRequest{certificate.toPem(), csr.toPem(), nonce, signature.value_or(QByteArray{})}.toJson();
	}

	static QByteArray nonce(PkiEnrollmentHandler& handler, const QHostAddress& source)
	{
		const auto response = handler.challenge(source);
		const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
		const auto challenge = object.has_value() ? Protocol::ChallengeResponse::fromJson(*object) : std::nullopt;
		return challenge.has_value() ? challenge->nonce : QByteArray{};
	}

	// the earliest time the server renews the certificate
	static QDateTime dueTime(const Certificate& certificate)
	{
		return QDateTime::fromSecsSinceEpoch(PkiEnrollmentHandler::renewalEarliestTime(certificate)).toUTC();
	}

	// renews the certificate with a new key; the response and the new key
	std::pair<PkiEnrollmentHandler::Response, PrivateKey> renewWithNewKey(PkiEnrollmentHandler& handler,
																		  const Certificate& certificate,
																		  const PrivateKey& currentKey)
	{
		auto next = newKey();
		const auto response = handler.renew(renewBody(nonce(handler, address("10.0.0.5")), certificate, currentKey, next.csr),
											address("10.0.0.5"));
		return {response, std::move(next.key)};
	}

	// certificate of the CA for pc01 with the given key
	std::optional<PkiAuthority::IssueResult> issueFor(const PrivateKey& key, const QStringList& dnsNames,
													  const QList<QHostAddress>& ipAddresses = {})
	{
		PkiAuthority::IssueRequest request;
		request.kind = PkiAuthority::IssueKind::New;
		request.request = CertificateRequest::create(key, QStringLiteral("x")).value_or(CertificateRequest{});
		request.dnsNames = dnsNames;
		request.ipAddresses = ipAddresses;
		request.sourceAddress = address("10.0.0.5");
		request.approver = QStringLiteral("admin");
		auto pki = authority();
		return pki.issue(request);
	}

	using Transport = PkiEnrollmentServer::Transport;
	using HttpProtocol = PkiEnrollmentHttpServerProtocol;

	// every transport of this build (WP11h)
	static void addTransportRows()
	{
		QTest::addColumn<Transport>("transport");
		QTest::newRow("minimal") << Transport::Minimal;
		if (PkiEnrollmentServer::isTransportAvailable(Transport::HttpServer))
		{
			QTest::newRow("qhttpserver") << Transport::HttpServer;
		}
	}

	// listens on 127.0.0.1 with a CA-issued certificate; the CA certificate for the client
	QSslCertificate startServer(PkiEnrollmentServer& server, Transport transport)
	{
		const auto serverKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto serverCertificate = issueFor(*serverKey, {QStringLiteral("localhost")}, {address("127.0.0.1")});
		if (serverCertificate.has_value() == false)
		{
			return QSslCertificate{};
		}
		const auto chain = QSslCertificate::fromData(serverCertificate->chainPem, QSsl::Pem);
		const QSslKey sslKey(serverKey->toPkcs8Pem()->toUnprotectedByteArray(), QSsl::Ec, QSsl::Pem);
		if (sslKey.isNull() || server.start(QHostAddress::LocalHost, 0, chain, sslKey, transport) == false)
		{
			return QSslCertificate{};
		}
		return chain.constLast();
	}

	// TLS 1.3 connection to the server
	static bool connectTo(QSslSocket& socket, const PkiEnrollmentServer& server, const QSslCertificate& caCertificate)
	{
		auto configuration = QSslConfiguration::defaultConfiguration();
		configuration.setCaCertificates({caCertificate});
		configuration.setProtocol(QSsl::TlsV1_3OrLater);
		socket.setSslConfiguration(configuration);
		QSignalSpy encrypted(&socket, &QSslSocket::encrypted);
		socket.connectToHostEncrypted(QStringLiteral("127.0.0.1"), server.serverPort());
		return encrypted.wait(10000);
	}

	// the next response on the socket (with Content-Length, as both transports send them);
	// std::nullopt if none arrives
	static std::optional<PkiEnrollmentHttpClient::Response> readResponse(QSslSocket& socket, QByteArray& received,
																		 int timeoutMs = 10000)
	{
		QElapsedTimer timer;
		timer.start();
		while (timer.elapsed() < timeoutMs)
		{
			received += socket.readAll();
			const auto headerEnd = received.indexOf("\r\n\r\n");
			if (headerEnd >= 0)
			{
				const auto header = received.left(headerEnd).toLower();
				const auto lengthStart = header.indexOf("\r\ncontent-length:");
				const auto lengthEnd = header.indexOf("\r\n", lengthStart + 2);
				const auto length = lengthStart < 0 ? 0 : header.mid(lengthStart + 17, (lengthEnd < 0 ? header.size() : lengthEnd) - lengthStart - 17).trimmed().toInt();
				const auto size = headerEnd + 4 + length;
				if (received.size() >= size)
				{
					const auto parsed = PkiEnrollmentHttpClient::parseResponse(received.left(size));
					received.remove(0, size);
					if (parsed.status != PkiEnrollmentHttpClient::ParseStatus::Complete)
					{
						return std::nullopt;
					}
					return parsed.response;
				}
			}
			if (socket.state() != QAbstractSocket::ConnectedState && socket.bytesAvailable() == 0)
			{
				return std::nullopt;
			}
			QTest::qWait(10);
		}
		return std::nullopt;
	}

	static bool waitForDisconnect(QSslSocket& socket, int timeoutMs = 10000)
	{
		QElapsedTimer timer;
		timer.start();
		while (socket.state() != QAbstractSocket::UnconnectedState && timer.elapsed() < timeoutMs)
		{
			QTest::qWait(10);
		}
		return socket.state() == QAbstractSocket::UnconnectedState;
	}

	static QByteArray get(const QByteArray& path, const QByteArray& extraFields = {})
	{
		return "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + extraFields + "\r\n";
	}

	static QByteArray post(const QByteArray& path, const QByteArray& body, const QByteArray& extraFields = {})
	{
		return "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: " +
			QByteArray::number(body.size()) + "\r\n" + extraFields + "\r\n" + body;
	}

private Q_SLOTS:
	void init()
	{
		m_storage.m_secrets.clear();
		m_storage.m_unreadable.clear();
		m_storage.m_failWrites = false;
		m_storage.m_failWritesOf.clear();
		m_storage.m_failWritesOnce.clear();
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);
		m_now = QDateTime::fromSecsSinceEpoch(1798761600).toUTC();
		m_monotonicOffset = 0;
		m_resolver.reset();
		m_settings = {};
		// 10.0.0.254 is the CA host; the HTTPS tests connect through loopback
		m_settings.isLocalAddress = [](const QHostAddress& address) { return address == QHostAddress(QStringLiteral("10.0.0.254")); };
	}

	void cleanup()
	{
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// --- enrollment token (06-pki.md §5), vectors of data/pki-enrollment/tokens.json ---

	void tokenVectors()
	{
		const auto document = QJsonDocument::fromJson(vector(QStringLiteral("tokens.json"))).object();
		const auto tokenKey = PrivateKey::fromPkcs8Pem(vector(QStringLiteral("token-signing-key.pem")));
		const auto caCertificate = Certificate::fromPem(vector(QStringLiteral("ca-certificate.pem")));
		QVERIFY(tokenKey.has_value());
		QVERIFY(caCertificate.has_value());
		QCOMPARE(PkiEnrollmentToken::keyId(tokenKey->publicKey()), document[QStringLiteral("kid")].toString());
		QCOMPARE(PkiEnrollmentToken::subject(*caCertificate), document[QStringLiteral("sub")].toString());

		const auto generation = document[QStringLiteral("tokenGeneration")].toVariant().toLongLong();
		const auto tokens = document[QStringLiteral("tokens")].toArray();
		QVERIFY(tokens.size() >= 30);
		for (const auto& value : tokens)
		{
			const auto testCase = value.toObject();
			const auto name = testCase[QStringLiteral("name")].toString();
			const auto claims = PkiEnrollmentToken::verify(testCase[QStringLiteral("token")].toString().toLatin1(),
														   tokenKey->publicKey(), *caCertificate, generation,
														   testCase[QStringLiteral("now")].toVariant().toLongLong());
			const auto expected = testCase[QStringLiteral("expect")].toString() == QLatin1String("valid");
			if (claims.has_value() != expected)
			{
				QFAIL(qPrintable(QStringLiteral("token vector %1").arg(name)));
			}
		}
	}

	void tokenRoundTrip()
	{
		const auto tokenKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
		const auto caCertificate = Certificate::fromPem(vector(QStringLiteral("ca-certificate.pem")));
		QVERIFY(tokenKey.has_value() && caCertificate.has_value());

		const qint64 now = 1798761600;
		const auto token = PkiEnrollmentToken::create(*tokenKey, *caCertificate, 7, now, now + Day);
		QVERIFY(token.has_value());
		QVERIFY(Protocol::isTokenSyntaxValid(*token));

		const auto claims = PkiEnrollmentToken::verify(*token, tokenKey->publicKey(), *caCertificate, 7, now);
		QVERIFY(claims.has_value());
		QCOMPARE(claims->generation, 7);
		QCOMPARE(claims->expiresAt, now + Day);
		QCOMPARE(claims->jti.size(), 32);

		// generation, key, time
		QVERIFY(PkiEnrollmentToken::verify(*token, tokenKey->publicKey(), *caCertificate, 8, now).has_value() == false);
		const auto otherKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
		QVERIFY(PkiEnrollmentToken::verify(*token, otherKey->publicKey(), *caCertificate, 7, now).has_value() == false);
		QVERIFY(PkiEnrollmentToken::verify(*token, tokenKey->publicKey(), *caCertificate, 7,
										   now + Day + PkiEnrollmentToken::ClockLeewaySeconds)
					.has_value() == false);

		// only Ed25519 keys, exp after now
		const auto ecKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(PkiEnrollmentToken::create(*ecKey, *caCertificate, 7, now, now + Day).has_value() == false);
		QVERIFY(PkiEnrollmentToken::create(*tokenKey, *caCertificate, 7, now, now).has_value() == false);
	}

	// --- request store (pki/requests) ---

	void requestStoreRoundTrip()
	{
		PkiRequestStore store;
		const auto spki = QString(64, QLatin1Char('a'));
		const auto id = store.requestId(spki);
		QCOMPARE(id.size(), Protocol::RequestIdSize);
		QVERIFY(Protocol::isValidRequestId(id));
		QCOMPARE(store.requestId(spki), id);
		QVERIFY(store.requestId(QString(64, QLatin1Char('b'))) != id);

		PkiRequest request;
		request.idHash = PkiRequestStore::idHash(id);
		request.hostname = QStringLiteral("pc01.school.example");
		request.dnsNames = QStringList{request.hostname};
		request.sourceAddress = QStringLiteral("10.0.0.5");
		request.csr = newKey().csr.toPem();
		request.spki = spki;
		request.createdAt = 1798761600;
		request.stateChangedAt = request.createdAt;
		const auto number = store.addRequest(request);
		QVERIFY(number.has_value());

		QVERIFY(store.addPreApproval({QStringLiteral("pc02.school.example"), QStringLiteral("admin"), 1798761600,
									  1798761600 + PkiRequestStore::PreApprovalLifetimeSeconds}));
		store.addRenewal({{QStringLiteral("pc03.school.example")}, QStringLiteral("10.0.0.7"), 1798761600});

		const auto json = store.toJson();
		auto parsed = PkiRequestStore::parse(json);
		QVERIFY(parsed.has_value());
		QCOMPARE(parsed->toJson(), json);
		QCOMPARE(parsed->requestId(spki), id);
		QVERIFY(parsed->requestByIdHash(PkiRequestStore::idHash(id)) != nullptr);
		QCOMPARE(parsed->requestByNumber(*number)->hostname, request.hostname);
		QCOMPARE(parsed->preApprovals().size(), 1);
		QCOMPARE(parsed->renewals().size(), 1);

		// strict parser
		QVERIFY(PkiRequestStore::parse(QByteArray("{}")).has_value() == false);
		QVERIFY(PkiRequestStore::parse(QByteArray("[]")).has_value() == false);
		auto document = QJsonDocument::fromJson(json).object();
		document[QStringLiteral("v")] = 2;
		QVERIFY(PkiRequestStore::parse(QJsonDocument(document).toJson()).has_value() == false);
		document = QJsonDocument::fromJson(json).object();
		document[QStringLiteral("extra")] = 1;
		QVERIFY(PkiRequestStore::parse(QJsonDocument(document).toJson()).has_value() == false);
	}

	void requestStoreLimits()
	{
		PkiRequestStore store;
		const auto csr = newKey().csr.toPem();
		const auto add = [&](int index, const QString& source) {
			PkiRequest request;
			request.spki = QStringLiteral("%1").arg(index, 64, 16, QLatin1Char('0'));
			request.idHash = PkiRequestStore::idHash(store.requestId(request.spki));
			request.hostname = QStringLiteral("pc%1.school.example").arg(index);
			request.dnsNames = QStringList{request.hostname};
			request.sourceAddress = source;
			request.csr = csr;
			request.createdAt = 1798761600;
			request.stateChangedAt = request.createdAt;
			return store.addRequest(request);
		};

		for (int i = 0; i < PkiRequestStore::MaximumPendingRequestsPerSource; ++i)
		{
			QVERIFY(add(i, QStringLiteral("10.0.0.5")).has_value());
		}
		QVERIFY(add(100, QStringLiteral("10.0.0.5")).has_value() == false);
		QVERIFY(add(101, QStringLiteral("10.0.0.6")).has_value());
		QCOMPARE(store.pendingCountForSource(QStringLiteral("10.0.0.5")), PkiRequestStore::MaximumPendingRequestsPerSource);
		// IPv6: per address, and per /64 with a higher limit that doesn't let one prefix fill the
		// whole queue
		QVERIFY(PkiRequestStore::MaximumPendingRequestsPerPrefix < PkiRequestStore::MaximumPendingRequests);
		for (int i = 0; i < PkiRequestStore::MaximumPendingRequestsPerPrefix; ++i)
		{
			QVERIFY(add(200 + i, QStringLiteral("2001:db8::%1").arg(i + 1, 0, 16)).has_value());
		}
		QCOMPARE(store.pendingCountForPrefix(QStringLiteral("2001:db8::/64")), PkiRequestStore::MaximumPendingRequestsPerPrefix);
		QCOMPARE(store.pendingCountForPrefix(QString{}), 0);
		QVERIFY(add(400, QStringLiteral("2001:db8::ffff")).has_value() == false);
		QVERIFY(add(401, QStringLiteral("2001:db8:0:1::1")).has_value());

		// pending requests expire after 14 days, final ones are removed after 30 days
		store.applyExpiry(1798761600 + PkiRequestStore::PendingLifetimeSeconds + 1);
		QCOMPARE(store.pendingCount(), 0);
		QCOMPARE(store.requests().constFirst().state, PkiRequest::State::Expired);
		store.applyExpiry(1798761600 + PkiRequestStore::PendingLifetimeSeconds + PkiRequestStore::FinalRetentionSeconds + 2);
		QCOMPARE(store.requests().size(), 0);
	}

	void requestStorePreApprovals()
	{
		PkiRequestStore store;
		const qint64 now = 1798761600;
		QVERIFY(store.addPreApproval({QStringLiteral("pc01.school.example"), QStringLiteral("admin"), now,
									  now + PkiRequestStore::PreApprovalLifetimeSeconds}));
		QVERIFY(store.takePreApproval({QStringLiteral("pc02.school.example")}, now).has_value() == false);
		QVERIFY(store.takePreApproval({QStringLiteral("pc01.school.example")},
									  now + PkiRequestStore::PreApprovalLifetimeSeconds + 1)
					.has_value() == false);
		QVERIFY(store.addPreApproval({QStringLiteral("pc01.school.example"), QStringLiteral("admin"), now,
									  now + PkiRequestStore::PreApprovalLifetimeSeconds}));
		const auto taken = store.takePreApproval({QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.5")}, now);
		QVERIFY(taken.has_value());
		QCOMPARE(taken->approver, QStringLiteral("admin"));
		// one-time
		QVERIFY(store.takePreApproval({QStringLiteral("pc01.school.example")}, now).has_value() == false);
	}

	// --- name binding (06-pki.md §7) ---

	void nameBindingStaticAddress()
	{
		addKnownHost();
		const auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QCOMPARE(result.dnsNames, QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("pc01")}));
		QCOMPARE(result.ipAddresses, QList<QHostAddress>{address("10.0.0.5")});
		QCOMPARE(result.nameSource, PkiIssueLogEntry::NameSource::Directory);

		// IPv4-mapped source address
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("::ffff:10.0.0.5"), {}).known);

		// the claimed name at another address
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.6"), {}).known == false);

		// the static address identifies the host (directory entries often have display names): the
		// names come from the directory, never from the claim
		const auto other = PkiNameBinding::bind(m_resolver, QStringLiteral("pc02"), address("10.0.0.5"), {});
		QVERIFY(other.known);
		QCOMPARE(other.dnsNames, result.dnsNames);

		// ... unless the claimed name belongs to another entry
		m_resolver.addHost(QStringLiteral("pc02"), QStringLiteral("10.0.0.6"));
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc02"), address("10.0.0.5"), {}).known == false);
	}

	void nameBindingNotAuthoritative()
	{
		// network scan results don't identify a host
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.0.5"), false);
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {}).known == false);
	}

	void nameBindingDnsName()
	{
		m_resolver.addHost(QStringLiteral("Room 1 PC 1"), QStringLiteral("pc01.school.example"));
		m_resolver.dns.insert(QStringLiteral("pc01.school.example"), {address("10.0.0.5")});

		auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QCOMPARE(result.dnsNames, QStringList{QStringLiteral("pc01.school.example")});
		QVERIFY(result.ipAddresses.isEmpty());
		QCOMPARE(result.nameSource, PkiIssueLogEntry::NameSource::Dns);

		// DNS doesn't point to the source
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.9"), {}).known == false);

		// DNS failure
		m_resolver.dns.clear();
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), {}).known == false);
	}

	void nameBindingDnsNameWithAddress()
	{
		// an entry matched via its DNS name (3b) gets no IP SAN, even if it carries an IP literal
		// that isn't authoritative (network scan) or isn't the source address (stale)
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.0.5"), false)
			.setDnsHostName(QStringLiteral("pc01.school.example"));
		m_resolver.addHost(QStringLiteral("pc02"), QStringLiteral("10.0.0.99"))
			.setDnsHostName(QStringLiteral("pc02.school.example"));
		m_resolver.dns.insert(QStringLiteral("pc01.school.example"), {address("10.0.0.5")});
		m_resolver.dns.insert(QStringLiteral("pc02.school.example"), {address("10.0.0.6")});

		PkiNameBinding::Options options;
		options.allowReverseDns = true;
		m_resolver.ptr.insert(QStringLiteral("10.0.0.5"), QStringLiteral("host-5.dhcp.school.example"));
		m_resolver.dns.insert(QStringLiteral("host-5.dhcp.school.example"), {address("10.0.0.5")});

		const auto scanned = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), options);
		QVERIFY(scanned.known);
		QVERIFY(scanned.ipAddresses.isEmpty());
		QVERIFY(scanned.dnsNames.contains(QStringLiteral("host-5.dhcp.school.example")) == false);
		QCOMPARE(scanned.nameSource, PkiIssueLogEntry::NameSource::Dns);

		const auto stale = PkiNameBinding::bind(m_resolver, QStringLiteral("pc02.school.example"), address("10.0.0.6"), options);
		QVERIFY(stale.known);
		QVERIFY(stale.ipAddresses.isEmpty());
	}

	void nameBindingMulticastDns()
	{
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("pc01.local"));
		m_resolver.dns.insert(QStringLiteral("pc01.local"), {address("10.0.0.5")});

		QVERIFY(PkiNameBinding::normalizedHostname(QStringLiteral("pc01.local"), false).isEmpty());
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {}).known == false);

		PkiNameBinding::Options options;
		options.allowMulticastDns = true;
		const auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.local"), address("10.0.0.5"), options);
		QVERIFY(result.known);
		QCOMPARE(result.nameSource, PkiIssueLogEntry::NameSource::MulticastDns);
	}

	void nameBindingReverseDns()
	{
		addKnownHost();
		m_resolver.ptr.insert(QStringLiteral("10.0.0.5"), QStringLiteral("host-5.dhcp.school.example"));
		m_resolver.dns.insert(QStringLiteral("host-5.dhcp.school.example"), {address("10.0.0.5")});

		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {})
					.dnsNames.contains(QStringLiteral("host-5.dhcp.school.example")) == false);

		PkiNameBinding::Options options;
		options.allowReverseDns = true;
		auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), options);
		QVERIFY(result.dnsNames.contains(QStringLiteral("host-5.dhcp.school.example")));
		QCOMPARE(result.nameSource, PkiIssueLogEntry::NameSource::ReverseDns);

		// not forward-confirmed
		m_resolver.dns.insert(QStringLiteral("host-5.dhcp.school.example"), {address("10.0.0.99")});
		result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), options);
		QVERIFY(result.dnsNames.contains(QStringLiteral("host-5.dhcp.school.example")) == false);
	}

	void nameBindingAmbiguous()
	{
		// the claimed name belongs to another entry than the address
		addKnownHost();
		m_resolver.addHost(QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.6"));
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), {}).known == false);

		// two entries with the same address
		m_resolver.reset();
		addKnownHost();
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.0.5"));
		QVERIFY(PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {}).known == false);
	}

	void nameBindingDisplayNames()
	{
		// a display name repeated in another room is no DNS SAN (06-pki.md §7 step 4)
		addKnownHost();
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.1.5")).setDnsHostName(QStringLiteral("pc01.room2.school.example"));
		auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QCOMPARE(result.dnsNames, QStringList{QStringLiteral("pc01.school.example")});

		// ... and neither is a display name that is another host's DNS name
		m_resolver.reset();
		m_resolver.addHost(QStringLiteral("server.school.example"), QStringLiteral("10.0.0.5"))
			.setDnsHostName(QStringLiteral("pc01.school.example"));
		m_resolver.addHost(QStringLiteral("Server"), QStringLiteral("server.school.example"));
		result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01.school.example"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QCOMPARE(result.dnsNames, QStringList{QStringLiteral("pc01.school.example")});
		QVERIFY(PkiNameBinding::isStaticAddress(m_resolver, {QStringLiteral("server.school.example")}, address("10.0.0.5"), {})
					.value_or(true) == false);

		// ... nor a single label that is the first label of another host's FQDN
		m_resolver.reset();
		m_resolver.addHost(QStringLiteral("pc01"), QStringLiteral("10.0.0.5"));
		m_resolver.addHost(QStringLiteral("Other"), QStringLiteral("10.0.1.5")).setDnsHostName(QStringLiteral("pc01.school.example"));
		result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc02"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QVERIFY(result.dnsNames.isEmpty());
		QCOMPARE(result.ipAddresses, QList<QHostAddress>{address("10.0.0.5")});

		// the first label of a declared DNS name matches the claimed hostname
		m_resolver.reset();
		m_resolver.addHost(QStringLiteral("Room 1 PC 1"), QStringLiteral("pc01.school.example"));
		m_resolver.dns.insert(QStringLiteral("pc01.school.example"), {address("10.0.0.5")});
		result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {});
		QVERIFY(result.known);
		QCOMPARE(result.dnsNames, QStringList{QStringLiteral("pc01.school.example")});

		// one directory query per binding
		m_resolver.directoryQueries = 0;
		(void)PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {});
		QCOMPARE(m_resolver.directoryQueries.load(), 1);
	}

	void nameBindingDirectoryUnavailable()
	{
		addKnownHost();
		m_resolver.directoryAvailable = false;
		const auto result = PkiNameBinding::bind(m_resolver, QStringLiteral("pc01"), address("10.0.0.5"), {});
		QVERIFY(result.known == false);
		QVERIFY(result.directoryUnavailable);
		QCOMPARE(result.dnsNames, QStringList{QStringLiteral("pc01")});
	}

	void normalizedHostname_data()
	{
		QTest::addColumn<QString>("hostname");
		QTest::addColumn<QString>("expected");
		QTest::newRow("plain") << QStringLiteral("PC01.School.Example") << QStringLiteral("pc01.school.example");
		QTest::newRow("trailing dot") << QStringLiteral("pc01.school.example.") << QStringLiteral("pc01.school.example");
		QTest::newRow("idn") << QStringLiteral("bücherei.example") << QStringLiteral("xn--bcherei-n2a.example");
		QTest::newRow("localhost") << QStringLiteral("localhost") << QString();
		QTest::newRow("sub.localhost") << QStringLiteral("a.localhost") << QString();
		QTest::newRow("ipv4") << QStringLiteral("10.0.0.5") << QString();
		QTest::newRow("ipv6") << QStringLiteral("::1") << QString();
		QTest::newRow("underscore") << QStringLiteral("pc_01") << QString();
		QTest::newRow("empty") << QString() << QString();
		QTest::newRow("too long") << QString(254, QLatin1Char('a')) << QString();
		QTest::newRow("wildcard") << QStringLiteral("*.school.example") << QString();
	}

	void normalizedHostname()
	{
		QFETCH(QString, hostname);
		QFETCH(QString, expected);
		QCOMPARE(PkiNameBinding::normalizedHostname(hostname, false), expected);
	}

	// --- handler: POST /enroll and GET /requests/<id> ---

	void status()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler statusHandler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto response = statusHandler.status();
		QCOMPARE(response.status, 200);
		const auto object = Protocol::parseJsonObject(response.body, Protocol::MaximumResponseBodySize);
		const auto status = object.has_value() ? Protocol::StatusResponse::fromJson(*object) : std::nullopt;
		QVERIFY(status.has_value());
		QCOMPARE(status->policy, QStringLiteral("Approve"));
		QCOMPARE(Certificate::fromPem(status->caCertificates)->toDer(), pki.caCertificate()->toDer());
	}

	// a failing SecretStore fails every request: one warning per minute
	void internalErrorWarningThrottled()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		m_storage.m_unreadable.append(QLatin1String(PkiAuthority::StateSecret));
		const QRegularExpression warning(QStringLiteral("enrollment request failed"));

		QTest::ignoreMessage(QtWarningMsg, warning);
		QCOMPARE(handler.status().status, 500);
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
		QTest::failOnWarning(warning);
#endif
		for (int i = 0; i < 5; ++i)
		{
			QCOMPARE(handler.status().status, 500);
		}
		m_monotonicOffset += (PkiEnrollmentHandler::InternalErrorWarningSeconds - 1) * 1000;
		QCOMPARE(handler.status().status, 500);
	}

	void internalErrorWarningAfterAMinute()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		m_storage.m_unreadable.append(QLatin1String(PkiAuthority::StateSecret));

		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("enrollment request failed")));
		QCOMPARE(handler.status().status, 500);
		QCOMPARE(handler.status().status, 500);
		m_monotonicOffset += PkiEnrollmentHandler::InternalErrorWarningSeconds * 1000;
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("enrollment request failed.*1 more failed requests")));
		QCOMPARE(handler.status().status, 500);
	}

	void enrollMalformed()
	{
		setupCa();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto source = address("10.0.0.5");
		const auto validToken = token();

		QCOMPARE(handler.enroll("{", source).status, 400);
		QCOMPARE(handler.enroll("[]", source).status, 400);
		QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("localhost"), newKey().csr), source).status, 400);
		QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("10.0.0.5"), newKey().csr), source).status, 400);

		// key policy: Ed25519 reserved, RSA below 3072 bits
		QCOMPARE(handler.enroll(Protocol::EnrollRequest{validToken, QStringLiteral("pc01"), vector(QStringLiteral("csr-ed25519.pem"))}.toJson(),
								source)
					 .status,
				 400);
		QCOMPARE(handler.enroll(Protocol::EnrollRequest{validToken, QStringLiteral("pc01"), vector(QStringLiteral("csr-rsa2048.pem"))}.toJson(),
								source)
					 .status,
				 400);
		QVERIFY(store()->requests().isEmpty());
	}

	void enrollInvalidToken()
	{
		setupCa();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		const auto response = handler.enroll(enrollBody("a.b.c", QStringLiteral("pc01"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 401);
		QCOMPARE(errorCode(response), QStringLiteral("invalid-token"));
		QVERIFY(response.authFailed);
		QVERIFY(response.authSucceeded == false);

		// a token of an earlier generation (window reopened with "new token")
		const auto oldToken = token();
		QVERIFY(pki.updateState([](PkiState& state) {
			++state.tokenGeneration;
			return true;
		}));
		QCOMPARE(handler.enroll(enrollBody(oldToken, QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")).status, 401);
	}

	// the CA host gets its certificate locally, not through the network stack
	void enrollFromCaHost()
	{
		setupCa(PkiState::Policy::Auto);
		m_resolver.addHost(QStringLiteral("ca-display-name"), QStringLiteral("10.0.0.254"));
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		auto response = handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.254"));
		QCOMPARE(response.status, 403);
		QCOMPARE(errorCode(response), QStringLiteral("forbidden"));
		response = handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("::ffff:10.0.0.254"));
		QCOMPARE(response.status, 403);
		QVERIFY(pki.issueLog()->entries().isEmpty());
		QVERIFY(store()->requests().isEmpty());

		// by default loopback and the addresses of the network interfaces
		QVERIFY(PkiEnrollmentHandler::isLocalAddress(address("127.0.0.1")));
		QVERIFY(PkiEnrollmentHandler::isLocalAddress(address("127.0.0.2")));
		QVERIFY(PkiEnrollmentHandler::isLocalAddress(address("::1")));
		QVERIFY(PkiEnrollmentHandler::isLocalAddress(address("::ffff:127.0.0.1")));
		for (const auto& localAddress : QNetworkInterface::allAddresses())
		{
			QVERIFY(PkiEnrollmentHandler::isLocalAddress(localAddress));
		}
		QVERIFY(PkiEnrollmentHandler::isLocalAddress(address("192.0.2.1")) == false);

		auto settings = m_settings;
		settings.isLocalAddress = {};
		handler.setSettings(settings);
		response = handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("127.0.0.1"));
		QCOMPARE(response.status, 403);
		QCOMPARE(errorCode(response), QStringLiteral("forbidden"));
	}

	void enrollClosed()
	{
		setupCa(PkiState::Policy::Auto);
		const auto validToken = token();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Closed;
			return true;
		}));
		auto response = handler.enroll(enrollBody(validToken, QStringLiteral("pc01"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 403);
		QCOMPARE(errorCode(response), QStringLiteral("enrollment-closed"));
		QVERIFY(response.authFailed == false);

		// window closed, policy Auto: the tokens of the window are invalid
		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Auto;
			state.openUntil = 0;
			return true;
		}));
		response = handler.enroll(enrollBody(validToken, QStringLiteral("pc01"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 401);
	}

	void enrollAutoKnownHost()
	{
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto key = newKey();
		const auto body = enrollBody(token(), QStringLiteral("pc01"), key.csr);

		const auto response = issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll);
		QVERIFY(response.has_value());
		QCOMPARE(response->state, Protocol::State::Issued);
		QVERIFY(handler.enroll(body, address("10.0.0.5")).authSucceeded);
		const auto chain = Certificate::chainFromPem(response->certificateChain);
		QVERIFY(chain.has_value() && chain->size() == 2);
		QCOMPARE(chain->at(0).dnsNames(), QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("pc01")}));
		QCOMPARE(chain->at(0).ipAddresses(), QList<QHostAddress>{address("10.0.0.5")});
		QVERIFY(chain->at(0).publicKey() == key.csr.publicKey());
		QVERIFY(chain->at(0).isSignedBy(pki.caCertificate()->publicKey()));

		const auto log = pki.issueLog();
		QCOMPARE(log->entries().size(), 1);
		QCOMPARE(log->entries().constFirst().approver, QStringLiteral("auto"));

		// lost response: the same request gets the same chain (WP11c F14), also with enrollment closed
		// (closing the window would invalidate the token)
		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Closed;
			return true;
		}));
		const auto repeated = issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll);
		QVERIFY(repeated.has_value());
		QCOMPARE(repeated->state, Protocol::State::Issued);
		QCOMPARE(repeated->certificateChain, response->certificateChain);
		QCOMPARE(pki.issueLog()->entries().size(), 1);

		// after the chain retention, the requester starts over with a new key
		m_now = m_now.addSecs(PkiRequestStore::ChainRetentionSeconds + 1);
		QVERIFY(pki.updateState([this](PkiState& state) {
			state.policy = PkiState::Policy::Auto;
			state.openUntil = m_now.toSecsSinceEpoch() + Day;
			return true;
		}));
		const auto late = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), key.csr), address("10.0.0.5")),
								   Protocol::Endpoint::Enroll);
		QVERIFY(late.has_value());
		QCOMPARE(late->state, Protocol::State::Denied);
	}

	void enrollUnknownHostPending()
	{
		setupCa(PkiState::Policy::Auto);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto key = newKey();
		const auto body = enrollBody(token(), QStringLiteral("pc09.school.example"), key.csr);

		const auto response = issuance(handler.enroll(body, address("10.0.0.9")), Protocol::Endpoint::Enroll);
		QVERIFY(response.has_value());
		QCOMPARE(response->state, Protocol::State::Pending);
		QVERIFY(Protocol::isValidRequestId(response->id));
		QVERIFY(pki.issueLog()->entries().isEmpty());

		const auto request = storedRequest(1);
		QCOMPARE(request.state, PkiRequest::State::Pending);
		QCOMPARE(request.kind, PkiRequest::Kind::New);
		QVERIFY(request.known == false);
		QCOMPARE(request.dnsNames, QStringList{QStringLiteral("pc09.school.example")});
		QVERIFY(request.ipAddresses.isEmpty());
		QCOMPARE(request.sourceAddress, QStringLiteral("10.0.0.9"));
		QVERIFY(request.idHash != response->id);

		// polling and repeated requests get the same id
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.9")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Pending);
		QCOMPARE(issuance(handler.enroll(body, address("10.0.0.9")), Protocol::Endpoint::Enroll)->id, response->id);
		QCOMPARE(store()->requests().size(), 1);

		// unknown ids
		QCOMPARE(handler.request(QString(32, QLatin1Char('0')), address("10.0.0.9")).status, 404);
		QCOMPARE(handler.request(QStringLiteral("../status"), address("10.0.0.9")).status, 404);

		// approved by the admin
		const auto approved = pki.approveRequest(1, QStringLiteral("admin"));
		QVERIFY(approved.has_value());
		const auto polled = issuance(handler.request(response->id, address("10.0.0.9")), Protocol::Endpoint::Request);
		QCOMPARE(polled->state, Protocol::State::Issued);
		QCOMPARE(polled->certificateChain, approved->chainPem);
		QCOMPARE(Certificate::chainFromPem(polled->certificateChain)->constFirst().dnsNames(),
				 QStringList{QStringLiteral("pc09.school.example")});
	}

	void enrollUnknownHostSuggestedAddress()
	{
		setupCa(PkiState::Policy::Auto);
		auto pki = authority();
		auto settings = m_settings;
		settings.suggestSourceAddressForUnknownHosts = true;
		PkiEnrollmentHandler handler(pki, m_resolver, settings, clock(), monotonicClock());

		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc09"), newKey().csr),
													  address("::ffff:10.0.0.9")),
									   Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);
		const auto request = storedRequest(1);
		QVERIFY(request.known == false);
		QCOMPARE(request.dnsNames, QStringList{QStringLiteral("pc09")});
		QCOMPARE(request.ipAddresses, QStringList{QStringLiteral("10.0.0.9")});

		const auto approved = pki.approveRequest(1, QStringLiteral("admin"));
		QVERIFY(approved.has_value());
		QCOMPARE(Certificate::chainFromPem(approved->chainPem)->constFirst().ipAddresses(),
				 QList<QHostAddress>{address("10.0.0.9")});
	}

	void enrollApprovePolicy()
	{
		setupCa(PkiState::Policy::Approve);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
									   Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);
		const auto request = storedRequest(1);
		QVERIFY(request.known);
		QCOMPARE(request.ipAddresses, QStringList{QStringLiteral("10.0.0.5")});

		QVERIFY(pki.denyRequest(1, QStringLiteral("admin")));
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.5")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Denied);
	}

	// the stored answer never hands out a certificate revoked in the meantime
	void enrollApprovedThenRevoked()
	{
		setupCa(PkiState::Policy::Approve);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto key = newKey();

		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), key.csr), address("10.0.0.5")),
									   Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);
		const auto approved = pki.approveRequest(1, QStringLiteral("admin"));
		QVERIFY(approved.has_value());
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.5")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Issued);

		QVERIFY(pki.revokeHost(QStringLiteral("pc01.school.example")).has_value());
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.5")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Denied);
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), key.csr), address("10.0.0.5")),
						  Protocol::Endpoint::Enroll)
					 ->state,
				 Protocol::State::Denied);
	}

	void enrollRevokedByConfiguration()
	{
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		auto settings = m_settings;
		const auto key = newKey();
		std::optional<Protocol::IssuanceResponse> response;
		{
			PkiEnrollmentHandler handler(pki, m_resolver, settings, clock(), monotonicClock());
			response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), key.csr), address("10.0.0.5")),
								Protocol::Endpoint::Enroll);
			QCOMPARE(response->state, Protocol::State::Issued);
		}
		const auto serial = pki.issueLog()->entries().constLast().serial;
		settings.configuredRevokedSerials = QStringList{serial.toUpper()};
		PkiEnrollmentHandler handler(pki, m_resolver, settings, clock(), monotonicClock());
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), key.csr), address("10.0.0.5")),
						  Protocol::Endpoint::Enroll)
					 ->state,
				 Protocol::State::Denied);
	}

	void enrollPendingExpires()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
									   Protocol::Endpoint::Enroll);
		m_now = m_now.addSecs(PkiRequestStore::PendingLifetimeSeconds + 1);
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.5")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Expired);
	}

	void enrollReplace()
	{
		// the names have a certificate: never automatic (WP11c F5), the approval revokes the old one
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		const auto oldKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto old = issueFor(*oldKey, {QStringLiteral("pc01.school.example")});
		QVERIFY(old.has_value());

		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
									   Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);
		const auto request = storedRequest(1);
		QCOMPARE(request.kind, PkiRequest::Kind::Replace);
		QCOMPARE(request.affectedSerials, QStringList{old->entry.serial});

		// the approvers of the server are reserved: an admin can't pass for a renewal
		QVERIFY(pki.approveRequest(1, QStringLiteral("Renew")).has_value() == false);
		QVERIFY(pki.approveRequest(1, QStringLiteral("auto")).has_value() == false);
		QVERIFY(pki.denyRequest(1, QStringLiteral("local")) == false);
		QVERIFY(pki.addPreApproval(QStringLiteral("pc01.school.example"), QStringLiteral("renew")) == false);
		QVERIFY(PkiAuthority::isReservedApprover(QStringLiteral("renewer")) == false);

		const auto approved = pki.approveRequest(1, QStringLiteral("admin"));
		QVERIFY(approved.has_value());
		QCOMPARE(approved->revokedSerials, QStringList{old->entry.serial});

		// recorded as revoked in the stored issue log, not only returned
		const auto log = authority().issueLog();
		QVERIFY(log.has_value());
		QCOMPARE(log->entry(old->entry.serial)->state, PkiIssueLogEntry::State::Revoked);
		QCOMPARE(log->entry(approved->entry.serial)->state, PkiIssueLogEntry::State::Issued);
	}

	void enrollPreApproval()
	{
		// "reset host": the next replacement request of the name is issued without a second approval
		setupCa(PkiState::Policy::Approve);
		addKnownHost();
		const auto oldKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto old = issueFor(*oldKey, {QStringLiteral("pc01.school.example")});
		auto pki = authority();
		QVERIFY(pki.addPreApproval(QStringLiteral("pc01.school.example"), QStringLiteral("admin")));

		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		// not for an unknown host claiming the name
		auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01.school.example"), newKey().csr),
												address("10.0.0.66")),
								 Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);

		response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
							Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Issued);
		const auto log = pki.issueLog();
		QCOMPARE(log->entry(old->entry.serial)->state, PkiIssueLogEntry::State::Revoked);
		QCOMPARE(log->entries().constLast().approver, QStringLiteral("admin"));

		// used up
		QVERIFY(store()->preApprovals().isEmpty());
	}

	// the same key from another computer (disk image captured during enrollment)
	void enrollRepeatedFromOtherHost()
	{
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		m_resolver.addHost(QStringLiteral("pc02"), QStringLiteral("10.0.0.6")).setDnsHostName(QStringLiteral("pc02.school.example"));
		// pc03 by DNS name: its address may change
		m_resolver.addHost(QStringLiteral("pc03"), QStringLiteral("pc03.school.example"));
		m_resolver.dns.insert(QStringLiteral("pc03.school.example"), {address("10.0.0.7")});
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto key = newKey();
		const auto body = enrollBody(token(), QStringLiteral("pc01"), key.csr);

		const auto response = issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Issued);

		const auto repeated = [&](const QString& hostname, const char* source) {
			return issuance(handler.enroll(enrollBody(token(), hostname, key.csr), address(source)),
							Protocol::Endpoint::Enroll);
		};
		// another known host, or the name of the first one from another address
		QCOMPARE(repeated(QStringLiteral("pc02"), "10.0.0.6")->state, Protocol::State::Denied);
		QCOMPARE(repeated(QStringLiteral("pc01"), "10.0.0.6")->state, Protocol::State::Denied);
		QCOMPARE(repeated(QStringLiteral("pc02"), "10.0.0.5")->state, Protocol::State::Denied);
		// an unknown host
		QCOMPARE(repeated(QStringLiteral("pc09"), "10.0.0.9")->state, Protocol::State::Denied);
		// the first host itself
		QCOMPARE(repeated(QStringLiteral("pc01"), "10.0.0.5")->certificateChain, response->certificateChain);
		QCOMPARE(pki.issueLog()->entries().size(), 1);

		// a host whose address changed (DNS) gets its answer
		const auto otherKey = newKey();
		const auto other = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc03"), otherKey.csr), address("10.0.0.7")),
									Protocol::Endpoint::Enroll);
		QCOMPARE(other->state, Protocol::State::Issued);
		m_resolver.dns.insert(QStringLiteral("pc03.school.example"), {address("10.0.0.8")});
		const auto moved = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc03"), otherKey.csr), address("10.0.0.8")),
									Protocol::Endpoint::Enroll);
		QCOMPARE(moved->state, Protocol::State::Issued);
		QCOMPARE(moved->certificateChain, other->certificateChain);

		// pending requests of unknown hosts: the claimed name decides
		QVERIFY(pki.updateState([](PkiState& state) {
			state.policy = PkiState::Policy::Approve;
			return true;
		}));
		const auto unknownKey = newKey();
		const auto pending = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc10"), unknownKey.csr), address("10.0.0.10")),
									  Protocol::Endpoint::Enroll);
		QCOMPARE(pending->state, Protocol::State::Pending);
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc10"), unknownKey.csr), address("10.0.0.11")),
						  Protocol::Endpoint::Enroll)
					 ->id,
				 pending->id);
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc11"), unknownKey.csr), address("10.0.0.10")),
						  Protocol::Endpoint::Enroll)
					 ->state,
				 Protocol::State::Denied);
	}

	void enrollCertifiedKey()
	{
		// a key with a certificate is refused at submission (WP11c N2)
		setupCa(PkiState::Policy::Approve);
		const auto key = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(issueFor(*key, {QStringLiteral("pc01.school.example")}).has_value());

		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto csr = CertificateRequest::create(*key, QStringLiteral("x"));
		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc02"), *csr), address("10.0.0.6")),
									   Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Denied);
		QVERIFY(store()->requests().isEmpty());
	}

	void enrollRateLimits()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto validToken = token();

		// pending requests per source
		for (int i = 0; i < PkiRequestStore::MaximumPendingRequestsPerSource; ++i)
		{
			QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("pc%1").arg(i), newKey().csr), address("10.0.0.5")).status,
					 200);
		}
		auto response = handler.enroll(enrollBody(validToken, QStringLiteral("pcx"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 429);
		QVERIFY(response.retryAfter > 0);

		// enrollments per source and hour
		for (int i = PkiRequestStore::MaximumPendingRequestsPerSource + 1;
			 i < PkiEnrollmentHandler::MaximumEnrollmentsPerSourcePerHour; ++i)
		{
			QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("pc%1").arg(i), newKey().csr), address("10.0.0.5")).status,
					 429);
		}
		response = handler.enroll(enrollBody(validToken, QStringLiteral("pcy"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 429);
		QCOMPARE(errorCode(response), QStringLiteral("rate-limited"));

		// other sources are not affected; the limit ends after an hour
		QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("pcz"), newKey().csr), address("10.0.0.6")).status, 200);
		m_now = m_now.addSecs(PkiEnrollmentHandler::HourSeconds + 1);
		QVERIFY(pki.denyRequest(1, QStringLiteral("admin")));
		QCOMPARE(handler.enroll(enrollBody(token(), QStringLiteral("pcw"), newKey().csr), address("10.0.0.5")).status, 200);
	}

	// IPv6 sources are limited per address and, with higher limits, per /64 or link (a host
	// chooses its interface identifiers freely, a classroom shares one prefix); IPv4 per address
	void sourceLimitsPerAddressAndPrefix()
	{
		QCOMPARE(PkiRequestStore::prefixKey(QStringLiteral("10.0.0.5")), QString{});
		QCOMPARE(PkiRequestStore::prefixKey(QStringLiteral("::ffff:10.0.0.5")), QString{});
		QCOMPARE(PkiRequestStore::prefixKey(QStringLiteral("2001:db8:1:2:a:b:c:d")), QStringLiteral("2001:db8:1:2::/64"));
		QCOMPARE(PkiRequestStore::prefixKey(QStringLiteral("fe80::1")), QStringLiteral("fe80::/64"));
		QCOMPARE(PkiRequestStore::prefixKey(QStringLiteral("fe80::1"), QStringLiteral("eth0")), QStringLiteral("fe80::/64%eth0"));

		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto validToken = token();
		const auto prefixAddress = [](int index, const char* prefix = "2001:db8:1:2::") {
			return QHostAddress(QLatin1String(prefix) + QString::number(index + 1, 16));
		};
		const auto linkLocal = [](int index, const QString& link) {
			QHostAddress result(QStringLiteral("fe80::%1").arg(index + 1, 0, 16));
			result.setScopeId(link);
			return result;
		};

		// a classroom in one /64: every host gets through
		for (int i = 0; i < 30; ++i)
		{
			QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("pc%1").arg(i), newKey().csr), prefixAddress(i)).status, 200);
			QCOMPARE(handler.challenge(prefixAddress(i)).status, 200);
		}

		// the per-address limits are unchanged
		for (int i = 1; i < PkiRequestStore::MaximumPendingRequestsPerSource; ++i)
		{
			QCOMPARE(handler.enroll(enrollBody(validToken, QStringLiteral("pc0-%1").arg(i), newKey().csr), prefixAddress(0)).status, 200);
		}
		auto response = handler.enroll(enrollBody(validToken, QStringLiteral("pc0-x"), newKey().csr), prefixAddress(0));
		QCOMPARE(response.status, 429);
		QVERIFY(response.body.contains("pending"));
		for (int i = 1; i < PkiEnrollmentHandler::MaximumNoncesPerSource; ++i)
		{
			QCOMPARE(handler.challenge(prefixAddress(0)).status, 200);
		}
		QCOMPARE(handler.challenge(prefixAddress(0)).status, 429);

		// one host rotating its addresses within the /64 hits the limit of the /64
		const auto noncesOfPrefix = 30 + PkiEnrollmentHandler::MaximumNoncesPerSource - 1;
		for (int i = noncesOfPrefix; i < PkiEnrollmentHandler::MaximumNoncesPerPrefix; ++i)
		{
			QCOMPARE(handler.challenge(prefixAddress(1000 + i)).status, 200);
		}
		QCOMPARE(handler.challenge(prefixAddress(5000)).status, 429);
		// another /64 is another prefix
		QCOMPARE(handler.challenge(prefixAddress(0, "2001:db8:1:3::")).status, 200);

		// link-local addresses: per address and per link
		for (int i = 0; i < PkiEnrollmentHandler::MaximumNoncesPerPrefix; ++i)
		{
			QCOMPARE(handler.challenge(linkLocal(i, QStringLiteral("eth0"))).status, 200);
		}
		QCOMPARE(handler.challenge(linkLocal(5000, QStringLiteral("eth0"))).status, 429);
		QCOMPARE(handler.challenge(linkLocal(5000, QStringLiteral("eth1"))).status, 200);

		// enrollments per hour: the /64 gets far more than one address
		QVERIFY(PkiEnrollmentHandler::MaximumEnrollmentsPerPrefixPerHour >= 64 * PkiEnrollmentHandler::MaximumEnrollmentsPerSourcePerHour);
		QVERIFY(PkiEnrollmentHandler::MaximumAutomaticIssuancesPerPrefixPerDay >=
				64 * PkiEnrollmentHandler::MaximumAutomaticIssuancesPerSourcePerDay);
	}

	// the limits kept in memory follow a monotonic clock: setting the clock forward lifts none of
	// them, and doesn't expire a nonce either
	void limitsFollowMonotonicClock()
	{
		setupCa(PkiState::Policy::Approve);
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		m_now = dueTime(current->certificate);
		auto pki = authority();
		QVERIFY(pki.openEnrollmentWindow(Day).has_value());
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto validToken = token();
		const auto setClockForward = [this](qint64 seconds) {
			m_now = m_now.addSecs(seconds);
			m_monotonicOffset -= seconds * 1000;
		};

		for (int i = 0; i < PkiEnrollmentHandler::MaximumEnrollmentsPerSourcePerHour; ++i)
		{
			(void)handler.enroll(enrollBody(validToken, QStringLiteral("pc%1").arg(i + 10), newKey().csr), address("10.0.0.5"));
		}
		const auto renewalNonce = nonce(handler, address("10.0.0.6"));
		for (int i = 1; i < PkiEnrollmentHandler::MaximumNoncesPerSource; ++i)
		{
			QCOMPARE(handler.challenge(address("10.0.0.6")).status, 200);
		}

		setClockForward(PkiEnrollmentHandler::HourSeconds + 1);
		auto response = handler.enroll(enrollBody(token(), QStringLiteral("pcx"), newKey().csr), address("10.0.0.5"));
		QCOMPARE(response.status, 429);
		QVERIFY(response.body.contains("pending") == false);
		QCOMPARE(handler.challenge(address("10.0.0.6")).status, 429);
		QCOMPARE(issuance(handler.renew(renewBody(renewalNonce, current->certificate, *currentKey, newKey().csr), address("10.0.0.6")),
						  Protocol::Endpoint::Renew)
					 ->state,
				 Protocol::State::Issued);

		// an hour of the monotonic clock
		m_monotonicOffset += (PkiEnrollmentHandler::HourSeconds + 1) * 1000;
		QVERIFY(pki.denyRequest(1, QStringLiteral("admin")));
		QCOMPARE(handler.enroll(enrollBody(token(), QStringLiteral("pcy"), newKey().csr), address("10.0.0.5")).status, 200);
	}

	void enrollAutomaticIssuanceLimit()
	{
		setupCa(PkiState::Policy::Auto);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto validToken = token();

		// several known hosts behind one address (NAT): only 4 automatic issuances per day
		for (int i = 0; i < PkiEnrollmentHandler::MaximumAutomaticIssuancesPerSourcePerDay + 1; ++i)
		{
			const auto name = QStringLiteral("pc%1").arg(i);
			m_resolver.addHost(name, QStringLiteral("%1.school.example").arg(name));
			m_resolver.dns.insert(QStringLiteral("%1.school.example").arg(name), {address("10.0.0.1")});
			const auto raw = handler.enroll(enrollBody(validToken, name, newKey().csr), address("10.0.0.1"));
			const auto response = issuance(raw, Protocol::Endpoint::Enroll);
			if (i < PkiEnrollmentHandler::MaximumAutomaticIssuancesPerSourcePerDay)
			{
				QVERIFY(response.has_value());
				QCOMPARE(response->state, Protocol::State::Issued);
			}
			else
			{
				// no sticky pending request: retried when the limit has passed
				QVERIFY(response.has_value() == false);
				QCOMPARE(raw.status, 429);
				QVERIFY(raw.retryAfter > 0);
			}
		}
		QVERIFY(store()->pendingCount() == 0);
	}

	void enrollDirectoryUnavailable()
	{
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto body = enrollBody(token(), QStringLiteral("pc01"), newKey().csr);

		m_resolver.directoryAvailable = false;
		const auto response = handler.enroll(body, address("10.0.0.5"));
		QCOMPARE(response.status, 429);
		QVERIFY(response.retryAfter > 0);
		QVERIFY(store()->requests().isEmpty());

		// the retry of the same key is issued once the directory is back
		m_resolver.directoryAvailable = true;
		QCOMPARE(issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll)->state, Protocol::State::Issued);
	}

	void enrollPreApprovalKeptOnFailure()
	{
		// a pre-approval is used up by an issued certificate only
		setupCa(PkiState::Policy::Approve);
		addKnownHost();
		auto pki = authority();
		QVERIFY(pki.addPreApproval(QStringLiteral("pc01.school.example"), QStringLiteral("admin")));
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		m_storage.m_failWrites = true;
		QVERIFY(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")).status != 200 ||
				pki.issueLog()->entries().isEmpty());
		m_storage.m_failWrites = false;

		const auto response = issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
									   Protocol::Endpoint::Enroll);
		QVERIFY(response.has_value());
		QCOMPARE(response->state, Protocol::State::Issued);
	}

	// --- handler: GET /challenge and POST /renew (06-pki.md §9) ---

	void renew()
	{
		setupCa(PkiState::Policy::Closed, false);
		addKnownHost();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")}, {address("10.0.0.5")});
		QVERIFY(current.has_value());
		m_now = dueTime(current->certificate);

		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto next = newKey();
		const auto body = renewBody(nonce(handler, address("10.0.0.5")), current->certificate, *currentKey, next.csr);

		// renewal works while enrollment is closed
		const auto response = issuance(handler.renew(body, address("10.0.0.5")), Protocol::Endpoint::Renew);
		QVERIFY(response.has_value());
		QCOMPARE(response->state, Protocol::State::Issued);
		const auto renewed = Certificate::chainFromPem(response->certificateChain)->constFirst();
		QVERIFY(renewed.publicKey() == next.csr.publicKey());
		QCOMPARE(renewed.dnsNames(), QStringList{QStringLiteral("pc01.school.example")});
		QCOMPARE(renewed.ipAddresses(), QList<QHostAddress>{address("10.0.0.5")});
		QCOMPARE(pki.issueLog()->entry(current->entry.serial)->state, PkiIssueLogEntry::State::Superseded);

		// the nonce is single-use
		const auto replay = handler.renew(body, address("10.0.0.5"));
		QCOMPARE(issuance(replay, Protocol::Endpoint::Renew)->state, Protocol::State::Denied);
		// no backoff for failures anyone can cause before the proof
		QVERIFY(replay.authFailed == false);

		// a repeated renewal with the same new key (lost response) gets the stored chain
		const auto repeated = issuance(
			handler.renew(renewBody(nonce(handler, address("10.0.0.5")), current->certificate, *currentKey, next.csr),
						  address("10.0.0.5")),
			Protocol::Endpoint::Renew);
		QCOMPARE(repeated->state, Protocol::State::Issued);
		QCOMPARE(repeated->certificateChain, response->certificateChain);

		QCOMPARE(pki.keyTheftAlarms()->size(), 0);

		// another new key for the superseded certificate: denied, and an alarm for the admin
		m_now = m_now.addSecs(60);
		QCOMPARE(issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.7")), current->certificate, *currentKey,
												  newKey().csr),
										address("10.0.0.7")),
						  Protocol::Endpoint::Renew)
					 ->state,
				 Protocol::State::Denied);
		const auto alarms = *pki.keyTheftAlarms();
		QCOMPARE(alarms.size(), 1);
		QCOMPARE(alarms.constFirst().serial, current->entry.serial);
		QCOMPARE(alarms.constFirst().currentSerial, PkiIssueLog::normalizedSerial(renewed.serialNumberHex()));
		QCOMPARE(alarms.constFirst().names, QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.5")}));
		QCOMPARE(alarms.constFirst().sourceAddress, QStringLiteral("10.0.0.7"));
		QCOMPARE(alarms.constFirst().time, m_now.toSecsSinceEpoch());

		// further attempts: logged at most hourly, the alarm updated at most every 10 minutes
		const auto theftAttempt = [&]() {
			return issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.7")), current->certificate,
													*currentKey, newKey().csr),
										  address("10.0.0.7")),
							Protocol::Endpoint::Renew)
				->state;
		};
		const QRegularExpression theftWarning(QStringLiteral("KEY THEFT ALARM"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
		QTest::failOnWarning(theftWarning);
#endif
		const auto firstAttempt = m_now.toSecsSinceEpoch();
		for (int i = 0; i < 3; ++i)
		{
			m_now = m_now.addSecs(60);
			QCOMPARE(theftAttempt(), Protocol::State::Denied);
		}
		QCOMPARE(pki.keyTheftAlarms()->constFirst().count, 1);
		QCOMPARE(pki.keyTheftAlarms()->constFirst().lastTime, firstAttempt);
		m_now = m_now.addSecs(PkiEnrollmentHandler::KeyTheftAlarmWriteSeconds);
		QCOMPARE(theftAttempt(), Protocol::State::Denied);
		QCOMPARE(pki.keyTheftAlarms()->constFirst().count, 5);
		QCOMPARE(pki.keyTheftAlarms()->constFirst().lastTime, m_now.toSecsSinceEpoch());

		// an acknowledged alarm is raised again at once
		QVERIFY(pki.acknowledgeKeyTheftAlarm(current->entry.serial));
		m_now = m_now.addSecs(60);
		QCOMPARE(theftAttempt(), Protocol::State::Denied);
		QCOMPARE(pki.keyTheftAlarms()->size(), 1);
		QCOMPARE(pki.keyTheftAlarms()->constFirst().count, 1);

		m_now = m_now.addSecs(PkiEnrollmentHandler::KeyTheftAlarmLogSeconds);
		QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("KEY THEFT ALARM.* 6 attempt")));
		QCOMPARE(theftAttempt(), Protocol::State::Denied);

		// nothing is blocked: the current certificate is renewed as usual
		QCOMPARE(pki.issueLog()->entry(PkiIssueLog::normalizedSerial(renewed.serialNumberHex()))->state,
				 PkiIssueLogEntry::State::Issued);
	}

	void renewWithoutStaticAddress()
	{
		// the address is not in the directory (any more): no IP SAN
		setupCa();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")}, {address("10.0.0.5")});
		m_now = dueTime(current->certificate);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto response = issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.5")), current->certificate,
															   *currentKey, newKey().csr),
													 address("10.0.0.5")),
									   Protocol::Endpoint::Renew);
		QCOMPARE(response->state, Protocol::State::Issued);
		QVERIFY(Certificate::chainFromPem(response->certificateChain)->constFirst().ipAddresses().isEmpty());
	}

	// renewals earlier than the client would renew are answered with 429, never denied
	void renewTooEarly()
	{
		setupCa();
		addKnownHost();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		QVERIFY(current.has_value());
		const auto& certificate = current->certificate;

		// default validity 730 days: renewed by the client 180 days before notAfter, accepted from
		// 7 days before half the lifetime
		const auto lifetime = certificate.notBefore().secsTo(certificate.notAfter());
		QCOMPARE(PkiEnrollmentHandler::renewalEarliestTime(certificate),
				 certificate.notBefore().toSecsSinceEpoch() + lifetime / 2 - PkiEnrollmentHandler::RenewalEarlinessMarginSeconds);
		QVERIFY(PkiEnrollmentHandler::renewalEarliestTime(certificate) <
				PkiEnrollmentClient::renewalTime(certificate, 180).toSecsSinceEpoch());
		// the shortest validity
		const auto shortKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		PkiAuthority::IssueRequest shortRequest;
		shortRequest.request = CertificateRequest::create(*shortKey, QStringLiteral("x")).value_or(CertificateRequest{});
		shortRequest.dnsNames = QStringList{QStringLiteral("pc02.school.example")};
		shortRequest.sourceAddress = address("10.0.0.6");
		shortRequest.approver = QStringLiteral("admin");
		shortRequest.validityDays = PkiAuthority::MinimumValidityDays;
		auto pki = authority();
		const auto shortLived = pki.issue(shortRequest);
		QVERIFY(shortLived.has_value());
		const auto shortLifetime = shortLived->certificate.notBefore().secsTo(shortLived->certificate.notAfter());
		QCOMPARE(PkiEnrollmentHandler::renewalEarliestTime(shortLived->certificate),
				 shortLived->certificate.notBefore().toSecsSinceEpoch() + shortLifetime / 2 -
					 std::min(shortLifetime / 4, PkiEnrollmentHandler::RenewalEarlinessMarginSeconds));
		for (int renewBeforeDays : {1, 10, 180, 3650})
		{
			QVERIFY(PkiEnrollmentHandler::renewalEarliestTime(shortLived->certificate) <
					PkiEnrollmentClient::renewalTime(shortLived->certificate, renewBeforeDays).toSecsSinceEpoch());
		}

		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto earliest = dueTime(certificate);
		for (const auto& time : {m_now, earliest.addSecs(-1)})
		{
			m_now = time;
			const auto [response, key] = renewWithNewKey(handler, certificate, *currentKey);
			QCOMPARE(response.status, 429);
			QCOMPARE(errorCode(response), QStringLiteral("rate-limited"));
			QCOMPARE(response.retryAfter, int(std::min<qint64>(earliest.toSecsSinceEpoch() - m_now.toSecsSinceEpoch(), Protocol::MaximumRetryAfterSeconds)));
			QVERIFY(response.authFailed == false);
		}
		QCOMPARE(pki.issueLog()->entries().size(), 2);
		QVERIFY(store()->requests().isEmpty());

		m_now = earliest;
		QCOMPARE(issuance(renewWithNewKey(handler, certificate, *currentKey).first, Protocol::Endpoint::Renew)->state,
				 Protocol::State::Issued);
	}

	// a holder of a host key renewing in a loop doesn't fill the issue log
	void renewLoop()
	{
		setupCa();
		addKnownHost();
		auto currentKey = *PrivateKey::generate(KeyAlgorithm::EcP256);
		auto current = issueFor(currentKey, {QStringLiteral("pc01.school.example")})->certificate;
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());

		for (int i = 0; i < 50; ++i)
		{
			auto [response, key] = renewWithNewKey(handler, current, currentKey);
			QCOMPARE(response.status, 429);
			m_now = m_now.addSecs(Protocol::NonceLifetimeSeconds);
		}
		QCOMPARE(pki.issueLog()->entries().size(), 1);

		// renewed when due, then refused again for the new certificate
		m_now = dueTime(current);
		auto [renewed, renewedKey] = renewWithNewKey(handler, current, currentKey);
		QCOMPARE(issuance(renewed, Protocol::Endpoint::Renew)->state, Protocol::State::Issued);
		current = Certificate::chainFromPem(issuance(renewed, Protocol::Endpoint::Renew)->certificateChain)->constFirst();
		currentKey = std::move(renewedKey);
		for (int i = 0; i < 50; ++i)
		{
			QCOMPARE(renewWithNewKey(handler, current, currentKey).first.status, 429);
		}
		QCOMPARE(pki.issueLog()->entries().size(), 2);
	}

	// at most MaximumRenewalsPerNames renewals of a name set within 30 days, and at most
	// MaximumRenewalsPerDay of all hosts (e.g. after the clock of the CA host was far behind)
	void renewalCaps()
	{
		const auto issueTime = m_now;
		m_now = issueTime.addSecs(-365 * Day);
		setupCa();
		addKnownHost();

		// earlier renewals of the names, followed by the current certificate (issued a year ago)
		const auto addRenewals = [this](const QString& name, int count, qint64 issuedAt) {
			auto pki = authority();
			auto log = *pki.issueLog();
			for (int i = 0; i < count; ++i)
			{
				PkiIssueLogEntry entry;
				entry.serial = QString::number(quint64(0x100000 + log.entries().size()), 16);
				entry.issuer = QString(64, QLatin1Char('a'));
				entry.commonName = name;
				entry.dnsNames = QStringList{name};
				entry.spki = QString::number(quint64(0x100000 + log.entries().size()), 16).rightJustified(64, QLatin1Char('b'));
				entry.notBefore = issuedAt;
				entry.notAfter = issuedAt + 730 * Day;
				entry.issuedAt = issuedAt;
				entry.state = PkiIssueLogEntry::State::Superseded;
				entry.stateChangedAt = issuedAt;
				entry.approver = QStringLiteral("renew");
				entry.sourceAddress = QStringLiteral("10.0.0.5");
				QVERIFY(log.append(entry));
			}
			QVERIFY(m_storage.writeSecret(QLatin1String(PkiAuthority::IssueLogSecret),
										  Veyon::Crypto::SecureBuffer::fromByteArray(log.toJson())));
		};
		addRenewals(QStringLiteral("pc01.school.example"), PkiEnrollmentHandler::MaximumRenewalsPerNames,
					issueTime.toSecsSinceEpoch() - 20 * Day);
		m_now = issueTime.addSecs(-365 * Day);
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		const auto otherKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto other = issueFor(*otherKey, {QStringLiteral("pc02.school.example")});
		QVERIFY(current.has_value() && other.has_value());
		m_now = issueTime;

		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto refused = renewWithNewKey(handler, current->certificate, *currentKey).first;
		QCOMPARE(refused.status, 429);
		// 10 days, limited to the maximum of the protocol
		QCOMPARE(refused.retryAfter, Protocol::MaximumRetryAfterSeconds);
		QCOMPARE(pki.issueLog()->entries().size(), PkiEnrollmentHandler::MaximumRenewalsPerNames + 2);

		// 30 days after the earlier renewals
		m_now = issueTime.addSecs(10 * Day);
		const auto renewed = renewWithNewKey(handler, current->certificate, *currentKey).first;
		QCOMPARE(issuance(renewed, Protocol::Endpoint::Renew)->state, Protocol::State::Issued);

		// all hosts: with this renewal, MaximumRenewalsPerDay within 24 hours
		addRenewals(QStringLiteral("pc03.school.example"), PkiEnrollmentHandler::MaximumRenewalsPerDay - 1,
					m_now.toSecsSinceEpoch() + 3600);
		m_now = m_now.addSecs(2 * 3600);
		const auto refusedOther = renewWithNewKey(handler, other->certificate, *otherKey).first;
		QCOMPARE(refusedOther.status, 429);
		QCOMPARE(refusedOther.retryAfter, int(Day - 2 * 3600));

		// a day after the renewal of pc01
		m_now = issueTime.addSecs(11 * Day);
		const auto allowed = renewWithNewKey(handler, other->certificate, *otherKey).first;
		QCOMPARE(issuance(allowed, Protocol::Endpoint::Renew)->state, Protocol::State::Issued);
	}

	void renewRefused()
	{
		setupCa();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto source = address("10.0.0.5");
		// backs off only for failed proofs (forged certificate, wrong key)
		const auto denied = [&](const QByteArray& body, bool proofFailed = false) {
			const auto response = handler.renew(body, source);
			const auto result = issuance(response, Protocol::Endpoint::Renew);
			return response.authFailed == proofFailed && response.authSucceeded == false && result.has_value() &&
				result->state == Protocol::State::Denied;
		};

		// unknown nonce
		QVERIFY(denied(renewBody(QByteArray(Protocol::NonceSize, 'x'), current->certificate, *currentKey, newKey().csr)));
		// wrong key
		const auto otherKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *otherKey, newKey().csr), true));
		// same key
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *currentKey,
								 *CertificateRequest::create(*currentKey, QStringLiteral("x")))));
		// Ed25519 key
		const auto ed25519Csr = CertificateRequest::fromPem(vector(QStringLiteral("csr-ed25519.pem")));
		QVERIFY(ed25519Csr.has_value());
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *currentKey, *ed25519Csr)));
		// expired nonce
		const auto oldNonce = nonce(handler, source);
		m_now = m_now.addSecs(Protocol::NonceLifetimeSeconds + 1);
		QVERIFY(denied(renewBody(oldNonce, current->certificate, *currentKey, newKey().csr)));
		// certificate of another CA (test vectors)
		const auto otherCaCertificate = Certificate::fromPem(vector(QStringLiteral("host-certificate-ec.pem")));
		const auto otherCaKey = PrivateKey::fromPkcs8Pem(vector(QStringLiteral("host-key-ec.pem")));
		QVERIFY(otherCaCertificate.has_value() && otherCaKey.has_value());
		QVERIFY(denied(renewBody(nonce(handler, source), *otherCaCertificate, *otherCaKey, newKey().csr), true));

		// revoked via TLS/RevokedSerials only (WP11c F9)
		auto settings = m_settings;
		settings.configuredRevokedSerials = QStringList{current->entry.serial.toUpper()};
		handler.setSettings(settings);
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *currentKey, newKey().csr)));
		handler.setSettings(m_settings);

		// revoked in the issue log
		QVERIFY(pki.revokeSerial(current->entry.serial).has_value());
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *currentKey, newKey().csr)));

		// beyond the grace time after notAfter
		m_now = current->certificate.notAfter().addSecs(PkiEnrollmentHandler::RenewalGraceSeconds + 60);
		QVERIFY(denied(renewBody(nonce(handler, source), current->certificate, *currentKey, newKey().csr)));

		QCOMPARE(pki.issueLog()->entries().size(), 1);
	}

	// a CA host that can't issue right now gives no verdict on the renewal: the client retries after
	// an internal error, but gives up renewing the certificate after two denials
	void renewInternalFailureIsNoDenial()
	{
		setupCa(PkiState::Policy::Closed, false);
		addKnownHost();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")}, {address("10.0.0.5")});
		QVERIFY(current.has_value());
		const auto issuedAt = m_now;
		m_now = dueTime(current->certificate);

		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto next = newKey();
		const auto source = address("10.0.0.5");
		const auto attempt = [&]() {
			return handler.renew(renewBody(nonce(handler, source), current->certificate, *currentKey, next.csr), source);
		};

		// the issue log can't be written (e.g. disk full)
		m_storage.m_failWritesOf = QStringList{QLatin1String(PkiAuthority::IssueLogSecret)};
		auto response = attempt();
		QCOMPARE(response.status, 500);
		QVERIFY(response.authFailed == false);
		m_storage.m_failWritesOf.clear();

		// the PKI state is locked by another process for too long
		{
			const auto lock = SecretStore::lockScope(QLatin1String(PkiAuthority::Scope));
			QVERIFY(lock != nullptr);
			QCOMPARE(attempt().status, 500);
		}

		// the clock of the CA host is behind the certificate it issued (e.g. before the time sync)
		const auto dueNow = m_now;
		m_now = issuedAt.addSecs(-Day);
		QCOMPARE(attempt().status, 500);
		m_now = dueNow;

		// nothing was issued, and the same request succeeds once the cause is gone, with its IP SAN
		QCOMPARE(pki.issueLog()->entries().size(), 1);
		const auto renewed = issuance(attempt(), Protocol::Endpoint::Renew);
		QVERIFY(renewed.has_value());
		QCOMPARE(renewed->state, Protocol::State::Issued);
		QCOMPARE(Certificate::chainFromPem(renewed->certificateChain)->constFirst().ipAddresses(),
				 QList<QHostAddress>{source});
		QCOMPARE(pki.keyTheftAlarms()->size(), 0);
	}

	void renewDirectoryUnavailable()
	{
		// postponed like an enrollment: the renewed certificate must not lose its IP SAN
		setupCa();
		addKnownHost();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")}, {address("10.0.0.5")});
		m_now = dueTime(current->certificate);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto next = newKey();
		const auto source = address("10.0.0.5");

		m_resolver.directoryAvailable = false;
		const auto postponed = handler.renew(renewBody(nonce(handler, source), current->certificate, *currentKey, next.csr), source);
		QCOMPARE(postponed.status, 429);
		QCOMPARE(postponed.retryAfter, PkiEnrollmentHandler::DirectoryRetrySeconds);
		QCOMPARE(pki.issueLog()->entries().size(), 1);

		m_resolver.directoryAvailable = true;
		const auto renewed = issuance(
			handler.renew(renewBody(nonce(handler, source), current->certificate, *currentKey, next.csr), source),
			Protocol::Endpoint::Renew);
		QCOMPARE(renewed->state, Protocol::State::Issued);
		QCOMPARE(Certificate::chainFromPem(renewed->certificateChain)->constFirst().ipAddresses(),
				 QList<QHostAddress>{source});
	}

	void renewAddressOnlyCertificate()
	{
		// a certificate with an IP SAN only (directory entry without usable name)
		setupCa();
		m_resolver.addHost(QStringLiteral("Room 1 / PC 5"), QStringLiteral("10.0.0.5"));
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {}, {address("10.0.0.5")});
		QVERIFY(current.has_value());
		m_now = dueTime(current->certificate);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto source = address("10.0.0.5");
		const auto attempt = [&]() {
			return handler.renew(renewBody(nonce(handler, source), current->certificate, *currentKey, newKey().csr), source);
		};

		// no verdict while the directory can't be asked
		m_resolver.directoryAvailable = false;
		QCOMPARE(attempt().status, 429);
		m_resolver.directoryAvailable = true;

		// the address is not the host's any more: nothing is left to certify
		const auto objects = m_resolver.objects;
		m_resolver.objects.clear();
		QCOMPARE(issuance(attempt(), Protocol::Endpoint::Renew)->state, Protocol::State::Denied);
		QCOMPARE(pki.issueLog()->entries().size(), 1);

		m_resolver.objects = objects;
		const auto renewed = issuance(attempt(), Protocol::Endpoint::Renew);
		QCOMPARE(renewed->state, Protocol::State::Issued);
		QCOMPARE(Certificate::chainFromPem(renewed->certificateChain)->constFirst().ipAddresses(),
				 QList<QHostAddress>{source});
	}

	void renewRepeatedAfterLostRecord()
	{
		// the CA host stopped between writing the issue log and the request store: the host never got
		// its certificate and repeats the renewal with the same new key
		setupCa();
		addKnownHost();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")}, {address("10.0.0.5")});
		m_now = dueTime(current->certificate);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto next = newKey();
		const auto source = address("10.0.0.5");
		const auto attempt = [&](const CertificateRequest& csr) {
			return issuance(handler.renew(renewBody(nonce(handler, source), current->certificate, *currentKey, csr), source),
							Protocol::Endpoint::Renew);
		};

		m_storage.m_failWritesOnce = QStringList{QLatin1String(PkiAuthority::RequestsSecret)};
		const auto lost = attempt(next.csr);
		QCOMPARE(lost->state, Protocol::State::Issued);
		const auto lostSerial = PkiIssueLog::normalizedSerial(Certificate::chainFromPem(lost->certificateChain)->constFirst().serialNumberHex());
		QVERIFY(store()->requests().isEmpty());
		QCOMPARE(pki.issueLog()->entry(current->entry.serial)->state, PkiIssueLogEntry::State::Superseded);

		m_now = m_now.addSecs(60);
		const auto repeated = attempt(next.csr);
		QVERIFY(repeated.has_value());
		QCOMPARE(repeated->state, Protocol::State::Issued);
		const auto certificate = Certificate::chainFromPem(repeated->certificateChain)->constFirst();
		const auto serial = PkiIssueLog::normalizedSerial(certificate.serialNumberHex());
		QVERIFY(serial != lostSerial);
		QVERIFY(certificate.publicKey() == next.csr.publicKey());
		QCOMPARE(certificate.dnsNames(), QStringList{QStringLiteral("pc01.school.example")});
		QCOMPARE(certificate.ipAddresses(), QList<QHostAddress>{source});
		QCOMPARE(pki.keyTheftAlarms()->size(), 0);
		const auto log = *pki.issueLog();
		QCOMPARE(log.entries().size(), 3);
		QCOMPARE(log.entry(lostSerial)->state, PkiIssueLogEntry::State::Superseded);
		QCOMPARE(log.entry(serial)->state, PkiIssueLogEntry::State::Issued);
		QCOMPARE(storedRequest(1).renewedSerial, current->entry.serial);

		// from now on the stored answer
		m_now = m_now.addSecs(60);
		QCOMPARE(attempt(next.csr)->certificateChain, repeated->certificateChain);
		QCOMPARE(pki.issueLog()->entries().size(), 3);

		// any other key for the superseded certificate is still an alarm
		QCOMPARE(attempt(newKey().csr)->state, Protocol::State::Denied);
		QCOMPARE(pki.keyTheftAlarms()->size(), 1);
		QCOMPARE(pki.issueLog()->entries().size(), 3);

		// the new certificate renews as usual
		m_now = dueTime(certificate);
		const auto later = handler.renew(renewBody(nonce(handler, source), certificate, next.key, newKey().csr), source);
		QCOMPARE(issuance(later, Protocol::Endpoint::Renew)->state, Protocol::State::Issued);
	}

	void enrollIssuingUnavailable()
	{
		// the CA can't issue right now: no pending request that would stick to the key, the client
		// repeats the request
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto body = enrollBody(token(), QStringLiteral("pc01"), newKey().csr);

		m_storage.m_failWritesOf = QStringList{QLatin1String(PkiAuthority::IssueLogSecret)};
		QCOMPARE(handler.enroll(body, address("10.0.0.5")).status, 500);
		QVERIFY(store()->requests().isEmpty());
		m_storage.m_failWritesOf.clear();

		QCOMPARE(issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll)->state, Protocol::State::Issued);
	}

	void enrollWindowStateUnavailable()
	{
		// a PKI state that can't be locked says nothing about the window: no "enrollment closed"
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		const auto body = enrollBody(token(), QStringLiteral("pc01"), newKey().csr);
		{
			const auto lock = SecretStore::lockScope(QLatin1String(PkiAuthority::Scope));
			QVERIFY(lock != nullptr);
			QVERIFY(pki.checkEnrollmentWindow().has_value() == false);
			QVERIFY(pki.isEnrollmentWindowOpen() == false);
			QCOMPARE(handler.enroll(body, address("10.0.0.5")).status, 500);
		}
		QCOMPARE(pki.checkEnrollmentWindow(), std::optional<bool>(true));
		QCOMPARE(issuance(handler.enroll(body, address("10.0.0.5")), Protocol::Endpoint::Enroll)->state, Protocol::State::Issued);
	}

	void acceptClock()
	{
		// one certificate issued while the clock of the CA host was ahead keeps the window closed
		// until an administrator accepts the clock
		setupCa(PkiState::Policy::Auto);
		addKnownHost();
		auto pki = authority();
		const auto realTime = m_now;
		m_now = m_now.addDays(40);
		QVERIFY(issueFor(*PrivateKey::generate(KeyAlgorithm::EcP256), {QStringLiteral("pc09.school.example")}).has_value());
		m_now = realTime;

		QVERIFY(pki.isClockRolledBack());
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QVERIFY(pki.openEnrollmentWindow(Day).has_value() == false);

		QVERIFY(pki.acceptClock());
		QVERIFY(pki.isClockRolledBack() == false);
		QCOMPARE(pki.state()->clockAcceptedIssueTime, realTime.addDays(40).toSecsSinceEpoch());
		QVERIFY(pki.openEnrollmentWindow(Day).has_value());
		QVERIFY(pki.isEnrollmentWindowOpen());
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc01"), newKey().csr), address("10.0.0.5")),
						  Protocol::Endpoint::Enroll)
					 ->state,
				 Protocol::State::Issued);

		// nothing to accept
		const auto state = *pki.state();
		QCOMPARE(state.clockAcceptedAt, realTime.toSecsSinceEpoch());
		QVERIFY(pki.acceptClock());
		QCOMPARE(*pki.state(), state);

		// the check stays alive while the accepted entry is in the future: a clock set back behind
		// the acceptance (e.g. to revive an expired window) is a rollback
		m_now = realTime.addSecs(-PkiAuthority::ClockRollbackToleranceSeconds - 1);
		QVERIFY(pki.isClockRolledBack());
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		m_now = realTime.addSecs(-PkiAuthority::ClockRollbackToleranceSeconds);
		QVERIFY(pki.isClockRolledBack() == false);
		m_now = realTime;
		QVERIFY(pki.isEnrollmentWindowOpen());

		// a later issuance from the future counts again
		m_now = realTime.addDays(80);
		QVERIFY(issueFor(*PrivateKey::generate(KeyAlgorithm::EcP256), {QStringLiteral("pc10.school.example")}).has_value());
		m_now = realTime;
		QVERIFY(pki.isClockRolledBack());
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
	}

	void issueLogUsage()
	{
		// what the capacity figures of the documentation rest on: an entry with typical names (FQDN,
		// IPv4 address) takes about 550 bytes, a bit more than MaximumEncodedSize / MaximumEntries, so
		// the encoded size limits the log to about 15000 such entries
		PkiIssueLog log;
		QCOMPARE(log.usagePercent(), 0);
		for (int i = 0; i < PkiIssueLog::MaximumEntries / 4; ++i)
		{
			PkiIssueLogEntry entry;
			entry.serial = QStringLiteral("a%1").arg(i, 31, 16, QLatin1Char('0'));
			entry.issuer = QString(64, QLatin1Char('b'));
			entry.commonName = QStringLiteral("workstation-%1.classrooms.school.example").arg(i);
			entry.dnsNames = QStringList{entry.commonName};
			entry.ipAddresses = QStringList{QStringLiteral("192.168.100.200")};
			entry.spki = QString(64, QLatin1Char('c'));
			entry.notBefore = 1800000000;
			entry.notAfter = 1900000000;
			entry.issuedAt = 1800000000;
			entry.stateChangedAt = 1800000000;
			entry.approver = QStringLiteral("renew");
			entry.sourceAddress = QStringLiteral("192.168.100.200");
			QVERIFY(log.append(entry));
		}
		const auto json = log.toJson();
		QVERIFY(PkiIssueLog::parse(Veyon::Crypto::ByteView(json.constData(), json.size())).has_value());
		const auto bytesPerEntry = json.size() / log.entries().size();
		QVERIFY2(bytesPerEntry > 500 && bytesPerEntry < 600, qPrintable(QString::number(bytesPerEntry)));
		QCOMPARE(log.usagePercent(), int(qint64(json.size()) * 100 / PkiIssueLog::MaximumEncodedSize));
		QVERIFY(log.usagePercent() >= 25 && log.usagePercent() <= 28);
	}

	void renewIncompleteIssueLog()
	{
		// CA restored without its issue log: renewals of unknown serials are decided by the admin (Q5)
		setupCa();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		auto pki = authority();
		QVERIFY(m_storage.writeSecret(QLatin1String(PkiAuthority::IssueLogSecret),
									  Veyon::Crypto::SecureBuffer::fromByteArray(PkiIssueLog{}.toJson())));

		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		auto response = issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.5")), current->certificate,
														 *currentKey, newKey().csr),
											   address("10.0.0.5")),
								 Protocol::Endpoint::Renew);
		QCOMPARE(response->state, Protocol::State::Denied);

		m_now = m_now.addSecs(Day);
		QVERIFY(pki.updateState([this](PkiState& state) {
			state.issueLogIncompleteSince = m_now.toSecsSinceEpoch();
			return true;
		}));
		// too early
		response = issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.5")), current->certificate, *currentKey,
													newKey().csr),
										  address("10.0.0.5")),
							Protocol::Endpoint::Renew);
		QVERIFY(response.has_value() == false);
		QVERIFY(store()->requests().isEmpty());

		m_now = dueTime(current->certificate);
		response = issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.5")), current->certificate, *currentKey,
													newKey().csr),
										  address("10.0.0.5")),
							Protocol::Endpoint::Renew);
		QCOMPARE(response->state, Protocol::State::Pending);
		const auto request = storedRequest(1);
		QCOMPARE(request.kind, PkiRequest::Kind::Renew);
		QCOMPARE(request.renewedSerial, current->entry.serial);

		// the certificate has no IP SAN and the directory no static address: no stale IP SAN
		QVERIFY(request.ipAddresses.isEmpty());

		// approved as a replacement: the renewed serial is revoked as well (decision Q5)
		const auto approved = pki.approveRequest(1, QStringLiteral("admin"));
		QVERIFY(approved.has_value());
		QVERIFY(approved->revokedSerials.contains(current->entry.serial));
		QCOMPARE(issuance(handler.request(response->id, address("10.0.0.5")), Protocol::Endpoint::Request)->state,
				 Protocol::State::Issued);

		// certificates issued after the restore are in the issue log
		m_now = m_now.addSecs(Day);
		const auto laterKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto later = issueFor(*laterKey, {QStringLiteral("pc02.school.example")});
		QVERIFY(later.has_value());
		QVERIFY(m_storage.writeSecret(QLatin1String(PkiAuthority::IssueLogSecret),
									  Veyon::Crypto::SecureBuffer::fromByteArray(PkiIssueLog{}.toJson())));
		response = issuance(handler.renew(renewBody(nonce(handler, address("10.0.0.5")), later->certificate, *laterKey,
													newKey().csr),
										  address("10.0.0.5")),
							Protocol::Endpoint::Renew);
		QCOMPARE(response->state, Protocol::State::Denied);
	}

	void approveExpiredRequest()
	{
		setupCa(PkiState::Policy::Approve);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		QCOMPARE(issuance(handler.enroll(enrollBody(token(), QStringLiteral("pc09"), newKey().csr), address("10.0.0.9")),
						  Protocol::Endpoint::Enroll)
					 ->state,
				 Protocol::State::Pending);

		m_now = m_now.addSecs(PkiRequestStore::PendingLifetimeSeconds + 1);
		QVERIFY(pki.approveRequest(1, QStringLiteral("admin")).has_value() == false);
		QVERIFY(pki.issueLog()->entries().isEmpty());
	}

	void challengeLimits()
	{
		setupCa();
		const auto currentKey = PrivateKey::generate(KeyAlgorithm::EcP256);
		const auto current = issueFor(*currentKey, {QStringLiteral("pc01.school.example")});
		m_now = dueTime(current->certificate);
		auto pki = authority();
		PkiEnrollmentHandler handler(pki, m_resolver, m_settings, clock(), monotonicClock());
		QSet<QByteArray> nonces;
		for (int i = 0; i < PkiEnrollmentHandler::MaximumNoncesPerSource; ++i)
		{
			const auto value = nonce(handler, address("10.0.0.5"));
			QCOMPARE(value.size(), Protocol::NonceSize);
			nonces.insert(value);
		}
		QCOMPARE(nonces.size(), PkiEnrollmentHandler::MaximumNoncesPerSource);
		QCOMPARE(handler.challenge(address("10.0.0.5")).status, 429);
		QCOMPARE(handler.challenge(address("10.0.0.6")).status, 200);

		m_now = m_now.addSecs(Protocol::NonceLifetimeSeconds);
		QCOMPARE(handler.challenge(address("10.0.0.5")).status, 200);

		// a full table is not flushed by other addresses
		const auto renewing = nonce(handler, address("10.0.0.6"));
		for (int i = 0; handler.challenge(QHostAddress(quint32(0x0a010000 + i))).status == 200; ++i)
		{
			QVERIFY(i < PkiEnrollmentHandler::MaximumNonces);
		}
		QCOMPARE(handler.challenge(address("10.0.0.7")).status, 429);
		QCOMPARE(issuance(handler.renew(renewBody(renewing, current->certificate, *currentKey, newKey().csr), address("10.0.0.6")),
						  Protocol::Endpoint::Renew)
					 ->state,
				 Protocol::State::Issued);
	}

	// --- HTTPS server (loopback) ---

	void server_data()
	{
		addTransportRows();
	}

	void server()
	{
		QFETCH(Transport, transport);

		// the TLS peer checks the certificate against the real time
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);

		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, transport);
		QVERIFY(caCertificate.isNull() == false);
		QVERIFY(server.serverPort() != 0);

		QNetworkAccessManager network;
		auto sslConfiguration = QSslConfiguration::defaultConfiguration();
		sslConfiguration.setCaCertificates({caCertificate});
		sslConfiguration.setProtocol(QSsl::TlsV1_3OrLater);

		const auto url = [&server](const char* path) {
			return QUrl(QStringLiteral("https://127.0.0.1:%1%2").arg(server.serverPort()).arg(QLatin1String(path)));
		};
		const auto send = [&](const QUrl& target, const QByteArray& body = {}, const QByteArray& contentType = {}) {
			QNetworkRequest request(target);
			request.setSslConfiguration(sslConfiguration);
			if (contentType.isEmpty() == false)
			{
				request.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
			}
			auto* reply = body.isEmpty() ? network.get(request) : network.post(request, body);
			QSignalSpy finished(reply, &QNetworkReply::finished);
			finished.wait(10000);
			reply->deleteLater();
			return reply;
		};

		auto* reply = send(url(Protocol::StatusPath));
		QCOMPARE(reply->error(), QNetworkReply::NoError);
		QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
		QCOMPARE(reply->rawHeader("Cache-Control"), QByteArray("no-store"));
		QVERIFY(reply->header(QNetworkRequest::ContentTypeHeader).toString().startsWith(QLatin1String("application/json")));
		const auto status = Protocol::StatusResponse::fromJson(*Protocol::parseJsonObject(reply->readAll(), Protocol::MaximumResponseBodySize));
		QVERIFY(status.has_value());
		QCOMPARE(status->policy, QStringLiteral("Approve"));

		reply = send(url("/api/v1/pki/unknown"));
		QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);

		// POST /enroll needs application/json
		const auto body = enrollBody(token(), QStringLiteral("pc01"), newKey().csr);
		reply = send(url(Protocol::EnrollPath), body, "text/plain");
		QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 400);

		reply = send(url(Protocol::EnrollPath), body, "application/json; charset=utf-8");
		QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
		const auto response = Protocol::IssuanceResponse::fromJson(
			*Protocol::parseJsonObject(reply->readAll(), Protocol::MaximumResponseBodySize), Protocol::Endpoint::Enroll);
		QCOMPARE(response->state, Protocol::State::Pending);

		reply = send(QUrl(url(Protocol::RequestsPathPrefix).toString() + response->id));
		QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);

		// oversized body
		reply = send(url(Protocol::EnrollPath), QByteArray(Protocol::MaximumRequestBodySize + 1, ' '), "application/json");
		QVERIFY(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 413 || reply->error() != QNetworkReply::NoError);

		server.stop();
	}

	void serverRefusesTls12_data()
	{
		addTransportRows();
	}

	// only TLS 1.3
	void serverRefusesTls12()
	{
		QFETCH(Transport, transport);
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);
		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, transport);
		QVERIFY(caCertificate.isNull() == false);

		QSslSocket socket;
		QVERIFY(connectEncrypted(socket, caCertificate, server.serverPort(), QSsl::TlsV1_2) == false);

		QSslSocket tls13;
		QVERIFY(connectEncrypted(tls13, caCertificate, server.serverPort()));
		QCOMPARE(tls13.sessionProtocol(), QSsl::TlsV1_3);
		QCOMPARE(sendStatusRequest(tls13), 200);
	}

	void serverRequestsPerConnection_data()
	{
		addTransportRows();
	}

	// at most MaximumRequestsPerConnection requests on one connection
	void serverRequestsPerConnection()
	{
		QFETCH(Transport, transport);
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);
		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, transport);
		QVERIFY(caCertificate.isNull() == false);

		QSslSocket socket;
		QVERIFY(connectEncrypted(socket, caCertificate, server.serverPort()));
		for (int i = 0; i < PkiEnrollmentListener::MaximumRequestsPerConnection; ++i)
		{
			QCOMPARE(sendStatusRequest(socket), 200);
		}
		// the connection is closed: the next request gets no answer
		QCOMPARE(sendStatusRequest(socket), 0);
		QVERIFY(waitForDisconnect(socket));

		// a new connection may send requests again
		QSslSocket next;
		QVERIFY(connectEncrypted(next, caCertificate, server.serverPort()));
		QCOMPARE(sendStatusRequest(next), 200);
	}

	void serverConnectionsPerAddress_data()
	{
		addTransportRows();
	}

	// at most MaximumConnectionsPerAddress connections per address (also loopback)
	void serverConnectionsPerAddress()
	{
		QFETCH(Transport, transport);
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);
		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, transport);
		QVERIFY(caCertificate.isNull() == false);

		std::vector<std::unique_ptr<QSslSocket>> sockets;
		for (int i = 0; i < PkiEnrollmentListener::MaximumConnectionsPerAddress; ++i)
		{
			sockets.push_back(std::make_unique<QSslSocket>());
			QVERIFY(connectEncrypted(*sockets.back(), caCertificate, server.serverPort()));
		}

		QSslSocket refused;
		QVERIFY(connectEncrypted(refused, caCertificate, server.serverPort()) == false);

		// the open ones still work
		QCOMPARE(sendStatusRequest(*sockets.front()), 200);

		// a closed connection frees its place
		sockets.front()->abort();
		sockets.erase(sockets.begin());
		QTest::qWait(200);
		QSslSocket admitted;
		QVERIFY(connectEncrypted(admitted, caCertificate, server.serverPort()));
		QCOMPARE(sendStatusRequest(admitted), 200);
	}

	void serverClosesSlowConnections_data()
	{
		addTransportRows();
	}

	// the handshake and the first request must arrive within FirstRequestTimeoutMs (slow headers,
	// no handshake at all)
	void serverClosesSlowConnections()
	{
		QFETCH(Transport, transport);
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);
		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, transport);
		QVERIFY(caCertificate.isNull() == false);

		QElapsedTimer timer;
		timer.start();

		QSslSocket slowHeaders;
		QVERIFY(connectEncrypted(slowHeaders, caCertificate, server.serverPort()));
		slowHeaders.write("GET " + QByteArray(Protocol::StatusPath) + " HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Slow: ");

		QTcpSocket noHandshake;
		noHandshake.connectToHost(QHostAddress::LocalHost, server.serverPort());
		QVERIFY(noHandshake.waitForConnected(5000));

		const auto closed = [&]() {
			return slowHeaders.state() == QAbstractSocket::UnconnectedState &&
				noHandshake.state() == QAbstractSocket::UnconnectedState;
		};
		QVERIFY(QTest::qWaitFor(closed, PkiEnrollmentListener::FirstRequestTimeoutMs + 5000));
		QVERIFY(timer.elapsed() >= PkiEnrollmentListener::FirstRequestTimeoutMs - 1000);
		QCOMPARE(slowHeaders.bytesAvailable(), 0);
	}

	// the outcome of an authenticating request: success frees the pre-authentication slot of the
	// address and resets its backoff, failure keeps the slot until the connection is closed and
	// counts for the backoff
	void listenerAuthResult()
	{
		m_now = QDateTime::currentDateTimeUtc();
		const auto credentials = serverCredentials();
		QVERIFY(credentials.has_value());
		PkiEnrollmentListener listener(PkiEnrollmentServer::LimiterConfig);
		listener.setSslConfiguration(PkiEnrollmentServer::sslConfiguration(credentials->chain, credentials->key));
		QVERIFY(listener.listen(QHostAddress::LocalHost, 0));

		const auto acceptConnection = [&](QSslSocket& client) -> QTcpSocket* {
			if (connectEncrypted(client, credentials->chain.constLast(), listener.serverPort()) == false ||
				QTest::qWaitFor([&]() { return listener.hasPendingConnections(); }, 5000) == false)
			{
				return nullptr;
			}
			return listener.nextPendingConnection();
		};

		QSslSocket failing;
		auto* failingConnection = acceptConnection(failing);
		QVERIFY(failingConnection);
		QCOMPARE(listener.limiter().preAuthCount(), 1);
		QVERIFY(listener.beginRequest(failingConnection->peerAddress(), failingConnection->peerPort()));
		listener.setAuthResult(failingConnection->peerAddress(), failingConnection->peerPort(), false);
		QCOMPARE(listener.limiter().preAuthCount(), 1);

		QSslSocket succeeding;
		auto* succeedingConnection = acceptConnection(succeeding);
		QVERIFY(succeedingConnection);
		QCOMPARE(listener.limiter().preAuthCount(), 2);
		listener.setAuthResult(succeedingConnection->peerAddress(), succeedingConnection->peerPort(), true);
		QCOMPARE(listener.limiter().preAuthCount(), 1);
		// a later failure on the authenticated connection doesn't count
		listener.setAuthResult(succeedingConnection->peerAddress(), succeedingConnection->peerPort(), false);
		QCOMPARE(listener.limiter().preAuthCount(), 1);

		// the failed connection releases its slot when it's destroyed
		delete failingConnection;
		QCOMPARE(listener.limiter().preAuthCount(), 0);
		QCOMPARE(listener.connectionCount(), 1);

		// unknown connections are ignored
		QVERIFY(listener.beginRequest(QHostAddress::LocalHost, 1) == false);
		listener.setAuthResult(QHostAddress::LocalHost, 1, true);
	}

	// the backoff of the listener's limiter (loopback is exempt from it, see ConnectionLimiter):
	// doubles with every failed authentication up to 5 minutes, is reset by a successful one and
	// decays after 15 quiet minutes
	void listenerBackoff()
	{
		qint64 nowMs = 1000000;
		ConnectionLimiter limiter(PkiEnrollmentServer::LimiterConfig, [&nowMs]() { return nowMs; },
								  [](const QHostAddress&) { return false; });
		const QHostAddress peer(QStringLiteral("10.0.0.5"));
		const auto backoffSeconds = [&]() {
			int seconds = 0;
			const auto start = nowMs;
			while (limiter.admit(peer) == false && seconds <= PkiEnrollmentServer::LimiterConfig.backoffMaxSeconds)
			{
				nowMs += 1000;
				++seconds;
			}
			// refill the token bucket on the way: not part of the backoff
			nowMs = start + seconds * 1000 + PkiEnrollmentServer::LimiterConfig.perIpRefillSeconds * 1000;
			return seconds;
		};
		const auto fail = [&]() {
			limiter.closed(peer, true);
			return backoffSeconds();
		};

		QVERIFY(limiter.admit(peer));
		QCOMPARE(fail(), 1);
		QCOMPARE(fail(), 2);
		QCOMPARE(fail(), 4);
		limiter.authenticated(peer);

		// reset by a successful authentication, which also exempts the address from the backoff for
		// a while (other hosts behind the same NAT address)
		QVERIFY(limiter.admit(peer));
		QCOMPARE(fail(), 0);
		nowMs += ConnectionLimiter::TrustedPeerSeconds * 1000;
		QCOMPARE(fail(), 1);
		int backoff = 1;
		while (backoff < PkiEnrollmentServer::LimiterConfig.backoffMaxSeconds)
		{
			backoff = fail();
		}
		QCOMPARE(backoff, PkiEnrollmentServer::LimiterConfig.backoffMaxSeconds);

		// quiet for 15 minutes: back to 1 s
		nowMs += PkiEnrollmentServer::LimiterConfig.backoffDecaySeconds * 1000;
		QCOMPARE(fail(), 1);
	}

	void serverAbortAndStop_data()
	{
		addTransportRows();
	}

	void serverAbortAndStop()
	{
		QFETCH(Transport, transport);

		// the client goes away while its request is in the worker (WP11d review C1), and the server
		// stops with a request in flight (I1)
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);

		auto server = std::make_unique<PkiEnrollmentServer>(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(*server, transport);
		QVERIFY(caCertificate.isNull() == false);

		const auto validToken = token();
		const auto sendRequest = [&](QSslSocket& socket) {
			// new keys: repeated keys get the stored answer without the name binding
			const auto body = enrollBody(validToken, QStringLiteral("pc01"), newKey().csr);
			const QByteArray request = QByteArray("POST ") + QByteArray(Protocol::EnrollPath) + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" +
				"Content-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;

			if (connectTo(socket, *server, caCertificate) == false)
			{
				return false;
			}
			socket.write(request);
			return socket.waitForBytesWritten(5000);
		};

		// the name binding takes a while
		m_resolver.delayMs = 300;

		for (int i = 0; i < 3; ++i)
		{
			QSslSocket socket;
			QVERIFY(sendRequest(socket));
			// let the server read the request, then vanish: the first one while in the worker, the
			// others while queued behind it (one worker thread)
			QTest::qWait(50);
			socket.abort();
		}
		// the worker answers for connections that are gone (best effort: a following request queues
		// behind any leftovers anyway)
		QTRY_COMPARE_WITH_TIMEOUT(m_resolver.completedQueries.load(), m_resolver.directoryQueries.load(), 5000);

		// the server still works
		QSslSocket socket;
		QVERIFY(sendRequest(socket));
		QTRY_VERIFY_WITH_TIMEOUT(socket.bytesAvailable() > 0 && socket.peek(12).startsWith("HTTP/1.1 200"), 10000);

		// stop and destroy with a request in the worker, long enough for a busy computer
		m_resolver.delayMs = 1000;
		QSslSocket pending;
		QVERIFY(sendRequest(pending));
		QTRY_VERIFY_WITH_TIMEOUT(m_resolver.directoryQueries > m_resolver.completedQueries, 5000);
		server.reset();
		// waited for the worker (the handler and the CA are destroyed after the request)
		QCOMPARE(m_resolver.completedQueries.load(), m_resolver.directoryQueries.load());
		QTest::qWait(100);
		m_resolver.delayMs = 0;
	}

	// --- minimal HTTP/1.1 transport (WP11h) ---

	void httpServerProtocol_data()
	{
		QTest::addColumn<QByteArray>("data");
		QTest::addColumn<int>("status"); // ParseStatus
		QTest::addColumn<int>("errorStatus");

		const auto complete = int(HttpProtocol::ParseStatus::Complete);
		const auto incomplete = int(HttpProtocol::ParseStatus::Incomplete);
		const auto invalid = int(HttpProtocol::ParseStatus::Invalid);
		const QByteArray host = "Host: ca\r\n";

		QTest::newRow("get") << QByteArray("GET /api/v1/pki/status HTTP/1.1\r\n" + host + "\r\n") << complete << 0;
		QTest::newRow("post") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 2\r\n\r\n{}") << complete << 0;
		QTest::newRow("other method") << QByteArray("DELETE /x HTTP/1.1\r\n" + host + "\r\n") << complete << 0;
		QTest::newRow("empty") << QByteArray() << incomplete << 0;
		QTest::newRow("split CRLF") << QByteArray("GET /x HTTP/1.1\r\n" + host + "\r") << incomplete << 0;
		QTest::newRow("body missing") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 2\r\n\r\n{") << incomplete << 0;

		// request line
		QTest::newRow("leading CRLF") << QByteArray("\r\nGET /x HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("HTTP/1.0") << QByteArray("GET /x HTTP/1.0\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("HTTP/2") << QByteArray("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n") << invalid << 400;
		QTest::newRow("double space") << QByteArray("GET  /x HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("tab") << QByteArray("GET\t/x HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("absolute form") << QByteArray("GET http://ca/x HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("asterisk") << QByteArray("OPTIONS * HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("bare LF request line") << QByteArray("GET /x HTTP/1.1\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("bare CR request line") << QByteArray("GET /x\rHTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("non-ASCII target") << QByteArray("GET /\xc3\xa4 HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("long method") << QByteArray(QByteArray(17, 'G') + " /x HTTP/1.1\r\n" + host + "\r\n") << invalid << 400;
		QTest::newRow("target 512") << QByteArray("GET /" + QByteArray(511, 'a') + " HTTP/1.1\r\n" + host + "\r\n") << complete << 0;
		QTest::newRow("target 513") << QByteArray("GET /" + QByteArray(512, 'a') + " HTTP/1.1\r\n" + host + "\r\n") << invalid << 414;
		QTest::newRow("target too long, incomplete") << QByteArray("GET /" + QByteArray(600, 'a')) << invalid << 414;
		QTest::newRow("garbage, incomplete") << QByteArray(600, 'a') << invalid << 400;

		// header fields
		QTest::newRow("no Host") << QByteArray("GET /x HTTP/1.1\r\n\r\n") << invalid << 400;
		QTest::newRow("two Host") << QByteArray("GET /x HTTP/1.1\r\n" + host + host + "\r\n") << invalid << 400;
		QTest::newRow("bare LF field") << QByteArray("GET /x HTTP/1.1\r\n" + host + "A: b\n\r\n") << invalid << 400;
		QTest::newRow("bare CR field") << QByteArray("GET /x HTTP/1.1\r\n" + host + "A: b\rc\r\n\r\n") << invalid << 400;
		QTest::newRow("NUL") << QByteArray("GET /x HTTP/1.1\r\n" + host + QByteArray("A: b\0c\r\n\r\n", 10)) << invalid << 400;
		QTest::newRow("obsolete folding") << QByteArray("GET /x HTTP/1.1\r\n" + host + "A: b\r\n c\r\n\r\n") << invalid << 400;
		QTest::newRow("space before colon") << QByteArray("GET /x HTTP/1.1\r\nHost : ca\r\n\r\n") << invalid << 400;
		QTest::newRow("no colon") << QByteArray("GET /x HTTP/1.1\r\n" + host + "A\r\n\r\n") << invalid << 400;
		QTest::newRow("Transfer-Encoding") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Transfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n")
										   << invalid << 400;
		QTest::newRow("Content-Length and Transfer-Encoding")
			<< QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n{}") << invalid << 400;
		QTest::newRow("two Content-Length") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}")
											<< invalid << 400;
		QTest::newRow("Content-Length list") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 2, 2\r\n\r\n{}") << invalid << 400;
		QTest::newRow("Content-Length sign") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: +2\r\n\r\n{}") << invalid << 400;
		QTest::newRow("Content-Length empty") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length:\r\n\r\n") << invalid << 400;
		QTest::newRow("Content-Length 8192") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 8192\r\n\r\n") << incomplete << 0;
		QTest::newRow("Content-Length 8193") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 8193\r\n\r\n") << invalid << 413;
		QTest::newRow("Content-Length huge") << QByteArray("POST /x HTTP/1.1\r\n" + host + "Content-Length: 99999999999999999999\r\n\r\n")
											 << invalid << 400;

		// limits
		const auto field = [](int size) -> QByteArray { return "A: " + QByteArray(size - 3, 'a') + "\r\n"; };
		QTest::newRow("field 4096") << QByteArray("GET /x HTTP/1.1\r\n" + host + field(4096) + "\r\n") << complete << 0;
		QTest::newRow("field 4097") << QByteArray("GET /x HTTP/1.1\r\n" + host + field(4097) + "\r\n") << invalid << 431;
		QTest::newRow("field 4097, incomplete") << QByteArray("GET /x HTTP/1.1\r\n" + host + field(4097).left(4097)) << invalid << 431;
		// Host (10 bytes) and three fields, CRLFs included
		QTest::newRow("headers 8192") << QByteArray("GET /x HTTP/1.1\r\n" + host + field(4000) + field(4000) + field(176) + "\r\n")
									  << complete << 0;
		QTest::newRow("headers 8193") << QByteArray("GET /x HTTP/1.1\r\n" + host + field(4000) + field(4000) + field(177) + "\r\n")
									  << invalid << 431;
		QByteArray fields;
		for (int i = 0; i < 31; ++i)
		{
			fields += "A" + QByteArray::number(i) + ": b\r\n";
		}
		QTest::newRow("32 fields") << QByteArray("GET /x HTTP/1.1\r\n" + host + fields + "\r\n") << complete << 0;
		QTest::newRow("33 fields") << QByteArray("GET /x HTTP/1.1\r\n" + host + fields + "B: c\r\n\r\n") << invalid << 431;
		QTest::newRow("32 fields, split CRLF") << QByteArray("GET /x HTTP/1.1\r\n" + host + fields + "\r") << incomplete << 0;
	}

	void httpServerProtocol()
	{
		QFETCH(QByteArray, data);
		QFETCH(int, status);
		QFETCH(int, errorStatus);

		const auto result = HttpProtocol::parseRequest(data);
		QCOMPARE(int(result.status), status);
		QCOMPARE(result.errorStatus, errorStatus);
		if (result.status == HttpProtocol::ParseStatus::Complete)
		{
			QCOMPARE(result.size, data.size());
		}
	}

	void httpServerProtocolParseGate()
	{
		using Gate = HttpProtocol;
		QCOMPARE(Gate::hasLineEndOrInvalidByte({}, 0), false);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET /status HTTP/1.1", 0), false);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET /status HTTP/1.1\r", 0), false);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("A: b\tc", 0), false);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET /status HTTP/1.1\r\n", 0), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET /status HTTP/1.1\n", 0), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET /status\rX", 0), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte(QByteArray("GET \0", 5), 0), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("GET \x7f", 0), true);
		// only the bytes from offset on, and the CR before them
		QCOMPARE(Gate::hasLineEndOrInvalidByte("A\r\nB", 4), false);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("A\r\nB", 3), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("A\rB", 2), true);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("A\r\n", 2), true);

		// a complete request or an announced size needs the gate; parseRequest() may refuse earlier
		const auto post = "POST /enroll HTTP/1.1\r\nHost: ca\r\nContent-Length: 2\r\n\r\n{}";
		for (const auto& request : {QByteArray(post), QByteArray("\t"), QByteArray("GET\t/x"), QByteArray("\x80"),
									QByteArray(600, 'a'), QByteArray("GET /" + QByteArray(600, 'a'))})
		{
			for (int length = 0; length <= request.size(); ++length)
			{
				const auto prefix = request.left(length);
				const auto result = HttpProtocol::parseRequest(prefix);
				if (result.status == HttpProtocol::ParseStatus::Complete || result.size != 0)
				{
					QVERIFY(Gate::hasLineEndOrInvalidByte(prefix, 0));
				}
			}
		}
		QCOMPARE(HttpProtocol::parseRequest("\t").status, HttpProtocol::ParseStatus::Invalid);
		QCOMPARE(Gate::hasLineEndOrInvalidByte("\t", 0), false);
	}

	void httpServerProtocolRequest()
	{
		const QByteArray request = "POST /api/v1/pki/enroll HTTP/1.1\r\nhost:  ca \r\ncontent-TYPE: application/json\r\n"
								   "Content-Type: text/plain\r\nConnection: keep-alive, Close\r\nContent-Length: 2\r\n\r\n{}";
		const auto next = QByteArray("GET /api/v1/pki/status HTTP/1.1\r\nHost: ca\r\n\r\n");

		auto result = HttpProtocol::parseRequest(request + next);
		QCOMPARE(result.status, HttpProtocol::ParseStatus::Complete);
		QCOMPARE(result.size, request.size());
		QCOMPARE(result.request.method, HttpProtocol::Method::Post);
		QCOMPARE(result.request.target, QByteArray(Protocol::EnrollPath));
		QCOMPARE(result.request.contentTypes, QList<QByteArray>({"application/json", "text/plain"}));
		QCOMPARE(result.request.body, QByteArray("{}"));
		QVERIFY(result.request.closeConnection);

		result = HttpProtocol::parseRequest(next);
		QCOMPARE(result.request.method, HttpProtocol::Method::Get);
		QVERIFY(result.request.body.isEmpty());
		QVERIFY(result.request.closeConnection == false);

		// no proper prefix is complete, and the size is announced once the header section is complete
		const auto headerSize = request.indexOf("\r\n\r\n") + 4;
		for (int length = 0; length < request.size(); ++length)
		{
			const auto prefix = HttpProtocol::parseRequest(request.left(length));
			QCOMPARE(prefix.status, HttpProtocol::ParseStatus::Incomplete);
			QCOMPARE(prefix.size, length >= headerSize ? request.size() : 0);
			QCOMPARE(HttpProtocol::headerSectionEnd(request.left(length), 0) >= 0, length >= headerSize);
		}

		const auto response = HttpProtocol::encodeResponse(429, "application/json", "{}", 10, true);
		const auto parsed = PkiEnrollmentHttpClient::parseResponse(response);
		QCOMPARE(parsed.status, PkiEnrollmentHttpClient::ParseStatus::Complete);
		QCOMPARE(parsed.response.statusCode, 429);
		QCOMPARE(parsed.response.retryAfterSeconds.value_or(0), 10);
		QVERIFY(response.contains("\r\nCache-Control: no-store\r\n"));
		QVERIFY(response.contains("\r\nConnection: close\r\n"));
		QVERIFY(HttpProtocol::encodeResponse(413, {}, {}, 0, true).contains("Content-Type") == false);
	}

	void minimalTransport()
	{
		m_now = QDateTime::currentDateTimeUtc();
		setupCa(PkiState::Policy::Approve);

		PkiEnrollmentServer server(m_resolver, m_settings, clock());
		const auto caCertificate = startServer(server, Transport::Minimal);
		QVERIFY(caCertificate.isNull() == false);

		const auto status = get(Protocol::StatusPath);

		// keep-alive: up to MaximumRequestsPerConnection requests, the last one is answered with
		// "Connection: close", also when they arrive together
		{
			QSslSocket socket;
			QVERIFY(connectTo(socket, server, caCertificate));
			QByteArray received;
			socket.write(status);
			auto response = readResponse(socket, received);
			QVERIFY(response.has_value());
			QCOMPARE(response->statusCode, 200);
			QCOMPARE(response->contentType, QByteArray("application/json"));
			socket.write(status + get("/api/v1/pki/unknown") + status);
			for (const auto expected : {200, 404, 200})
			{
				response = readResponse(socket, received);
				QVERIFY(response.has_value());
				QCOMPARE(response->statusCode, expected);
			}
			QVERIFY(received.isEmpty());
			QVERIFY(waitForDisconnect(socket));
		}

		// "Connection: close"
		{
			QSslSocket socket;
			QVERIFY(connectTo(socket, server, caCertificate));
			QByteArray received;
			socket.write(get(Protocol::StatusPath, "Connection: close\r\n"));
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 200);
			QVERIFY(waitForDisconnect(socket));
		}

		// transport-independent request rules (PkiEnrollmentServer::admitRequest()): the connection
		// stays open
		{
			QSslSocket socket;
			QVERIFY(connectTo(socket, server, caCertificate));
			QByteArray received;
			socket.write(post(Protocol::EnrollPath, "{}").replace("application/json", "text/plain"));
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 400);
			socket.write(post(Protocol::EnrollPath, {}));
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 400);
			socket.write("GET " + QByteArray(Protocol::StatusPath) + " HTTP/1.1\r\nHost: ca\r\nContent-Length: 2\r\n\r\n{}");
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 400);
			QVERIFY(socket.state() == QAbstractSocket::ConnectedState);
			socket.write(get(QByteArray(Protocol::RequestsPathPrefix) + "00/11"));
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 404);
		}

		// an unknown method gets 404 with a body, then the connection is closed (HEAD would not
		// expect the body)
		{
			QSslSocket socket;
			QVERIFY(connectTo(socket, server, caCertificate));
			QByteArray received;
			socket.write("HEAD " + QByteArray(Protocol::StatusPath) + " HTTP/1.1\r\nHost: ca\r\n\r\n");
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 404);
			QVERIFY(waitForDisconnect(socket));
		}

		// malformed or too large: bare response, then the connection is closed
		const auto refused = [&](const QByteArray& request, int expectedStatus) {
			QSslSocket socket;
			if (connectTo(socket, server, caCertificate) == false)
			{
				return false;
			}
			QByteArray received;
			socket.write(request);
			const auto response = readResponse(socket, received);
			return response.has_value() && response->statusCode == expectedStatus && response->body.isEmpty() &&
				waitForDisconnect(socket);
		};
		QVERIFY(refused(post(Protocol::EnrollPath, QByteArray(Protocol::MaximumRequestBodySize + 1, ' ')), 413));
		QVERIFY(refused(get("/" + QByteArray(Protocol::MaximumUrlSize, 'a')), 414));
		QVERIFY(refused(get(Protocol::StatusPath, "A: " + QByteArray(Protocol::MaximumHeaderFieldSize, 'a') + "\r\n"), 431));
		QByteArray fields;
		for (int i = 0; i < Protocol::MaximumHeaderFields; ++i)
		{
			fields += "A" + QByteArray::number(i) + ": b\r\n";
		}
		QVERIFY(refused(get(Protocol::StatusPath, fields), 431));
		QVERIFY(refused("POST " + QByteArray(Protocol::EnrollPath) +
							" HTTP/1.1\r\nHost: ca\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n",
						400));
		QVERIFY(refused(QByteArray(status).replace("\r\n", "\n"), 400));
		// refused at once, not when the first-request timer ends the connection
		QVERIFY(refused("GET " + QByteArray(Protocol::StatusPath) + " HTTP/1.1\rX", 400));
		QVERIFY(refused("GET " + QByteArray(Protocol::StatusPath) + "\x01", 400));
		// a request that never ends
		QVERIFY(refused(QByteArray(status).replace("\r\n\r\n", "\r\n") + QByteArray(HttpProtocol::MaximumRequestSize, 'a'), 431));

		// a request that arrives in pieces
		{
			QSslSocket socket;
			QVERIFY(connectTo(socket, server, caCertificate));
			for (int i = 0; i < status.size(); i += 5)
			{
				socket.write(status.mid(i, 5));
				QVERIFY(socket.waitForBytesWritten(1000));
				QTest::qWait(2);
			}
			QByteArray received;
			QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 200);
		}

		// the server still answers
		QSslSocket socket;
		QVERIFY(connectTo(socket, server, caCertificate));
		QByteArray received;
		socket.write(status);
		QCOMPARE(readResponse(socket, received).value_or(PkiEnrollmentHttpClient::Response{}).statusCode, 200);
	}
};


QTEST_GUILESS_MAIN(PkiEnrollmentServerTest)
#include "PkiEnrollmentServerTest.moc"
