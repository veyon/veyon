#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Generates the test vectors of the PKI enrollment wire format v1 (06-pki.md §5, §6, §9;
# core/src/pki/PkiEnrollmentProtocol.h), consumed by the enrollment server tests (WP11d) and the
# enrollment client tests (WP11e). Independent of the Veyon code (Python "cryptography" >= 41), so
# that both sides are checked against a second implementation. EC and Ed25519 keys are fixed, RSA
# keys and ECDSA/RSA-PSS signatures are random: regenerating changes the files, the committed ones
# are the reference. Clock of all vectors: Now (2027-01-01T00:00:00Z).
#
#   python3 -I generate.py <output directory>

import base64
import datetime
import hashlib
import hmac
import json
import os
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, ed25519, padding, rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

Now = 1798761600  # 2027-01-01T00:00:00Z
OpenUntil = Now + 24 * 60 * 60
TokenGeneration = 3
Hostname = "pc01.school.example"

out = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))


def write(name, data):
	with open(os.path.join(out, name), "wb") as f:
		f.write(data if isinstance(data, bytes) else data.encode())


def b64url(data):
	return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def time(seconds):
	return datetime.datetime.fromtimestamp(seconds, datetime.timezone.utc)


def pkcs8(key):
	return key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())


def spki_der(key):
	return key.public_key().public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)


def pem(cert_or_csr):
	return cert_or_csr.public_bytes(serialization.Encoding.PEM)


def der(cert_or_csr):
	return cert_or_csr.public_bytes(serialization.Encoding.DER)


def sign_hash(key):
	return None if isinstance(key, ed25519.Ed25519PrivateKey) else hashes.SHA256()


def sign(key, message):
	if isinstance(key, ec.EllipticCurvePrivateKey):
		return key.sign(message, ec.ECDSA(hashes.SHA256()))
	if isinstance(key, rsa.RSAPrivateKey):
		return key.sign(message, padding.PSS(mgf=padding.MGF1(hashes.SHA256()), salt_length=32), hashes.SHA256())
	return key.sign(message)


# keys
ca_key = ec.derive_private_key(0x5EED_CA00_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0001, ec.SECP256R1())
token_key = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(range(1, 33)))
host_key_ec = ec.derive_private_key(0x5EED_1000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0002, ec.SECP256R1())
next_key_ec = ec.derive_private_key(0x5EED_2000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0003, ec.SECP256R1())
host_key_rsa = rsa.generate_private_key(65537, 3072)
next_key_rsa = rsa.generate_private_key(65537, 3072)
weak_key_rsa = rsa.generate_private_key(65537, 2048)
next_key_ed25519 = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(range(64, 96)))
other_ec = ec.derive_private_key(0x5EED_3000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0004, ec.SECP256R1())

# CA and host certificates
ca_name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Veyon CA Test School")])
ca = (x509.CertificateBuilder()
	  .subject_name(ca_name).issuer_name(ca_name)
	  .public_key(ca_key.public_key())
	  .serial_number(0x4CA0_0000_0000_0001)
	  .not_valid_before(time(Now - 365 * 86400)).not_valid_after(time(Now + 9 * 365 * 86400))
	  .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
	  .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
	  .add_extension(x509.SubjectKeyIdentifier.from_public_key(ca_key.public_key()), critical=False)
	  .sign(ca_key, hashes.SHA256()))


def host_certificate(key, serial):
	return (x509.CertificateBuilder()
			.subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, Hostname)]))
			.issuer_name(ca_name)
			.public_key(key.public_key())
			.serial_number(serial)
			.not_valid_before(time(Now - 30 * 86400)).not_valid_after(time(Now + 700 * 86400))
			.add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
			.add_extension(x509.KeyUsage(True, False, isinstance(key, rsa.RSAPrivateKey), False, False, False, False, False, False), critical=True)
			.add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH, ExtendedKeyUsageOID.CLIENT_AUTH]), critical=False)
			.add_extension(x509.SubjectAlternativeName([x509.DNSName(Hostname)]), critical=False)
			.add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()), critical=False)
			.sign(ca_key, hashes.SHA256()))


host_cert_ec = host_certificate(host_key_ec, 0x1234_5678_9ABC_DEF0_0000_0000_0000_0001)
host_cert_rsa = host_certificate(host_key_rsa, 0x1234_5678_9ABC_DEF0_0000_0000_0000_0002)


def csr(key, cn=Hostname, sans=None):
	builder = x509.CertificateSigningRequestBuilder().subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, cn)]))
	if sans:
		builder = builder.add_extension(x509.SubjectAlternativeName([x509.DNSName(name) for name in sans]), critical=False)
	return builder.sign(key, sign_hash(key))


csr_ec = csr(next_key_ec)
csr_rsa = csr(next_key_rsa)
csr_ed25519 = csr(next_key_ed25519)
csr_rsa2048 = csr(weak_key_rsa)
# requested SANs must be ignored by the server (06-pki.md §7 step 4)
csr_ec_with_sans = csr(other_ec, "evil.example", ["evil.example", "pc99.school.example"])

write("ca-key.pem", pkcs8(ca_key))
write("ca-certificate.pem", pem(ca))
write("token-signing-key.pem", pkcs8(token_key))
write("host-key-ec.pem", pkcs8(host_key_ec))
write("host-certificate-ec.pem", pem(host_cert_ec))
write("host-key-rsa3072.pem", pkcs8(host_key_rsa))
write("host-certificate-rsa3072.pem", pem(host_cert_rsa))
write("next-key-ec.pem", pkcs8(next_key_ec))
write("next-key-rsa3072.pem", pkcs8(next_key_rsa))
write("csr-ec.pem", pem(csr_ec))
write("csr-rsa3072.pem", pem(csr_rsa))
write("csr-ed25519.pem", pem(csr_ed25519))
write("csr-rsa2048.pem", pem(csr_rsa2048))
write("csr-ec-with-sans.pem", pem(csr_ec_with_sans))

# renewal proofs (06-pki.md §9.3)
nonce = bytes(range(0xa0, 0xc0))


def renewal_message(csr_object, certificate):
	return b"veyon-pki-renew-v1" + b"\0" + nonce + hashlib.sha256(der(csr_object)).digest() + hashlib.sha256(der(certificate)).digest()


renewals = []
for name, key, certificate, new_csr in (("ec", host_key_ec, host_cert_ec, csr_ec), ("rsa3072", host_key_rsa, host_cert_rsa, csr_rsa)):
	message = renewal_message(new_csr, certificate)
	assert len(message) == 115
	signature = b64url(sign(key, message))
	renewals.append({
		"name": name,
		"certificate": "host-certificate-%s.pem" % name,
		"csr": "csr-%s.pem" % name,
		"nonce": b64url(nonce),
		"message": message.hex(),
		"signature": signature,
		"request": {"certificate": pem(certificate).decode(), "csr": pem(new_csr).decode(),
					"nonce": b64url(nonce), "signature": signature},
	})
write("renewal.json", json.dumps({"now": Now, "renewals": renewals}, indent="\t") + "\n")

# enrollment tokens (06-pki.md §5)
kid = hashlib.sha256(spki_der(token_key)).hexdigest()[:16]
sub = hashlib.sha256(der(ca)).hexdigest()


def claims(**changes):
	c = {"iss": "veyon-pki", "aud": "veyon-pki/enroll", "sub": sub, "iat": Now - 3600, "nbf": Now - 3600,
		 "exp": OpenUntil, "jti": "0123456789abcdef0123456789abcdef", "gen": TokenGeneration, "scp": "enroll"}
	for k, v in changes.items():
		if v is None:
			c.pop(k)
		else:
			c[k] = v
	return c


def jwt(header=None, payload=None, raw_payload=None, signer="ed25519", tamper=False):
	header = header if header is not None else {"alg": "EdDSA", "typ": "JWT", "kid": kid}
	encoded_header = b64url(json.dumps(header, separators=(",", ":")).encode())
	encoded_payload = b64url(raw_payload if raw_payload is not None else json.dumps(payload if payload is not None else claims(), separators=(",", ":")).encode())
	signing_input = (encoded_header + "." + encoded_payload).encode()
	if signer == "ed25519":
		signature = token_key.sign(signing_input)
	elif signer == "none":
		signature = b""
	elif signer == "hs256":
		signature = hmac.new(token_key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw), signing_input, hashlib.sha256).digest()
	elif signer == "es256":
		signature = ca_key.sign(signing_input, ec.ECDSA(hashes.SHA256()))
	elif signer == "other-ed25519":
		signature = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(range(2, 34))).sign(signing_input)
	if tamper:
		signature = bytes([signature[0] ^ 1]) + signature[1:]
	return encoded_header + "." + encoded_payload + "." + b64url(signature)


h = {"alg": "EdDSA", "typ": "JWT", "kid": kid}
tokens = [
	("valid", jwt(), "valid", Now),
	("valid-skew-exp-plus-4min", jwt(), "valid", OpenUntil + 4 * 60 - 1),
	("expired-skew-exp-plus-6min", jwt(), "invalid-token", OpenUntil + 6 * 60),
	("valid-skew-nbf-minus-4min", jwt(payload=claims(nbf=Now + 4 * 60, iat=Now + 4 * 60)), "valid", Now),
	("not-yet-valid-nbf-plus-6min", jwt(payload=claims(nbf=Now + 6 * 60, iat=Now + 6 * 60)), "invalid-token", Now),
	("alg-none", jwt(header={"alg": "none", "typ": "JWT", "kid": kid}, signer="none"), "invalid-token", Now),
	("alg-hs256-public-key", jwt(header={"alg": "HS256", "typ": "JWT", "kid": kid}, signer="hs256"), "invalid-token", Now),
	("alg-es256", jwt(header={"alg": "ES256", "typ": "JWT", "kid": kid}, signer="es256"), "invalid-token", Now),
	("alg-eddsa-lower-case", jwt(header={"alg": "eddsa", "typ": "JWT", "kid": kid}), "invalid-token", Now),
	("wrong-kid", jwt(header={"alg": "EdDSA", "typ": "JWT", "kid": "0000000000000000"}), "invalid-token", Now),
	("missing-kid", jwt(header={"alg": "EdDSA", "typ": "JWT"}), "invalid-token", Now),
	("wrong-typ", jwt(header={"alg": "EdDSA", "typ": "at+jwt", "kid": kid}), "invalid-token", Now),
	("crit-header", jwt(header=dict(h, crit=["exp"])), "invalid-token", Now),
	("jku-header", jwt(header=dict(h, jku="https://evil.example/keys")), "invalid-token", Now),
	("other-key", jwt(signer="other-ed25519"), "invalid-token", Now),
	("tampered-signature", jwt(tamper=True), "invalid-token", Now),
	("wrong-iss", jwt(payload=claims(iss="veyon")), "invalid-token", Now),
	("wrong-aud", jwt(payload=claims(aud="veyon-pki/renew")), "invalid-token", Now),
	("aud-array", jwt(payload=claims(aud=["veyon-pki/enroll"])), "invalid-token", Now),
	("wrong-sub", jwt(payload=claims(sub="0" * 64)), "invalid-token", Now),
	("wrong-scp", jwt(payload=claims(scp="admin")), "invalid-token", Now),
	("old-gen", jwt(payload=claims(gen=TokenGeneration - 1)), "invalid-token", Now),
	("gen-string", jwt(payload=claims(gen=str(TokenGeneration))), "invalid-token", Now),
	("missing-exp", jwt(payload=claims(exp=None)), "invalid-token", Now),
	("exp-fraction", jwt(payload=claims(exp=OpenUntil + 0.5)), "invalid-token", Now),
	("missing-jti", jwt(payload=claims(jti=None)), "invalid-token", Now),
	("signed-non-json-payload", jwt(raw_payload=b"\xff not json"), "invalid-token", Now),
	("payload-array", jwt(raw_payload=b"[1,2,3]"), "invalid-token", Now),
	("too-large", jwt(payload=claims(pad="x" * 4096)), "invalid-token", Now),
	("two-segments", ".".join(jwt().split(".")[:2]), "invalid-token", Now),
	("padded-segment", jwt() + "=", "invalid-token", Now),
]
write("tokens.json", json.dumps({
	"note": "expect = result of the token verification at 'now' with the PKI state tokenGeneration; the "
			"enrollment window (openUntil) is checked separately and last (closed: enrollment-closed)",
	"tokenSigningKey": "token-signing-key.pem",
	"caCertificate": "ca-certificate.pem",
	"kid": kid,
	"sub": sub,
	"tokenGeneration": TokenGeneration,
	"openUntil": OpenUntil,
	"tokens": [{"name": n, "token": t, "expect": e, "now": now} for n, t, e, now in tokens],
}, indent="\t") + "\n")

# request and response documents (PkiEnrollmentProtocol, valid = accepted by the parser)
token = jwt()
csr_pem = pem(csr_ec).decode()
cert_pem = pem(host_cert_ec).decode()
chain_pem = pem(host_cert_ec).decode() + pem(ca).decode()
sig = renewals[0]["signature"]
renew = {"certificate": cert_pem, "csr": csr_pem, "nonce": b64url(nonce), "signature": sig}
enroll = {"token": token, "hostname": Hostname, "csr": csr_pem}


def doc(o):
	return json.dumps(o, separators=(",", ":"))


def nested(depth):
	o = "1"
	for _ in range(depth):
		o = '{"a":' + o + "}"
	return o


documents = {
	"enroll": {
		"valid": [
			("minimal", doc(enroll)),
			("unknown-member", doc(dict(enroll, client="veyon 4.12"))),
			("crlf-pem", doc(dict(enroll, csr=csr_pem.replace("\n", "\r\n")))),
			("idn-hostname", doc(dict(enroll, hostname="pc-ü.school.example"))),
			("hostname-253", doc(dict(enroll, hostname=".".join(["a" * 63] * 3 + ["b" * 61])))),
			("depth-4", doc(dict(enroll, extra=json.loads(nested(3))))),
			("16-members", doc(dict(enroll, **{"x%d" % i: i for i in range(13)}))),
		],
		"invalid": [
			("empty", ""),
			("not-json", "token=x"),
			("array", "[" + doc(enroll) + "]"),
			("bom", "﻿" + doc(enroll)),
			("trailing-garbage", doc(enroll) + "x"),
			("missing-token", doc({k: v for k, v in enroll.items() if k != "token"})),
			("missing-hostname", doc({k: v for k, v in enroll.items() if k != "hostname"})),
			("missing-csr", doc({k: v for k, v in enroll.items() if k != "csr"})),
			("token-number", doc(dict(enroll, token=1))),
			("token-two-segments", doc(dict(enroll, token=".".join(token.split(".")[:2])))),
			("token-empty-segment", doc(dict(enroll, token=token.split(".")[0] + "..x"))),
			("token-non-ascii", doc(dict(enroll, token=token + "ä"))),
			("token-too-large", doc(dict(enroll, token=token.split(".")[0] + "." + "A" * 4096 + ".AA"))),
			("hostname-empty", doc(dict(enroll, hostname=""))),
			("hostname-254", doc(dict(enroll, hostname=".".join(["a" * 63] * 3 + ["b" * 62])))),
			("hostname-space", doc(dict(enroll, hostname="pc01 .school.example"))),
			("hostname-control", doc(dict(enroll, hostname="pc01\u0007.school.example"))),
			("hostname-array", doc(dict(enroll, hostname=[Hostname]))),
			("csr-wrong-label", doc(dict(enroll, csr=cert_pem))),
			("csr-two-blocks", doc(dict(enroll, csr=csr_pem + csr_pem))),
			("csr-text-before", doc(dict(enroll, csr="subject=pc01\n" + csr_pem))),
			("csr-header", doc(dict(enroll, csr=csr_pem.replace("-----\n", "-----\nProc-Type: 4,ENCRYPTED\n\n", 1)))),
			("csr-legacy-label", doc(dict(enroll, csr=csr_pem.replace("CERTIFICATE REQUEST", "NEW CERTIFICATE REQUEST")))),
			("csr-too-large", doc(dict(enroll, csr=csr_pem.replace("-----\n", "-----\n" + ("A" * 64 + "\n") * 96, 1)))),
			("depth-5", doc(dict(enroll, extra=json.loads(nested(4))))),
			("17-members", doc(dict(enroll, **{"x%d" % i: i for i in range(14)}))),
		],
	},
	"renew": {
		"valid": [
			("minimal", doc(renew)),
		],
		"invalid": [
			("missing-nonce", doc({k: v for k, v in renew.items() if k != "nonce"})),
			("nonce-42", doc(dict(renew, nonce=b64url(nonce)[:42]))),
			("nonce-44", doc(dict(renew, nonce=b64url(nonce) + "A"))),
			("nonce-padding", doc(dict(renew, nonce=b64url(nonce)[:42] + "="))),
			("nonce-standard-alphabet", doc(dict(renew, nonce=base64.b64encode(bytes([0xfb] * 32)).decode().rstrip("=")))),
			("nonce-non-canonical", doc(dict(renew, nonce=b64url(nonce)[:42] + "B"))),
			("signature-empty", doc(dict(renew, signature=""))),
			("signature-1367", doc(dict(renew, signature="A" * 1367))),
			("signature-padding", doc(dict(renew, signature=sig + "=="))),
			("signature-number", doc(dict(renew, signature=12))),
			("certificate-is-csr", doc(dict(renew, certificate=csr_pem))),
			("certificate-chain", doc(dict(renew, certificate=chain_pem))),
			("csr-is-certificate", doc(dict(renew, csr=cert_pem))),
		],
	},
	"enroll-response": {
		"valid": [
			("issued", doc({"state": "issued", "certificate": chain_pem})),
			("pending", doc({"state": "pending", "id": "0123456789abcdef0123456789abcdef"})),
			("denied", doc({"state": "denied"})),
			("denied-unknown-member", doc({"state": "denied", "reason": "x"})),
		],
		"invalid": [
			("expired", doc({"state": "expired"})),
			("issued-without-certificate", doc({"state": "issued"})),
			("issued-not-pem", doc({"state": "issued", "certificate": "MIIB"})),
			("pending-without-id", doc({"state": "pending"})),
			("pending-upper-case-id", doc({"state": "pending", "id": "0123456789ABCDEF0123456789ABCDEF"})),
			("pending-short-id", doc({"state": "pending", "id": "0123456789abcdef"})),
			("unknown-state", doc({"state": "approved"})),
			("state-upper-case", doc({"state": "Issued", "certificate": chain_pem})),
		],
	},
	"request-response": {
		"valid": [
			("pending", doc({"state": "pending"})),
			("issued", doc({"state": "issued", "certificate": chain_pem})),
			("denied", doc({"state": "denied"})),
			("expired", doc({"state": "expired"})),
		],
		"invalid": [
			("unknown-state", doc({"state": "revoked"})),
			("state-number", doc({"state": 1})),
		],
	},
	"renew-response": {
		"valid": [
			("issued", doc({"state": "issued", "certificate": chain_pem})),
			("denied", doc({"state": "denied"})),
			("pending", doc({"state": "pending", "id": "fedcba9876543210fedcba9876543210"})),
		],
		"invalid": [
			("expired", doc({"state": "expired"})),
			("pending-without-id", doc({"state": "pending"})),
		],
	},
	"status-response": {
		"valid": [
			("auto", doc({"apiVersion": 1, "policy": "Auto", "caCertificates": pem(ca).decode()})),
			("closed-later-api", doc({"apiVersion": 2, "policy": "Closed", "caCertificates": pem(ca).decode()})),
		],
		"invalid": [
			("api-version-0", doc({"apiVersion": 0, "policy": "Auto", "caCertificates": pem(ca).decode()})),
			("api-version-string", doc({"apiVersion": "1", "policy": "Auto", "caCertificates": pem(ca).decode()})),
			("policy-lower-case", doc({"apiVersion": 1, "policy": "auto", "caCertificates": pem(ca).decode()})),
			("missing-ca", doc({"apiVersion": 1, "policy": "Auto"})),
		],
	},
	"challenge-response": {
		"valid": [
			("standard", doc({"nonce": b64url(nonce), "expiresIn": 60})),
		],
		"invalid": [
			("short-nonce", doc({"nonce": b64url(nonce[:31]), "expiresIn": 60})),
			("expires-in-0", doc({"nonce": b64url(nonce), "expiresIn": 0})),
			("expires-in-fraction", doc({"nonce": b64url(nonce), "expiresIn": 1.5})),
		],
	},
	"error": {
		"valid": [(code, doc({"error": {"code": code, "message": "m"}})) for code in
				  ("bad-request", "invalid-token", "enrollment-closed", "forbidden", "not-found", "too-large", "rate-limited", "internal")],
		"invalid": [
			("unknown-code", doc({"error": {"code": "teapot", "message": "m"}})),
			("code-not-string", doc({"error": {"code": 400}})),
			("error-string", doc({"error": "bad-request"})),
		],
	},
}
write("documents.json", json.dumps({kind: {validity: [{"name": n, "document": d} for n, d in items]
									   for validity, items in groups.items()}
									for kind, groups in documents.items()}, indent="\t", ensure_ascii=False) + "\n")
