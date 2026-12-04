// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHash>
#include <QSet>
#include <QSslSocket>

#include "Certificate.h"
#include "TlsPeerVerifier.h"
#include "TlsPinCollector.h"
#include "VncClientTransport.h"


QString TlsPinCollector::Entry::fingerprint() const
{
	return QStringLiteral("sha256:") + QString::fromLatin1(spkiSha256.toHex());
}



QString TlsPinCollector::Entry::pinEntry() const
{
	return pinHost + QLatin1Char('=') + fingerprint();
}



TlsPinCollector::Entry TlsPinCollector::probe(const QString& host, int port, bool addressIsAuthoritative, int timeout)
{
	Entry entry{host};

	QSslSocket socket;
	auto configuration = socket.sslConfiguration();
	configuration.setProtocol(QSsl::TlsV1_3OrLater);
	// the key is recorded, not trusted: the administrator decides
	configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
	configuration.setCaCertificates({});
	socket.setSslConfiguration(configuration);

	socket.connectToHost(host, quint16(port));
	if (socket.waitForConnected(timeout) == false)
	{
		entry.message = socket.errorString();
		return entry;
	}

	// a plain-only server sends its banner first (05-tls.md §4.6)
	(void)socket.waitForReadyRead(0);
	if (socket.peek(4) == "RFB ")
	{
		entry.state = State::NoTls;
		return entry;
	}

	socket.startClientEncryption();
	if (socket.waitForEncrypted(timeout) == false)
	{
		entry.message = socket.errorString();
		entry.state = VncClientTransport::isNonTlsPeerError(entry.message) ? State::NoTls : State::Unreachable;
		return entry;
	}

	const auto certificate = Veyon::Crypto::Certificate::fromDer(socket.peerCertificate().toDer());
	socket.abort();
	if (certificate.has_value() == false)
	{
		entry.message = QStringLiteral("invalid peer certificate");
		return entry;
	}

	entry.spkiSha256 = certificate->spkiSha256();
	entry.kind = certificate->isSelfSigned() ? CertificateKind::SelfSigned : CertificateKind::CaIssued;
	for (const auto& dnsName : certificate->dnsNames())
	{
		const auto name = TlsPeerVerifier::normalizedHost(dnsName);
		if (name.isEmpty() == false && entry.certificateNames.contains(name) == false)
		{
			entry.certificateNames.append(name);
		}
	}

	// pins are bound to the connect target, or to the certificate's name where the address does not
	// identify the computer (05-tls.md §5.7)
	entry.pinHost = addressIsAuthoritative ? TlsPeerVerifier::normalizedHost(host) : entry.certificateNames.value(0);
	entry.state = State::New;
	if (entry.pinHost.isEmpty())
	{
		entry.state = State::Conflict;
		entry.message = QStringLiteral("no name to bind the pin to");
	}

	return entry;
}



void TlsPinCollector::classify(QList<Entry>& entries, const QList<TlsPin>& configuredPins)
{
	QHash<QString, QSet<QByteArray>> keysByPinHost;
	QHash<QByteArray, QSet<QString>> pinHostsByKey;
	for (const auto& entry : std::as_const(entries))
	{
		if (entry.spkiSha256.isEmpty() == false && entry.pinHost.isEmpty() == false)
		{
			keysByPinHost[entry.pinHost].insert(entry.spkiSha256);
			pinHostsByKey[entry.spkiSha256].insert(entry.pinHost);
		}
	}

	for (auto& entry : entries)
	{
		if (entry.spkiSha256.isEmpty() || entry.pinHost.isEmpty())
		{
			continue;
		}

		if (keysByPinHost.value(entry.pinHost).size() > 1)
		{
			entry.state = State::Conflict;
			entry.message = QStringLiteral("several keys for %1").arg(entry.pinHost);
			continue;
		}
		if (pinHostsByKey.value(entry.spkiSha256).size() > 1)
		{
			entry.state = State::Conflict;
			entry.message = QStringLiteral("the same key on several computers (cloned image?)");
			continue;
		}

		entry.state = State::New;
		for (const auto& pin : configuredPins)
		{
			if (pin.host == entry.pinHost)
			{
				if (pin.spkiSha256 == entry.spkiSha256)
				{
					entry.state = State::Matches;
					break;
				}
				entry.state = State::Differs;
			}
		}
	}
}



QStringList TlsPinCollector::updatedPinEntries(const QStringList& configuredEntries, const QList<Entry>& acceptedEntries)
{
	QStringList acceptedHosts;
	for (const auto& entry : acceptedEntries)
	{
		acceptedHosts.append(entry.pinHost);
	}

	QStringList result;
	for (const auto& configuredEntry : configuredEntries)
	{
		const auto pin = TlsClientPolicy::parsePinEntry(configuredEntry);
		// keep everything else unchanged, also entries that can't be parsed
		if (pin.has_value() == false || acceptedHosts.contains(pin->host) == false)
		{
			result.append(configuredEntry);
		}
	}

	for (const auto& entry : acceptedEntries)
	{
		result.append(entry.pinEntry());
	}

	return result;
}



QString TlsPinCollector::stateName(State state)
{
	switch (state)
	{
	case State::New: return QStringLiteral("new");
	case State::Matches: return QStringLiteral("matches pin");
	case State::Differs: return QStringLiteral("differs from pin");
	case State::Conflict: return QStringLiteral("conflict");
	case State::NoTls: return QStringLiteral("no TLS");
	case State::Unreachable: return QStringLiteral("unreachable");
	}
	return {};
}



QString TlsPinCollector::kindName(CertificateKind kind)
{
	switch (kind)
	{
	case CertificateKind::Unknown: return {};
	case CertificateKind::SelfSigned: return QStringLiteral("self-signed");
	case CertificateKind::CaIssued: return QStringLiteral("CA-issued");
	}
	return {};
}
