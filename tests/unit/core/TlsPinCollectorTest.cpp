// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QTcpServer>
#include <QThread>
#include <QtTest>

#include "TestNetworkProxy.h"
#include "TlsSniffingServer.h"
#include "TlsTestHostCredentials.h"
#include "VeyonCore.h"
#include "pki/TlsEphemeralCredentials.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TlsPinCollector.h"

#include <atomic>
#include <functional>
#include <memory>

// collecting pins for `veyon-cli tls pins collect` (05-tls.md §5.5): probing real listeners,
// classification against configured pins and conflicts, and the resulting configuration entries
class TlsPinCollectorTest : public QObject
{
	Q_OBJECT
private:
	using State = TlsPinCollector::State;

	QDateTime m_now;
	Veyon::Crypto::PrivateKey m_key;
	Veyon::Crypto::Certificate m_certificate;
	std::optional<TlsHostCredentials> m_credentials;

	static TlsPinCollector::Entry probe(const QString& host, quint16 port)
	{
		TlsPinCollector::Entry entry{};
		std::unique_ptr<QThread> thread(QThread::create([&]() { entry = TlsPinCollector::probe(host, port, 5000); }));
		thread->start();
		while (thread->isFinished() == false)
		{
			QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
		}
		thread->wait();
		return entry;
	}

	static TlsPinCollector::Entry entry(const QString& pinHost, const QByteArray& key)
	{
		TlsPinCollector::Entry entry{pinHost};
		// a distinct address per computer unless a test sets one
		entry.peerAddress = pinHost;
		entry.pinHost = pinHost;
		entry.spkiSha256 = key;
		entry.state = State::New;
		return entry;
	}

private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("TlsPinCollectorTest"),
					  VeyonCore::minimalInitialization());

		m_now = QDateTime::currentDateTimeUtc();
		m_key = TlsTestHostCredentials::generateKey();
		// self-signed, DNS:pc01.school.example and IP:127.0.0.1
		m_certificate = TlsTestHostCredentials::createCertificate(m_key, m_now);
		m_credentials = TlsHostCredentials::fromEncoded(TlsTestHostCredentials::encode(m_key, {m_certificate}), m_now);
	}

	void probeListeners()
	{
		if (VeyonCore::isTlsAvailable() == false || m_credentials.has_value() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional, &*m_credentials);
		policy.sniffTimeoutMs = 100;
		TlsSniffingServer tlsServer(policy, ConnectionLimiter::Config{64, 64, 1, 0}, 30000);
		QVERIFY(tlsServer.listen(QHostAddress::LocalHost));

		auto entry = probe(QStringLiteral("127.0.0.1"), tlsServer.serverPort());
		QCOMPARE(entry.state, State::New);
		QCOMPARE(entry.spkiSha256, m_certificate.spkiSha256());
		QCOMPARE(entry.kind, TlsPinCollector::CertificateKind::SelfSigned);
		QCOMPARE(entry.pinHost, QStringLiteral("127.0.0.1"));
		QCOMPARE(entry.pinEntry(), QStringLiteral("127.0.0.1=sha256:") + QString::fromLatin1(m_certificate.spkiSha256().toHex()));

		QCOMPARE(entry.peerAddress, QStringLiteral("127.0.0.1"));
		QCOMPARE(entry.certificateNames, QStringList{QStringLiteral("pc01.school.example")});

		// scanned address (05-tls.md §5.7): bound to the name the administrator gave, which the
		// certificate has to contain
		auto scanned = entry;
		TlsPinCollector::bindToCertificateName(scanned, QStringLiteral("PC01.school.example"), QStringLiteral("dhcp-77"));
		QCOMPARE(scanned.pinHost, QStringLiteral("pc01.school.example"));
		QCOMPARE(scanned.directoryName, QStringLiteral("dhcp-77"));
		QCOMPARE(scanned.state, State::New);
		QVERIFY(scanned.acceptable);

		scanned = entry;
		TlsPinCollector::bindToCertificateName(scanned, QStringLiteral("pc02.school.example"), {});
		QCOMPARE(scanned.state, State::Conflict);

		// a member of a whole location: shown with the certificate's name, never pinned
		scanned = entry;
		TlsPinCollector::bindToCertificateName(scanned, {}, QStringLiteral("dhcp-77"));
		QCOMPARE(scanned.pinHost, QStringLiteral("pc01.school.example"));
		QVERIFY(scanned.acceptable == false);

		// a server without host key: its ephemeral key changes with every start and is never pinned
		const auto ephemeral = TlsEphemeralCredentials::generateHostKey();
		QVERIFY(ephemeral.has_value());
		auto ephemeralPolicy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional, &ephemeral->credentials);
		ephemeralPolicy.sniffTimeoutMs = 100;
		TlsSniffingServer ephemeralServer(ephemeralPolicy, ConnectionLimiter::Config{64, 64, 1, 0}, 30000);
		QVERIFY(ephemeralServer.listen(QHostAddress::LocalHost));
		entry = probe(QStringLiteral("127.0.0.1"), ephemeralServer.serverPort());
		QCOMPARE(entry.state, State::Unusable);
		QCOMPARE(entry.message, QStringLiteral("temporary key (the computer has no host key)"));
		QCOMPARE(entry.kind, TlsPinCollector::CertificateKind::Ephemeral);
		auto ephemeralEntries = QList<TlsPinCollector::Entry>{entry};
		TlsPinCollector::classify(ephemeralEntries, {});
		QCOMPARE(ephemeralEntries.constFirst().state, State::Unusable);
		// a key is pinned for it: still never pinned, but the admin learns that the master refuses it
		TlsPinCollector::classify(ephemeralEntries, {TlsPin{QStringLiteral("127.0.0.1"), QByteArray(32, 'k')}});
		QCOMPARE(ephemeralEntries.constFirst().state, State::Unusable);
		QVERIFY(ephemeralEntries.constFirst().message.contains(QLatin1String("a key is pinned for 127.0.0.1")));

		// Veyon 4.11
		QTcpServer plainServer;
		QVERIFY(plainServer.listen(QHostAddress::LocalHost));
		connect(&plainServer, &QTcpServer::newConnection, &plainServer, [&plainServer]() {
			plainServer.nextPendingConnection()->write("RFB 003.008\n");
		});
		entry = probe(QStringLiteral("127.0.0.1"), plainServer.serverPort());
		QCOMPARE(entry.state, State::NoTls);
		QVERIFY(entry.spkiSha256.isEmpty());

		const auto closedPort = plainServer.serverPort();
		plainServer.close();
		entry = probe(QStringLiteral("127.0.0.1"), closedPort);
		QCOMPARE(entry.state, State::Unreachable);
	}

	// the computer itself is probed, never a proxy (05-tls.md §4): the peer address is compared with
	// the other computers' ones
	void probeWithoutProxy()
	{
		if (VeyonCore::isTlsAvailable() == false || m_credentials.has_value() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}
		const auto address = TestNetworkProxy::nonLoopbackAddress();
		if (address.isNull())
		{
			QSKIP("no non-loopback address on this computer");
		}

		auto policy = TlsTestHostCredentials::policy(VeyonCore::TlsServerMode::Optional, &*m_credentials);
		policy.sniffTimeoutMs = 100;
		TlsSniffingServer tlsServer(policy, ConnectionLimiter::Config{64, 64, 1, 0}, 30000);
		QVERIFY(tlsServer.listen(address));

		const TestNetworkProxy::DeadApplicationProxy deadProxy;

		const auto entry = probe(address.toString(), tlsServer.serverPort());
		QCOMPARE(entry.state, State::New);
		QCOMPARE(entry.spkiSha256, m_certificate.spkiSha256());
		QCOMPARE(entry.peerAddress, TlsPeerVerifier::normalizedHost(address.toString()));
	}

	// certificates TlsPeerVerifier never accepts by pin are not offered for pinning
	// closing the collect dialog cancels running probes instead of waiting for their timeout (A13)
	void probeIsCancelled()
	{
		// accepts the connection, but never answers the TLS handshake
		QTcpServer silentServer;
		QVERIFY(silentServer.listen(QHostAddress::LocalHost));
		const auto port = silentServer.serverPort();

		std::atomic_bool cancelled{false};
		TlsPinCollector::Entry entry{};
		QElapsedTimer timer;
		timer.start();
		std::unique_ptr<QThread> thread(QThread::create([&]() {
			entry = TlsPinCollector::probe(QStringLiteral("127.0.0.1"), port, 10000, &cancelled);
		}));
		thread->start();
		QTest::qWait(300);
		QVERIFY(thread->isFinished() == false);
		cancelled = true;
		QVERIFY(thread->wait(2000));
		QVERIFY2(timer.elapsed() < 2500, QByteArray::number(timer.elapsed()).constData());
		QCOMPARE(entry.state, State::Unreachable);
		QCOMPARE(entry.message, QStringLiteral("cancelled"));
		QVERIFY(entry.spkiSha256.isEmpty());
	}

	void probeUnusableCertificate()
	{
		if (VeyonCore::isTlsAvailable() == false)
		{
			QSKIP("TLS (OpenSSL backend) not available");
		}

		const auto caCertificate = PkiTestCertificates::createCa(m_key, QStringLiteral("pc01.school.example"), m_now);
		const auto keyDer = m_key.toPkcs8Der();
		QVERIFY(keyDer.has_value());
		TlsServerPolicy policy;
		policy.mode = VeyonCore::TlsServerMode::Optional;
		policy.sniffTimeoutMs = 100;
		policy.certificateChain = {caCertificate.toQSslCertificate()};
		policy.privateKey = QSslKey(keyDer->toUnprotectedByteArray(), QSsl::Ec, QSsl::Der);
		QVERIFY(policy.hasCredentials());
		TlsSniffingServer tlsServer(policy, ConnectionLimiter::Config{64, 64, 1, 0}, 30000);
		QVERIFY(tlsServer.listen(QHostAddress::LocalHost));

		const auto entry = probe(QStringLiteral("127.0.0.1"), tlsServer.serverPort());
		QCOMPARE(entry.state, State::Unusable);
		QList<TlsPinCollector::Entry> entries{entry};
		TlsPinCollector::classify(entries, {});
		QCOMPARE(entries.first().state, State::Unusable);
	}

	void classify()
	{
		const auto keyA = QByteArray(32, 'a');
		const auto keyB = QByteArray(32, 'b');
		const auto keyC = QByteArray(32, 'c');

		QList<TlsPinCollector::Entry> entries{entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc02"), keyB),
											  entry(QStringLiteral("pc03"), keyC)};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("pc01"), keyA}, TlsPin{QStringLiteral("pc02"), QByteArray(32, 'd')}});
		QCOMPARE(entries.at(0).state, State::Matches);
		QCOMPARE(entries.at(1).state, State::Differs);
		QCOMPARE(entries.at(2).state, State::New);

		// pc03 presents the key pinned for pc02
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("pc02"), keyC}});
		QCOMPARE(entries.at(2).state, State::Conflict);

		// cloned image: the same key on two computers
		entries = {entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc02"), keyA), entry(QStringLiteral("pc03"), keyC)};
		TlsPinCollector::classify(entries, {});
		QCOMPARE(entries.at(0).state, State::Conflict);
		QCOMPARE(entries.at(1).state, State::Conflict);
		QCOMPARE(entries.at(2).state, State::New);

		// the same name with two keys (e.g. scanned addresses presenting the same certificate name)
		entries = {entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc01"), keyB)};
		TlsPinCollector::classify(entries, {});
		QCOMPARE(entries.at(0).state, State::Conflict);
		QCOMPARE(entries.at(1).state, State::Conflict);

		// one computer given by address and by name is no conflict
		auto byAddress = entry(QStringLiteral("192.0.2.10"), keyA);
		byAddress.peerAddress = QStringLiteral("192.0.2.10");
		auto byName = entry(QStringLiteral("pc01"), keyA);
		byName.peerAddress = QStringLiteral("192.0.2.10");
		entries = {byAddress, byName};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("192.0.2.10"), keyA}});
		QCOMPARE(entries.at(0).state, State::Matches);
		QCOMPARE(entries.at(1).state, State::New);

		// a cloned key already pinned for another address
		auto clone = entry(QStringLiteral("pc05"), keyA);
		clone.peerAddress = QStringLiteral("192.0.2.15");
		entries = {clone};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("192.0.2.12"), keyA}});
		QCOMPARE(entries.at(0).state, State::Conflict);

		// ... or for a computer probed in this run at another address
		auto pc02 = entry(QStringLiteral("pc02"), keyB);
		pc02.peerAddress = QStringLiteral("192.0.2.12");
		entries = {clone, pc02};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("pc02"), keyA}});
		QCOMPARE(entries.at(0).state, State::Conflict);
		QCOMPARE(entries.at(1).state, State::Differs);

		// a name pin of a computer that wasn't probed says nothing about this one
		entries = {clone};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("pc02"), keyA}});
		QCOMPARE(entries.at(0).state, State::New);

		// pc1=X configured, pc1 collected again together with its address and another name of it, in
		// any order: Matches, and no conflicts
		auto pc1 = entry(QStringLiteral("pc1"), keyA);
		pc1.peerAddress = QStringLiteral("10.0.0.5");
		auto pc1Address = entry(QStringLiteral("10.0.0.5"), keyA);
		pc1Address.peerAddress = QStringLiteral("10.0.0.5");
		auto pc1Fqdn = entry(QStringLiteral("pc1.example.com"), keyA);
		pc1Fqdn.peerAddress = QStringLiteral("10.0.0.5");
		for (const auto& order : {QList<TlsPinCollector::Entry>{pc1, pc1Address, pc1Fqdn},
								  QList<TlsPinCollector::Entry>{pc1Fqdn, pc1Address, pc1}})
		{
			entries = order;
			const QList<TlsPin> pins{TlsPin{QStringLiteral("pc1"), keyA}};
			TlsPinCollector::classify(entries, pins);
			for (const auto& classified : std::as_const(entries))
			{
				QCOMPARE(classified.state, classified.pinHost == QLatin1String("pc1") ? State::Matches : State::New);
			}
			// and with the address pinned as well, also in reversed pin order
			entries = order;
			TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("10.0.0.5"), keyA}, TlsPin{QStringLiteral("pc1"), keyA}});
			for (const auto& classified : std::as_const(entries))
			{
				QCOMPARE(classified.state, classified.pinHost == QLatin1String("pc1.example.com") ? State::New : State::Matches);
			}
		}

		// unusable certificates stay so
		auto unusable = entry(QStringLiteral("pc06"), keyC);
		unusable.state = State::Unusable;
		entries = {unusable};
		TlsPinCollector::classify(entries, {});
		QCOMPARE(entries.at(0).state, State::Unusable);
	}

	// `tls pins collect Room1 pc1` and `tls pins collect pc1 Room1`: the explicitly named scanned pc1
	// (at 10.0.0.7, also a member of Room1) keeps its expected name and stays acceptable
	void uniqueTargets()
	{
		const TlsPinCollector::Target locationMember{QStringLiteral("10.0.0.7"), false, {}, QStringLiteral("dhcp-7"), false};
		const TlsPinCollector::Target otherMember{QStringLiteral("10.0.0.8"), false, {}, QStringLiteral("dhcp-8"), false};
		const TlsPinCollector::Target explicitTarget{QStringLiteral("10.0.0.7"), false, QStringLiteral("pc1"), QStringLiteral("dhcp-7")};

		for (const auto& targets : {QList<TlsPinCollector::Target>{locationMember, otherMember, explicitTarget},
									QList<TlsPinCollector::Target>{explicitTarget, locationMember, otherMember}})
		{
			const auto unique = TlsPinCollector::uniqueTargets(targets);
			QCOMPARE(unique.size(), 2);
			const auto pc1 = std::find_if(unique.cbegin(), unique.cend(), [](const TlsPinCollector::Target& target) {
				return target.host == QLatin1String("10.0.0.7");
			});
			QVERIFY(pc1 != unique.cend());
			QCOMPARE(pc1->expectedName, QStringLiteral("pc1"));
			QVERIFY(pc1->explicitlyListed);
		}

		// the same computer in two locations is probed once
		QCOMPARE(TlsPinCollector::uniqueTargets({locationMember, locationMember}).size(), 1);

		// names that don't normalise are kept apart and reported by probe()
		const TlsPinCollector::Target invalidA{QStringLiteral("pc 1")};
		const TlsPinCollector::Target invalidB{QStringLiteral("pc\x1b[2J")};
		QCOMPARE(TlsPinCollector::uniqueTargets({invalidA, invalidB, otherMember}).size(), 3);
		QCOMPARE(TlsPinCollector::uniqueTargets({invalidA, invalidA}).size(), 1);
		const auto entry = TlsPinCollector::probe(invalidB.host, 1, 1000);
		QCOMPARE(entry.state, State::Unreachable);
		QCOMPARE(entry.message, QStringLiteral("invalid host name"));
	}

	// strings from the directory or the network are printed without control characters
	void printable()
	{
		QCOMPARE(TlsPinCollector::printable(QStringLiteral("pc01.school.example")), QStringLiteral("pc01.school.example"));
		QCOMPARE(TlsPinCollector::printable(QStringLiteral("dhcp\x1b[2K\rpc99\n\t")), QStringLiteral("dhcp?[2K?pc99??"));
		QCOMPARE(TlsPinCollector::printable(QStringLiteral("Räume")), QStringLiteral("Räume"));
	}

	void updatedPinEntries()
	{
		const auto keyA = QByteArray(32, 'a');
		const auto keyB = QByteArray(32, 'b');
		// --accept-changed replaces every pin of the host
		const auto oldEntry = entry(QStringLiteral("pc01"), keyB).pinEntry();
		const QStringList configured{oldEntry, QStringLiteral("pc02=sha256:") + QString::fromLatin1(keyA.toHex()),
									 QStringLiteral("garbage"), QStringLiteral("PC01=sha256:") + QString::fromLatin1(QByteArray(32, 'c').toHex())};

		const auto updated = TlsPinCollector::updatedPinEntries(
			configured, {entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc09"), keyB)});
		QCOMPARE(updated, (QStringList{configured.at(1), QStringLiteral("garbage"), entry(QStringLiteral("pc01"), keyA).pinEntry(), entry(QStringLiteral("pc09"), keyB).pinEntry()}));

		// one computer accepted twice (location member and network range): one entry
		const auto twice = TlsPinCollector::updatedPinEntries({}, {entry(QStringLiteral("pc09"), keyB), entry(QStringLiteral("pc09"), keyB)});
		QCOMPARE(twice, QStringList{entry(QStringLiteral("pc09"), keyB).pinEntry()});
	}
};


QTEST_GUILESS_MAIN(TlsPinCollectorTest)
#include "TlsPinCollectorTest.moc"
