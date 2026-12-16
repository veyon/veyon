// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtTest>

#include "Certificate.h"
#include "CertificateRequest.h"
#include "pki/PkiEnrollmentProtocol.h"

using Protocol = PkiEnrollmentProtocol;
using Veyon::Crypto::Certificate;
using Veyon::Crypto::CertificateRequest;

// wire format v1 against the vectors of tests/unit/core/data/pki-enrollment (generated with an
// independent implementation, see generate.py there)
class PkiEnrollmentProtocolTest : public QObject
{
	Q_OBJECT
private:
	static QByteArray vector(const QString& name)
	{
		QFile file(QStringLiteral(":/pki-enrollment/") + name);
		if (file.open(QFile::ReadOnly) == false)
		{
			qFatal("missing test vector");
		}
		return file.readAll();
	}

	static QJsonObject jsonVector(const QString& name)
	{
		QJsonParseError error;
		const auto document = QJsonDocument::fromJson(vector(name), &error);
		if (error.error != QJsonParseError::NoError)
		{
			qWarning() << name << error.errorString() << error.offset;
		}
		return document.object();
	}

	// parses a document of the given kind; returns whether it is accepted and its re-encoding
	static std::optional<QByteArray> parse(const QString& kind, const QByteArray& document)
	{
		const auto isRequest = kind == QLatin1String("enroll") || kind == QLatin1String("renew");
		const auto object = Protocol::parseJsonObject(document, isRequest ? Protocol::MaximumRequestBodySize : Protocol::MaximumResponseBodySize);
		if (object.has_value() == false)
		{
			return std::nullopt;
		}

		if (kind == QLatin1String("enroll"))
		{
			const auto request = Protocol::EnrollRequest::fromJson(*object);
			return request.has_value() ? std::optional(request->toJson()) : std::nullopt;
		}
		if (kind == QLatin1String("renew"))
		{
			const auto request = Protocol::RenewRequest::fromJson(*object);
			return request.has_value() ? std::optional(request->toJson()) : std::nullopt;
		}
		const std::map<QString, Protocol::Endpoint> issuanceKinds{
			{QStringLiteral("enroll-response"), Protocol::Endpoint::Enroll},
			{QStringLiteral("request-response"), Protocol::Endpoint::Request},
			{QStringLiteral("renew-response"), Protocol::Endpoint::Renew},
		};
		if (const auto it = issuanceKinds.find(kind); it != issuanceKinds.end())
		{
			const auto response = Protocol::IssuanceResponse::fromJson(*object, it->second);
			return response.has_value() ? std::optional(response->toJson(it->second)) : std::nullopt;
		}
		if (kind == QLatin1String("status-response"))
		{
			const auto response = Protocol::StatusResponse::fromJson(*object);
			return response.has_value() ? std::optional(response->toJson()) : std::nullopt;
		}
		if (kind == QLatin1String("challenge-response"))
		{
			const auto response = Protocol::ChallengeResponse::fromJson(*object);
			return response.has_value() ? std::optional(response->toJson()) : std::nullopt;
		}
		if (kind == QLatin1String("error"))
		{
			const auto code = Protocol::parseErrorDocument(*object);
			return code.has_value() ? std::optional(Protocol::errorDocument(*code, QStringLiteral("m"))) : std::nullopt;
		}
		qFatal("unknown document kind");
		return std::nullopt;
	}

private Q_SLOTS:
	void documents_data()
	{
		QTest::addColumn<QString>("kind");
		QTest::addColumn<QByteArray>("document");
		QTest::addColumn<bool>("valid");

		const auto documents = jsonVector(QStringLiteral("documents.json"));
		QCOMPARE(documents.size(), 8);
		for (auto kind = documents.constBegin(); kind != documents.constEnd(); ++kind)
		{
			for (const auto& validity : {QStringLiteral("valid"), QStringLiteral("invalid")})
			{
				const auto entries = kind.value().toObject().value(validity).toArray();
				for (const auto& entry : entries)
				{
					const QString name = kind.key() + QLatin1Char('/') + validity + QLatin1Char('/') +
						entry[QStringLiteral("name")].toString();
					QTest::newRow(qUtf8Printable(name))
						<< kind.key() << entry[QStringLiteral("document")].toString().toUtf8()
						<< (validity == QLatin1String("valid"));
				}
			}
		}
	}

	void documents()
	{
		QFETCH(QString, kind);
		QFETCH(QByteArray, document);
		QFETCH(bool, valid);

		const auto encoded = parse(kind, document);
		QCOMPARE(encoded.has_value(), valid);
		if (valid)
		{
			// the encoder produces documents the parser accepts with the same content
			const auto reencoded = parse(kind, *encoded);
			QVERIFY(reencoded.has_value());
			QCOMPARE(*reencoded, *encoded);
		}
	}

	void enrollRequestFields()
	{
		const auto documents = jsonVector(QStringLiteral("documents.json"));
		const auto document = documents[QStringLiteral("enroll")][QStringLiteral("valid")][0][QStringLiteral("document")];
		const auto request = Protocol::EnrollRequest::fromJson(
			*Protocol::parseJsonObject(document.toString().toUtf8(), Protocol::MaximumRequestBodySize));
		QVERIFY(request.has_value());
		QCOMPARE(request->hostname, QStringLiteral("pc01.school.example"));
		QCOMPARE(request->csr, vector(QStringLiteral("csr-ec.pem")));
		QVERIFY(CertificateRequest::fromPem(request->csr).has_value());
	}

	void renewal_data()
	{
		QTest::addColumn<QJsonObject>("renewal");

		const auto renewals = jsonVector(QStringLiteral("renewal.json"))[QStringLiteral("renewals")].toArray();
		QCOMPARE(renewals.size(), 2);
		for (const auto& renewal : renewals)
		{
			QTest::newRow(qUtf8Printable(renewal[QStringLiteral("name")].toString())) << renewal.toObject();
		}
	}

	void renewal()
	{
		QFETCH(QJsonObject, renewal);

		const auto certificate = Certificate::fromPem(vector(renewal[QStringLiteral("certificate")].toString()));
		const auto csr = CertificateRequest::fromPem(vector(renewal[QStringLiteral("csr")].toString()));
		QVERIFY(certificate.has_value());
		QVERIFY(csr.has_value());

		const auto nonce = Protocol::fromBase64Url(renewal[QStringLiteral("nonce")].toString().toLatin1(), Protocol::NonceSize);
		QVERIFY(nonce.has_value());

		const auto message = Protocol::renewalSignatureMessage(*nonce, csr->toDer(), certificate->toDer());
		QVERIFY(message.has_value());
		QCOMPARE(message->size(), Protocol::RenewalSignatureMessageSize);
		QCOMPARE(message->toHex(), renewal[QStringLiteral("message")].toString().toLatin1());

		const auto signature = Protocol::fromBase64Url(renewal[QStringLiteral("signature")].toString().toLatin1(),
													   Protocol::MaximumSignatureSize);
		QVERIFY(signature.has_value());
		QVERIFY(certificate->publicKey().verify(*message, *signature));

		// the signature covers nonce, CSR and certificate
		auto otherNonce = *nonce;
		otherNonce[0] = char(otherNonce[0] ^ 1);
		QVERIFY(certificate->publicKey().verify(*Protocol::renewalSignatureMessage(otherNonce, csr->toDer(), certificate->toDer()),
												*signature) == false);

		const auto request = Protocol::RenewRequest::fromJson(renewal[QStringLiteral("request")].toObject());
		QVERIFY(request.has_value());
		QCOMPARE(request->nonce, *nonce);
		QCOMPARE(request->signature, *signature);
		QCOMPARE(request->certificate, certificate->toPem());
	}

	void renewalSignatureMessageRejectsInvalidInput()
	{
		QVERIFY(Protocol::renewalSignatureMessage(QByteArray(31, 'n'), "c", "d").has_value() == false);
		QVERIFY(Protocol::renewalSignatureMessage(QByteArray(33, 'n'), "c", "d").has_value() == false);
		QVERIFY(Protocol::renewalSignatureMessage(QByteArray(32, 'n'), {}, "d").has_value() == false);
		QVERIFY(Protocol::renewalSignatureMessage(QByteArray(32, 'n'), "c", {}).has_value() == false);
	}

	void base64Url_data()
	{
		QTest::addColumn<QByteArray>("text");
		QTest::addColumn<int>("maximumSize");
		QTest::addColumn<bool>("valid");
		QTest::addColumn<QByteArray>("decoded");

		QTest::newRow("empty") << QByteArray() << 4 << true << QByteArray();
		QTest::newRow("one byte") << QByteArray("_w") << 4 << true << QByteArray("\xff");
		QTest::newRow("two bytes") << QByteArray("-_8") << 4 << true << QByteArray("\xfb\xff");
		QTest::newRow("three bytes") << QByteArray("AAAA") << 4 << true << QByteArray(3, '\0');
		QTest::newRow("too large") << QByteArray("AAAAAAA") << 4 << false << QByteArray();
		QTest::newRow("padding") << QByteArray("_w==") << 4 << false << QByteArray();
		QTest::newRow("standard alphabet") << QByteArray("+w") << 4 << false << QByteArray();
		QTest::newRow("whitespace") << QByteArray("AA AA") << 4 << false << QByteArray();
		QTest::newRow("single character") << QByteArray("A") << 4 << false << QByteArray();
		QTest::newRow("non-canonical") << QByteArray("_x") << 4 << false << QByteArray();
		QTest::newRow("nul") << QByteArray("AA\0A", 4) << 4 << false << QByteArray();
	}

	void base64Url()
	{
		QFETCH(QByteArray, text);
		QFETCH(int, maximumSize);
		QFETCH(bool, valid);
		QFETCH(QByteArray, decoded);

		const auto result = Protocol::fromBase64Url(text, maximumSize);
		QCOMPARE(result.has_value(), valid);
		if (valid)
		{
			QCOMPARE(*result, decoded);
			QCOMPARE(Protocol::toBase64Url(decoded), text);
		}
	}

	void pemBlock_data()
	{
		QTest::addColumn<QByteArray>("pem");
		QTest::addColumn<bool>("valid");

		const QByteArray begin("-----BEGIN CERTIFICATE-----\n");
		const QByteArray end("-----END CERTIFICATE-----");
		QTest::newRow("valid") << begin + "AAAA\n" + end << true;
		QTest::newRow("surrounding whitespace") << " \r\n" + begin + "AA==\r\n" + end + "\n\n"
												<< true;
		QTest::newRow("empty content") << begin + end << false;
		QTest::newRow("misaligned") << begin + "AAA\n" + end << false;
		QTest::newRow("padding in the middle") << begin + "AA==AAAA\n" + end << false;
		QTest::newRow("three padding characters") << begin + "A===\n" + end << false;
		QTest::newRow("header") << begin + "Proc-Type: 4\n\nAAAA\n" + end << false;
		QTest::newRow("other label") << QByteArray("-----BEGIN X509 CERTIFICATE-----\nAAAA\n-----END X509 CERTIFICATE-----") << false;
		QTest::newRow("text before") << "x\n" + begin + "AAAA\n" + end << false;
		QTest::newRow("text after") << begin + "AAAA\n" + end + "\nx" << false;
		QTest::newRow("two blocks") << begin + "AAAA\n" + end + "\n" + begin + "AAAA\n" + end << false;
		QTest::newRow("missing end") << begin + "AAAA\n"
									 << false;
		QTest::newRow("nul") << begin + QByteArray("AA\0A\n", 5) + end << false;
		QTest::newRow("too large") << begin + QByteArray(Protocol::MaximumPemSize, 'A') + "\n" + end << false;
	}

	void pemBlock()
	{
		QFETCH(QByteArray, pem);
		QFETCH(bool, valid);

		QCOMPARE(Protocol::isSinglePemBlock(pem, "CERTIFICATE", Protocol::MaximumPemSize), valid);
	}

	void tokenSyntax()
	{
		QVERIFY(Protocol::isTokenSyntaxValid("a.b.c"));
		QVERIFY(Protocol::isTokenSyntaxValid("a-_.b.c"));
		QVERIFY(Protocol::isTokenSyntaxValid("a.b") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a.b.c.d") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a..c") == false);
		QVERIFY(Protocol::isTokenSyntaxValid(".b.c") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a.b.") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a.b.c=") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a.b.c ") == false);
		QVERIFY(Protocol::isTokenSyntaxValid("a.b." + QByteArray(Protocol::MaximumTokenSize - 4, 'c')));
		QVERIFY(Protocol::isTokenSyntaxValid("a.b." + QByteArray(Protocol::MaximumTokenSize - 3, 'c')) == false);
	}

	void requestPaths()
	{
		const auto id = QStringLiteral("0123456789abcdef0123456789abcdef");
		QCOMPARE(Protocol::requestPath(id), QStringLiteral("/api/v1/pki/requests/") + id);
		QCOMPARE(Protocol::requestIdFromPath(Protocol::requestPath(id)), id);
		QVERIFY(Protocol::requestIdFromPath(Protocol::requestPath(id.toUpper())).has_value() == false);
		QVERIFY(Protocol::requestIdFromPath(Protocol::requestPath(id) + QLatin1Char('0')).has_value() == false);
		QVERIFY(Protocol::requestIdFromPath(Protocol::requestPath(id) + QLatin1Char('/')).has_value() == false);
		QVERIFY(Protocol::requestIdFromPath(Protocol::requestPath(id.left(31))).has_value() == false);
		QVERIFY(Protocol::requestIdFromPath(QStringLiteral("/api/v1/pki/request/") + id).has_value() == false);
		QVERIFY(Protocol::isValidRequestId(id.left(31) + QChar(0x0660)) == false);
	}

	void errors()
	{
		const std::map<Protocol::ErrorCode, int> statuses{
			{Protocol::ErrorCode::BadRequest, 400},
			{Protocol::ErrorCode::InvalidToken, 401},
			{Protocol::ErrorCode::EnrollmentClosed, 403},
			{Protocol::ErrorCode::Forbidden, 403},
			{Protocol::ErrorCode::NotFound, 404},
			{Protocol::ErrorCode::TooLarge, 413},
			{Protocol::ErrorCode::RateLimited, 429},
			{Protocol::ErrorCode::Internal, 500},
		};
		for (const auto& [code, status] : statuses)
		{
			QCOMPARE(Protocol::httpStatus(code), status);
			QCOMPARE(Protocol::errorCodeFromName(Protocol::errorCodeName(code)), code);
			const auto document = Protocol::parseJsonObject(Protocol::errorDocument(code, QStringLiteral("text")),
															Protocol::MaximumResponseBodySize);
			QVERIFY(document.has_value());
			QCOMPARE(Protocol::parseErrorDocument(*document), code);
		}
	}

	void jsonLimits()
	{
		QVERIFY(Protocol::parseJsonObject("{}", 2).has_value());
		QVERIFY(Protocol::parseJsonObject("{} ", 2).has_value() == false);
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xff\"}", 100).has_value() == false);
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xc3\xa4\"}", 100).has_value());
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xc0\xaf\"}", 100).has_value() == false);
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xed\xa0\x80\"}", 100).has_value() == false);
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xf4\x90\x80\x80\"}", 100).has_value() == false);
		QVERIFY(Protocol::parseJsonObject("{\"a\":\"\xf0\x9f\x98\x80\"}", 100).has_value());
		QVERIFY(Protocol::parseJsonObject(R"({"a":[[[1]]]})", 100).has_value());
		QVERIFY(Protocol::parseJsonObject(R"({"a":[[[[1]]]]})", 100).has_value() == false);
		QByteArray array("{\"a\":[");
		for (int i = 0; i < Protocol::MaximumJsonMembers; ++i)
		{
			array += "1,";
		}
		QVERIFY(Protocol::parseJsonObject(array.chopped(1) + "]}", 1000).has_value());
		QVERIFY(Protocol::parseJsonObject(array + "1]}", 1000).has_value() == false);
	}
};


QTEST_GUILESS_MAIN(PkiEnrollmentProtocolTest)
#include "PkiEnrollmentProtocolTest.moc"
