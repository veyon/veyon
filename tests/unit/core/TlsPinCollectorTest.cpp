// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QTcpServer>
#include <QThread>
#include <QtTest>

#include "TlsSniffingServer.h"
#include "TlsTestHostCredentials.h"
#include "VeyonCore.h"
#include "pki/TlsPinCollector.h"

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

	static TlsPinCollector::Entry probe(const QString& host, quint16 port, bool addressIsAuthoritative = true)
	{
		TlsPinCollector::Entry entry{};
		std::unique_ptr<QThread> thread(QThread::create([&]() {
			entry = TlsPinCollector::probe(host, port, addressIsAuthoritative, 5000);
		}));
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

		// scanned address: the pin is bound to the certificate's name (05-tls.md §5.7)
		entry = probe(QStringLiteral("127.0.0.1"), tlsServer.serverPort(), false);
		QCOMPARE(entry.pinHost, QStringLiteral("pc01.school.example"));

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

	void classify()
	{
		const auto keyA = QByteArray(32, 'a');
		const auto keyB = QByteArray(32, 'b');
		const auto keyC = QByteArray(32, 'c');

		QList<TlsPinCollector::Entry> entries{entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc02"), keyB),
											  entry(QStringLiteral("pc03"), keyC)};
		TlsPinCollector::classify(entries, {TlsPin{QStringLiteral("pc01"), keyA}, TlsPin{QStringLiteral("pc02"), keyC}});
		QCOMPARE(entries.at(0).state, State::Matches);
		QCOMPARE(entries.at(1).state, State::Differs);
		QCOMPARE(entries.at(2).state, State::New);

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
	}

	void updatedPinEntries()
	{
		const auto keyA = QByteArray(32, 'a');
		const auto keyB = QByteArray(32, 'b');
		const auto oldEntry = entry(QStringLiteral("pc01"), keyB).pinEntry();
		const QStringList configured{oldEntry, QStringLiteral("pc02=sha256:") + QString::fromLatin1(keyA.toHex()),
									 QStringLiteral("garbage")};

		const auto updated = TlsPinCollector::updatedPinEntries(
			configured, {entry(QStringLiteral("pc01"), keyA), entry(QStringLiteral("pc09"), keyB)});
		QCOMPARE(updated, (QStringList{configured.at(1), QStringLiteral("garbage"), entry(QStringLiteral("pc01"), keyA).pinEntry(), entry(QStringLiteral("pc09"), keyB).pinEntry()}));
	}
};


QTEST_GUILESS_MAIN(TlsPinCollectorTest)
#include "TlsPinCollectorTest.moc"
