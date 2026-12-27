// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// `veyon-cli tls` commands of the authority plugin (06-pki.md §12, 09-ui.md §8): arguments, exit
// codes, privilege and CA host checks, and the effects on the PKI state and the configuration;
// the PKI itself is tested in PkiAuthorityTest

#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

#include "MemorySecretStorage.h"
#include "PkiAuthorityPlugin.h"
#include "SecretStore.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TrustBundle.h"

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SecureBuffer;
using RunResult = CommandLinePluginInterface::RunResult;

static constexpr auto Passphrase = "correct horse battery staple";
static constexpr auto EnrollmentUrl = "https://ca.school.example:11443";

class UnavailableSecretStorage : public MemorySecretStorage
{
public:
	bool isAvailable() override
	{
		return false;
	}
};

class PkiAuthorityCommandsTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QTemporaryDir m_directory;
	QDateTime m_now;
	int m_configurationWrites = 0;
	QList<QStringList> m_revokedSerialsWrites;
	bool m_writable = true;
	bool m_failConfigurationWrites = false;
	bool m_failConfigurationApply = false;

	std::unique_ptr<PkiAuthorityPlugin> plugin()
	{
		auto plugin = std::make_unique<PkiAuthorityPlugin>([this]() { return m_now; });
		auto& operations = plugin->operations();
		operations.setConfigurationWriter([this](QString& errorString) {
			if (m_failConfigurationWrites)
			{
				errorString = QStringLiteral("not writable");
				return PkiAuthorityOperations::WriteResult::Failed;
			}
			if (m_failConfigurationApply)
			{
				errorString = QStringLiteral("firewall");
				return PkiAuthorityOperations::WriteResult::SavedNotApplied;
			}
			++m_configurationWrites;
			return PkiAuthorityOperations::WriteResult::Written;
		});
		operations.setRevokedSerialsWriter([this](const QStringList& serials, QString&) {
			m_revokedSerialsWrites.append(serials);
			return PkiAuthorityOperations::WriteResult::Written;
		});
		operations.setRevokedSerialsReader([this]() {
			return std::optional<QStringList>(m_revokedSerialsWrites.isEmpty() ? QStringList{} : m_revokedSerialsWrites.constLast());
		});
		operations.setConfigurationWritableCheck([this]() { return m_writable; });
		plugin->setPassphraseReader([](const QString&, bool) {
			return std::optional<SecureBuffer>(SecureBuffer::fromByteArray(QByteArray(Passphrase)));
		});
		return plugin;
	}

	QString path(const QString& fileName) const
	{
		return m_directory.filePath(fileName);
	}

	void createCa(PkiAuthorityPlugin& authority)
	{
		QCOMPARE(authority.handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("Test School"),
									  QStringLiteral("--backup"), path(QStringLiteral("ca-backup.json")),
									  QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
				 RunResult::Successful);
	}

	void addPendingRequest(PkiAuthorityPlugin& authority, const QString& name)
	{
		const auto key = PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
		QVERIFY(key.has_value());
		const auto csr = CertificateRequest::create(*key, name);
		QVERIFY(csr.has_value());

		PkiRequest request;
		request.idHash = QString::fromLatin1(QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256).toHex());
		request.hostname = name;
		request.dnsNames = QStringList{name};
		request.sourceAddress = QStringLiteral("10.0.0.9");
		request.csr = csr->toPem();
		request.spki = QString::fromLatin1(csr->publicKey().spkiSha256().toHex());
		request.createdAt = m_now.toSecsSinceEpoch();
		request.stateChangedAt = request.createdAt;
		QVERIFY(authority.operations().authority().updateRequestStore(
			[&request](PkiRequestStore& store) { return store.addRequest(request).has_value(); }));
	}

private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("PkiAuthorityCommandsTest"),
					  VeyonCore::minimalInitialization());
		QVERIFY(m_directory.isValid());
	}

	void init()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		m_storage.m_secrets.clear();
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);
		m_now = QDateTime::fromString(QStringLiteral("2027-03-01T08:00:00Z"), Qt::ISODate);
		m_configurationWrites = 0;
		m_revokedSerialsWrites.clear();
		m_writable = true;
		m_failConfigurationWrites = false;
		m_failConfigurationApply = false;

		// defaults only, never saved; no TLS listener, so no local certificate is issued
		VeyonCore::config().clear();
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
	}

	void cleanupTestCase()
	{
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// 09-ui.md §8
	void exitCodes()
	{
		const auto authority = plugin();
		QCOMPARE(authority->exitCode(RunResult::Successful), 0);
		QCOMPARE(authority->exitCode(RunResult::NoResult), 0);
		QCOMPARE(authority->exitCode(RunResult::Failed), 1);
		QCOMPARE(authority->exitCode(RunResult::InvalidArguments), 2);
		QCOMPARE(authority->exitCode(RunResult::NotEnoughArguments), 2);
		QCOMPARE(authority->exitCode(RunResult::InvalidCommand), 2);
		QCOMPARE(authority->exitCode(RunResult::InsufficientPrivileges), 3);
		QCOMPARE(authority->exitCode(RunResult::NotCaHost), 4);
		QCOMPARE(authority->exitCode(RunResult::Unreachable), 5);

		QVERIFY(authority->isEnabled());
		QVERIFY(authority->commands().contains(QStringLiteral("ca")));
		QVERIFY(authority->commands().contains(QStringLiteral("reset-host")));
		QCOMPARE(authority->commandLineModuleName(), QStringLiteral("tls"));
	}

	void notCaHost()
	{
		const auto authority = plugin();
		QCOMPARE(authority->handle_enrollment({QStringLiteral("status")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_policy({QStringLiteral("show")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_token({QStringLiteral("revoke-all")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_requests({QStringLiteral("list")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_issued({QStringLiteral("list")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_revoke({QStringLiteral("pc01")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_bundle({QStringLiteral("create")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_ca({QStringLiteral("show")}), RunResult::NotCaHost);
		QCOMPARE(authority->handle_ca({QStringLiteral("export-key"), path(QStringLiteral("x.json"))}), RunResult::NotCaHost);
		QVERIFY(authority->issuedHostNames().has_value() == false);
		QVERIFY(authority->localAuthority() == nullptr);
	}

	void insufficientPrivileges()
	{
		UnavailableSecretStorage unavailable;
		SecretStore::setTestBackend(&unavailable, VeyonCore::InitializationFlag::SecretStore);

		const auto authority = plugin();
		QCOMPARE(authority->handle_enrollment({QStringLiteral("status")}), RunResult::InsufficientPrivileges);
		QCOMPARE(authority->exitCode(authority->handle_policy({QStringLiteral("show")})), 3);
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup"), path(QStringLiteral("never.json")),
									   QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
				 RunResult::InsufficientPrivileges);
		QVERIFY(QFile::exists(path(QStringLiteral("never.json"))) == false);

		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);

		// the configuration has to be writable as well
		m_writable = false;
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup"), path(QStringLiteral("never.json")),
									   QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
				 RunResult::InsufficientPrivileges);
		QVERIFY(QFile::exists(path(QStringLiteral("never.json"))) == false);
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(false));
	}

	void invalidArguments()
	{
		const auto authority = plugin();
		QCOMPARE(authority->handle_ca({}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("frobnicate")}), RunResult::InvalidCommand);
		// --backup is mandatory (maintainer decision Q4)
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School")}),
				 RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup"), path(QStringLiteral("b.json")), QStringLiteral("--bogus")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup"), path(QStringLiteral("b.json")),
									   QStringLiteral("--policy"), QStringLiteral("Closed")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("School"),
									   QStringLiteral("--backup"), path(QStringLiteral("b.json")),
									   QStringLiteral("--url"), QStringLiteral("http://ca.school.example")}),
				 RunResult::InvalidArguments);
		QVERIFY(QFile::exists(path(QStringLiteral("b.json"))) == false);

		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--hours"), QStringLiteral("0")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--hours"), QStringLiteral("169")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--hours=abc")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_policy({QStringLiteral("set"), QStringLiteral("Sometimes")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_policy({QStringLiteral("set")}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("x")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1"), QStringLiteral("--ip"),
											 QStringLiteral("not-an-address")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_requests({QStringLiteral("deny"), QStringLiteral("-1")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_issued({QStringLiteral("list"), QStringLiteral("--state"), QStringLiteral("lost")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_reset_host({}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_token({QStringLiteral("revoke")}), RunResult::InvalidCommand);
		QCOMPARE(authority->handle_bundle({QStringLiteral("import")}), RunResult::NotEnoughArguments);
	}

	void createCa()
	{
		const auto authority = plugin();
		createCa(*authority);

		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(true));
		QCOMPARE(m_configurationWrites, 1);
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), QLatin1String(EnrollmentUrl));
		const auto caCertificate = authority->operations().authority().caCertificate();
		QVERIFY(caCertificate.has_value());
		QCOMPARE(VeyonCore::config().tlsCaCertificate(), QString::fromUtf8(caCertificate->toPem()));

		// the backup has been verified before the CA was stored
		const auto state = authority->operations().authority().state();
		QVERIFY(state.has_value());
		QCOMPARE(state->caBackupVerifiedAt, m_now.toSecsSinceEpoch());
		QCOMPARE(state->policy, PkiState::Policy::Auto);
#ifdef Q_OS_UNIX
		struct stat status{};
		QCOMPARE(stat(QFile::encodeName(path(QStringLiteral("ca-backup.json"))).constData(), &status), 0);
		QCOMPARE(status.st_mode & 0077, 0u);
#endif

		// a second CA is refused
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("Other"),
									   QStringLiteral("--backup"), path(QStringLiteral("other.json")),
									   QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
				 RunResult::Failed);
		QVERIFY(QFile::exists(path(QStringLiteral("other.json"))) == false);

		QCOMPARE(authority->handle_ca({QStringLiteral("show")}), RunResult::NoResult);
		QVERIFY(authority->localAuthority() != nullptr);
	}

	// the configuration could not be saved: the same command again completes it (keeps CA and backup)
	void createCaCompletesConfiguration()
	{
		const auto authority = plugin();
		const QStringList arguments{QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("Test School"),
									QStringLiteral("--backup"), path(QStringLiteral("ca-backup.json")),
									QStringLiteral("--url"), QLatin1String(EnrollmentUrl)};
		m_failConfigurationWrites = true;
		QCOMPARE(authority->handle_ca(arguments), RunResult::Failed);
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(true));
		const auto caCertificate = authority->operations().authority().caCertificate();
		QVERIFY(caCertificate.has_value());
		const auto backup = QFileInfo(path(QStringLiteral("ca-backup.json"))).lastModified();

		// a new process: nothing of the configuration has been saved
		VeyonCore::config().setTlsCaCertificate({});
		VeyonCore::config().setTlsEnrollmentUrl({});
		QVERIFY(authority->operations().isCaHostConfigured() == false);

		m_failConfigurationWrites = false;
		QCOMPARE(authority->handle_ca(arguments), RunResult::Successful);
		QCOMPARE(m_configurationWrites, 1);
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), QLatin1String(EnrollmentUrl));
		QCOMPARE(VeyonCore::config().tlsCaCertificate(), QString::fromUtf8(caCertificate->toPem()));
		QCOMPARE(authority->operations().authority().caCertificate(), caCertificate);
		QCOMPARE(QFileInfo(path(QStringLiteral("ca-backup.json"))).lastModified(), backup);
		QVERIFY(authority->operations().isCaHostConfigured());

		// complete now: a further run is refused as before
		QCOMPARE(authority->handle_ca(arguments), RunResult::Failed);

		// the recovery hint follows what failed: not saved (run again) or saved, not applied
		m_failConfigurationWrites = true;
		const auto notSaved = authority->operations().configureCaHost(QLatin1String(EnrollmentUrl));
		QVERIFY(notSaved.isOk() == false && notSaved.saved == false);
		m_failConfigurationWrites = false;
		m_failConfigurationApply = true;
		const auto notApplied = authority->operations().configureCaHost(QLatin1String(EnrollmentUrl));
		QVERIFY(notApplied.isOk() == false && notApplied.saved);
		QVERIFY(PkiAuthorityOperations::configurationRecoveryHint(notSaved, QStringLiteral("cmd")).contains(QStringLiteral("\"cmd\"")));
		QVERIFY(PkiAuthorityOperations::configurationRecoveryHint(notApplied, QStringLiteral("cmd")).contains(QStringLiteral("cmd")) == false);
	}

	void createCaWithApprovePolicy()
	{
		const auto authority = plugin();
		QCOMPARE(authority->handle_ca({QStringLiteral("create"), QStringLiteral("--name=School"),
									   QStringLiteral("--organization=Org"), QStringLiteral("--policy=approve"),
									   QStringLiteral("--backup"), path(QStringLiteral("approve.json")),
									   QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
				 RunResult::Successful);
		QCOMPARE(authority->operations().authority().state()->policy, PkiState::Policy::Approve);
	}

	void enrollmentWindowAndPolicy()
	{
		const auto authority = plugin();
		createCa(*authority);
		auto& pki = authority->operations().authority();

		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		// opening and closing invalidate the tokens of earlier windows (06-pki.md §5)
		auto generation = pki.state()->tokenGeneration;
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open")}), RunResult::Successful);
		QVERIFY(pki.isEnrollmentWindowOpen());
		QCOMPARE(pki.state()->openUntil, m_now.toSecsSinceEpoch() + 24 * 60 * 60);
		QCOMPARE(pki.state()->tokenGeneration, ++generation);

		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--hours=2")}), RunResult::Successful);
		QCOMPARE(pki.state()->openUntil, m_now.toSecsSinceEpoch() + 2 * 60 * 60);
		QCOMPARE(pki.state()->tokenGeneration, ++generation);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("status")}), RunResult::NoResult);

		QCOMPARE(authority->handle_enrollment({QStringLiteral("close")}), RunResult::Successful);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QCOMPARE(pki.state()->tokenGeneration, ++generation);

		QCOMPARE(authority->handle_policy({QStringLiteral("set"), QStringLiteral("Closed")}), RunResult::Successful);
		QCOMPARE(pki.state()->policy, PkiState::Policy::Closed);
		QCOMPARE(authority->handle_policy({QStringLiteral("set"), QStringLiteral("approve")}), RunResult::Successful);
		QCOMPARE(pki.state()->policy, PkiState::Policy::Approve);
		QCOMPARE(authority->handle_policy({QStringLiteral("show")}), RunResult::NoResult);

		QCOMPARE(authority->handle_token({QStringLiteral("revoke-all")}), RunResult::Successful);
		QCOMPARE(pki.state()->tokenGeneration, ++generation);

		// no configuration writes besides the one of `ca create` (maintainer decision Q5)
		QCOMPARE(m_configurationWrites, 1);
	}

	void enrollmentOpenAcceptsClock()
	{
		// a certificate issued while the clock was ahead keeps the window closed until the
		// administrator accepts the clock
		const auto authority = plugin();
		createCa(*authority);
		auto& pki = authority->operations().authority();

		const auto realTime = m_now;
		m_now = m_now.addDays(30);
		const auto key = PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
		PkiAuthority::IssueRequest request;
		request.request = *CertificateRequest::create(*key, QStringLiteral("pc01.school.example"));
		request.dnsNames = QStringList{QStringLiteral("pc01.school.example")};
		request.sourceAddress = QHostAddress(QStringLiteral("10.0.0.9"));
		request.approver = QStringLiteral("admin");
		QVERIFY(pki.issue(request).has_value());
		m_now = realTime;

		QCOMPARE(authority->handle_enrollment({QStringLiteral("open")}), RunResult::Failed);
		QVERIFY(pki.isEnrollmentWindowOpen() == false);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--accept-clock"), QStringLiteral("--hours=2")}),
				 RunResult::Successful);
		QVERIFY(pki.isEnrollmentWindowOpen());
		QCOMPARE(pki.state()->openUntil, m_now.toSecsSinceEpoch() + 2 * 60 * 60);
		QCOMPARE(authority->handle_enrollment({QStringLiteral("open"), QStringLiteral("--accept-clock=1")}), RunResult::InvalidArguments);
	}

	void bundleCreateAndImport()
	{
		const auto authority = plugin();
		createCa(*authority);

		const auto bundleFile = path(QStringLiteral("bundle.json"));
		// only while the enrollment window is open
		QCOMPARE(authority->handle_bundle({QStringLiteral("create"), QStringLiteral("--out"), bundleFile}), RunResult::Failed);
		QVERIFY(QFile::exists(bundleFile) == false);

		QCOMPARE(authority->handle_enrollment({QStringLiteral("open")}), RunResult::Successful);
		QCOMPARE(authority->handle_bundle({QStringLiteral("create"), QStringLiteral("--out"), bundleFile,
										   QStringLiteral("--with-modes")}),
				 RunResult::Successful);
#ifdef Q_OS_UNIX
		struct stat status{};
		QCOMPARE(stat(QFile::encodeName(bundleFile).constData(), &status), 0);
		QCOMPARE(status.st_mode & 0077, 0u);
#endif

		QFile file(bundleFile);
		QVERIFY(file.open(QFile::ReadOnly));
		auto bundle = TrustBundle::fromJson(file.readAll());
		QVERIFY(bundle.has_value());
		QCOMPARE(bundle->caCertificates.size(), 1);
		QCOMPARE(bundle->caCertificates.constFirst(), *authority->operations().authority().caCertificate());
		QCOMPARE(bundle->enrollmentUrl, QLatin1String(EnrollmentUrl));
		QVERIFY(bundle->enrollmentToken.isEmpty() == false);
		QCOMPARE(bundle->serverMode, std::optional(VeyonCore::TlsServerMode::Disabled));

		// import on a computer of the classroom network (here: the same configuration)
		VeyonCore::config().clear();
		const auto client = plugin();
		auto confirmations = 0;
		client->setConfirmation([&confirmations](const QString&) {
			++confirmations;
			return false;
		});
		QCOMPARE(client->handle_bundle({QStringLiteral("import"), bundleFile}), RunResult::Failed);
		QCOMPARE(confirmations, 1);
		QVERIFY(VeyonCore::config().tlsCaCertificate().isEmpty());

		const auto writes = m_configurationWrites;
		QCOMPARE(client->handle_bundle({QStringLiteral("import"), QStringLiteral("--yes"), bundleFile}), RunResult::Successful);
		QCOMPARE(confirmations, 1);
		QCOMPARE(m_configurationWrites, writes + 1);
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), QLatin1String(EnrollmentUrl));
		QCOMPARE(VeyonCore::config().tlsCaCertificate(), bundle->caCertificatesPem());
		QCOMPARE(VeyonCore::config().tlsServerMode(), VeyonCore::TlsServerMode::Disabled);

		// garbage
		QFile garbage(path(QStringLiteral("garbage.json")));
		QVERIFY(garbage.open(QFile::WriteOnly));
		garbage.write("{\"v\": 1}");
		garbage.close();
		QCOMPARE(client->handle_bundle({QStringLiteral("import"), QStringLiteral("--yes"), garbage.fileName()}),
				 RunResult::Failed);
		QCOMPARE(client->handle_bundle({QStringLiteral("import"), QStringLiteral("--yes"), path(QStringLiteral("missing"))}),
				 RunResult::Failed);
	}

	void requests()
	{
		const auto authority = plugin();
		createCa(*authority);

		QCOMPARE(authority->handle_requests({QStringLiteral("list")}), RunResult::NoResult);
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1")}), RunResult::Failed);

		addPendingRequest(*authority, QStringLiteral("pc01.school.example"));
		addPendingRequest(*authority, QStringLiteral("pc02.school.example"));
		QCOMPARE(authority->handle_requests({QStringLiteral("list")}), RunResult::NoResult);

		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1"), QStringLiteral("--dns"),
											 QStringLiteral("pc01.school.example"), QStringLiteral("--ip"),
											 QStringLiteral("10.0.0.9")}),
				 RunResult::Successful);
		QCOMPARE(authority->handle_requests({QStringLiteral("deny"), QStringLiteral("2")}), RunResult::Successful);
		QCOMPARE(authority->handle_requests({QStringLiteral("deny"), QStringLiteral("2")}), RunResult::Failed);
		QCOMPARE(authority->handle_requests({QStringLiteral("list"), QStringLiteral("--all")}), RunResult::NoResult);

		const auto store = authority->operations().authority().requestStore();
		QVERIFY(store.has_value());
		QCOMPARE(store->requests().size(), 2);
		QCOMPARE(store->requests().at(0).state, PkiRequest::State::Issued);
		QCOMPARE(store->requests().at(1).state, PkiRequest::State::Denied);
		// the approver is the logged-on user, never one of the automatic approvers
		const auto approver = store->requests().at(0).approver;
		QVERIFY(approver.isEmpty() == false);
		QVERIFY(approver != QLatin1String("auto") && approver != QLatin1String("renew") && approver != QLatin1String("local"));

		const auto log = authority->operations().authority().issueLog();
		QVERIFY(log.has_value());
		QCOMPARE(log->entries().size(), 1);
		QCOMPARE(log->entries().constFirst().dnsNames, QStringList{QStringLiteral("pc01.school.example")});
		QCOMPARE(log->entries().constFirst().ipAddresses, QStringList{QStringLiteral("10.0.0.9")});

		QCOMPARE(authority->issuedHostNames(), std::optional(QStringList{QStringLiteral("pc01.school.example")}));
		QCOMPARE(authority->handle_issued({QStringLiteral("list")}), RunResult::NoResult);
		QCOMPARE(authority->handle_issued({QStringLiteral("list"), QStringLiteral("--csv"), QStringLiteral("--state=issued")}),
				 RunResult::NoResult);
		QVERIFY(m_revokedSerialsWrites.isEmpty());
	}

	void revoke()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"));
		addPendingRequest(*authority, QStringLiteral("pc02.school.example"));
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1")}), RunResult::Successful);
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("2")}), RunResult::Successful);
		const auto log = authority->operations().authority().issueLog();
		QVERIFY(log.has_value());
		QCOMPARE(log->entries().size(), 2);
		const auto serial1 = log->entries().at(0).serial;
		const auto serial2 = log->entries().at(1).serial;

		// unknown host, invalid name
		QCOMPARE(authority->handle_revoke({QStringLiteral("pc03.school.example")}), RunResult::Failed);
		QCOMPARE(authority->handle_revoke({QStringLiteral("not a host")}), RunResult::InvalidArguments);
		QVERIFY(m_revokedSerialsWrites.isEmpty());

		// by host: TLS/RevokedSerials is written alone (maintainer decision Q5)
		QCOMPARE(authority->handle_revoke({QStringLiteral("PC01.school.example")}), RunResult::Successful);
		QCOMPARE(m_revokedSerialsWrites.size(), 1);
		QCOMPARE(m_revokedSerialsWrites.constFirst(), QStringList{serial1});
		QCOMPARE(VeyonCore::config().tlsRevokedSerials(), QStringList{serial1});

		// by serial (upper case with leading zeros and colons as some tools print them)
		QString printedSerial = QStringLiteral("00") + serial2.toUpper();
		for (int i = printedSerial.size() - 2; i > 0; i -= 2)
		{
			printedSerial.insert(i, QLatin1Char(':'));
		}
		// a serial added on the configurator page, not applied yet: stays pending, never saved along
		const auto pendingSerial = QStringLiteral("0abcdef1");
		VeyonCore::config().setTlsRevokedSerials({serial1, pendingSerial});
		QCOMPARE(authority->handle_revoke({printedSerial}), RunResult::Successful);
		QCOMPARE(m_revokedSerialsWrites.size(), 2);
		QCOMPARE(m_revokedSerialsWrites.constLast(), (QStringList{serial1, serial2}));
		QVERIFY(VeyonCore::config().tlsRevokedSerials().contains(serial1));
		QVERIFY(VeyonCore::config().tlsRevokedSerials().contains(serial2));
		QVERIFY(VeyonCore::config().tlsRevokedSerials().contains(pendingSerial));

		// again: nothing new, nothing written
		QCOMPARE(authority->handle_revoke({serial2}), RunResult::Successful);
		QCOMPARE(m_revokedSerialsWrites.size(), 2);

		QCOMPARE(authority->issuedHostNames(), std::optional(QStringList{}));
		QCOMPARE(authority->handle_issued({QStringLiteral("list"), QStringLiteral("--state"), QStringLiteral("revoked")}),
				 RunResult::NoResult);
		QCOMPARE(m_configurationWrites, 1);
	}

	// pins of the names of revoked certificates are pointed at (06-pki.md §11.3)
	void revokePinnedHost()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"));
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1"), QStringLiteral("--dns"),
											 QStringLiteral("pc01.school.example"), QStringLiteral("--ip"),
											 QStringLiteral("10.0.0.9")}),
				 RunResult::Successful);
		const auto serial = authority->operations().authority().issueLog()->entries().constFirst().serial;

		const QString fingerprint = QStringLiteral("sha256:") + QString(64, QLatin1Char('a'));
		const QStringList pins{QStringLiteral("10.0.0.9=") + fingerprint, QStringLiteral("pc02.school.example=") + fingerprint,
							   QStringLiteral("pc01.school.example=") + fingerprint};
		VeyonCore::config().setTlsPinnedFingerprints(pins);

		auto& operations = authority->operations();
		QCOMPARE(operations.namesOfSerials({serial}), (QStringList{QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.9")}));
		QCOMPARE(PkiAuthorityOperations::pinnedEntriesForNames(operations.namesOfSerials({serial})),
				 (QStringList{pins.at(0), pins.at(2)}));
		QCOMPARE(PkiAuthorityOperations::pinnedEntriesForNames({QStringLiteral("pc03.school.example")}), QStringList{});

		// the pins are only pointed at, never removed
		QCOMPARE(authority->handle_revoke({QStringLiteral("pc01.school.example")}), RunResult::Successful);
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), pins);
		QCOMPARE(VeyonCore::config().tlsRevokedSerials(), QStringList{serial});
	}

	// 06-pki.md §11.2
	void compactIssueLog()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"));
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1")}), RunResult::Successful);
		auto& pki = authority->operations().authority();
		QStringList serials{pki.issueLog()->entries().constFirst().serial};

		// two renewals: two superseded certificates that are still valid
		for (int i = 0; i < 2; ++i)
		{
			m_now = m_now.addDays(200);
			const auto key = PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
			QVERIFY(key.has_value());
			const auto csr = CertificateRequest::create(*key, QStringLiteral("pc01.school.example"));
			QVERIFY(csr.has_value());
			PkiAuthority::IssueRequest renewal;
			renewal.kind = PkiAuthority::IssueKind::Renew;
			renewal.request = *csr;
			renewal.dnsNames = QStringList{QStringLiteral("pc01.school.example")};
			renewal.sourceAddress = QHostAddress(QStringLiteral("10.0.0.9"));
			renewal.approver = QStringLiteral("renew");
			renewal.renewedSerial = serials.constLast();
			const auto renewed = pki.issue(renewal);
			QVERIFY(renewed.has_value());
			serials.append(renewed->entry.serial);
		}
		QCOMPARE(pki.issueLog()->entries().size(), 3);

		QCOMPARE(authority->handle_issued({QStringLiteral("compact")}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_issued({QStringLiteral("compact"), QStringLiteral("not a host")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_issued({QStringLiteral("compact"), QStringLiteral("a"), QStringLiteral("b")}),
				 RunResult::InvalidArguments);

		// without --revoke-unexpired: removed, the valid ones are only named
		QCOMPARE(authority->handle_issued({QStringLiteral("compact"), QStringLiteral("PC01.school.example")}), RunResult::NoResult);
		QCOMPARE(pki.issueLog()->entries().size(), 1);
		QCOMPARE(pki.issueLog()->entries().constFirst().serial, serials.constLast());
		QVERIFY(m_revokedSerialsWrites.isEmpty());

		// nothing left to remove
		QCOMPARE(authority->handle_issued({QStringLiteral("compact"), QStringLiteral("pc01.school.example"),
										   QStringLiteral("--revoke-unexpired")}),
				 RunResult::NoResult);
		QVERIFY(m_revokedSerialsWrites.isEmpty());

		// with --revoke-unexpired: the still valid removed serials go into TLS/RevokedSerials
		PkiAuthority::Compaction compaction;
		m_now = m_now.addDays(200);
		const auto key = PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
		const auto csr = CertificateRequest::create(*key, QStringLiteral("pc01.school.example"));
		PkiAuthority::IssueRequest renewal;
		renewal.kind = PkiAuthority::IssueKind::Renew;
		renewal.request = *csr;
		renewal.dnsNames = QStringList{QStringLiteral("pc01.school.example")};
		renewal.sourceAddress = QHostAddress(QStringLiteral("10.0.0.9"));
		renewal.approver = QStringLiteral("renew");
		renewal.renewedSerial = serials.constLast();
		QVERIFY(pki.issue(renewal).has_value());
		// configuration not writable: nothing is removed, so the serials don't get lost
		m_writable = false;
		QVERIFY(authority->operations().compactIssueLog(QStringLiteral("pc01.school.example"), true, &compaction).isOk() == false);
		QCOMPARE(pki.issueLog()->entries().size(), 2);
		QVERIFY(m_revokedSerialsWrites.isEmpty());
		m_writable = true;
		QVERIFY(authority->operations().compactIssueLog(QStringLiteral("pc01.school.example"), true, &compaction).isOk());
		QCOMPARE(compaction.removedEntries, 1);
		QCOMPARE(compaction.unexpiredSerials, QStringList{serials.constLast()});
		QCOMPARE(m_revokedSerialsWrites.size(), 1);
		QCOMPARE(m_revokedSerialsWrites.constFirst(), QStringList{serials.constLast()});
		QCOMPARE(VeyonCore::config().tlsRevokedSerials(), QStringList{serials.constLast()});
		QCOMPARE(m_configurationWrites, 1);
	}

	// approvals under a name of the enrollment server are refused (06-pki.md §9)
	void reservedApprover()
	{
		for (const auto& name : {QStringLiteral("auto"), QStringLiteral("Renew"), QStringLiteral("LOCAL")})
		{
			QVERIFY(PkiAuthority::isReservedApprover(name));
		}
		// the logged-on user of the test is no reserved name
		QVERIFY(PkiAuthority::isReservedApprover(PkiAuthorityOperations::approver()) == false);
		QVERIFY(plugin()->operations().checkApprover().isOk());
	}

	void resetHost()
	{
		const auto authority = plugin();
		createCa(*authority);

		QCOMPARE(authority->handle_reset_host({QStringLiteral("not a host")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_reset_host({QStringLiteral("PC01.School.Example")}), RunResult::Successful);

		const auto store = authority->operations().authority().requestStore();
		QVERIFY(store.has_value());
		QCOMPARE(store->preApprovals().size(), 1);
		QCOMPARE(store->preApprovals().constFirst().name, QStringLiteral("pc01.school.example"));
	}

	// 06-pki.md §9: shown by "ca show" (exit code 1 while there are any), removed by "ca acknowledge-alarm"
	void keyTheftAlarms()
	{
		const auto authority = plugin();
		createCa(*authority);
		auto& pkiAuthority = authority->operations().authority();
		QCOMPARE(authority->handle_ca({QStringLiteral("show"), QStringLiteral("--json")}), RunResult::NoResult);
		QCOMPARE(authority->handle_ca({QStringLiteral("show"), QStringLiteral("--yaml")}), RunResult::InvalidArguments);

		QVERIFY(pkiAuthority.raiseKeyTheftAlarm({QStringLiteral("pc01.school.example")}, QStringLiteral("1f"),
												QStringLiteral("2e"), QHostAddress(QStringLiteral("10.0.0.99"))));
		QCOMPARE(authority->handle_ca({QStringLiteral("show")}), RunResult::Failed);
		QCOMPARE(authority->handle_ca({QStringLiteral("show"), QStringLiteral("--json")}), RunResult::Failed);

		QCOMPARE(authority->handle_ca({QStringLiteral("acknowledge-alarm")}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("acknowledge-alarm"), QStringLiteral("1f"), QStringLiteral("2e")}),
				 RunResult::InvalidArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("acknowledge-alarm"), QStringLiteral("xyz")}), RunResult::InvalidArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("acknowledge-alarm"), QStringLiteral("2e")}), RunResult::Failed);
		QCOMPARE(pkiAuthority.keyTheftAlarms()->size(), 1);

		// the superseded serial of an alarm can be revoked without an issue-log entry (compacted)
		QCOMPARE(authority->handle_revoke({QStringLiteral("1f")}), RunResult::Successful);
		QVERIFY(VeyonCore::config().tlsRevokedSerials().contains(QStringLiteral("1f")));
		// as does the current serial of the alarm
		QCOMPARE(authority->handle_revoke({QStringLiteral("2e")}), RunResult::Successful);
		QVERIFY(VeyonCore::config().tlsRevokedSerials().contains(QStringLiteral("2e")));
		// not an alarm serial: taken for a host name without certificate
		QCOMPARE(authority->handle_revoke({QStringLiteral("3c")}), RunResult::Failed);

		// as printed by other tools
		QCOMPARE(authority->handle_ca({QStringLiteral("acknowledge-alarm"), QStringLiteral("00:1F")}), RunResult::Successful);
		QVERIFY(pkiAuthority.keyTheftAlarms()->isEmpty());
		QCOMPARE(authority->handle_ca({QStringLiteral("show")}), RunResult::NoResult);
	}

	void exportAndImportKey()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"));
		QCOMPARE(authority->handle_requests({QStringLiteral("approve"), QStringLiteral("1")}), RunResult::Successful);
		const auto caCertificate = authority->operations().authority().caCertificate();

		const auto backupFile = path(QStringLiteral("export.json"));
		QCOMPARE(authority->handle_ca({QStringLiteral("export-key")}), RunResult::NotEnoughArguments);
		QCOMPARE(authority->handle_ca({QStringLiteral("export-key"), backupFile, QStringLiteral("--with-issue-log")}),
				 RunResult::Successful);
		QVERIFY(QFile::exists(backupFile));

		// restore on a computer without CA
		m_storage.m_secrets.clear();
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(false));

		const auto restored = plugin();
		restored->setPassphraseReader([](const QString&, bool) {
			return std::optional<SecureBuffer>(SecureBuffer::fromByteArray(QByteArrayLiteral("wrong passphrase, really")));
		});
		QCOMPARE(restored->handle_ca({QStringLiteral("import-key"), backupFile}), RunResult::Failed);
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(false));

		// a reinstalled computer: the configuration is completed after the import
		VeyonCore::config().setTlsCaCertificate({});
		VeyonCore::config().setTlsEnrollmentUrl({});
		m_failConfigurationWrites = true;
		const auto restoredWithPassphrase = plugin();
		QCOMPARE(restoredWithPassphrase->handle_ca({QStringLiteral("import-key"), backupFile}), RunResult::Failed);
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(true));
		// a new process (nothing saved): the same command again completes it without importing, but
		// neither with the wrong passphrase nor with the backup of another CA
		VeyonCore::config().setTlsCaCertificate({});
		VeyonCore::config().setTlsEnrollmentUrl({});
		m_failConfigurationWrites = false;
		QCOMPARE(restored->handle_ca({QStringLiteral("import-key"), backupFile}), RunResult::Failed);
		QVERIFY(restoredWithPassphrase->operations().isCaHostConfigured() == false);
		{
			const auto otherHost = plugin();
			auto storedSecrets = std::move(m_storage.m_secrets);
			m_storage.m_secrets.clear();
			QCOMPARE(otherHost->handle_ca({QStringLiteral("create"), QStringLiteral("--name"), QStringLiteral("Other School"),
										   QStringLiteral("--backup"), path(QStringLiteral("other-ca.json")),
										   QStringLiteral("--url"), QLatin1String(EnrollmentUrl)}),
					 RunResult::Successful);
			m_storage.m_secrets = std::move(storedSecrets);
		}
		VeyonCore::config().setTlsCaCertificate({});
		VeyonCore::config().setTlsEnrollmentUrl({});
		m_configurationWrites = 0;
		QCOMPARE(restoredWithPassphrase->handle_ca({QStringLiteral("import-key"), path(QStringLiteral("other-ca.json"))}),
				 RunResult::Failed);
		QVERIFY(restoredWithPassphrase->operations().isCaHostConfigured() == false);
		QCOMPARE(m_configurationWrites, 0);
		QCOMPARE(restoredWithPassphrase->operations().authority().caCertificate(), caCertificate);
		QCOMPARE(restoredWithPassphrase->handle_ca({QStringLiteral("import-key"), backupFile}), RunResult::Successful);
		QVERIFY(restoredWithPassphrase->operations().isCaHostConfigured());
		QCOMPARE(VeyonCore::config().tlsCaCertificate(), QString::fromUtf8(caCertificate->toPem()));
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(),
				 TrustBundle::normalizedEnrollmentUrl(PkiAuthorityOperations::defaultEnrollmentUrl()));
		QCOMPARE(restoredWithPassphrase->operations().authority().caCertificate(), caCertificate);
		QCOMPARE(restoredWithPassphrase->operations().authority().issueLog()->entries().size(), 1);

		// never over an existing CA
		QCOMPARE(restoredWithPassphrase->handle_ca({QStringLiteral("import-key"), backupFile}), RunResult::Failed);

		QCOMPARE(restoredWithPassphrase->handle_ca({QStringLiteral("import-key"), path(QStringLiteral("missing.json"))}),
				 RunResult::Failed);
	}

	void help()
	{
		const auto authority = plugin();
		for (const auto& command : authority->commands())
		{
			QCOMPARE(authority->handle_help({command}), RunResult::NoResult);
			QVERIFY(authority->commandHelp(command).isEmpty() == false);
		}
	}
};

QTEST_GUILESS_MAIN(PkiAuthorityCommandsTest)
#include "PkiAuthorityCommandsTest.moc"
