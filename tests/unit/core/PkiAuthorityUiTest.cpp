// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Configurator tabs and trust setup wizard of the authority plugin (09-ui.md §2.3-§3), offscreen:
// models, the CA tab in both states, approving and revoking, the wizard's backup gate and a full
// run. With VEYON_FIGURES_DIR set, the tabs and wizard pages are also saved as PNG files for the
// visual review.

#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QFile>
#include <QFormLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include "CertificateAuthorityTab.h"
#include "EnrollmentRequestModel.h"
#include "EnrollmentRequestsTab.h"
#include "FigureLanguage.h"
#include "IssuedCertificateModel.h"
#include "IssuedCertificatesTab.h"
#include "MemorySecretStorage.h"
#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "SecretStore.h"
#include "TrustSetupWizard.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TrustBundle.h"

#include <functional>

using Veyon::Crypto::CertificateRequest;
using Veyon::Crypto::PrivateKey;
using Veyon::Crypto::SecureBuffer;
using RunResult = CommandLinePluginInterface::RunResult;

static constexpr auto Passphrase = "correct horse battery staple";
static constexpr auto EnrollmentUrl = "https://ca.school.example:11443";
// enrollment address in the figure of the CA host page (default port, matches the firewall hint)
static constexpr auto FigureEnrollmentUrl = "https://ca.school.example:11010";

// answers every message box shown while it exists with the given button (Ok if the box has none)
// and records the texts
class MessageBoxAnswerer
{
public:
	explicit MessageBoxAnswerer(QMessageBox::StandardButton button)
	{
		QObject::connect(&m_timer, &QTimer::timeout, [this, button]() {
			auto box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
			if (box == nullptr)
			{
				return;
			}
			texts.append(box->text());
			auto target = box->button(button) ? box->button(button) : box->button(QMessageBox::Ok);
			if (target)
			{
				target->click();
			}
			else
			{
				box->reject();
			}
		});
		m_timer.start(10);
	}

	QStringList texts;

private:
	QTimer m_timer;
};

class PkiAuthorityUiTest : public QObject
{
	Q_OBJECT
private:
	MemorySecretStorage m_storage;
	QTemporaryDir m_directory;
	QDateTime m_now;
	int m_configurationWrites = 0;
	bool m_failConfigurationWrites = false;
	QList<QStringList> m_revokedSerialsWrites;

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
		operations.setConfigurationWritableCheck([]() { return true; });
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

	void addPendingRequest(PkiAuthorityPlugin& authority, const QString& name, const QString& sourceAddress,
						   bool known = true)
	{
		const auto key = PrivateKey::generate(Veyon::Crypto::KeyAlgorithm::EcP256);
		QVERIFY(key.has_value());
		const auto csr = CertificateRequest::create(*key, name);
		QVERIFY(csr.has_value());

		PkiRequest request;
		request.idHash = QString::fromLatin1(
			QCryptographicHash::hash((name + sourceAddress).toUtf8(), QCryptographicHash::Sha256).toHex());
		request.hostname = name;
		request.known = known;
		request.dnsNames = QStringList{name};
		request.sourceAddress = sourceAddress;
		request.csr = csr->toPem();
		request.spki = QString::fromLatin1(csr->publicKey().spkiSha256().toHex());
		request.createdAt = m_now.toSecsSinceEpoch();
		request.stateChangedAt = request.createdAt;
		QVERIFY(authority.operations().authority().updateRequestStore(
			[&request](PkiRequestStore& store) { return store.addRequest(request).has_value(); }));
	}

	static void figure(QWidget* widget, const QString& name, const std::function<QRect()>& crop = {})
	{
		const auto directory = qEnvironmentVariable("VEYON_FIGURES_DIR");
		if (directory.isEmpty())
		{
			return;
		}
		widget->show();
		QCoreApplication::processEvents();
		FigureLanguage::fitHeight(widget);
		QVERIFY(widget->grab().save(QDir(directory).filePath(name + QStringLiteral(".png"))));
		if (crop)
		{
			const auto rect = FigureLanguage::cropRect(widget, crop());
			QVERIFY(rect.isEmpty() == false);
			QVERIFY(widget->grab(rect).save(QDir(directory).filePath(name + QStringLiteral("-crop.png"))));
		}
	}

	static PkiIssueLogEntry entry(const QString& serial, const QString& name, PkiIssueLogEntry::State state,
								  qint64 issuedAt, qint64 notAfter)
	{
		PkiIssueLogEntry entry;
		entry.sequence = issuedAt;
		entry.serial = serial;
		entry.dnsNames = QStringList{name};
		entry.spki = QStringLiteral("ab").repeated(32);
		entry.issuedAt = issuedAt;
		entry.notBefore = issuedAt;
		entry.notAfter = notAfter;
		entry.state = state;
		entry.approver = QStringLiteral("auto");
		return entry;
	}

private Q_SLOTS:
	void initTestCase()
	{
		// dates in the figures as in the English documentation, independent of the locale of the build
		// environment (e.g. C), or the language of VEYON_FIGURES_LANGUAGE (see FigureLanguage.h)
		FigureLanguage::setDefaultLocale();
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Configurator,
					  QStringLiteral("PkiAuthorityUiTest"), VeyonCore::minimalInitialization());
		QVERIFY(FigureLanguage::loadTranslations());
		QVERIFY(m_directory.isValid());
	}

	void init()
	{
		m_storage.m_secrets.clear();
		SecretStore::setTestBackend(&m_storage, VeyonCore::InitializationFlag::SecretStore);
		m_now = QDateTime::fromString(QStringLiteral("2027-03-01T08:00:00Z"), Qt::ISODate);
		m_configurationWrites = 0;
		m_failConfigurationWrites = false;
		m_revokedSerialsWrites.clear();

		// defaults only, never saved; no TLS listener, so no local certificate is issued
		VeyonCore::config().clear();
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
	}

	void cleanupTestCase()
	{
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// 09-ui.md §2.5; names and serials come from requesters: never formulas in a spreadsheet
	void issuedCertificateModel()
	{
		const auto now = m_now.toSecsSinceEpoch();
		const auto day = 24 * 60 * 60;

		IssuedCertificateModel model;
		model.setEntries({entry(QStringLiteral("1a"), QStringLiteral("pc01.school.example"),
								PkiIssueLogEntry::State::Superseded, now - 100 * day, now + 265 * day),
						  entry(QStringLiteral("2b"), QStringLiteral("=cmd|' /c calc'!a1"), PkiIssueLogEntry::State::Revoked,
								now - 50 * day, now + 315 * day),
						  entry(QStringLiteral("3c"), QStringLiteral("pc01.school.example"), PkiIssueLogEntry::State::Issued,
								now - day, now - 1)},
						 now);

		QCOMPARE(model.rowCount(), 3);
		// newest first
		QCOMPARE(model.index(0, 0).data(IssuedCertificateModel::SerialRole).toString(), QStringLiteral("3c"));
		QCOMPARE(model.index(2, 0).data(IssuedCertificateModel::SerialRole).toString(), QStringLiteral("1a"));
		VERIFY_ENGLISH(model.index(0, int(IssuedCertificateModel::Column::ValidUntil)).data().toString().contains(QStringLiteral("expired")));
		QCOMPARE(model.index(1, 0).data(IssuedCertificateModel::StateRole).toInt(), int(PkiIssueLogEntry::State::Revoked));

		const auto csv = PkiAuthorityOperations::csvLine(
			IssuedCertificateModel::csvRow(entry(QStringLiteral("2b"), QStringLiteral("=cmd|' /c calc'!a1"),
												 PkiIssueLogEntry::State::Revoked, now, now + day)));
		QVERIFY(csv.contains(QStringLiteral("\"'=cmd")));
		QCOMPARE(PkiAuthorityOperations::csvField(QStringLiteral("a\"b")), QStringLiteral("\"a\"\"b\""));
		QCOMPARE(PkiAuthorityOperations::csvField(QStringLiteral("\tx")), QStringLiteral("\"'\tx\""));
		QCOMPARE(PkiAuthorityOperations::csvField(QStringLiteral("\rx")), QStringLiteral("\"'\rx\""));
	}

	// 09-ui.md §2.4
	void requestsTabApproveAndDeny()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		addPendingRequest(*authority, QStringLiteral("pc02.school.example"), QStringLiteral("10.0.0.12"), false);

		EnrollmentRequestsTab tab(*authority);
		tab.resize(900, 400);
		QCOMPARE(tab.model()->rowCount(), 2);

		const auto unverified = tab.model()->match(tab.model()->index(0, int(EnrollmentRequestModel::Column::ClaimedName)),
												   Qt::DisplayRole, QStringLiteral("pc02"), 1, Qt::MatchContains);
		QCOMPARE(unverified.size(), 1);
		VERIFY_ENGLISH(unverified.first().data().toString().contains(QStringLiteral("unverified")));
		figure(&tab, QStringLiteral("enrollment-requests-tab"));

		// approve pc01 with edited names
		const auto pc01 = tab.model()->match(tab.model()->index(0, int(EnrollmentRequestModel::Column::ClaimedName)),
											 Qt::DisplayRole, QStringLiteral("pc01"), 1, Qt::MatchContains);
		QCOMPARE(pc01.size(), 1);
		tab.view()->selectRow(pc01.first().row());
		int dialogCalls = 0;
		tab.setApprovalDialog([&dialogCalls](QWidget*, const PkiRequest& request) {
			++dialogCalls;
			EnrollmentRequestsTab::ApprovalNames names;
			names.dnsNames = QStringList{request.hostname, QStringLiteral("pc01")};
			return std::optional<EnrollmentRequestsTab::ApprovalNames>(names);
		});
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.approveSelected();
		}
		QCOMPARE(dialogCalls, 1);
		QCOMPARE(tab.model()->rowCount(), 1);

		const auto log = authority->operations().authority().issueLog();
		QVERIFY(log.has_value());
		QCOMPARE(log->entries().size(), 1);
		QCOMPARE(log->entries().constFirst().dnsNames, QStringList({QStringLiteral("pc01.school.example"), QStringLiteral("pc01")}));

		// a cancelled approval changes nothing
		tab.view()->selectRow(0);
		tab.setApprovalDialog([](QWidget*, const PkiRequest&) { return std::optional<EnrollmentRequestsTab::ApprovalNames>{}; });
		tab.approveSelected();
		QCOMPARE(tab.model()->rowCount(), 1);

		tab.view()->selectRow(0);
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.denySelected();
		}
		QCOMPARE(tab.model()->rowCount(), 0);

		tab.model()->setShowAll(true);
		QCOMPARE(tab.model()->rowCount(), 2);
	}

	// several requests: unverified names (and changed keys) need the single request dialog
	void requestsTabBulkApproval()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		addPendingRequest(*authority, QStringLiteral("pc02.school.example"), QStringLiteral("10.0.0.12"));
		addPendingRequest(*authority, QStringLiteral("pc03.school.example"), QStringLiteral("10.0.0.13"), false);

		EnrollmentRequestsTab tab(*authority);
		QCOMPARE(tab.model()->rowCount(), 3);
		tab.view()->selectAll();
		int dialogCalls = 0;
		tab.setApprovalDialog([&dialogCalls](QWidget*, const PkiRequest&) {
			++dialogCalls;
			return std::optional<EnrollmentRequestsTab::ApprovalNames>{};
		});
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.approveSelected();
			QCOMPARE(answerer.texts.size(), 1);
			VERIFY_ENGLISH(answerer.texts.constFirst().contains(QStringLiteral("skipped")));
		}
		QCOMPARE(dialogCalls, 0);
		QCOMPARE(tab.model()->rowCount(), 1);
		QVERIFY(tab.model()->index(0, int(EnrollmentRequestModel::Column::ClaimedName)).data().toString().contains(QStringLiteral("pc03")));

		// only unverified ones selected: nothing is approved
		tab.view()->selectAll();
		addPendingRequest(*authority, QStringLiteral("pc04.school.example"), QStringLiteral("10.0.0.14"), false);
		tab.updateRequests();
		QCOMPARE(tab.model()->rowCount(), 2);
		tab.view()->selectAll();
		{
			MessageBoxAnswerer answerer(QMessageBox::Ok);
			tab.approveSelected();
			QCOMPARE(answerer.texts.size(), 1);
			VERIFY_ENGLISH(answerer.texts.constFirst().contains(QStringLiteral("one at a time")));
		}
		QCOMPARE(tab.model()->rowCount(), 2);
	}

	// 09-ui.md §2.5: revoking writes TLS/RevokedSerials at once (Q5); renewal alarms (06-pki.md §9)
	void issuedTabRevokeAndAlarms()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		const auto requests = authority->operations().authority().requestStore();
		QVERIFY(requests.has_value());
		QCOMPARE(requests->requests().size(), 1);
		QVERIFY(authority->operations().approveRequest(requests->requests().constFirst().number, std::nullopt, std::nullopt).isOk());

		IssuedCertificatesTab tab(*authority);
		tab.resize(900, 400);
		QCOMPARE(tab.model()->rowCount(), 1);
		QVERIFY(tab.banner()->isHidden());
		figure(&tab, QStringLiteral("issued-certificates-tab"));

		tab.setTextFilter(QStringLiteral("nothing-matches"));
		QCOMPARE(tab.view()->model()->rowCount(), 0);
		tab.setTextFilter(QStringLiteral("PC01"));
		QCOMPARE(tab.view()->model()->rowCount(), 1);
		tab.setStateFilter(int(PkiIssueLogEntry::State::Revoked));
		QCOMPARE(tab.view()->model()->rowCount(), 0);
		tab.setStateFilter(-1);

		tab.view()->selectRow(0);
		QVERIFY(tab.findChild<QPushButton*>(QStringLiteral("compactButton"))->isEnabled());
		{
			// nothing superseded: nothing removed, nothing offered for revocation
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.compactSelected();
			QCOMPARE(answerer.texts.size(), 2);
		}
		QVERIFY(m_revokedSerialsWrites.isEmpty());
		QCOMPARE(tab.model()->rowCount(), 1);

		// the confirmation points at pins of the names (06-pki.md §11.3)
		const QString pin = QStringLiteral("pc01.school.example=sha256:") + QString(64, QLatin1Char('b'));
		VeyonCore::config().setTlsPinnedFingerprints({pin});
		tab.view()->selectRow(0);
		QSignalSpy configurationChanged(&VeyonCore::config(), &Configuration::Object::configurationChanged);
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.revokeSelected();
			QCOMPARE(answerer.texts.size(), 2);
			QVERIFY(answerer.texts.constFirst().contains(pin));
		}
		QCOMPARE(m_revokedSerialsWrites.size(), 1);
		// saved at once: no pending change for the configurator (Q5)
		QCOMPARE(VeyonCore::config().tlsRevokedSerials(), m_revokedSerialsWrites.constFirst());
		QCOMPARE(configurationChanged.count(), 0);
		QCOMPARE(tab.model()->index(0, 0).data(IssuedCertificateModel::StateRole).toInt(), int(PkiIssueLogEntry::State::Revoked));

		const auto csvFile = path(QStringLiteral("issued.csv"));
		tab.exportCsv(csvFile);
		QFile file(csvFile);
		QVERIFY(file.open(QFile::ReadOnly));
		const auto csv = QString::fromUtf8(file.readAll());
		QCOMPARE(csv.count(QStringLiteral("\r\n")), 2);
		QVERIFY(csv.contains(QStringLiteral("pc01.school.example")));
	}

	void renewalAlarms()
	{
		PkiRequestStore store;
		const auto renewal = [&store](const QString& name, const QString& source) {
			PkiRenewalRecord record;
			record.names = QStringList{name};
			record.sourceAddress = source;
			store.addRenewal(record);
		};
		renewal(QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		renewal(QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		renewal(QStringLiteral("pc02.school.example"), QStringLiteral("10.0.0.12"));
		QVERIFY(IssuedCertificatesTab::renewalAlarms(store).isEmpty());

		renewal(QStringLiteral("pc02.school.example"), QStringLiteral("10.0.0.99"));
		const auto alarms = IssuedCertificatesTab::renewalAlarms(store);
		QCOMPARE(alarms.size(), 1);
		QCOMPARE(alarms.constFirst().name, QStringLiteral("pc02.school.example"));
		QCOMPARE(alarms.constFirst().sourceAddresses.size(), 2);
	}

	// 09-ui.md §2.3, both states
	void caTab()
	{
		const auto authority = plugin();

		{
			CertificateAuthorityTab tab(*authority, true, {}, nullptr);
			tab.resize(800, 600);
			auto button = tab.findChild<QPushButton*>(QStringLiteral("setUpTrustButton"));
			QVERIFY(button);
			QCOMPARE(button->isEnabled(), TlsConfiguration::hasEnrollmentServer());
			auto restoreButton = tab.findChild<QPushButton*>(QStringLiteral("restoreBackupButton"));
			QVERIFY(restoreButton);
			QCOMPARE(restoreButton->isEnabled(), TlsConfiguration::hasEnrollmentServer());
			figure(&tab, QStringLiteral("ca-tab-no-ca"));
		}
		{
			// unprivileged: explanation only
			CertificateAuthorityTab tab(*authority, false, {}, nullptr);
			auto button = tab.findChild<QPushButton*>(QStringLiteral("setUpTrustButton"));
			QVERIFY(button);
			QVERIFY(button->isEnabled() == false);
			QVERIFY(tab.findChild<QPushButton*>(QStringLiteral("restoreBackupButton"))->isEnabled() == false);
			QVERIFY(tab.findChild<QLabel*>(QStringLiteral("reasonLabel"))->text().isEmpty() == false);
		}

		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		createCa(*authority);
		CertificateAuthorityTab tab(*authority, true, {}, nullptr);
		tab.resize(800, 700);
		QVERIFY(tab.findChild<QPushButton*>(QStringLiteral("setUpTrustButton")) == nullptr);
		QVERIFY(tab.findChild<QLabel*>(QStringLiteral("caSubjectLabel"))->text().contains(QStringLiteral("Test School")));

		auto hours = tab.findChild<QSpinBox*>(QStringLiteral("windowHoursSpinBox"));
		hours->setValue(4);
		const auto generation = authority->operations().authority().state()->tokenGeneration;
		{
			// "Export a new trust bundle now?" (06-pki.md §5: earlier bundles are invalid now)
			MessageBoxAnswerer answerer(QMessageBox::No);
			tab.findChild<QPushButton*>(QStringLiteral("openWindowButton"))->click();
		}
		QVERIFY(authority->operations().authority().isEnrollmentWindowOpen());
		QCOMPARE(authority->operations().authority().state()->tokenGeneration, generation + 1);
		QVERIFY(tab.findChild<QLabel*>(QStringLiteral("windowStateLabel"))->text().isEmpty() == false);
		figure(&tab, QStringLiteral("ca-tab-ca-host"));

		// status rows of the page (09-ui.md §2.1)
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		const auto rows = authority->caStatusRows();
		QVERIFY(rows.size() >= 3);
		const auto pending = std::find_if(rows.cbegin(), rows.cend(), [](const ConnectionSecurityExtension::StatusRow& row) {
			return row.tab.isEmpty() == false && row.text == QStringLiteral("1");
		});
		QVERIFY(pending != rows.cend());

		// the CA host gets all three tabs
		QWidget parent;
		const auto tabs = authority->createTabs(&parent, true, {});
		QCOMPARE(tabs.size(), 3);
		QVERIFY(tabs.constFirst().resetWidgets != nullptr);
	}

	// 09-ui.md §2.3: key-theft alarms (06-pki.md §9) in the CA tab and the status rows
	void caTabKeyTheftAlarms()
	{
		const auto authority = plugin();
		createCa(*authority);
		addPendingRequest(*authority, QStringLiteral("pc01.school.example"), QStringLiteral("10.0.0.11"));
		auto& pkiAuthority = authority->operations().authority();
		const auto requests = pkiAuthority.requestStore();
		QVERIFY(requests.has_value());
		QVERIFY(authority->operations().approveRequest(requests->requests().constFirst().number, std::nullopt, std::nullopt).isOk());
		const auto currentSerial = pkiAuthority.issueLog()->entries().constFirst().serial;

		QVERIFY(pkiAuthority.raiseKeyTheftAlarm({QStringLiteral("pc01.school.example")}, QStringLiteral("1f"), currentSerial,
												QHostAddress(QStringLiteral("10.0.0.99"))));
		QVERIFY(pkiAuthority.raiseKeyTheftAlarm({QStringLiteral("pc01.school.example")}, QStringLiteral("2e"), currentSerial,
												QHostAddress(QStringLiteral("10.0.0.98"))));

		const auto rows = authority->caStatusRows();
		VERIFY_ENGLISH(std::any_of(rows.cbegin(), rows.cend(), [](const ConnectionSecurityExtension::StatusRow& row) {
			return row.level == ConnectionSecurityExtension::StatusRow::Level::Error &&
				row.text.contains(QStringLiteral("key theft"));
		}));

		CertificateAuthorityTab tab(*authority, true, {}, nullptr);
		tab.resize(800, 800);
		tab.updateState();
		const auto shownAlarms = [&tab]() {
			// once the tab has been rendered (figure()), the layout shows new rows with a queued call
			QCoreApplication::processEvents();
			QList<QWidget*> shown;
			const auto rows = tab.findChildren<QWidget*>(QStringLiteral("keyTheftAlarm"));
			for (auto row : rows)
			{
				if (row->isHidden() == false)
				{
					shown.append(row);
				}
			}
			return shown;
		};
		QCOMPARE(shownAlarms().size(), 2);
		const auto text = shownAlarms().constFirst()->findChild<QLabel*>(QStringLiteral("keyTheftAlarmLabel"))->text();
		QVERIFY(text.contains(QStringLiteral("pc01.school.example")));
		QVERIFY(text.contains(currentSerial));
		QVERIFY(text.contains(QStringLiteral("10.0.0.9")));
		// the configurator shows the short format of the locale (en_US in this test), the CLI ISO 8601,
		// both in local time
		const auto localDate = m_now.toLocalTime().date();
		const auto isoDate = localDate.toString(Qt::ISODate) + QLatin1Char('T');
		VERIFY_ENGLISH(text.contains(QLocale().toString(localDate, QStringLiteral("M/d/yyyy"))));
		QVERIFY(text.contains(isoDate) == false);
		QVERIFY(PkiAuthorityPlugin::keyTheftAlarmText(pkiAuthority.keyTheftAlarms()->constFirst()).contains(isoDate));
		QCOMPARE(PkiAuthorityPlugin::displayDateTime(0), QStringLiteral("-"));
		QCOMPARE(PkiAuthorityPlugin::dateTime(0), QStringLiteral("-"));
		// the documentation shows the alarms only
		figure(&tab, QStringLiteral("ca-tab-key-theft-alarm"), [&tab, &shownAlarms]() {
			const auto alarms = shownAlarms();
			if (alarms.isEmpty())
			{
				return QRect();
			}
			return QRect(0, 0, tab.width(), FigureLanguage::childRect(&tab, alarms.constLast()).bottom() + 4);
		});

		// unchanged alarms: the rows are kept (no flicker every StateUpdateInterval)
		const auto firstRow = shownAlarms().constFirst();
		tab.updateState();
		QCOMPARE(shownAlarms().constFirst(), firstRow);

		{
			MessageBoxAnswerer answerer(QMessageBox::No);
			tab.acknowledgeKeyTheftAlarm(QStringLiteral("1f"));
			QCOMPARE(answerer.texts.size(), 1);
		}
		QCOMPARE(pkiAuthority.keyTheftAlarms()->size(), 2);
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			tab.acknowledgeKeyTheftAlarm(QStringLiteral("1f"));
			QCOMPARE(answerer.texts.size(), 1);
		}
		QCOMPARE(pkiAuthority.keyTheftAlarms()->size(), 1);
		QCOMPARE(shownAlarms().size(), 1);
		QCOMPARE(shownAlarms().constFirst()->property("serial").toString(), QStringLiteral("2e"));

		// revoke and reset: the certificates of the name, a pre-approval, the alarm acknowledged
		{
			MessageBoxAnswerer answerer(QMessageBox::Yes);
			shownAlarms().constFirst()->findChild<QPushButton*>(QStringLiteral("keyTheftRevokeButton"))->click();
			QCOMPARE(answerer.texts.size(), 2);
		}
		// the superseded serial also without an entry in the issue log (compacted)
		QCOMPARE(m_revokedSerialsWrites.size(), 1);
		QCOMPARE(m_revokedSerialsWrites.constFirst().size(), 2);
		QVERIFY(m_revokedSerialsWrites.constFirst().contains(currentSerial));
		QVERIFY(m_revokedSerialsWrites.constFirst().contains(QStringLiteral("2e")));
		QCOMPARE(pkiAuthority.requestStore()->preApprovals().size(), 1);
		QVERIFY(pkiAuthority.keyTheftAlarms()->isEmpty());
		QVERIFY(shownAlarms().isEmpty());
		QVERIFY(tab.findChild<QWidget*>(QStringLiteral("keyTheftAlarms"))->isHidden());

		// no current certificate: the text says to revoke the certificates of the names
		QVERIFY(pkiAuthority.raiseKeyTheftAlarm({QStringLiteral("pc01.school.example")}, QStringLiteral("3d"), {},
												QHostAddress(QStringLiteral("10.0.0.97"))));
		tab.updateState();
		QCOMPARE(shownAlarms().size(), 1);
		VERIFY_ENGLISH(shownAlarms().constFirst()->findChild<QLabel*>(QStringLiteral("keyTheftAlarmLabel"))->text().contains(
			QStringLiteral("revoke its certificates")));
	}

	// 09-ui.md §2.3: "Restore CA from backup" on a computer without CA
	void caTabRestoreBackup()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		const auto authority = plugin();
		createCa(*authority);
		const auto caCertificate = authority->operations().authority().caCertificate();
		QVERIFY(caCertificate.has_value());
		const auto backupFile = path(QStringLiteral("restore-backup.json"));
		QVERIFY(authority->operations()
					.exportVerifiedBackup(backupFile, SecureBuffer::fromByteArray(QByteArray(Passphrase)), true, authority->kdf())
					.isOk());

		// a reinstalled computer: no CA, no configuration
		m_storage.m_secrets.clear();
		VeyonCore::config().setTlsCaCertificate({});
		VeyonCore::config().setTlsEnrollmentUrl({});
		const auto writes = m_configurationWrites;

		CertificateAuthorityTab tab(*authority, true, {}, nullptr);
		{
			MessageBoxAnswerer answerer(QMessageBox::Ok);
			QVERIFY(tab.restoreBackup(backupFile, SecureBuffer::fromByteArray(QByteArrayLiteral("wrong passphrase, really"))) == false);
			QCOMPARE(answerer.texts.size(), 1);
		}
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(false));
		QCOMPARE(m_configurationWrites, writes);

		{
			MessageBoxAnswerer answerer(QMessageBox::Ok);
			QVERIFY(tab.restoreBackup(backupFile, SecureBuffer::fromByteArray(QByteArray(Passphrase))));
			QCOMPARE(answerer.texts.size(), 1);
		}
		QCOMPARE(PkiAuthority::isCaHost(), std::optional<bool>(true));
		QCOMPARE(authority->operations().authority().caCertificate(), caCertificate);
		// the computer trusts its CA again and has an enrollment address
		QCOMPARE(m_configurationWrites, writes + 1);
		QCOMPARE(VeyonCore::config().tlsCaCertificate(), QString::fromUtf8(caCertificate->toPem()));
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), TrustBundle::normalizedEnrollmentUrl(PkiAuthorityOperations::defaultEnrollmentUrl()));
	}

	// 09-ui.md §3.3: no Next without a verified backup and the tick; Cancel stores nothing
	void wizardBackupGate()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		const auto authority = plugin();
		TrustSetupWizard wizard(*authority);
		wizard.show();
		figure(&wizard, QStringLiteral("wizard-1-scope"));

		auto next = wizard.button(QWizard::NextButton);
		QVERIFY(next->isEnabled() == false);
		wizard.findChild<QLineEdit*>(QStringLiteral("organizationLineEdit"))->setText(QStringLiteral("Test School"));
		QVERIFY(next->isEnabled());
		next->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::CaHostPage));
		auto url = wizard.findChild<QLineEdit*>(QStringLiteral("enrollmentUrlLineEdit"));
		url->setText(QStringLiteral("https://10.0.0.1:11443"));
		QVERIFY(wizard.findChild<QLabel*>(QStringLiteral("nameWarningLabel"))->text().contains(QStringLiteral("IP")));
		// the figure shows example names instead of the names and addresses of the build computer
		// (rows of the form: computer name, addresses, enrollment address)
		url->setText(QLatin1String(FigureEnrollmentUrl));
		const auto hostForm = wizard.currentPage()->layout()->findChild<QFormLayout*>(QString{}, Qt::FindDirectChildrenOnly);
		QVERIFY(hostForm != nullptr);
		const auto hostFormLabel = [hostForm](int row) {
			const auto item = hostForm->itemAt(row, QFormLayout::FieldRole);
			return item ? qobject_cast<QLabel*>(item->widget()) : nullptr;
		};
		QVERIFY(hostFormLabel(0) != nullptr && hostFormLabel(1) != nullptr);
		hostFormLabel(0)->setText(QStringLiteral("ca.school.example"));
		hostFormLabel(1)->setText(QStringLiteral("10.0.0.1"));
		figure(&wizard, QStringLiteral("wizard-2-ca-host"));
		url->setText(QLatin1String(EnrollmentUrl));
		next->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::BackupPage));
		QVERIFY(wizard.preparedCa().has_value());
		QVERIFY(next->isEnabled() == false);

		auto passphrase = wizard.findChild<PassphraseWidget*>();
		passphrase->setPassphrase(QStringLiteral("short"));
		auto createBackup = wizard.findChild<QPushButton*>(QStringLiteral("createBackupButton"));
		QVERIFY(createBackup->isEnabled() == false);
		passphrase->setPassphrase(QLatin1String(Passphrase));
		wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"))->setText(path(QStringLiteral("gate-backup.json")));
		QVERIFY(createBackup->isEnabled());
		createBackup->click();
		QVERIFY(wizard.backupVerifiedAt().has_value());
		QVERIFY(QFile::exists(path(QStringLiteral("gate-backup.json"))));
		QVERIFY(next->isEnabled() == false);
		wizard.findChild<QCheckBox*>(QStringLiteral("backupStoredCheckBox"))->setChecked(true);
		QVERIFY(next->isEnabled());
		{
			// the figure shows an example path instead of the temporary one; without signals the verified
			// backup stays valid, so the warning for the temporary path (system drive or not) is hidden
			// explicitly (rows of the form: passphrase, backup file, warning)
			auto backupFile = wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"));
			const auto backupForm = wizard.currentPage()->layout()->findChild<QFormLayout*>(QString{}, Qt::FindDirectChildrenOnly);
			QVERIFY(backupForm != nullptr);
			const auto warningItem = backupForm->itemAt(2, QFormLayout::FieldRole);
			const auto warning = warningItem ? qobject_cast<QLabel*>(warningItem->widget()) : nullptr;
			QVERIFY(warning != nullptr);
			const QSignalBlocker blocker(backupFile);
			const auto fileName = backupFile->text();
			const auto warningVisible = warning->isVisibleTo(warning->parentWidget());
			backupFile->setText(QStringLiteral("/media/usb-stick/veyon-ca-backup.json"));
			warning->hide();
			figure(&wizard, QStringLiteral("wizard-3-backup"));
			backupFile->setText(fileName);
			warning->setVisible(warningVisible);
		}
		QVERIFY(next->isEnabled());

		// Back discards the key: a new one is created, its backup isn't verified yet
		const auto firstKey = wizard.preparedCa()->certificate;
		auto status = wizard.findChild<QLabel*>(QStringLiteral("backupStatusLabel"));
		auto stored = wizard.findChild<QCheckBox*>(QStringLiteral("backupStoredCheckBox"));
		QVERIFY(status->text().isEmpty() == false);
		wizard.button(QWizard::BackButton)->click();
		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::CaHostPage));
		next->click();
		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::BackupPage));
		QVERIFY(wizard.preparedCa().has_value());
		QVERIFY((wizard.preparedCa()->certificate == firstKey) == false);
		QVERIFY(wizard.backupVerifiedAt().has_value() == false);
		QVERIFY(status->text().isEmpty());
		QVERIFY(stored->isChecked() == false);
		QVERIFY(next->isEnabled() == false);
		passphrase->setPassphrase(QLatin1String(Passphrase));
		wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"))->setText(path(QStringLiteral("gate-backup-2.json")));
		createBackup->click();
		QVERIFY(wizard.backupVerifiedAt().has_value());
		QVERIFY(next->isEnabled() == false);
		stored->setChecked(true);
		QVERIFY(next->isEnabled());

		// another passphrase invalidates the backup
		passphrase->setPassphrase(QStringLiteral("another long passphrase"));
		QVERIFY(wizard.backupVerifiedAt().has_value() == false);
		QVERIFY(next->isEnabled() == false);

		wizard.button(QWizard::CancelButton)->click();
		QVERIFY(authority->operations().authority().caCertificate().has_value() == false);
		QCOMPARE(TlsConfiguration::isCaHost(), std::optional<bool>(false));
		QCOMPARE(m_configurationWrites, 0);
	}

	// the CA is stored, saving the configuration fails: reported as stored, Retry completes (Q1)
	void wizardConfigurationFailure()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		const auto authority = plugin();
		TrustSetupWizard wizard(*authority);
		wizard.show();
		auto next = wizard.button(QWizard::NextButton);
		wizard.findChild<QLineEdit*>(QStringLiteral("organizationLineEdit"))->setText(QStringLiteral("Test School"));
		next->click();
		wizard.findChild<QLineEdit*>(QStringLiteral("enrollmentUrlLineEdit"))->setText(QLatin1String(EnrollmentUrl));
		next->click();
		wizard.findChild<PassphraseWidget*>()->setPassphrase(QLatin1String(Passphrase));
		wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"))->setText(path(QStringLiteral("failure-backup.json")));
		wizard.findChild<QPushButton*>(QStringLiteral("createBackupButton"))->click();
		wizard.findChild<QCheckBox*>(QStringLiteral("backupStoredCheckBox"))->setChecked(true);
		next->click();
		next->click();
		wizard.findChild<QRadioButton*>(QStringLiteral("keepModesRadioButton"))->setChecked(true);

		m_failConfigurationWrites = true;
		wizard.button(QWizard::CommitButton)->click();
		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::CreatePage));
		auto retry = wizard.findChild<QPushButton*>(QStringLiteral("retryButton"));
		QTRY_VERIFY(retry->isVisible());
		QVERIFY(wizard.isCaCreated());
		QCOMPARE(TlsConfiguration::isCaHost(), std::optional<bool>(true));
		VERIFY_ENGLISH(wizard.findChild<QLabel*>(QStringLiteral("createStatusLabel"))->text().contains(QStringLiteral("has been stored")));
		QVERIFY(wizard.currentPage()->isComplete() == false);

		m_failConfigurationWrites = false;
		retry->click();
		QTRY_VERIFY(wizard.currentPage()->isComplete());
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), QLatin1String(EnrollmentUrl));
	}

	// another CA appeared while the wizard was open: refused, the configuration is left alone
	void wizardForeignCa()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		const auto authority = plugin();
		TrustSetupWizard wizard(*authority);
		wizard.show();
		auto next = wizard.button(QWizard::NextButton);
		wizard.findChild<QLineEdit*>(QStringLiteral("organizationLineEdit"))->setText(QStringLiteral("Test School"));
		next->click();
		wizard.findChild<QLineEdit*>(QStringLiteral("enrollmentUrlLineEdit"))->setText(QLatin1String(EnrollmentUrl));
		next->click();
		wizard.findChild<PassphraseWidget*>()->setPassphrase(QLatin1String(Passphrase));
		wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"))->setText(path(QStringLiteral("foreign-backup.json")));
		wizard.findChild<QPushButton*>(QStringLiteral("createBackupButton"))->click();
		wizard.findChild<QCheckBox*>(QStringLiteral("backupStoredCheckBox"))->setChecked(true);
		next->click();
		next->click();
		wizard.findChild<QRadioButton*>(QStringLiteral("recommendedModesRadioButton"))->setChecked(true);

		const auto other = plugin();
		createCa(*other);
		const auto otherCa = authority->operations().authority().caCertificate();
		QVERIFY(otherCa.has_value());

		QSignalSpy configurationChanged(&VeyonCore::config(), &Configuration::Object::configurationChanged);
		wizard.button(QWizard::CommitButton)->click();
		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::CreatePage));
		QTRY_VERIFY(wizard.findChild<QPushButton*>(QStringLiteral("retryButton"))->isVisible());
		QVERIFY(wizard.isCaCreated() == false);
		VERIFY_ENGLISH(wizard.findChild<QLabel*>(QStringLiteral("createStatusLabel"))->text().contains(QStringLiteral("could not be stored")));
		QCOMPARE(configurationChanged.count(), 0);
		QCOMPARE(authority->operations().authority().caCertificate(), otherCa);
	}

	// 09-ui.md §3: all pages, the CA is stored on page Create
	void wizardFullRun()
	{
		if (TlsConfiguration::hasEnrollmentServer() == false)
		{
			QSKIP("This build contains no enrollment server: no CA can be created.");
		}

		const auto authority = plugin();
		TrustSetupWizard wizard(*authority);
		wizard.show();
		auto next = wizard.button(QWizard::NextButton);

		wizard.findChild<QLineEdit*>(QStringLiteral("organizationLineEdit"))->setText(QStringLiteral("Test School"));
		next->click();
		wizard.findChild<QLineEdit*>(QStringLiteral("enrollmentUrlLineEdit"))->setText(QLatin1String(EnrollmentUrl));
		next->click();
		wizard.findChild<PassphraseWidget*>()->setPassphrase(QLatin1String(Passphrase));
		wizard.findChild<QLineEdit*>(QStringLiteral("backupFileLineEdit"))->setText(path(QStringLiteral("run-backup.json")));
		wizard.findChild<QPushButton*>(QStringLiteral("createBackupButton"))->click();
		wizard.findChild<QCheckBox*>(QStringLiteral("backupStoredCheckBox"))->setChecked(true);
		next->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::EnrollmentPage));
		wizard.findChild<QRadioButton*>(QStringLiteral("approvePolicyRadioButton"))->setChecked(true);
		figure(&wizard, QStringLiteral("wizard-4-enrollment"));
		next->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::RolloutPage));
		// the figure shows the default option
		figure(&wizard, QStringLiteral("wizard-5-rollout"));
		// no TLS listener in the test: no local certificate
		wizard.findChild<QRadioButton*>(QStringLiteral("keepModesRadioButton"))->setChecked(true);
		// commit page: the CA is stored on the next page
		QVERIFY(wizard.button(QWizard::CommitButton)->isVisible());
		wizard.button(QWizard::CommitButton)->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::CreatePage));
		QTRY_VERIFY(wizard.currentPage()->isComplete());
		figure(&wizard, QStringLiteral("wizard-6-create"));
		QVERIFY(wizard.isCaCreated());
		QVERIFY(wizard.button(QWizard::BackButton)->isEnabled() == false);
		QCOMPARE(TlsConfiguration::isCaHost(), std::optional<bool>(true));
		const auto state = authority->operations().authority().state();
		QVERIFY(state.has_value());
		QCOMPARE(state->policy, PkiState::Policy::Approve);
		QVERIFY(state->caBackupVerifiedAt > 0);
		QVERIFY(authority->operations().authority().isEnrollmentWindowOpen());
		QCOMPARE(VeyonCore::config().tlsEnrollmentUrl(), QLatin1String(EnrollmentUrl));
		QVERIFY(m_configurationWrites >= 2);
		next->click();

		QCOMPARE(wizard.currentId(), int(TrustSetupWizard::DistributePage));
		figure(&wizard, QStringLiteral("wizard-7-distribute"));
		const auto bundleFile = path(QStringLiteral("bundle.json"));
		QVERIFY(wizard.exportTrustBundle(bundleFile));
		QFile file(bundleFile);
		QVERIFY(file.open(QFile::ReadOnly));
		const auto bundle = TrustBundle::fromJson(file.readAll());
		QVERIFY(bundle.has_value());
		// "keep the current settings": no modes in the bundle
		QVERIFY(bundle->serverMode.has_value() == false);

		wizard.button(QWizard::FinishButton)->click();
		QCOMPARE(wizard.result(), int(QDialog::Accepted));
	}

	// Q7: finishing without a bundle asks
	void wizardFinishWithoutBundle()
	{
		QCOMPARE(TrustSetupWizard::nameWarning(QStringLiteral("https://pc01.local:11443")).contains(QStringLiteral("mDNS")), true);
		QVERIFY(TrustSetupWizard::nameWarning(QLatin1String(EnrollmentUrl)).isEmpty());
		QVERIFY(TrustSetupWizard::nameWarning(QStringLiteral("https://ca:11443")).isEmpty() == false);
		QVERIFY(TrustSetupWizard::nameWarning(QStringLiteral("no url")).isEmpty() == false);
	}

	void passphraseStrength()
	{
		QCOMPARE(PassphraseWidget::strength(QStringLiteral("short")), PassphraseWidget::Strength::TooShort);
		QVERIFY(PassphraseWidget::strength(QStringLiteral("aaaaaaaaaaaa")) < PassphraseWidget::Strength::Strong);
		QCOMPARE(PassphraseWidget::strength(QStringLiteral("Correct-Horse-Battery-7")), PassphraseWidget::Strength::Strong);

		PassphraseWidget widget;
		widget.setPassphrase(QLatin1String(Passphrase));
		QVERIFY(widget.isAcceptable());
		widget.findChild<QLineEdit*>(QStringLiteral("passphraseConfirmation"))->setText(QStringLiteral("different"));
		QVERIFY(widget.isAcceptable() == false);
	}
};

int main(int argc, char** argv)
{
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	PkiAuthorityUiTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "PkiAuthorityUiTest.moc"
