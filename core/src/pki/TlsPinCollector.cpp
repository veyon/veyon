// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDeadlineTimer>
#include <QEventLoop>
#include <QHash>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSet>
#include <QSslSocket>
#include <QTimer>

#include "Certificate.h"
#include "TlsEphemeralCredentials.h"
#include "TlsPeerVerifier.h"
#include "TlsPinCollector.h"
#include "VncClientTransport.h"

#include <algorithm>


QString TlsPinCollector::Entry::fingerprint() const
{
	return QStringLiteral("sha256:") + QString::fromLatin1(spkiSha256.toHex());
}



QString TlsPinCollector::Entry::pinEntry() const
{
	return pinHost + QLatin1Char('=') + fingerprint();
}



QList<TlsPinCollector::Target> TlsPinCollector::uniqueTargets(const QList<Target>& targets)
{
	QList<Target> result;
	QStringList addresses;
	for (const auto& target : targets)
	{
		// distinct invalid names must not collapse into one empty key
		const auto normalizedHost = TlsPeerVerifier::normalizedHost(target.host);
		const auto address = normalizedHost.isEmpty() ? target.host : normalizedHost;
		const auto index = addresses.indexOf(address);
		if (index < 0)
		{
			addresses.append(address);
			result.append(target);
		}
		else if (target.explicitlyListed && result.at(index).explicitlyListed == false)
		{
			result[index] = target;
		}
	}
	return result;
}



TlsPinCollector::Entry TlsPinCollector::probe(const QString& host, int port, int timeout,
											  const std::atomic_bool* cancelled)
{
	Entry entry{host};

	if (TlsPeerVerifier::normalizedHost(host).isEmpty())
	{
		entry.message = tr("invalid host name");
		return entry;
	}

	QSslSocket socket;
	// the computer itself, never a proxy (its address is compared with the other computers' ones)
	socket.setProxy(QNetworkProxy::NoProxy);
	auto configuration = socket.sslConfiguration();
	configuration.setProtocol(QSsl::TlsV1_3OrLater);
	// the key is recorded, not trusted: the administrator decides
	configuration.setPeerVerifyMode(QSslSocket::VerifyNone);
	configuration.setCaCertificates({});
	socket.setSslConfiguration(configuration);

	// like VncClientTransport: "localhost" is not resolved
	// waits until the condition holds, the socket fails, the timeout expires or the probe is cancelled
	// (waitForConnected() can't be called in steps: it resets the socket on its timeout)
	const auto waitUntil = [&](const auto& condition) {
		if (condition() == false)
		{
			QEventLoop loop;
			const QDeadlineTimer deadline(timeout);
			QTimer step;
			step.setInterval(CancelCheckInterval);
			QObject::connect(&step, &QTimer::timeout, &loop, [&]() {
				if (condition() || deadline.hasExpired() || (cancelled && *cancelled))
				{
					loop.quit();
				}
			});
			QObject::connect(&socket, &QAbstractSocket::connected, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QSslSocket::encrypted, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QAbstractSocket::disconnected, &loop, &QEventLoop::quit);
			QObject::connect(&socket, &QAbstractSocket::errorOccurred, &loop, &QEventLoop::quit);
			step.start();
			loop.exec();
		}
		return condition();
	};
	const auto failureMessage = [&]() {
		if (cancelled && *cancelled)
		{
			return tr("cancelled");
		}
		return socket.error() == QAbstractSocket::UnknownSocketError ? tr("Socket operation timed out")
																	  : socket.errorString();
	};

	socket.connectToHost(VncClientTransport::isLocalHostName(host) ? QHostAddress(QHostAddress::LocalHost).toString() : host,
						 quint16(port));
	if (waitUntil([&]() { return socket.state() == QAbstractSocket::ConnectedState; }) == false)
	{
		entry.message = failureMessage();
		return entry;
	}
	entry.peerAddress = TlsPeerVerifier::normalizedHost(socket.peerAddress().toString());

	// a plain-only server sends its banner first (05-tls.md §4.6)
	(void)socket.waitForReadyRead(0);
	if (socket.peek(4) == "RFB ")
	{
		entry.state = State::NoTls;
		return entry;
	}

	socket.startClientEncryption();
	if (waitUntil([&]() { return socket.isEncrypted(); }) == false)
	{
		entry.message = failureMessage();
		entry.state = VncClientTransport::isNonTlsPeerError(entry.message) ? State::NoTls : State::Unreachable;
		return entry;
	}

	const auto certificate = Veyon::Crypto::Certificate::fromDer(socket.peerCertificate().toDer());
	socket.abort();
	if (certificate.has_value() == false)
	{
		entry.message = tr("invalid peer certificate");
		return entry;
	}

	entry.spkiSha256 = certificate->spkiSha256();
	entry.kind = certificate->isSelfSigned() ? CertificateKind::SelfSigned : CertificateKind::CaIssued;
	for (const auto& dnsName : certificate->dnsNames())
	{
		const auto name = TlsPeerVerifier::normalizedHost(dnsName);
		if (name.isEmpty() == false && QHostAddress(name).isNull() && entry.certificateNames.contains(name) == false)
		{
			entry.certificateNames.append(name);
		}
	}

	entry.pinHost = TlsPeerVerifier::normalizedHost(host);
	entry.state = State::New;

	// changes with every start of the server and proves nothing (05-tls.md §5.5)
	if (TlsEphemeralCredentials::isEphemeralHostCertificate(*certificate))
	{
		entry.kind = CertificateKind::Ephemeral;
		entry.state = State::Unusable;
		entry.message = tr("temporary key (the computer has no host key)");
	}
	// TlsPeerVerifier never accepts such a certificate by pin
	else if (certificate->isCa() || certificate->hasUnsupportedCriticalExtension())
	{
		entry.state = State::Unusable;
		entry.message = certificate->isCa() ? tr("CA certificate") : tr("unsupported critical extension");
	}
	else if (entry.pinHost.isEmpty())
	{
		entry.state = State::Conflict;
		entry.message = tr("no name to bind the pin to");
	}

	return entry;
}



void TlsPinCollector::bindToCertificateName(Entry& entry, const QString& expectedName, const QString& directoryName)
{
	entry.directoryName = directoryName;
	if (entry.spkiSha256.isEmpty() || entry.state == State::Unusable)
	{
		return;
	}

	const auto name = TlsPeerVerifier::normalizedHost(expectedName);
	if (name.isEmpty() || QHostAddress(name).isNull() == false)
	{
		// pins for such hosts are bound to certificate names, never to scanned addresses
		entry.pinHost = entry.certificateNames.value(0);
		entry.acceptable = false;
		entry.message = tr("give the computer name explicitly to pin it");
		return;
	}

	entry.pinHost = name;
	if (entry.certificateNames.contains(name) == false)
	{
		entry.state = State::Conflict;
		entry.message = tr("certificate is not issued for %1").arg(name);
	}
}



void TlsPinCollector::classify(QList<Entry>& entries, const QList<TlsPin>& configuredPins)
{
	QHash<QString, QSet<QByteArray>> keysByPinHost;
	// one computer may be given by address and by name: the same key at the same address is no conflict
	QHash<QByteArray, QSet<QString>> addressesByKey;
	// the addresses each name or address of this run was reached at
	QHash<QString, QSet<QString>> probedAddresses;
	for (const auto& entry : std::as_const(entries))
	{
		if (entry.spkiSha256.isEmpty() == false && entry.pinHost.isEmpty() == false)
		{
			keysByPinHost[entry.pinHost].insert(entry.spkiSha256);
			addressesByKey[entry.spkiSha256].insert(entry.peerAddress.isEmpty() ? entry.pinHost : entry.peerAddress);
		}
		if (entry.peerAddress.isEmpty() == false)
		{
			probedAddresses[TlsPeerVerifier::normalizedHost(entry.host)].insert(entry.peerAddress);
			if (entry.pinHost.isEmpty() == false)
			{
				probedAddresses[entry.pinHost].insert(entry.peerAddress);
			}
		}
	}

	for (auto& entry : entries)
	{
		// a temporary key where a key is pinned: Veyon Master refuses it, which matters more (review H6)
		if (entry.kind == CertificateKind::Ephemeral && entry.pinHost.isEmpty() == false &&
			std::any_of(configuredPins.cbegin(), configuredPins.cend(),
						[&entry](const TlsPin& pin) { return pin.host == entry.pinHost; }))
		{
			entry.message = tr("temporary key, but a key is pinned for %1 (host key lost, or another computer "
							   "answers) - refused by Veyon Master")
								.arg(entry.pinHost);
		}

		if (entry.spkiSha256.isEmpty() || entry.pinHost.isEmpty() ||
			entry.state == State::Conflict || entry.state == State::Unusable)
		{
			continue;
		}

		if (keysByPinHost.value(entry.pinHost).size() > 1)
		{
			entry.state = State::Conflict;
			entry.message = tr("several keys for %1").arg(entry.pinHost);
			continue;
		}
		if (addressesByKey.value(entry.spkiSha256).size() > 1)
		{
			entry.state = State::Conflict;
			entry.message = tr("the same key on several computers (cloned image?)");
			continue;
		}

		// 1. the pins of this computer's own pin host
		auto hasOwnPin = false;
		auto ownPinMatches = false;
		for (const auto& pin : configuredPins)
		{
			if (pin.host == entry.pinHost)
			{
				hasOwnPin = true;
				ownPinMatches = ownPinMatches || pin.spkiSha256 == entry.spkiSha256;
			}
		}
		entry.state = ownPinMatches ? State::Matches : (hasOwnPin ? State::Differs : State::New);

		// 2. the same key pinned for a demonstrably different computer (e.g. a cloned image): an address
		// other than this one, or a host probed in this run at another address; pins of names that
		// weren't probed may well be this computer and say nothing
		for (const auto& pin : configuredPins)
		{
			if (pin.spkiSha256 != entry.spkiSha256 || pin.host.isEmpty() || pin.host == entry.pinHost)
			{
				continue;
			}
			const auto pinHostIsAddress = QHostAddress(pin.host).isNull() == false;
			const auto otherAddresses = probedAddresses.value(pin.host);
			if ((pinHostIsAddress && pin.host != entry.peerAddress) ||
				(otherAddresses.isEmpty() == false && otherAddresses.contains(entry.peerAddress) == false))
			{
				entry.state = State::Conflict;
				entry.message = tr("the key is already pinned for %1").arg(pin.host);
				break;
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
		// one computer may be accepted twice, e.g. as a location member and by a network range
		if (result.contains(entry.pinEntry()) == false)
		{
			result.append(entry.pinEntry());
		}
	}

	return result;
}



QString TlsPinCollector::printable(const QString& text)
{
	QString result = text;
	for (auto& character : result)
	{
		if (character.isPrint() == false)
		{
			character = QLatin1Char('?');
		}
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
	case State::Unusable: return QStringLiteral("unusable");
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
	case CertificateKind::Ephemeral: return QStringLiteral("ephemeral");
	}
	return {};
}
