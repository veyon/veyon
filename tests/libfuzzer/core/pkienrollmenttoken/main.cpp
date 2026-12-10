// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiEnrollmentToken.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <cstdlib>

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}

// key and CA of tests/unit/core/data/pki-enrollment (tokens.json: generation 3, now 1798761600);
// the corpus holds the token vectors
static constexpr auto TokenKey = "-----BEGIN PUBLIC KEY-----\n"
								 "MCowBQYDK2VwAyEAebVWLo/mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ=\n"
								 "-----END PUBLIC KEY-----\n";
static constexpr auto CaCertificate = "-----BEGIN CERTIFICATE-----\n"
									  "MIIBeDCCAR+gAwIBAgIITKAAAAAAAAEwCgYIKoZIzj0EAwIwHzEdMBsGA1UEAwwU\n"
									  "VmV5b24gQ0EgVGVzdCBTY2hvb2wwHhcNMjYwMTAxMDAwMDAwWhcNMzUxMjMwMDAw\n"
									  "MDAwWjAfMR0wGwYDVQQDDBRWZXlvbiBDQSBUZXN0IFNjaG9vbDBZMBMGByqGSM49\n"
									  "AgEGCCqGSM49AwEHA0IABOUEvMYWJeHzpnHXT0z41VJm4ZZnIX53o429WiKdvWo3\n"
									  "5lt2HZUBbXEGX2O5fr/THkCW2//Z0jbK8dexLQrVBQCjRTBDMBIGA1UdEwEB/wQI\n"
									  "MAYBAf8CAQAwDgYDVR0PAQH/BAQDAgEGMB0GA1UdDgQWBBQjsjrhxK0b0TLOYBn/\n"
									  "QLWodUTTYDAKBggqhkjOPQQDAgNHADBEAiAuPHtjmNuDe8U6qKKtzLSDeMpG1yiM\n"
									  "exAFEw5lnCcgpwIgUU6Q5/x8dtJcB5lB2kHOL8bYme6MqU0DnJZh3jCtQpw=\n"
									  "-----END CERTIFICATE-----\n";
static constexpr qint64 Generation = 3;
static constexpr qint64 Now = 1798761600;



// enrollment token verification (06-pki.md §5): the token comes from any host on the network
// before authentication; it must never crash the CA host, and an accepted token must satisfy every
// documented claim rule
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	static const auto tokenKey = Veyon::Crypto::PublicKey::fromPem(QByteArray(TokenKey));
	static const auto caCertificate = Veyon::Crypto::Certificate::fromPem(QByteArray(CaCertificate));
	if (tokenKey.has_value() == false || caCertificate.has_value() == false)
	{
		abort();
	}

	const auto token = QByteArray(data, qsizetype(size));
	const auto claims = PkiEnrollmentToken::verify(token, *tokenKey, *caCertificate, Generation, Now);
	if (claims.has_value())
	{
		if (PkiEnrollmentProtocol::isTokenSyntaxValid(token) == false || claims->generation != Generation ||
			claims->jti.size() != 32 || Now < claims->notBefore - PkiEnrollmentToken::ClockLeewaySeconds ||
			Now >= claims->expiresAt + PkiEnrollmentToken::ClockLeewaySeconds)
		{
			abort();
		}
	}

	return 0;
}
