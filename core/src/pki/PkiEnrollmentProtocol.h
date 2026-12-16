// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include "VeyonCore.h"

#include <optional>

// Wire format v1 of the PKI enrollment API (06-pki.md §6, §9), shared by the enrollment server on
// the CA host (WP11d) and the enrollment client of every host (WP11e), so that both sides use the
// same paths, limits and parsers. Test vectors: tests/data/pki-enrollment/.
//
//   GET  /api/v1/pki/status         → {"apiVersion":1,"policy":"Auto|Approve|Closed","caCertificates":"<PEM>"}
//   POST /api/v1/pki/enroll         {"token","hostname","csr"}
//                                   → {"state":"issued","certificate":"<PEM chain>"}
//                                   | {"state":"pending","id":"<32 hex>"} | {"state":"denied"}
//   GET  /api/v1/pki/requests/<id>  → {"state":"pending"} | {"state":"issued","certificate":"<PEM chain>"}
//                                   | {"state":"denied"} | {"state":"expired"}
//   GET  /api/v1/pki/challenge      → {"nonce":"<base64url, 32 bytes>","expiresIn":60}
//   POST /api/v1/pki/renew          {"certificate","csr","nonce","signature"}
//                                   → issued | denied | {"state":"pending","id":"<32 hex>"} (renewal of a
//                                     certificate missing from an incomplete issue log, decided by the admin)
//   errors                          → {"error":{"code":"<code>","message":"<text>"}}, see ErrorCode
//
// All parsers take untrusted input and fail closed: sizes are checked before parsing, every known
// member must have the documented type and range, unknown members are ignored (additive evolution,
// 06-pki.md §16). Duplicate member names are folded by QJsonDocument (one value wins); every member
// is validated after folding, so this creates no difference between what is checked and what is
// used. Clients act on the error code only, the message is informational.
class VEYON_CORE_EXPORT PkiEnrollmentProtocol
{
public:
	static constexpr int ApiVersion = 1;

	static constexpr auto StatusPath = "/api/v1/pki/status";
	static constexpr auto EnrollPath = "/api/v1/pki/enroll";
	static constexpr auto RequestsPathPrefix = "/api/v1/pki/requests/";
	static constexpr auto ChallengePath = "/api/v1/pki/challenge";
	static constexpr auto RenewPath = "/api/v1/pki/renew";
	static constexpr auto JsonContentType = "application/json";

	// HTTP limits of the server (06-pki.md §6)
	static constexpr qsizetype MaximumRequestBodySize = 8 * 1024;
	static constexpr qsizetype MaximumUrlSize = 512;
	static constexpr qsizetype MaximumHeadersSize = 8 * 1024;
	static constexpr qsizetype MaximumHeaderFieldSize = 4 * 1024;
	static constexpr int MaximumHeaderFields = 32;
	// limit of the client for responses
	static constexpr qsizetype MaximumResponseBodySize = 64 * 1024;

	// JSON documents (requests and responses)
	static constexpr int MaximumJsonDepth = 4;
	static constexpr int MaximumJsonMembers = 16;

	// fields
	static constexpr qsizetype MaximumTokenSize = 4 * 1024;
	static constexpr qsizetype MaximumHostnameSize = 253;
	static constexpr qsizetype MaximumPemSize = 6 * 1024;		// one CSR or certificate in a request
	static constexpr qsizetype MaximumChainPemSize = 32 * 1024; // certificate chain or CA bundle in a response
	static constexpr qsizetype RequestIdSize = 32;				// lower-case hex of 128 random bits
	static constexpr qsizetype NonceSize = 32;
	static constexpr qsizetype EncodedNonceSize = 43;
	static constexpr qsizetype MaximumSignatureSize = 1024; // RSA-8192
	static constexpr qsizetype MaximumEncodedSignatureSize = 1366;
	static constexpr int NonceLifetimeSeconds = 60;
	static constexpr int MaximumRetryAfterSeconds = 24 * 60 * 60;

	// renewal proof (06-pki.md §9.3): context ‖ 0x00 ‖ nonce ‖ SHA-256(CSR DER) ‖ SHA-256(old certificate DER)
	static constexpr auto RenewalSignatureContext = "veyon-pki-renew-v1";
	static constexpr qsizetype RenewalSignatureMessageSize = 18 + 1 + NonceSize + 32 + 32;

	enum class ErrorCode {
		BadRequest,		  // 400
		InvalidToken,	  // 401
		EnrollmentClosed, // 403
		Forbidden,		  // 403
		NotFound,		  // 404
		TooLarge,		  // 413
		RateLimited,	  // 429 (+ Retry-After)
		Internal,		  // 500
	};

	enum class State {
		Issued,
		Pending,
		Denied,
		Expired, // GET /requests/<id> only
	};

	// which response a document answers; determines the allowed states and members
	enum class Endpoint {
		Enroll,
		Request,
		Renew,
	};

	struct VEYON_CORE_EXPORT EnrollRequest
	{
		QByteArray token; // JWT (06-pki.md §5), syntax checked only
		QString hostname; // as reported by the client, normalised and bound by the server (06-pki.md §7)
		QByteArray csr;	  // exactly one PEM "CERTIFICATE REQUEST" block

		[[nodiscard]] static std::optional<EnrollRequest> fromJson(const QJsonObject& object);
		QByteArray toJson() const;
	};

	struct VEYON_CORE_EXPORT RenewRequest
	{
		QByteArray certificate; // exactly one PEM "CERTIFICATE" block: the current certificate
		QByteArray csr;			// exactly one PEM "CERTIFICATE REQUEST" block with the new key
		QByteArray nonce;		// NonceSize raw bytes
		QByteArray signature;	// raw signature over renewalSignatureMessage() with the current key

		[[nodiscard]] static std::optional<RenewRequest> fromJson(const QJsonObject& object);
		QByteArray toJson() const;
	};

	struct VEYON_CORE_EXPORT IssuanceResponse
	{
		State state = State::Denied;
		QByteArray certificateChain; // Issued: PEM chain, leaf first
		QString id;					 // Pending on Enroll/Renew: request id

		[[nodiscard]] static std::optional<IssuanceResponse> fromJson(const QJsonObject& object, Endpoint endpoint);
		QByteArray toJson(Endpoint endpoint) const;
	};

	struct VEYON_CORE_EXPORT StatusResponse
	{
		QString policy;			   // "Auto", "Approve" or "Closed"
		QByteArray caCertificates; // PEM bundle

		[[nodiscard]] static std::optional<StatusResponse> fromJson(const QJsonObject& object);
		QByteArray toJson() const;
	};

	struct VEYON_CORE_EXPORT ChallengeResponse
	{
		QByteArray nonce; // NonceSize raw bytes
		int expiresIn = NonceLifetimeSeconds;

		[[nodiscard]] static std::optional<ChallengeResponse> fromJson(const QJsonObject& object);
		QByteArray toJson() const;
	};

	// one JSON object of at most maximumSize bytes, valid UTF-8 (a UTF-8 BOM is refused), depth
	// ≤ MaximumJsonDepth, ≤ maximumMembers members per object and elements per array
	[[nodiscard]] static std::optional<QJsonObject> parseJsonObject(const QByteArray& data, qsizetype maximumSize,
																	int maximumMembers = MaximumJsonMembers);

	static QString errorCodeName(ErrorCode code);
	[[nodiscard]] static std::optional<ErrorCode> errorCodeFromName(const QString& name);
	static int httpStatus(ErrorCode code);
	static QByteArray errorDocument(ErrorCode code, const QString& message);
	// the code of an error document; std::nullopt if it is none (unknown codes included)
	[[nodiscard]] static std::optional<ErrorCode> parseErrorDocument(const QJsonObject& object);

	static QString stateName(State state);

	// "<RequestsPathPrefix><id>"
	static QString requestPath(const QString& id);
	// the id of a request path, std::nullopt for anything but RequestsPathPrefix + valid id
	[[nodiscard]] static std::optional<QString> requestIdFromPath(const QString& path);
	// exactly RequestIdSize lower-case hex characters
	static bool isValidRequestId(const QString& id);

	// base64url without padding (RFC 4648 §5); decoding is strict: only the URL alphabet, no
	// padding, no whitespace, canonical trailing bits
	static QByteArray toBase64Url(const QByteArray& data);
	[[nodiscard]] static std::optional<QByteArray> fromBase64Url(const QByteArray& text, qsizetype maximumDecodedSize);

	// exactly one PEM block with the given label and RFC 7468 base64 content; nothing but white
	// space outside the block, no headers; size ≤ maximumSize
	static bool isSinglePemBlock(const QByteArray& pem, const char* label, qsizetype maximumSize);

	// JWS compact serialisation syntax: printable ASCII, ≤ MaximumTokenSize, three non-empty
	// base64url segments (the signature is checked by the server only)
	static bool isTokenSyntaxValid(const QByteArray& token);

	// 06-pki.md §9.3, byte exact; std::nullopt if the nonce has not NonceSize bytes or DER input is empty
	[[nodiscard]] static std::optional<QByteArray> renewalSignatureMessage(const QByteArray& nonce,
																		   const QByteArray& csrDer,
																		   const QByteArray& certificateDer);
};
