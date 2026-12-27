// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "WebApiLogRedaction.h"

// debug output of the WebAPI (WebApiHttpServer) never contains the session token or credentials (05-tls.md §7a);
// status codes and limits of requests
class WebApiLogRedactionTest : public QObject
{
	Q_OBJECT
private:
	static QByteArray marker()
	{
		return QByteArrayLiteral("0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0");
	}

private Q_SLOTS:
	// PUT feature (setFeatureStatus): a refused credential-bearing feature (UserLogin) is 409, success 200
	void httpStatusCodes()
	{
		QCOMPARE(WebApiController::httpStatusCode(WebApiController::Error::FeatureNotApplied), 409);
		QCOMPARE(WebApiController::httpStatusCode(WebApiController::Error::NoError), 200);
		QCOMPARE(WebApiController::httpStatusCode(WebApiController::Error::InvalidConnection), 401);
		QCOMPARE(WebApiController::httpStatusCode(WebApiController::Error::ProtocolMismatch), 501);
	}

	// GET framebuffer: the image size of the request is limited
	void framebufferSizes()
	{
		const QSize fullHd{1920, 1080};
		// no size: the framebuffer as it is, however large
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({}, fullHd));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({}, {11520, 2160}));
		// thumbnails, the framebuffer size, moderate enlargements
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({320, 180}, fullHd));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed(fullHd, fullHd));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({3840, 2160}, fullHd));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({7680, 4320}, fullHd));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({4320, 7680}, fullHd));
		// a framebuffer of several screens in its own size
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({11520, 2160}, {11520, 2160}));
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({15360, 4320}, {15360, 4320}));

		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({30000, 30000}, fullHd) == false);
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({8192, 8192}, fullHd) == false);
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({8193, 16}, fullHd) == false);
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({16, 8193}, fullHd) == false);
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({2000000000, 2000000000}, fullHd) == false);
		QVERIFY(WebApiConnection::isFramebufferSizeAllowed({15360, 4321}, {15360, 4320}) == false);
	}

	void sensitiveHeaders_data()
	{
		QTest::addColumn<QByteArray>("name");
		QTest::addColumn<bool>("sensitive");

		QTest::newRow("Connection-Uid") << WebApiController::connectionUidHeaderFieldName() << true;
		QTest::newRow("connection-uid") << QByteArray("connection-uid") << true;
		QTest::newRow("CONNECTION-UID") << QByteArray("CONNECTION-UID") << true;
		QTest::newRow("Authorization") << QByteArray("Authorization") << true;
		QTest::newRow("Proxy-Authorization") << QByteArray("Proxy-Authorization") << true;
		QTest::newRow("Cookie") << QByteArray("Cookie") << true;
		QTest::newRow("Set-Cookie") << QByteArray("Set-Cookie") << true;
		QTest::newRow("Host") << QByteArray("Host") << false;
		QTest::newRow("Content-Type") << QByteArray("Content-Type") << false;
	}

	void sensitiveHeaders()
	{
		QFETCH(QByteArray, name);
		QFETCH(bool, sensitive);

		QCOMPARE(WebApiLogRedaction::isSensitiveHeader(name), sensitive);

		const QList<QPair<QByteArray, QByteArray>> headerList{{QByteArrayLiteral("Host"), QByteArrayLiteral("example")},
															  {name, marker()}};
		const auto listOutput = WebApiLogRedaction::redactedHeaders(headerList);
		QCOMPARE(listOutput.contains(marker()), sensitive == false);
		QVERIFY(listOutput.contains("example"));
		QVERIFY(listOutput.contains(name));

		const QVariantMap headerMap{{QStringLiteral("host"), QStringLiteral("example")},
									{QString::fromUtf8(name), QString::fromUtf8(marker())}};
		const auto mapOutput = WebApiLogRedaction::redactedHeaders(headerMap);
		QCOMPARE(mapOutput.contains(marker()), sensitive == false);
		QVERIFY(mapOutput.contains("example"));
	}

	void redactedHeadersFormat()
	{
		const QList<QPair<QByteArray, QByteArray>> headers{{QByteArrayLiteral("Host"), QByteArrayLiteral("example")},
														   {QByteArrayLiteral("Connection-Uid"), marker()}};
		QCOMPARE(WebApiLogRedaction::redactedHeaders(headers),
				 QByteArray(R"([["Host","example"],["Connection-Uid","<redacted>"]])"));
	}

	void authenticationResponse()
	{
		// WebApiController::performAuthentication()
		const QVariantMap response{{QString::fromUtf8(WebApiController::connectionUidHeaderFieldName().toLower()),
									QString::fromUtf8(marker())},
								   {QStringLiteral("validUntil"), 1234}};
		const auto output = WebApiLogRedaction::redactedResponseData(response);
		QVERIFY(output.contains(QString::fromUtf8(marker())) == false);
		QCOMPARE(output, QStringLiteral("{connection-uid=<redacted>, validUntil=1234}"));
	}

	void requestData()
	{
		const QVariantMap request{{QStringLiteral("method"), QStringLiteral("0c69b301-81b4-42d6-8fae-128cdd113314")},
								  {QStringLiteral("credentials"), QVariantMap{{QStringLiteral("password"), QString::fromUtf8(marker())}}},
								  {QStringLiteral("arguments"), QVariantMap{{QStringLiteral("password"), QString::fromUtf8(marker())}}}};
		const auto output = WebApiLogRedaction::redactedRequestData(request);
		QVERIFY(output.contains(QString::fromUtf8(marker())) == false);
		QVERIFY(output.contains(QStringLiteral("credentials=<redacted>")));
		QVERIFY(output.contains(QStringLiteral("arguments=<redacted>")));
		QVERIFY(output.contains(QStringLiteral("0c69b301")));
	}
};

QTEST_GUILESS_MAIN(WebApiLogRedactionTest)
#include "WebApiLogRedactionTest.moc"
