// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "Jws.h"
#include "PrivateKey.h"

#include <limits>

using namespace Veyon::Crypto;

namespace {

constexpr qsizetype MaximumToken = 4096;
constexpr qsizetype MaximumPayload = 4096;
QByteArray testPayload()
{
	return QByteArrayLiteral("{\"hello\":\"world\"}");
}

QByteArray b64u(const QByteArray& data)
{
	return Jws::toBase64Url(data);
}

// the same data with a set bit among the unused trailing bits of the last base64url character
// (text length not a multiple of 4)
QByteArray withUnusedBitSet(const QByteArray& text)
{
	static const QByteArray alphabet("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
	const auto index = alphabet.indexOf(text.right(1));
	return text.left(text.size() - 1) + alphabet.at(index | 1);
}

} // namespace



class VeyonCryptoJwsTest : public QObject
{
	Q_OBJECT

private Q_SLOTS:
	void initTestCase();

	void roundTrip();
	void headerIsByteExact();
	void keyId();
	void keyIdOf();
	void keyIdOfRejects();
	void verifyRejectsKeys();
	void verifyRejectsHeaders();
	void headerParserBehaviour();
	void knownAnswer();
	void verifyRejectsSyntax();
	void verifyRejectsTampering();
	void verifyRejectsSizes();
	void signRefuses();
	void base64Url();

private:
	// a token with an arbitrary header signed by the key (the header is not checked here)
	QByteArray signWithHeader(const QByteArray& header, const QByteArray& payload = testPayload()) const;
	QByteArray signSegments(const QByteArray& first, const QByteArray& second) const;
	bool verifies(const QByteArray& token) const
	{
		return Jws::verify(token, m_key->publicKey(), MaximumToken, MaximumPayload).has_value();
	}

	std::optional<PrivateKey> m_key;
	std::optional<PrivateKey> m_otherKey;
};



void VeyonCryptoJwsTest::initTestCase()
{
	m_key = PrivateKey::generate(KeyAlgorithm::Ed25519);
	m_otherKey = PrivateKey::generate(KeyAlgorithm::Ed25519);
	QVERIFY(m_key.has_value() && m_otherKey.has_value());
}



QByteArray VeyonCryptoJwsTest::signSegments(const QByteArray& first, const QByteArray& second) const
{
	const QByteArray input = first + '.' + second;
	return input + '.' + b64u(*m_key->sign(input));
}



QByteArray VeyonCryptoJwsTest::signWithHeader(const QByteArray& header, const QByteArray& payload) const
{
	return signSegments(b64u(header), b64u(payload));
}



void VeyonCryptoJwsTest::roundTrip()
{
	const auto token = Jws::sign(*m_key, testPayload());
	QVERIFY(token.has_value());
	const auto payload = Jws::verify(*token, m_key->publicKey(), MaximumToken, MaximumPayload);
	QVERIFY(payload.has_value());
	QCOMPARE(*payload, testPayload());

	// binary payloads are returned unchanged
	const auto binary = QByteArray("\x00\x01\xff\xfe", 4);
	const auto binaryToken = Jws::sign(*m_key, binary);
	QVERIFY(binaryToken.has_value());
	QCOMPARE(Jws::verify(*binaryToken, m_key->publicKey(), MaximumToken, MaximumPayload), std::optional<QByteArray>(binary));

	QVERIFY(Jws::verify(*token, m_otherKey->publicKey(), MaximumToken, MaximumPayload).has_value() == false);
}



void VeyonCryptoJwsTest::headerIsByteExact()
{
	const auto token = Jws::sign(*m_key, testPayload());
	QVERIFY(token.has_value());
	const auto header = Jws::fromBase64Url(token->split('.').at(0), Jws::MaximumHeaderSize);
	QVERIFY(header.has_value());
	const QByteArray expected = QByteArray("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"") +
		Jws::keyId(m_key->publicKey()).toLatin1() + "\"}";
	QCOMPARE(*header, expected);
}



void VeyonCryptoJwsTest::keyId()
{
	const auto id = Jws::keyId(m_key->publicKey());
	QCOMPARE(id.size(), 16);
	QCOMPARE(id, QString::fromLatin1(m_key->publicKey().spkiSha256().toHex().left(16)));
	QVERIFY(id != Jws::keyId(m_otherKey->publicKey()));
	QVERIFY(Jws::keyId(PublicKey{}).isEmpty());
}



void VeyonCryptoJwsTest::keyIdOf()
{
	const auto token = Jws::sign(*m_key, testPayload());
	QVERIFY(token.has_value());
	QCOMPARE(Jws::keyIdOf(*token, MaximumToken), std::optional<QString>(Jws::keyId(m_key->publicKey())));

	// unauthenticated: a bad signature does not matter
	auto tampered = *token;
	tampered[tampered.size() - 3] = tampered[tampered.size() - 3] == 'A' ? 'B' : 'A';
	QCOMPARE(Jws::keyIdOf(tampered, MaximumToken), std::optional<QString>(Jws::keyId(m_key->publicKey())));

	const auto kid = QByteArray("0123456789abcdef");
	const auto custom = signWithHeader("{\"typ\":\"JWT\",\"kid\":\"" + kid + "\",\"alg\":\"EdDSA\"}");
	QCOMPARE(Jws::keyIdOf(custom, MaximumToken), std::optional<QString>(QString::fromLatin1(kid)));
}



void VeyonCryptoJwsTest::keyIdOfRejects()
{
	const auto check = [this](const QByteArray& header) {
		QVERIFY2(Jws::keyIdOf(signWithHeader(header), MaximumToken).has_value() == false, header.constData());
	};

	const auto good = QByteArray("0123456789abcdef");
	const auto withKid = [](const QByteArray& kid) -> QByteArray {
		return QByteArray("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"") + kid + "\"}";
	};
	QVERIFY(Jws::keyIdOf(signWithHeader(withKid(good)), MaximumToken).has_value());

	// the kid is always derived: exactly 16 lower-case hex characters
	check(withKid(""));
	check(withKid("0123456789abcde"));
	check(withKid("0123456789abcdef0"));
	check(withKid("0123456789ABCDEF"));
	check(withKid("0123456789abcdeg"));
	check(withKid("0123456789abcde "));
	check(withKid(QByteArray(64, 'a')));
	check(withKid(QByteArray(65, 'a')));
	check(withKid("0123456789abcde\\n"));
	check(withKid("0123456789abcde\\u00e9"));
	check(withKid("0123456789abcd\xc3\xa9"));
	check(withKid(QByteArray("0123456789abcdef\0", 17)));
	check(QByteArray("\xEF\xBB\xBF") + withKid(good));
	check(withKid(good) + "x");
	check(withKid(good) + " {}");
	check(withKid(good) + QByteArray("\0", 1));
	check(QByteArray("\0", 1) + withKid(good));
	check("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":1}");
	check("{\"alg\":\"EdDSA\",\"typ\":\"JWT\"}");
	check("[\"EdDSA\",\"JWT\",\"a\"]");
	check("\"EdDSA\"");
	check("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"0123456789abcdef\"");
	check({});

	QVERIFY(Jws::keyIdOf({}, MaximumToken).has_value() == false);
	QVERIFY(Jws::keyIdOf("a.b", MaximumToken).has_value() == false);
	const auto token = Jws::sign(*m_key, testPayload());
	QVERIFY(Jws::keyIdOf(*token, 0).has_value() == false);
	QVERIFY(Jws::keyIdOf(*token, -1).has_value() == false);
	QVERIFY(Jws::keyIdOf(*token, token->size() - 1).has_value() == false);
	QVERIFY(Jws::keyIdOf(*token, token->size()).has_value());
}



void VeyonCryptoJwsTest::verifyRejectsKeys()
{
	const auto token = Jws::sign(*m_key, testPayload());
	QVERIFY(token.has_value());
	QVERIFY(verifies(*token));

	QVERIFY(Jws::verify(*token, m_otherKey->publicKey(), MaximumToken, MaximumPayload).has_value() == false);
	QVERIFY(Jws::verify(*token, PublicKey{}, MaximumToken, MaximumPayload).has_value() == false);

	const auto ecKey = PrivateKey::generate(KeyAlgorithm::EcP256);
	QVERIFY(ecKey.has_value());
	QVERIFY(Jws::verify(*token, ecKey->publicKey(), MaximumToken, MaximumPayload).has_value() == false);

	// right signature, wrong kid
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"0000000000000000\"}")) == false);
	// the same key id in upper case
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"" +
									Jws::keyId(m_key->publicKey()).toUpper().toLatin1() + "\"}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"" +
									Jws::keyId(m_otherKey->publicKey()).toLatin1() + "\"}")) == false);
}



void VeyonCryptoJwsTest::verifyRejectsHeaders()
{
	const auto kid = Jws::keyId(m_key->publicKey()).toLatin1();
	const auto header = [&kid](const QByteArray& alg, const QByteArray& typ) -> QByteArray {
		return "{\"alg\":\"" + alg + "\",\"typ\":\"" + typ + "\",\"kid\":\"" + kid + "\"}";
	};

	QVERIFY(verifies(signWithHeader(header("EdDSA", "JWT"))));
	// member order and insignificant white space are allowed
	QVERIFY(verifies(signWithHeader("{ \"kid\" : \"" + kid + "\", \"typ\":\"JWT\", \"alg\":\"EdDSA\" }")));

	for (const auto* alg : {"none", "HS256", "ES256", "eddsa", "EDDSA", "Ed25519", ""})
	{
		QVERIFY2(verifies(signWithHeader(header(alg, "JWT"))) == false, alg);
	}
	for (const auto* typ : {"jwt", "JOSE", ""})
	{
		QVERIFY2(verifies(signWithHeader(header("EdDSA", typ))) == false, typ);
	}

	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"" + kid + "\",\"crit\":[\"exp\"]}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"" + kid + "\",\"jku\":\"http://x\"}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"kid\":\"" + kid + "\"}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\"}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":5}")) == false);
	QVERIFY(verifies(signWithHeader("{\"alg\":[\"EdDSA\"],\"typ\":\"JWT\",\"kid\":\"" + kid + "\"}")) == false);
	QVERIFY(verifies(signWithHeader("[\"EdDSA\",\"JWT\"]")) == false);
	QVERIFY(verifies(signWithHeader("null")) == false);
	QVERIFY(verifies(signWithHeader("not json")) == false);
	QVERIFY(verifies(signWithHeader("\xEF\xBB\xBF" + header("EdDSA", "JWT"))) == false);

	// header larger than MaximumHeaderSize
	QByteArray big = "{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":\"" + kid + "\"";
	big += QByteArray(Jws::MaximumHeaderSize, ' ');
	big += '}';
	QVERIFY(big.size() > Jws::MaximumHeaderSize);
	QVERIFY(verifies(signWithHeader(big)) == false);
}



// QJsonDocument collapses duplicate members (the last one wins) and decodes \u escapes. Both are
// acceptable: alg, typ and kid are compared after decoding, the algorithm is fixed and the member
// count is checked after collapsing, so nothing but the one accepted header meaning gets through.
void VeyonCryptoJwsTest::headerParserBehaviour()
{
	const auto kid = Jws::keyId(m_key->publicKey()).toLatin1();
	const QByteArray tail = "\"typ\":\"JWT\",\"kid\":\"" + kid + "\"}";

	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\"," + tail)));
	QVERIFY(verifies(signWithHeader("{\"alg\":\"Ed\\u0044SA\"," + tail)));
	QVERIFY(verifies(signWithHeader("{\"\\u0061lg\":\"EdDSA\"," + tail)));
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\\u0000\"," + tail)) == false);

	// duplicates: the last member wins
	QVERIFY(verifies(signWithHeader("{\"alg\":\"none\",\"alg\":\"EdDSA\"," + tail)));
	QVERIFY(verifies(signWithHeader("{\"alg\":\"EdDSA\",\"alg\":\"none\"," + tail)) == false);
}



void VeyonCryptoJwsTest::verifyRejectsSyntax()
{
	const auto token = *Jws::sign(*m_key, testPayload());
	const auto segments = token.split('.');
	QCOMPARE(segments.size(), 3);

	QVERIFY(verifies(segments[0] + '.' + segments[1]) == false);
	QVERIFY(verifies(token + '.' + segments[2]) == false);
	QVERIFY(verifies(token + '.') == false);
	QVERIFY(verifies('.' + token) == false);
	QVERIFY(verifies(segments[0] + ".." + segments[2]) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.') == false);
	QVERIFY(verifies(QByteArray("..")) == false);
	QVERIFY(verifies({}) == false);
	QVERIFY(verifies(token + '\n') == false);
	QVERIFY(verifies(' ' + token) == false);

	// padding and characters outside of the URL alphabet
	QVERIFY(verifies(segments[0] + '.' + segments[1] + "=." + segments[2]) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + segments[2] + "=") == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + "+." + segments[2]) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + "/." + segments[2]) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + "!." + segments[2]) == false);

	// non-canonical trailing bits: the decoded data is the same and the signature is valid over
	// the received text, so the rejection comes from the canonical check only
	QCOMPARE(segments[2].size(), 86);
	QVERIFY(verifies(token));
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + withUnusedBitSet(segments[2])) == false);

	const auto header = *Jws::fromBase64Url(segments[0], Jws::MaximumHeaderSize);
	QVERIFY(header.size() % 3 != 0);
	QVERIFY(verifies(signSegments(segments[0], segments[1])));
	QVERIFY(verifies(signSegments(withUnusedBitSet(segments[0]), segments[1])) == false);

	QCOMPARE(testPayload().size(), 17);
	QVERIFY(verifies(signSegments(segments[0], segments[1])));
	QVERIFY(verifies(signSegments(segments[0], withUnusedBitSet(segments[1]))) == false);
}



void VeyonCryptoJwsTest::verifyRejectsTampering()
{
	const auto token = *Jws::sign(*m_key, testPayload());
	const auto segments = token.split('.');

	// payload: one different byte
	auto payload = testPayload();
	payload[2] = payload[2] == 'x' ? 'y' : 'x';
	QVERIFY(verifies(segments[0] + '.' + b64u(payload) + '.' + segments[2]) == false);

	// signature: one flipped bit in every position of the decoded signature
	const auto signature = *Jws::fromBase64Url(segments[2], Jws::Ed25519SignatureSize);
	for (int i = 0; i < signature.size(); ++i)
	{
		auto tampered = signature;
		tampered[i] = char(tampered[i] ^ 0x01);
		QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + b64u(tampered)) == false);
	}

	// signature lengths 63 and 65, and empty
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + b64u(signature.left(63))) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + b64u(signature + '\0')) == false);
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + b64u(signature.left(32))) == false);

	// signature of another key
	const auto other = *m_otherKey->sign(QByteArray(segments[0] + '.' + segments[1]));
	QVERIFY(verifies(segments[0] + '.' + segments[1] + '.' + b64u(other)) == false);

	// swapped segments
	QVERIFY(verifies(segments[1] + '.' + segments[0] + '.' + segments[2]) == false);
}



void VeyonCryptoJwsTest::verifyRejectsSizes()
{
	const auto token = *Jws::sign(*m_key, testPayload());
	QVERIFY(Jws::verify(token, m_key->publicKey(), token.size(), MaximumPayload).has_value());
	QVERIFY(Jws::verify(token, m_key->publicKey(), token.size() - 1, MaximumPayload).has_value() == false);
	QVERIFY(Jws::verify(token, m_key->publicKey(), 0, MaximumPayload).has_value() == false);
	QVERIFY(Jws::verify(token, m_key->publicKey(), -1, MaximumPayload).has_value() == false);
	QVERIFY(Jws::verify(token, m_key->publicKey(), MaximumToken, 0).has_value() == false);
	QVERIFY(Jws::verify(token, m_key->publicKey(), MaximumToken, -1).has_value() == false);

	QVERIFY(Jws::verify(token, m_key->publicKey(), MaximumToken, testPayload().size()).has_value());
	QVERIFY(Jws::verify(token, m_key->publicKey(), MaximumToken, testPayload().size() - 1).has_value() == false);

	// a payload beyond the token limit
	const auto large = *Jws::sign(*m_key, QByteArray(MaximumToken, 'a'));
	QVERIFY(Jws::verify(large, m_key->publicKey(), MaximumToken, MaximumToken).has_value() == false);
	QVERIFY(Jws::verify(large, m_key->publicKey(), 2 * MaximumToken, MaximumToken).has_value());
}



void VeyonCryptoJwsTest::knownAnswer()
{
	// Ed25519 is deterministic: key, payload and token are fixed
	const auto key = PrivateKey::fromPkcs8Pem(QByteArrayLiteral(
		"-----BEGIN PRIVATE KEY-----\n"
		"MC4CAQAwBQYDK2VwBCIEIAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8g\n"
		"-----END PRIVATE KEY-----\n"));
	QVERIFY(key.has_value());
	const QByteArray expected = QByteArrayLiteral(
		"eyJhbGciOiJFZERTQSIsInR5cCI6IkpXVCIsImtpZCI6IjY0NmQ2YmU0OWQ5ZjAwNDgifQ.eyJoZWxsbyI6IndvcmxkIn0."
		"__uHQLBAuBS2NQYoM3tp-HNHdjOfYrkkNfw8MbunUZ9ODSJSn18c5a1LBul6JOOroxmN1h7qwyAPSny-C0IsAA");

	const auto token = Jws::sign(*key, testPayload());
	QVERIFY(token.has_value());
	QCOMPARE(*token, expected);
	QCOMPARE(Jws::verify(expected, key->publicKey(), MaximumToken, MaximumPayload),
			 std::optional<QByteArray>(testPayload()));
	QCOMPARE(Jws::keyIdOf(expected, MaximumToken), std::optional<QString>(Jws::keyId(key->publicKey())));
}



void VeyonCryptoJwsTest::signRefuses()
{
	QVERIFY(Jws::sign(*m_key, {}).has_value() == false);
	QVERIFY(Jws::sign(PrivateKey{}, testPayload()).has_value() == false);

	const auto ecKey = PrivateKey::generate(KeyAlgorithm::EcP256);
	QVERIFY(ecKey.has_value());
	QVERIFY(Jws::sign(*ecKey, testPayload()).has_value() == false);
}



void VeyonCryptoJwsTest::base64Url()
{
	QCOMPARE(Jws::toBase64Url(QByteArray("\xfb\xff", 2)), QByteArray("-_8"));
	QCOMPARE(Jws::fromBase64Url("-_8", 2), std::optional<QByteArray>(QByteArray("\xfb\xff", 2)));
	QVERIFY(Jws::fromBase64Url("-_8", 1).has_value() == false);
	QVERIFY(Jws::fromBase64Url("-_9", 2).has_value() == false);
	QVERIFY(Jws::fromBase64Url("-_8=", 2).has_value() == false);
	QVERIFY(Jws::fromBase64Url("+/8", 2).has_value() == false);
	QVERIFY(Jws::fromBase64Url("A", 2).has_value() == false);
	QVERIFY(Jws::fromBase64Url("", 2) == std::optional<QByteArray>(QByteArray()));

	// size boundaries: 3 bytes are 4 characters, 4 bytes are 6 characters
	QVERIFY(Jws::fromBase64Url("AAAA", 3).has_value());
	QVERIFY(Jws::fromBase64Url("AAAA", 2).has_value() == false);
	QVERIFY(Jws::fromBase64Url("AAAAAA", 4).has_value());
	QVERIFY(Jws::fromBase64Url("AAAAAA", 3).has_value() == false);
	QVERIFY(Jws::fromBase64Url("AAAAAAA", 4).has_value() == false);
	QVERIFY(Jws::fromBase64Url("AAAAAAA", 5).has_value());
	QVERIFY(Jws::fromBase64Url("AAAAAAAA", 5).has_value() == false);
	QVERIFY(Jws::fromBase64Url("AA", -1).has_value() == false);
	QVERIFY(Jws::fromBase64Url("AA", std::numeric_limits<qsizetype>::max()).has_value());
}



QTEST_GUILESS_MAIN(VeyonCryptoJwsTest)
#include "VeyonCryptoJwsTest.moc"
