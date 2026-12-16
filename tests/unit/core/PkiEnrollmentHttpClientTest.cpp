// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpServer>
#include <QtTest>

#include "PkiTestCertificates.h"
#include "pki/PkiEnrollmentHttpClient.h"
#include "pki/PkiEnrollmentProtocol.h"

using Veyon::Crypto::Certificate;
using Veyon::Crypto::PrivateKey;
using Http = PkiEnrollmentHttpClient;

Q_DECLARE_METATYPE(Http::ParseStatus)
Q_DECLARE_METATYPE(Http::Error)


// TLS server of the tests: answers every complete request with a fixed response
class LoopbackServer : public QTcpServer
{
	Q_OBJECT
public:
	LoopbackServer(const QList<QSslCertificate>& chain, const QSslKey& key) :
		m_chain(chain),
		m_key(key)
	{
	}

	QByteArray response;
	QByteArray received;
	bool closeAfterResponse = true;
	int connections = 0;

protected:
	void incomingConnection(qintptr descriptor) override
	{
		++connections;
		auto* socket = new QSslSocket(this);
		if (socket->setSocketDescriptor(descriptor) == false)
		{
			delete socket;
			return;
		}
		auto configuration = QSslConfiguration::defaultConfiguration();
		configuration.setLocalCertificateChain(m_chain);
		configuration.setPrivateKey(m_key);
		configuration.setProtocol(QSsl::TlsV1_3OrLater);
		configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
		socket->setSslConfiguration(configuration);
		connect(socket, &QSslSocket::readyRead, socket, [this, socket]() {
			received += socket->readAll();
			const auto headerEnd = received.indexOf("\r\n\r\n");
			if (headerEnd < 0)
			{
				return;
			}
			const auto lengthIndex = received.indexOf("Content-Length: ");
			const auto length = lengthIndex >= 0 && lengthIndex < headerEnd ? received.mid(lengthIndex + 16, received.indexOf("\r\n", lengthIndex) - lengthIndex - 16).toInt() : 0;
			if (received.size() < headerEnd + 4 + length)
			{
				return;
			}
			socket->write(response);
			if (closeAfterResponse)
			{
				socket->disconnectFromHost();
			}
		});
		connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
		socket->startServerEncryption();
	}

private:
	QList<QSslCertificate> m_chain;
	QSslKey m_key;
};



class PkiEnrollmentHttpClientTest : public QObject
{
	Q_OBJECT
private:
	PrivateKey m_caKey;
	Certificate m_caCertificate;
	PrivateKey m_serverKey;
	Certificate m_serverCertificate;

	static QByteArray json(const QByteArray& body)
	{
		return "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) +
			"\r\n\r\n" + body;
	}

	Http::Endpoint endpoint(const LoopbackServer& server, const QString& host = QStringLiteral("127.0.0.1")) const
	{
		Http::Endpoint result;
		result.host = host;
		result.port = server.serverPort();
		result.policy.mode = VeyonCore::TlsClientMode::Required;
		result.policy.caCertificates = {m_caCertificate};
		result.policy.ipTargetPolicy = VeyonCore::TlsIpTargetPolicy::RequireIpSan;
		result.target.host = host;
		result.target.addressIsAuthoritative = true;
		return result;
	}

	std::unique_ptr<LoopbackServer> startServer(const Certificate& certificate)
	{
		const QSslKey key(m_serverKey.toPkcs8Pem()->toUnprotectedByteArray(), QSsl::Ec, QSsl::Pem);
		auto server = std::make_unique<LoopbackServer>(
			QList<QSslCertificate>{certificate.toQSslCertificate(), m_caCertificate.toQSslCertificate()}, key);
		return server->listen(QHostAddress::LocalHost, 0) ? std::move(server) : nullptr;
	}

private Q_SLOTS:
	void initTestCase()
	{
		const auto now = QDateTime::currentDateTimeUtc();
		m_caKey = PkiTestCertificates::generateKey();
		m_caCertificate = PkiTestCertificates::createCa(m_caKey, QStringLiteral("Test CA"), now);
		m_serverKey = PkiTestCertificates::generateKey();
		PkiTestCertificates::Specification specification;
		specification.commonName = QStringLiteral("ca.school.example");
		specification.subjectAltNames = QStringLiteral("DNS:ca.school.example,IP:127.0.0.1");
		m_serverCertificate = PkiTestCertificates::create(m_serverKey, specification, m_caKey, QStringLiteral("Test CA"), now);
		QVERIFY(m_serverCertificate.isNull() == false);
	}

	void parseResponse_data()
	{
		QTest::addColumn<QByteArray>("data");
		QTest::addColumn<Http::ParseStatus>("status");
		QTest::addColumn<int>("statusCode");
		QTest::addColumn<QByteArray>("body");

		const auto Complete = Http::ParseStatus::Complete;
		const auto Incomplete = Http::ParseStatus::Incomplete;
		const auto Invalid = Http::ParseStatus::Invalid;

		QTest::newRow("ok") << json("{}") << Complete << 200 << QByteArray("{}");
		QTest::newRow("http-1.0") << QByteArray("HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n") << Complete << 404 << QByteArray();
		QTest::newRow("no-reason") << QByteArray("HTTP/1.1 500\r\nContent-Length: 0\r\n\r\n") << Complete << 500 << QByteArray();
		QTest::newRow("empty") << QByteArray() << Incomplete << 0 << QByteArray();
		QTest::newRow("header-incomplete") << QByteArray("HTTP/1.1 200 OK\r\nContent-Le") << Incomplete << 0 << QByteArray();
		QTest::newRow("body-incomplete") << json("{}").chopped(1) << Incomplete << 0 << QByteArray();
		QTest::newRow("trailing-data") << json("{}") + "x" << Invalid << 0 << QByteArray();
		QTest::newRow("no-length") << QByteArray("HTTP/1.1 200 OK\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("duplicate-length") << QByteArray("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("signed-length") << QByteArray("HTTP/1.1 200 OK\r\nContent-Length: +2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("huge-length") << QByteArray("HTTP/1.1 200 OK\r\nContent-Length: 65537\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("chunked") << QByteArray("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("bare-lf") << QByteArray("HTTP/1.1 200 OK\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("bare-cr") << QByteArray("HTTP/1.1 200 OK\r\nX: a\rb\r\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("obs-fold") << QByteArray("HTTP/1.1 200 OK\r\nX: a\r\n b\r\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("space-in-name") << QByteArray("HTTP/1.1 200 OK\r\nX Y: a\r\nContent-Length: 2\r\n\r\n{}") << Invalid << 0 << QByteArray();
		QTest::newRow("nul") << QByteArray("HTTP/1.1 200 OK\r\nX: a\0b\r\nContent-Length: 2\r\n\r\n{}", 47) << Invalid << 0 << QByteArray();
		QTest::newRow("http-2") << QByteArray("HTTP/2 200 OK\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("status-99") << QByteArray("HTTP/1.1 099 x\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("status-letters") << QByteArray("HTTP/1.1 2x0 x\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("status-no-space") << QByteArray("HTTP/1.1 200OK\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("duplicate-type") << QByteArray("HTTP/1.1 200 OK\r\nContent-Type: a\r\nContent-Type: b\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();
		QTest::newRow("duplicate-retry-after") << QByteArray("HTTP/1.1 429 x\r\nRetry-After: 1\r\nRetry-After: 2\r\nContent-Length: 0\r\n\r\n") << Invalid << 0 << QByteArray();

		QByteArray manyFields = "HTTP/1.1 200 OK\r\n";
		for (int i = 0; i < Http::MaximumHeaderFields; ++i)
		{
			manyFields += "X: y\r\n";
		}
		QTest::newRow("too-many-fields") << manyFields + "Content-Length: 0\r\n\r\n"
										 << Invalid << 0 << QByteArray();
		QTest::newRow("huge-header") << QByteArray("HTTP/1.1 200 OK\r\nX: ") + QByteArray(Http::MaximumHeaderSize, 'a')
									 << Invalid << 0 << QByteArray();
	}

	void parseResponse()
	{
		QFETCH(QByteArray, data);
		QFETCH(Http::ParseStatus, status);
		QFETCH(int, statusCode);
		QFETCH(QByteArray, body);

		const auto result = Http::parseResponse(data);
		QCOMPARE(result.status, status);
		if (status == Http::ParseStatus::Complete)
		{
			QCOMPARE(result.response.statusCode, statusCode);
			QCOMPARE(result.response.body, body);
		}
	}

	void parseRetryAfter()
	{
		auto result = Http::parseResponse("HTTP/1.1 429 Too Many\r\nretry-after:  120 \r\nContent-Length: 0\r\n\r\n");
		QCOMPARE(result.status, Http::ParseStatus::Complete);
		QCOMPARE(result.response.retryAfterSeconds, 120);

		// the HTTP-date form is ignored
		result = Http::parseResponse("HTTP/1.1 429 x\r\nRetry-After: Fri, 31 Dec 2027 23:59:59 GMT\r\nContent-Length: 0\r\n\r\n");
		QCOMPARE(result.status, Http::ParseStatus::Complete);
		QVERIFY(result.response.retryAfterSeconds.has_value() == false);

		result = Http::parseResponse("HTTP/1.1 429 x\r\nRetry-After: 9999999999\r\nContent-Length: 0\r\n\r\n");
		QVERIFY(result.status == Http::ParseStatus::Complete || result.status == Http::ParseStatus::Invalid);
		QVERIFY(result.response.retryAfterSeconds.value_or(0) <= 999999999);

		result = Http::parseResponse("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: 0\r\n\r\n");
		QCOMPARE(result.response.contentType, QByteArray("application/json; charset=utf-8"));
	}

	void encodeRequest()
	{
		Http::Endpoint target;
		target.host = QStringLiteral("ca.school.example");
		target.port = 11010;
		QCOMPARE(Http::encodeRequest(target, {"GET", "/api/v1/pki/challenge"}),
				 QByteArray("GET /api/v1/pki/challenge HTTP/1.1\r\nHost: ca.school.example:11010\r\nUser-Agent: Veyon\r\n"
							"Accept: application/json\r\nConnection: close\r\n\r\n"));

		target.host = QStringLiteral("2001:db8::1");
		target.port = 443;
		const auto post = Http::encodeRequest(target, {"POST", "/api/v1/pki/enroll", "{}"});
		QVERIFY(post.startsWith("POST /api/v1/pki/enroll HTTP/1.1\r\nHost: [2001:db8::1]\r\n"));
		QVERIFY(post.endsWith("Content-Type: application/json\r\nContent-Length: 2\r\n\r\n{}"));
	}

	void parseUrl()
	{
		auto url = Http::parseUrl(QStringLiteral("https://CA.School.Example"));
		QVERIFY(url.has_value());
		QCOMPARE(url->host, QStringLiteral("ca.school.example"));
		QCOMPARE(url->port, quint16(Http::DefaultPort));

		url = Http::parseUrl(QStringLiteral("https://[2001:db8::1]:8443"));
		QVERIFY(url.has_value());
		QCOMPARE(url->host, QStringLiteral("2001:db8::1"));
		QCOMPARE(url->port, quint16(8443));

		QVERIFY(Http::parseUrl(QStringLiteral("http://ca.school.example")).has_value() == false);
		QVERIFY(Http::parseUrl(QStringLiteral("https://user@ca.school.example")).has_value() == false);
		QVERIFY(Http::parseUrl(QStringLiteral("https://ca.school.example/path")).has_value() == false);
		QVERIFY(Http::parseUrl(QString()).has_value() == false);
	}

	// --- loopback ---

	void exchange()
	{
		auto server = startServer(m_serverCertificate);
		QVERIFY(server);
		server->response = json(R"({"v":1})");

		const auto result = Http(endpoint(*server)).exchange({"POST", "/api/v1/pki/enroll", "{\"x\":1}"});
		QCOMPARE(result.error, Http::Error::None);
		QCOMPARE(result.response.statusCode, 200);
		QCOMPARE(result.response.body, QByteArray(R"({"v":1})"));
		QVERIFY(server->received.startsWith("POST /api/v1/pki/enroll HTTP/1.1\r\n"));
		QVERIFY(server->received.endsWith("{\"x\":1}"));

		// a response that is complete before the server closes the connection
		server->received.clear();
		server->closeAfterResponse = false;
		QCOMPARE(Http(endpoint(*server)).exchange({"GET", "/api/v1/pki/challenge"}).error, Http::Error::None);
	}

	void exchangeRefusesUnverifiedServer_data()
	{
		QTest::addColumn<int>("variant");
		QTest::newRow("other-ca") << 0;
		QTest::newRow("name-mismatch") << 1;
		QTest::newRow("no-ip-san") << 2;
	}

	void exchangeRefusesUnverifiedServer()
	{
		QFETCH(int, variant);

		auto certificate = m_serverCertificate;
		auto host = QStringLiteral("127.0.0.1");
		if (variant == 0)
		{
			const auto otherCaKey = PkiTestCertificates::generateKey();
			PkiTestCertificates::Specification specification;
			specification.subjectAltNames = QStringLiteral("IP:127.0.0.1");
			certificate = PkiTestCertificates::create(m_serverKey, specification, otherCaKey, QStringLiteral("Other CA"),
													  QDateTime::currentDateTimeUtc());
		}
		else if (variant == 1)
		{
			// connected by address, checked against another name (no DNS involved)
			host = QStringLiteral("other.school.example");
		}
		else
		{
			PkiTestCertificates::Specification specification;
			specification.subjectAltNames = QStringLiteral("DNS:ca.school.example");
			certificate = PkiTestCertificates::create(m_serverKey, specification, m_caKey, QStringLiteral("Test CA"),
													  QDateTime::currentDateTimeUtc());
		}

		auto server = startServer(certificate);
		QVERIFY(server);
		server->response = json("{}");

		auto target = endpoint(*server);
		target.target.host = host;
		const auto result = Http(target).exchange({"POST", "/api/v1/pki/enroll", "{\"token\":\"secret\"}"});
		QCOMPARE(result.error, Http::Error::Verification);
		// nothing (the token) reaches an unverified server
		QTest::qWait(100);
		QVERIFY(server->received.isEmpty());
	}

	void exchangeInvalidResponses_data()
	{
		QTest::addColumn<QByteArray>("response");
		QTest::addColumn<Http::Error>("error");
		QTest::newRow("garbage") << QByteArray("garbage\r\n\r\n") << Http::Error::InvalidResponse;
		QTest::newRow("truncated") << json("{}").chopped(1) << Http::Error::InvalidResponse;
		QTest::newRow("trailing") << json("{}") + "x" << Http::Error::InvalidResponse;
		QTest::newRow("oversized") << QByteArray("HTTP/1.1 200 OK\r\nX: ") + QByteArray(Http::MaximumHeaderSize + 10, 'a')
								   << Http::Error::InvalidResponse;
	}

	void exchangeInvalidResponses()
	{
		QFETCH(QByteArray, response);
		QFETCH(Http::Error, error);

		auto server = startServer(m_serverCertificate);
		QVERIFY(server);
		server->response = response;
		QCOMPARE(Http(endpoint(*server)).exchange({"GET", "/api/v1/pki/challenge"}).error, error);
	}

	// every address of the host gets a connection timeout of its own; the server is still verified
	// for the URL host
	void exchangeTriesEveryAddress()
	{
		auto server = startServer(m_serverCertificate);
		QVERIFY(server);
		server->response = json("{}");

		auto target = endpoint(*server, QStringLiteral("ca.school.example"));
		// a black hole (or an unreachable network), a refused connection, the server
		target.addresses = {QHostAddress(QStringLiteral("192.0.2.1")), QHostAddress(QStringLiteral("127.0.0.2")),
							QHostAddress(QHostAddress::LocalHost)};
		QElapsedTimer timer;
		timer.start();
		const auto result = Http(target).exchange({"GET", "/api/v1/pki/challenge"});
		QCOMPARE(result.error, Http::Error::None);
		QVERIFY(timer.elapsed() < Http::ExchangeTimeoutMs);
		QCOMPARE(server->connections, 1);

		// the URL host decides about the name, whichever address answered
		target.target.host = QStringLiteral("other.school.example");
		target.addresses = {QHostAddress(QHostAddress::LocalHost)};
		QCOMPARE(Http(target).exchange({"GET", "/api/v1/pki/challenge"}).error, Http::Error::Verification);

		// no address answers
		target.addresses = {QHostAddress(QStringLiteral("127.0.0.2"))};
		const auto error = Http(target).exchange({"GET", "/api/v1/pki/challenge"}).error;
		QVERIFY(error == Http::Error::Unreachable || error == Http::Error::Timeout);
	}

	// an address that accepts the connection but closes it during the TLS handshake (e.g. a port
	// forwarder without its target) is skipped as well, a verification failure is not
	void exchangeSkipsClosedConnection()
	{
		auto server = startServer(m_serverCertificate);
		QVERIFY(server);
		server->response = json("{}");

		QTcpServer closing;
		if (closing.listen(QHostAddress(QStringLiteral("127.0.0.2")), server->serverPort()) == false)
		{
			QSKIP("can't listen on 127.0.0.2");
		}
		int closed = 0;
		connect(&closing, &QTcpServer::newConnection, &closing, [&]() {
			while (auto connection = closing.nextPendingConnection())
			{
				++closed;
				connection->close();
				connection->deleteLater();
			}
		});

		auto target = endpoint(*server, QStringLiteral("ca.school.example"));
		target.addresses = {QHostAddress(QStringLiteral("127.0.0.2")), QHostAddress(QHostAddress::LocalHost)};
		const auto result = Http(target).exchange({"GET", "/api/v1/pki/challenge"});
		QCOMPARE(result.error, Http::Error::None);
		QCOMPARE(closed, 1);
		QCOMPARE(server->connections, 1);

		// a server that fails the verification ends the exchange
		target.target.host = QStringLiteral("other.school.example");
		target.addresses = {QHostAddress(QHostAddress::LocalHost), QHostAddress(QStringLiteral("127.0.0.2"))};
		QCOMPARE(Http(target).exchange({"GET", "/api/v1/pki/challenge"}).error, Http::Error::Verification);
		QCOMPARE(closed, 1);
	}

	// a host name is resolved by the client itself: "localhost" (IPv6 and IPv4) for a server that
	// listens on IPv4 only
	void exchangeResolvesHostName()
	{
		auto server = startServer(m_serverCertificate);
		QVERIFY(server);
		server->response = json("{}");

		auto target = endpoint(*server);
		target.host = QStringLiteral("localhost");
		const auto result = Http(target).exchange({"GET", "/api/v1/pki/challenge"});
		QCOMPARE(result.error, Http::Error::None);

		target.host = QStringLiteral("unresolvable.invalid");
		QCOMPARE(Http(target).exchange({"GET", "/api/v1/pki/challenge"}).error, Http::Error::Unreachable);
	}

	void exchangeUnreachable()
	{
		quint16 port = 0;
		{
			QTcpServer server;
			QVERIFY(server.listen(QHostAddress::LocalHost, 0));
			port = server.serverPort();
		}
		Http::Endpoint target;
		target.host = QStringLiteral("127.0.0.1");
		target.port = port;
		target.policy.caCertificates = {m_caCertificate};
		target.target.host = target.host;
		// Wine doesn't report the refused connection but lets it time out
		const auto error = Http(target).exchange({"GET", "/api/v1/pki/challenge"}).error;
		QVERIFY(error == Http::Error::Unreachable || error == Http::Error::Timeout);
	}
};


QTEST_GUILESS_MAIN(PkiEnrollmentHttpClientTest)
#include "PkiEnrollmentHttpClientTest.moc"
