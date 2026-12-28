// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QMessageBox>
#include <QMutex>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include "ConnectionSecurityInfoBar.h"
#include "ConnectionSecurityPage.h"
#include "ConnectionSecurityStatus.h"
#include "FigureLanguage.h"
#include "HardenDialog.h"
#include "MemorySecretStorage.h"
#include "ModalDriver.h"
#include "ObjectDirectory.h"
#include "PinCollectModel.h"
#include "PinCollectTargets.h"
#include "PinEntryDialog.h"
#include "PkiPlugin.h"
#include "PkiTestCertificates.h"
#include "SecretStore.h"
#include "VeyonConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TlsVerificationProbe.h"
#include "pki/TrustBundle.h"

// The configurator and CLI part of the connection security UI (09-ui.md §2, §5, §8, WP8a): the
// settings tab writes and shows the configuration, the collect dialog's model, `veyon-cli tls pins
// remove` and `pins collect --expect` with their exit codes, and the first-start info bar. Works on
// the in-memory configuration only (cleared, never saved).
namespace {

class UnavailableSecretStorage : public MemorySecretStorage
{
public:
	bool isAvailable() override
	{
		return false;
	}
};

class FixedObjectDirectory : public ObjectDirectory
{
	Q_OBJECT
public:
	explicit FixedObjectDirectory(bool addressesAreAuthoritative) :
		ObjectDirectory(nullptr),
		m_addressesAreAuthoritative(addressesAreAuthoritative)
	{
	}

	bool addressesAreAuthoritative() const override
	{
		return m_addressesAreAuthoritative;
	}

	void update() override
	{
	}

	void addHost(const QString& name, const QString& hostAddress, const QString& dnsHostName = {})
	{
		DirectoryObject host(DirectoryObject::Type::Host, name, hostAddress);
		host.setAddressAuthoritative(m_addressesAreAuthoritative);
		host.setDnsHostName(dnsHostName);
		addOrUpdateObject(host, rootObject());
	}

private:
	const bool m_addressesAreAuthoritative;
};

// the CA tabs and status rows of the authority plugin
class FakeExtension : public ConnectionSecurityExtension
{
public:
	bool privileged = false;
	int createCalls = 0;
	int resets = 0;
	PageCallbacks callbacks;

	QList<Tab> createTabs(QWidget* parent, bool privilegedPage, const PageCallbacks& pageCallbacks) override
	{
		privileged = privilegedPage;
		callbacks = pageCallbacks;
		++createCalls;
		QList<Tab> tabs{{QStringLiteral("Certificate authority"), new QLabel(QStringLiteral("CA"), parent), [this]() { ++resets; }},
						{QStringLiteral("Enrollment requests"), new QLabel(QStringLiteral("requests"), parent)}};
		if (createCalls > 1)
		{
			tabs.append({QStringLiteral("Issued certificates"), new QLabel(QStringLiteral("issued"), parent)});
		}
		return tabs;
	}

	bool runTrustSetupWizard(QWidget*, const PageCallbacks&) override
	{
		return false;
	}

	std::optional<QStringList> issuedHostNames() override
	{
		return std::nullopt;
	}

	PkiEnrollmentClient::LocalAuthority* localAuthority() override
	{
		return nullptr;
	}

	QList<StatusRow> caStatusRows() override
	{
		return {{QStringLiteral("Certificate authority"), QStringLiteral("this computer (CN=Veyon CA Test School)")},
				{QStringLiteral("Enrollment"), QStringLiteral("open until 3/1/2027 1:00 PM (policy Approve)")},
				{QStringLiteral("Pending requests"), QStringLiteral("2"), StatusRow::Level::Warning,
				 QStringLiteral("Enrollment requests")}};
	}
};
}

class ConnectionSecurityUiTest : public QObject
{
	Q_OBJECT
private:
	using State = TlsPinCollector::State;
	using Run = CommandLinePluginInterface::RunResult;

	static QByteArray key(char value)
	{
		return QByteArray(32, value);
	}

	static QString fingerprint(char value)
	{
		return QStringLiteral("sha256:") + QString::fromLatin1(key(value).toHex());
	}

	static TlsPinCollector::Entry probedEntry(const QString& host, const QByteArray& spkiSha256, State state = State::New)
	{
		TlsPinCollector::Entry entry{host};
		entry.peerAddress = host;
		entry.pinHost = TlsPeerVerifier::normalizedHost(host);
		entry.spkiSha256 = spkiSha256;
		entry.kind = TlsPinCollector::CertificateKind::SelfSigned;
		entry.state = state;
		return entry;
	}

	static void figure(QWidget* widget, const QString& name)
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
	}

	static TlsPinCollector::Entry unreachableEntry(const QString& host)
	{
		TlsPinCollector::Entry entry{host};
		entry.message = QStringLiteral("Connection refused");
		return entry;
	}

	// a PkiPlugin probing the given keys instead of the network, writing the configuration nowhere
	struct CliFixture
	{
		PkiPlugin plugin;
		QMap<QString, QByteArray> keys;
		int writes = 0;
		PkiPlugin::WriteResult writeResult = PkiPlugin::WriteResult::Written;

		CliFixture()
		{
			plugin.setDirectoryProvider([]() { return nullptr; });
			plugin.setProbe([this](const QString& host, int) {
				return keys.contains(host) ? probedEntry(host, keys.value(host)) : unreachableEntry(host);
			});
			plugin.setConfigurationWriter([this](QString& errorString) {
				++writes;
				if (writeResult == PkiPlugin::WriteResult::InsufficientPrivileges)
				{
					errorString = QStringLiteral("no privileges");
				}
				return writeResult;
			});
		}

		Run pins(const QStringList& arguments)
		{
			return plugin.handle_pins(arguments);
		}
	};

private Q_SLOTS:
	void initTestCase()
	{
		FigureLanguage::setDefaultLocale();
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Configurator,
					  QStringLiteral("ConnectionSecurityUiTest"), VeyonCore::minimalInitialization());
		QVERIFY(FigureLanguage::loadTranslations());
	}

	void init()
	{
		// defaults only, never saved
		VeyonCore::config().clear();
	}

	void settingsRoundTrip()
	{
		ConnectionSecurityPage page;
		page.setPrivileged(true);
		page.resetWidgets();
		page.connectWidgetsToProperties();

		auto serverMode = page.findChild<QComboBox*>(QStringLiteral("tlsServerMode"));
		auto clientMode = page.findChild<QComboBox*>(QStringLiteral("tlsClientMode"));
		auto credentialPolicy = page.findChild<QComboBox*>(QStringLiteral("tlsAllowCredentialsOverUnverifiedChannel"));
		auto ipTargetPolicy = page.findChild<QComboBox*>(QStringLiteral("tlsIpTargetPolicy"));
		QVERIFY(serverMode && clientMode && credentialPolicy && ipTargetPolicy);

		// defaults (03-secretstore-config.md §5)
		QCOMPARE(serverMode->currentData().toInt(), int(VeyonCore::TlsServerMode::Optional));
		QCOMPARE(clientMode->currentData().toInt(), int(VeyonCore::TlsClientMode::Prefer));
		QCOMPARE(credentialPolicy->currentData().toInt(), int(VeyonCore::TlsCredentialPolicy::Auto));
		QCOMPARE(credentialPolicy->currentIndex(), 0);
		QCOMPARE(ipTargetPolicy->currentData().toInt(), int(VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname));

		// widgets → configuration
		serverMode->setCurrentIndex(serverMode->findData(int(VeyonCore::TlsServerMode::Required)));
		clientMode->setCurrentIndex(clientMode->findData(int(VeyonCore::TlsClientMode::Disabled)));
		credentialPolicy->setCurrentIndex(credentialPolicy->findData(int(VeyonCore::TlsCredentialPolicy::Never)));
		ipTargetPolicy->setCurrentIndex(ipTargetPolicy->findData(int(VeyonCore::TlsIpTargetPolicy::RequireIpSan)));
		QCOMPARE(VeyonCore::config().tlsServerMode(), VeyonCore::TlsServerMode::Required);
		QCOMPARE(VeyonCore::config().tlsClientMode(), VeyonCore::TlsClientMode::Disabled);
		QCOMPARE(VeyonCore::config().tlsAllowCredentialsOverUnverifiedChannel(), VeyonCore::TlsCredentialPolicy::Never);
		QCOMPARE(VeyonCore::config().tlsIpTargetPolicy(), VeyonCore::TlsIpTargetPolicy::RequireIpSan);

		// configuration → widgets
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		VeyonCore::config().setTlsAllowCredentialsOverUnverifiedChannel(VeyonCore::TlsCredentialPolicy::Always);
		page.resetWidgets();
		QCOMPARE(serverMode->currentData().toInt(), int(VeyonCore::TlsServerMode::Disabled));
		QCOMPARE(credentialPolicy->currentData().toInt(), int(VeyonCore::TlsCredentialPolicy::Always));

		// an invalid value is shown as what it is handled as, and not written back by the reset
		VeyonCore::config().tlsServerModeProperty().setVariantValue(QStringLiteral("Requierd"));
		page.resetWidgets();
		QCOMPARE(serverMode->currentData().toInt(), int(VeyonCore::TlsServerMode::Required));
		QCOMPARE(VeyonCore::config().tlsServerModeProperty().variantValue().toString(), QStringLiteral("Requierd"));
	}

	void credentialsWarning()
	{
		ConnectionSecurityPage page;
		page.setPrivileged(true);
		page.resetWidgets();
		page.connectWidgetsToProperties();

		auto credentialPolicy = page.findChild<QComboBox*>(QStringLiteral("tlsAllowCredentialsOverUnverifiedChannel"));
		auto warning = page.findChild<QLabel*>(QStringLiteral("credentialsWarningLabel"));
		QVERIFY(credentialPolicy && warning);

		// Auto without trust anchor
		QVERIFY(warning->isHidden() == false);

		credentialPolicy->setCurrentIndex(credentialPolicy->findData(int(VeyonCore::TlsCredentialPolicy::Never)));
		QVERIFY(warning->isHidden());

		credentialPolicy->setCurrentIndex(credentialPolicy->findData(int(VeyonCore::TlsCredentialPolicy::Auto)));
		page.addPinEntries({QStringLiteral("pc01.school.example=") + fingerprint('a')});
		QVERIFY(warning->isHidden());

		credentialPolicy->setCurrentIndex(credentialPolicy->findData(int(VeyonCore::TlsCredentialPolicy::Always)));
		QVERIFY(warning->isHidden() == false);
	}

	void pinnedKeysTable()
	{
		VeyonCore::config().setTlsPinnedFingerprints({QStringLiteral("pc01.school.example=") + fingerprint('a'),
													  fingerprint('b'), QStringLiteral("pc02=bogus")});

		ConnectionSecurityPage page;
		page.setPrivileged(true);
		page.resetWidgets();

		auto table = page.findChild<QTableWidget*>(QStringLiteral("pinnedKeysTable"));
		QVERIFY(table);
		QCOMPARE(table->rowCount(), 3);
		QCOMPARE(table->item(0, 0)->text(), QStringLiteral("pc01.school.example"));
		QCOMPARE(table->item(0, 1)->text(), fingerprint('a'));
		COMPARE_ENGLISH(table->item(0, 2)->text(), QStringLiteral("valid"));
		COMPARE_ENGLISH(table->item(1, 2)->text(), QStringLiteral("ignored: no computer"));
		COMPARE_ENGLISH(table->item(2, 2)->text(), QStringLiteral("ignored: invalid entry"));

		// a new key for the same computer replaces the old one, the rest stays as it is
		page.addPinEntries({QStringLiteral("pc01.school.example=") + fingerprint('c')});
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(),
				 QStringList({fingerprint('b'), QStringLiteral("pc02=bogus"), QStringLiteral("pc01.school.example=") + fingerprint('c')}));
		QCOMPARE(table->rowCount(), 3);
	}

	// adding a pin from a certificate file asks before it replaces the computer's pin (review A6)
	void certificateFilePinAsksBeforeReplacing()
	{
		const auto now = QDateTime::currentDateTimeUtc();
		const auto hostKey = PkiTestCertificates::generateKey();
		PkiTestCertificates::Specification specification;
		specification.subjectAltNames = QStringLiteral("DNS:pc01.school.example");
		const auto certificate = PkiTestCertificates::create(hostKey, specification, hostKey, {}, now);
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto fileName = directory.filePath(QStringLiteral("pc01.pem"));
		QFile file(fileName);
		QVERIFY(file.open(QFile::WriteOnly));
		file.write(certificate.toPem());
		file.close();

		const QStringList previousPins{QStringLiteral("pc01.school.example=") + fingerprint('a')};
		VeyonCore::config().setTlsPinnedFingerprints(previousPins);

		ConnectionSecurityPage page;
		page.setPrivileged(true);
		page.resetWidgets();
		const auto addButton = page.findChild<QPushButton*>(QStringLiteral("addPinFromCertificateButton"));
		QVERIFY(addButton);

		QString question;
		{
			ModalDriver driver({ModalDriver::chooseFile(fileName), ModalDriver::acceptDialog(),
								ModalDriver::answer(QMessageBox::No, &question)});
			addButton->click();
			QVERIFY(driver.isDone());
		}
		QVERIFY2(question.contains(QStringLiteral("pc01.school.example")), qPrintable(question));
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), previousPins);

		{
			ModalDriver driver({ModalDriver::chooseFile(fileName), ModalDriver::acceptDialog(),
								ModalDriver::answer(QMessageBox::Yes)});
			addButton->click();
			QVERIFY(driver.isDone());
		}
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(),
				 QStringList{QStringLiteral("pc01.school.example=") + certificate.spkiFingerprint()});
	}

	// the import confirmation names the TLS modes a bundle sets and marks lowered ones (review A7)
	void trustBundleImportNamesModes()
	{
		const auto now = QDateTime::currentDateTimeUtc();
		const auto caKey = PkiTestCertificates::generateKey();
		TrustBundle bundle;
		bundle.caCertificates = {PkiTestCertificates::createCa(caKey, QStringLiteral("Bundle CA"), now)};
		bundle.serverMode = VeyonCore::TlsServerMode::Disabled;
		bundle.clientMode = VeyonCore::TlsClientMode::Required;
		const auto json = bundle.toJson();
		QVERIFY(json.has_value());
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto fileName = directory.filePath(QStringLiteral("veyon-trust-bundle.json"));
		QFile file(fileName);
		QVERIFY(file.open(QFile::WriteOnly));
		file.write(json->toUnprotectedByteArray());
		file.close();

		auto& configuration = VeyonCore::config();
		configuration.setTlsServerMode(VeyonCore::TlsServerMode::Required);
		configuration.setTlsClientMode(VeyonCore::TlsClientMode::Prefer);

		ConnectionSecurityPage page;
		page.setPrivileged(true);
		page.resetWidgets();
		const auto importButton = page.findChild<QPushButton*>(QStringLiteral("importTrustBundleButton"));
		QVERIFY(importButton);
		const auto serverModeComboBox = page.findChild<QComboBox*>(QStringLiteral("tlsServerMode"));
		const auto clientModeComboBox = page.findChild<QComboBox*>(QStringLiteral("tlsClientMode"));
		const auto modeText = [](const QComboBox* comboBox, int value) {
			return comboBox->itemText(comboBox->findData(value));
		};

		QString question;
		{
			ModalDriver driver({ModalDriver::chooseFile(fileName), ModalDriver::answer(QMessageBox::No, &question)});
			importButton->click();
			QVERIFY(driver.isDone());
		}
		const auto questionLines = question.split(QLatin1Char('\n'));
		const auto serverLine = QStringLiteral("Incoming connections: %1").arg(modeText(serverModeComboBox, int(VeyonCore::TlsServerMode::Disabled)));
		const auto clientLine = QStringLiteral("Outgoing connections: %1").arg(modeText(clientModeComboBox, int(VeyonCore::TlsClientMode::Required)));
		VERIFY2_ENGLISH(std::any_of(questionLines.cbegin(), questionLines.cend(), [&](const QString& line) {
			return line.startsWith(serverLine) && line.contains(QStringLiteral("less secure"));
		}),
						qPrintable(question));
		VERIFY2_ENGLISH(questionLines.contains(clientLine), qPrintable(question));
		QVERIFY(question.contains(QStringLiteral("Bundle CA")));
		// refused: nothing changed
		QVERIFY(configuration.tlsCaCertificate().isEmpty());
		QCOMPARE(configuration.tlsServerMode(), VeyonCore::TlsServerMode::Required);

		{
			ModalDriver driver({ModalDriver::chooseFile(fileName), ModalDriver::answer(QMessageBox::Yes),
								ModalDriver::answer(QMessageBox::Ok)});
			importButton->click();
			QVERIFY(driver.isDone());
		}
		QVERIFY(configuration.tlsCaCertificate().contains(QStringLiteral("BEGIN CERTIFICATE")));
		QCOMPARE(configuration.tlsServerMode(), VeyonCore::TlsServerMode::Disabled);
		QCOMPARE(configuration.tlsClientMode(), VeyonCore::TlsClientMode::Required);
	}

	void privilegeHandling()
	{
		ConnectionSecurityPage page;
		page.setPrivileged(false);

		QVERIFY(page.findChild<QLabel*>(QStringLiteral("privilegeInfoLabel"))->isHidden() == false);
		QVERIFY(page.findChild<QComboBox*>(QStringLiteral("tlsServerMode"))->isEnabled() == false);
		QVERIFY(page.findChild<QWidget*>(QStringLiteral("collectPinsButton"))->isEnabled() == false);
		QVERIFY(page.findChild<QWidget*>(QStringLiteral("importTrustBundleButton"))->isEnabled() == false);
		// the status tab stays functional
		QVERIFY(page.findChild<QWidget*>(QStringLiteral("checkButton"))->isEnabled());

		page.setPrivileged(true);
		QVERIFY(page.findChild<QLabel*>(QStringLiteral("privilegeInfoLabel"))->isHidden());
		QVERIFY(page.findChild<QComboBox*>(QStringLiteral("tlsServerMode"))->isEnabled());
	}

	void pinEntryValidation()
	{
		QCOMPARE(PinEntryDialog::pinEntry(QStringLiteral(" PC01.School.Example. "), fingerprint('a').toUpper().replace(QStringLiteral("SHA256"), QStringLiteral("sha256"))),
				 QStringLiteral("pc01.school.example=") + fingerprint('a'));
		QCOMPARE(PinEntryDialog::pinEntry(QStringLiteral("10.1.2.3"), fingerprint('a')), QStringLiteral("10.1.2.3=") + fingerprint('a'));

		QString errorMessage;
		QVERIFY(PinEntryDialog::pinEntry({}, fingerprint('a'), &errorMessage).has_value() == false);
		QVERIFY(errorMessage.isEmpty() == false);
		QVERIFY(PinEntryDialog::pinEntry(QStringLiteral("pc01"), QStringLiteral("sha256:abcd")).has_value() == false);
		QVERIFY(PinEntryDialog::pinEntry(QStringLiteral("pc01"), QString::fromLatin1(key('a').toHex())).has_value() == false);
	}

	void networkRanges()
	{
		QCOMPARE(PinCollectTargets::networkRangeAddresses(QStringLiteral("192.168.1.0/30")),
				 QStringList({QStringLiteral("192.168.1.1"), QStringLiteral("192.168.1.2")}));
		QCOMPARE(PinCollectTargets::networkRangeAddresses(QStringLiteral("10.0.0.254-10.0.1.1")),
				 QStringList({QStringLiteral("10.0.0.254"), QStringLiteral("10.0.0.255"), QStringLiteral("10.0.1.0"),
							  QStringLiteral("10.0.1.1")}));
		QCOMPARE(PinCollectTargets::networkRangeAddresses(QStringLiteral("10.0.0.7/32")), QStringList({QStringLiteral("10.0.0.7")}));
		QCOMPARE(PinCollectTargets::networkRangeAddresses(QStringLiteral("10.0.0.0/24"))->size(), 254);
		QCOMPARE(PinCollectTargets::networkRangesAddresses(QStringLiteral(" 10.0.0.1, 10.0.0.1-10.0.0.2 ")),
				 QStringList({QStringLiteral("10.0.0.1"), QStringLiteral("10.0.0.2")}));
		QCOMPARE(PinCollectTargets::networkRangesAddresses({}), QStringList());

		for (const auto& invalid : {QStringLiteral("10.0.0.0/8"), QStringLiteral("10.0.0.2-10.0.0.1"), QStringLiteral("10.1"),
									QStringLiteral("0x7f.0.0.1"), QStringLiteral("010.1.1.1"), QStringLiteral("10.0.0.0/33"), QStringLiteral("fe80::1/64"),
									QStringLiteral("pc01")})
		{
			QString errorMessage;
			QVERIFY2(PinCollectTargets::networkRangeAddresses(invalid, &errorMessage).has_value() == false, qPrintable(invalid));
			QVERIFY(errorMessage.isEmpty() == false);
		}
	}

	void networkRangePinHost()
	{
		const auto bound = [](ObjectDirectory* directory, const QString& reverseName,
							  const QStringList& certificateNames = {QStringLiteral("pc09.example.org")}) {
			auto entry = probedEntry(QStringLiteral("10.0.0.9"), key('d'));
			entry.certificateNames = certificateNames;
			PinCollectTargets::bindNetworkRangeEntry(PinCollectTargets::networkRangeHosts(directory), entry, reverseName);
			return entry;
		};

		// no directory: the (forward-confirmed) reverse DNS name, as the master would connect by name
		auto entry = bound(nullptr, QStringLiteral("PC09.example.org"));
		QCOMPARE(entry.pinHost, QStringLiteral("pc09.example.org"));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry));

		// a name the certificate does not contain (stale or forged reverse DNS): offered, not checked
		entry = bound(nullptr, QStringLiteral("pc05.example.org"));
		QCOMPARE(entry.pinHost, QStringLiteral("pc05.example.org"));
		QVERIFY(PinCollectModel::isCheckable(entry));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry) == false);

		// no name: pinned for the address, but the administrator has to check it
		entry = bound(nullptr, {});
		QCOMPARE(entry.pinHost, QStringLiteral("10.0.0.9"));
		QVERIFY(PinCollectModel::isCheckable(entry));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry) == false);

		// the directory lists the computer by the address: the master connects to the address
		FixedObjectDirectory byAddress(true);
		byAddress.addHost(QStringLiteral("PC 09"), QStringLiteral("10.0.0.9"));
		entry = bound(&byAddress, QStringLiteral("pc09.example.org"));
		QCOMPARE(entry.pinHost, QStringLiteral("10.0.0.9"));
		QCOMPARE(entry.directoryName, QStringLiteral("PC 09"));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry));

		// the directory lists the computer by its short name
		FixedObjectDirectory byShortName(true);
		byShortName.addHost(QStringLiteral("PC 09"), QStringLiteral("PC09"));
		entry = bound(&byShortName, QStringLiteral("pc09.example.org"));
		QCOMPARE(entry.pinHost, QStringLiteral("pc09"));
		QCOMPARE(entry.directoryName, QStringLiteral("PC 09"));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry));

		// the directory lists the full name, the reverse DNS name is the short one
		FixedObjectDirectory byFullName(true);
		byFullName.addHost(QStringLiteral("PC 09"), QStringLiteral("pc09.example.org"));
		entry = bound(&byFullName, QStringLiteral("pc09"));
		QCOMPARE(entry.pinHost, QStringLiteral("pc09.example.org"));
		QVERIFY(PinCollectModel::isCheckedByDefault(entry));

		// a name the directory does not list: the pin would apply to no connection
		entry = bound(&byFullName, QStringLiteral("pc10.example.org"), {QStringLiteral("pc10.example.org")});
		QVERIFY(PinCollectModel::isCheckedByDefault(entry) == false);

		// scanned hosts are never pinned (05-tls.md §5.7), listed or not
		FixedObjectDirectory scanned(false);
		scanned.addHost(QStringLiteral("pc09"), QStringLiteral("10.0.0.9"));
		entry = bound(&scanned, QStringLiteral("pc09.example.org"));
		QVERIFY(PinCollectModel::isCheckable(entry) == false);
		FixedObjectDirectory emptyScanned(false);
		entry = bound(&emptyScanned, QStringLiteral("pc09.example.org"));
		QVERIFY(PinCollectModel::isCheckable(entry) == false);
	}

	void collectModel()
	{
		auto differs = probedEntry(QStringLiteral("pc02"), key('b'), State::Differs);
		auto scanned = probedEntry(QStringLiteral("10.0.0.9"), key('d'));
		scanned.acceptable = false;

		PinCollectModel model;
		model.setEntries({probedEntry(QStringLiteral("pc01"), key('a')), differs,
						  probedEntry(QStringLiteral("pc03"), key('c'), State::Matches),
						  probedEntry(QStringLiteral("pc04"), key('e'), State::Conflict), scanned,
						  unreachableEntry(QStringLiteral("pc05"))});

		QCOMPARE(model.rowCount(), 6);
		QCOMPARE(model.columnCount(), int(PinCollectModel::Column::Count));

		const auto checkState = [&model](int row) { return model.data(model.index(row, 0), Qt::CheckStateRole); };
		// new: checked; differs: unchecked, highlighted, with the warning
		QCOMPARE(checkState(0).toInt(), int(Qt::Checked));
		QCOMPARE(checkState(1).toInt(), int(Qt::Unchecked));
		QVERIFY(model.data(model.index(1, 0), Qt::BackgroundRole).isValid());
		QVERIFY(model.data(model.index(1, 3), Qt::ToolTipRole).toString().contains(PinCollectModel::changedKeyWarning()));
		QVERIFY(model.data(model.index(0, 0), Qt::BackgroundRole).isValid() == false);
		// names from the network or the directory are never rich text
		auto markup = probedEntry(QStringLiteral("pc06"), key('f'));
		markup.directoryName = QStringLiteral("<img src=\"x.png\"><b>pc06</b>");
		PinCollectModel markupModel;
		markupModel.setEntries({markup});
		const auto toolTip = markupModel.data(markupModel.index(0, 0), Qt::ToolTipRole).toString();
		QVERIFY(toolTip.contains(QLatin1String("&lt;img")));
		QVERIFY(toolTip.contains(QLatin1String("<img")) == false);
		// matches, conflicts, unacceptable and unreachable rows can't be checked
		for (int row = 2; row < 6; ++row)
		{
			QVERIFY(checkState(row).isValid() == false);
			QVERIFY(model.flags(model.index(row, 0)).testFlag(Qt::ItemIsUserCheckable) == false);
			QVERIFY(model.setData(model.index(row, 0), Qt::Checked, Qt::CheckStateRole) == false);
		}

		QCOMPARE(model.data(model.index(0, int(PinCollectModel::Column::Fingerprint))).toString(), fingerprint('a'));
		COMPARE_ENGLISH(model.data(model.index(0, int(PinCollectModel::Column::Certificate))).toString(), QStringLiteral("self-signed"));
		COMPARE_ENGLISH(model.data(model.index(1, int(PinCollectModel::Column::State))).toString(), QStringLiteral("differs"));
		COMPARE_ENGLISH(model.data(model.index(5, int(PinCollectModel::Column::State))).toString(), QStringLiteral("unreachable"));

		QCOMPARE(model.checkedEntries().size(), 1);
		QCOMPARE(model.checkedEntries().first().pinHost, QStringLiteral("pc01"));

		// accepting a changed key is a deliberate step
		QSignalSpy checkedEntriesChangedSpy(&model, &PinCollectModel::checkedEntriesChanged);
		QVERIFY(model.setData(model.index(1, 0), Qt::Checked, Qt::CheckStateRole));
		QCOMPARE(checkedEntriesChangedSpy.count(), 1);
		QCOMPARE(model.checkedEntries().size(), 2);
		QVERIFY(model.setData(model.index(0, 0), Qt::Unchecked, Qt::CheckStateRole));
		QCOMPARE(model.checkedEntries().size(), 1);
		QCOMPARE(model.checkedEntries().first().pinHost, QStringLiteral("pc02"));
	}

	void pinsRemove()
	{
		const QString pc01 = QStringLiteral("pc01.school.example=") + fingerprint('a');
		const QString pc01Second = QStringLiteral("pc01.school.example=") + fingerprint('b');
		const QString pc02 = QStringLiteral("pc02.school.example=") + fingerprint('c');
		VeyonCore::config().setTlsPinnedFingerprints({pc01, pc02, pc01Second});

		CliFixture cli;

		// all pins of the computer, the name is normalised
		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("PC01.School.Example.")}), Run::Successful);
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), QStringList({pc02}));
		QCOMPARE(cli.writes, 1);
		QCOMPARE(cli.plugin.exitCode(Run::Successful), 0);

		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("pc01.school.example")}), Run::Failed);
		QCOMPARE(cli.plugin.exitCode(Run::Failed), 1);
		QCOMPARE(cli.pins({QStringLiteral("remove")}), Run::NotEnoughArguments);
		QCOMPARE(cli.plugin.exitCode(Run::NotEnoughArguments), 2);
		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("bad host name")}), Run::InvalidArguments);
		QCOMPARE(cli.plugin.exitCode(Run::InvalidArguments), 2);
		QCOMPARE(cli.writes, 1);

		// entries that can't be parsed have no host: --invalid removes them, and only them
		const QString bare = fingerprint('d');
		const QString malformed = QStringLiteral("pc03=sha256:1234");
		VeyonCore::config().setTlsPinnedFingerprints({pc02, bare, malformed});
		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("--invalid")}), Run::Successful);
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), QStringList({pc02}));
		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("--invalid")}), Run::Failed);

		cli.writeResult = PkiPlugin::WriteResult::InsufficientPrivileges;
		QCOMPARE(cli.pins({QStringLiteral("remove"), QStringLiteral("pc02.school.example")}), Run::InsufficientPrivileges);
		QCOMPARE(cli.plugin.exitCode(Run::InsufficientPrivileges), 3);
	}

	void collectExpect()
	{
		const QString pc01Old = QStringLiteral("pc01=") + fingerprint('a');
		VeyonCore::config().setTlsPinnedFingerprints({pc01Old});

		CliFixture cli;
		cli.keys[QStringLiteral("pc01")] = key('b');
		cli.keys[QStringLiteral("pc02")] = key('c');

		// a changed key is never replaced without having been reviewed, which a script must not take for
		// success
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--accept-changed"), QStringLiteral("pc01")}), Run::Failed);
		QCOMPARE(cli.writes, 0);
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), QStringList({pc01Old}));

		// a different key than the reviewed one: nothing is written, not even the new computer
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--accept-changed"), QStringLiteral("--accept-new"),
						   QStringLiteral("--expect"), QStringLiteral("pc01=") + fingerprint('x'), QStringLiteral("pc01"),
						   QStringLiteral("pc02")}),
				 Run::Failed);
		QCOMPARE(cli.writes, 0);

		// --expect also applies to new computers
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--accept-new"),
						   QStringLiteral("--expect=pc02=") + fingerprint('x'), QStringLiteral("pc02")}),
				 Run::Failed);
		QCOMPARE(cli.writes, 0);

		// the reviewed key
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--accept-changed"), QStringLiteral("--expect"),
						   QStringLiteral("PC01=") + fingerprint('b').toUpper().replace(QStringLiteral("SHA256"), QStringLiteral("sha256")),
						   QStringLiteral("pc01"), QStringLiteral("pc02")}),
				 Run::Successful);
		QCOMPARE(cli.writes, 1);
		QCOMPARE(VeyonCore::config().tlsPinnedFingerprints(), QStringList({QStringLiteral("pc01=") + fingerprint('b')}));

		// usage errors
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--expect"), QStringLiteral("pc01=sha256:12"), QStringLiteral("pc01")}),
				 Run::InvalidArguments);
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--expect"), fingerprint('b'), QStringLiteral("pc01")}),
				 Run::InvalidArguments);
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--expect"), QStringLiteral("pc03=") + fingerprint('b'),
						   QStringLiteral("pc01")}),
				 Run::InvalidArguments);
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--expect"), QStringLiteral("pc01=") + fingerprint('b'),
						   QStringLiteral("--expect"), QStringLiteral("pc01=") + fingerprint('c'), QStringLiteral("pc01")}),
				 Run::InvalidArguments);
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--expect")}), Run::InvalidArguments);

		// unreachable computers (exit code 5)
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("pc09")}), Run::Unreachable);
		QCOMPARE(cli.pins({QStringLiteral("collect"), QStringLiteral("--accept-new"), QStringLiteral("--expect"),
						   QStringLiteral("pc09=") + fingerprint('b'), QStringLiteral("pc02"), QStringLiteral("pc09")}),
				 Run::Unreachable);
		QCOMPARE(cli.plugin.exitCode(Run::Unreachable), 5);
		QCOMPARE(cli.writes, 1);
	}

	void infoBar()
	{
		auto& configuration = VeyonCore::config();
		const auto now = QDateTime::currentDateTimeUtc();

		// the defaults after an upgrade: TLS optional, no CA, no pins
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, {}, now));
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, now.addDays(-10), now) == false);
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, now.addDays(-ConnectionSecurityInfoBar::DismissDays), now));
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, now.addDays(5), now));

		configuration.setTlsPinnedFingerprints({QStringLiteral("pc01=") + fingerprint('a')});
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, {}, now) == false);

		// an empty list stored as [""] is no trust anchor
		configuration.setTlsPinnedFingerprints({QString()});
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, {}, now));

		configuration.setTlsPinnedFingerprints({});
		configuration.setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		QVERIFY(ConnectionSecurityInfoBar::shouldShow(configuration, {}, now) == false);

		QVERIFY(ConnectionSecurityInfoBar::text(true).size() > ConnectionSecurityInfoBar::text(false).size());

		// the sentence about passwords sent over unverified connections only where they are sent (review A10)
		ConnectionSecurityInfoBar infoBar;
		const auto textLabel = infoBar.findChild<QLabel*>(QStringLiteral("textLabel"));
		QVERIFY(textLabel);
		configuration.setAuthenticationMethod(VeyonCore::AuthenticationMethod::LogonAuthentication);
		configuration.setTlsAllowCredentialsOverUnverifiedChannel(VeyonCore::TlsCredentialPolicy::Always);
		infoBar.updateFromConfiguration(configuration);
		QCOMPARE(textLabel->text(), ConnectionSecurityInfoBar::text(true));
		configuration.setTlsAllowCredentialsOverUnverifiedChannel(VeyonCore::TlsCredentialPolicy::Never);
		infoBar.updateFromConfiguration(configuration);
		QCOMPARE(textLabel->text(), ConnectionSecurityInfoBar::text(false));
		configuration.setAuthenticationMethod(VeyonCore::AuthenticationMethod::KeyFileAuthentication);
		configuration.setTlsAllowCredentialsOverUnverifiedChannel(VeyonCore::TlsCredentialPolicy::Always);
		infoBar.updateFromConfiguration(configuration);
		QCOMPARE(textLabel->text(), ConnectionSecurityInfoBar::text(false));
	}

	void statusExpiry()
	{
		using Level = ConnectionSecurityStatus::Level;
		const auto& configuration = VeyonCore::config();
		const auto now = QDateTime::currentDateTimeUtc();

		TlsHostCredentials::CredentialStatus status;
		status.error = TlsHostCredentials::Error::None;
		status.notBefore = now.addDays(-30);
		status.notAfter = now.addDays(200);
		QCOMPARE(ConnectionSecurityStatus::hostCertificate(configuration, status, now).state.level, Level::Normal);

		status.notAfter = now.addDays(5);
		QCOMPARE(ConnectionSecurityStatus::hostCertificate(configuration, status, now).state.level, Level::Warning);

		// later today: no "0 days"
		status.notAfter = now.addSecs(60);
		const auto today = ConnectionSecurityStatus::hostCertificate(configuration, status, now).state;
		QCOMPARE(today.level, Level::Warning);
		QVERIFY(today.text.contains(QLatin1Char('0')) == false);

		// the cached status (Error::None) went stale while the page stayed open
		const auto expired = ConnectionSecurityStatus::hostCertificate(configuration, status, now.addSecs(120)).state;
		QCOMPARE(expired.level, Level::Error);
		QCOMPARE(expired.text, ConnectionSecurityStatus::tr("expired"));
	}

	// the enrollment row gives feedback while the enrollment client works (no blind waiting)
	void statusEnrollment()
	{
		using Level = ConnectionSecurityStatus::Level;
		using State = PkiEnrollmentClientState;
		auto& configuration = VeyonCore::config();
		const auto previousUrl = configuration.tlsEnrollmentUrl();
		const auto now = QDateTime::currentDateTimeUtc();

		// nothing configured, client inactive: no row
		configuration.setTlsEnrollmentUrl({});
		QCOMPARE(ConnectionSecurityStatus::enrollment(configuration, State{}, now).visible, false);

		configuration.setTlsEnrollmentUrl(QStringLiteral("https://ca.school.example:11010"));

		// configured, the service hasn't started yet: busy
		auto enrollment = ConnectionSecurityStatus::enrollment(configuration, State{}, now);
		QVERIFY(enrollment.visible);
		QVERIFY(enrollment.busy);
		QVERIFY(enrollment.state.text.contains(QStringLiteral("https://ca.school.example:11010")));

		State state;
		state.phase = State::Phase::Enrolling;
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QVERIFY(enrollment.busy);
		QCOMPARE(enrollment.state.level, Level::Normal);

		state.phase = State::Phase::Pending;
		state.pendingReference = QStringLiteral("01234567");
		state.nextAttempt = now.addSecs(60).toSecsSinceEpoch();
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QVERIFY(enrollment.busy);
		QVERIFY(enrollment.state.text.contains(QStringLiteral("01234567")));
		QVERIFY(enrollment.state.text.contains(QStringLiteral("0123456789abcdef0123")) == false);

		// a failed attempt with a long backoff: warning, not busy
		state.phase = State::Phase::Enrolling;
		state.pendingReference.clear();
		state.lastResult = State::Result::EnrollmentClosed;
		state.lastError = QStringLiteral("the enrollment window is closed");
		state.nextAttempt = now.addSecs(3600).toSecsSinceEpoch();
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QCOMPARE(enrollment.busy, false);
		QCOMPARE(enrollment.state.level, Level::Warning);
		QVERIFY(enrollment.state.text.contains(state.lastError));

		state.phase = State::Phase::Failed;
		QCOMPARE(ConnectionSecurityStatus::enrollment(configuration, state, now).state.level, Level::Error);

		// a cloned or renamed computer still presenting the certificate of the other one
		state.foreignCertificate = true;
		state.phase = State::Phase::Enrolling;
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QCOMPARE(enrollment.state.level, Level::Warning);
		VERIFY_ENGLISH(enrollment.state.text.contains(QStringLiteral("another computer")));
		QVERIFY(enrollment.state.text.contains(state.lastError));
		state.phase = State::Phase::Pending;
		state.pendingReference = QStringLiteral("01234567");
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QCOMPARE(enrollment.state.level, Level::Warning);
		VERIFY_ENGLISH(enrollment.state.text.contains(QStringLiteral("another computer")));
		state.pendingReference.clear();
		state.foreignCertificate = false;

		state.phase = State::Phase::Enrolled;
		state.lastResult = State::Result::Issued;
		state.lastContact = now.toSecsSinceEpoch();
		enrollment = ConnectionSecurityStatus::enrollment(configuration, state, now);
		QCOMPARE(enrollment.busy, false);
		QCOMPARE(enrollment.state.level, Level::Normal);

		// unreadable state file
		enrollment = ConnectionSecurityStatus::enrollment(configuration, std::nullopt, now);
		QCOMPARE(enrollment.state.level, Level::Warning);

		configuration.setTlsEnrollmentUrl(previousUrl);
	}

	void statusCaValidity()
	{
		using Level = ConnectionSecurityStatus::Level;
		auto& configuration = VeyonCore::config();
		const auto now = QDateTime::currentDateTimeUtc();

		const auto caKey = PkiTestCertificates::generateKey();
		const auto caCertificate = PkiTestCertificates::createCa(caKey, QStringLiteral("Test CA"), now);
		configuration.setTlsCaCertificate(QString::fromUtf8(caCertificate.toPem()));

		const auto valid = ConnectionSecurityStatus::trustAnchors(configuration, now);
		QCOMPARE(valid.level, Level::Normal);
		QVERIFY(valid.text.contains(QStringLiteral("Test CA")));

		const auto expired = ConnectionSecurityStatus::trustAnchors(configuration, caCertificate.notAfter().addSecs(1));
		QCOMPARE(expired.level, Level::Error);
		QVERIFY(expired.text.contains(ConnectionSecurityStatus::tr("expired")));

		const auto notYetValid = ConnectionSecurityStatus::trustAnchors(configuration, caCertificate.notBefore().addSecs(-1));
		QCOMPARE(notYetValid.level, Level::Error);
		QVERIFY(notYetValid.text.contains(ConnectionSecurityStatus::tr("not yet valid")));
	}
	// `veyon-cli tls show|fingerprint` (09-ui.md §8)
	void cliCertificateFiles()
	{
		const auto now = QDateTime::currentDateTimeUtc();
		const auto caKey = PkiTestCertificates::generateKey();
		const auto caCertificate = PkiTestCertificates::createCa(caKey, QStringLiteral("Test CA"), now);
		QVERIFY(caCertificate.isNull() == false);

		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto writeFile = [&directory](const QString& name, const QByteArray& data) {
			QFile file(directory.filePath(name));
			[&] { QVERIFY(file.open(QFile::WriteOnly)); }();
			file.write(data);
			return file.fileName();
		};
		const auto pemFile = writeFile(QStringLiteral("ca.pem"), caCertificate.toPem() + caCertificate.toPem());
		const auto derFile = writeFile(QStringLiteral("ca.der"), caCertificate.toDer());
		const auto garbageFile = writeFile(QStringLiteral("garbage.pem"), QByteArrayLiteral("-----BEGIN CERTIFICATE-----\nxx\n"));

		CliFixture cli;
		QCOMPARE(cli.plugin.handle_show({pemFile}), Run::NoResult);
		QCOMPARE(cli.plugin.handle_show({derFile}), Run::NoResult);
		QCOMPARE(cli.plugin.handle_show({garbageFile}), Run::Failed);
		QCOMPARE(cli.plugin.handle_show({directory.filePath(QStringLiteral("missing"))}), Run::Failed);
		QCOMPARE(cli.plugin.handle_show({}), Run::NotEnoughArguments);
		QCOMPARE(cli.plugin.handle_show({pemFile, derFile}), Run::InvalidArguments);

		QCOMPARE(cli.plugin.handle_fingerprint({derFile}), Run::NoResult);
		QCOMPARE(cli.plugin.handle_fingerprint({garbageFile}), Run::Failed);
		QCOMPARE(cli.plugin.handle_fingerprint({}), Run::NotEnoughArguments);
	}

	void cliPinsJson()
	{
		const QString pc01 = QStringLiteral("pc01.school.example=") + fingerprint('a');
		VeyonCore::config().setTlsPinnedFingerprints({pc01, QStringLiteral("broken")});

		CliFixture cli;
		QCOMPARE(cli.pins({QStringLiteral("list")}), Run::Successful);
		QCOMPARE(cli.pins({QStringLiteral("list"), QStringLiteral("--json")}), Run::NoResult);
		QCOMPARE(cli.pins({QStringLiteral("list"), QStringLiteral("--xml")}), Run::InvalidArguments);
	}

	// `veyon-cli tls enroll`: exit status for the state after the step (09-ui.md §8)
	void cliEnroll()
	{
		using State = PkiEnrollmentClientState;
		const auto state = [](State::Phase phase, State::Result result) {
			State value;
			value.phase = phase;
			value.lastResult = result;
			return value;
		};

		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Enrolled, State::Result::Issued)), Run::Successful);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Pending, State::Result::Pending)), Run::Successful);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Enrolling, State::Result::Unreachable)), Run::Unreachable);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Renewing, State::Result::Unreachable)), Run::Unreachable);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Enrolling, State::Result::Denied)), Run::Failed);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Enrolling, State::Result::EnrollmentClosed)), Run::Failed);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Enrolling, State::Result::InvalidToken)), Run::Failed);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Failed, State::Result::LocalError)), Run::Failed);
		QCOMPARE(PkiPlugin::enrollmentResult(state(State::Phase::Inactive, State::Result::None)), Run::Failed);

		MemorySecretStorage storage;
		SecretStore::setTestBackend(&storage, VeyonCore::InitializationFlag::SecretStore);

		CliFixture cli;
		auto steps = 0;
		auto next = state(State::Phase::Pending, State::Result::Pending);
		next.pendingId = QString(32, QLatin1Char('a'));
		cli.plugin.setEnrollmentStep([&](VeyonConfiguration&) {
			++steps;
			return next;
		});
		QCOMPARE(cli.plugin.handle_enroll({}), Run::Successful);
		next = state(State::Phase::Enrolling, State::Result::Unreachable);
		QCOMPARE(cli.plugin.handle_enroll({}), Run::Unreachable);
		QCOMPARE(cli.plugin.exitCode(Run::Unreachable), 5);
		next = state(State::Phase::Inactive, State::Result::None);
		QCOMPARE(cli.plugin.handle_enroll({}), Run::Failed);
		QCOMPARE(cli.plugin.handle_enroll({QStringLiteral("--now")}), Run::InvalidArguments);
		QCOMPARE(steps, 3);

		UnavailableSecretStorage unavailable;
		SecretStore::setTestBackend(&unavailable, VeyonCore::InitializationFlag::SecretStore);
		QCOMPARE(cli.plugin.handle_enroll({}), Run::InsufficientPrivileges);
		QCOMPARE(steps, 3);

		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	// `veyon-cli tls check`: the rows of the Check button, exit 1 only with errors
	void cliCheck()
	{
		// neither this computer's certificate nor its enrollment.json
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		VeyonCore::config().setTlsHostCertificateFile(directory.filePath(QStringLiteral("host.pem")));

		CliFixture cli;
		auto probes = 0;
		TlsPinCollector::Entry entry;
		entry.state = TlsPinCollector::State::Unreachable;
		cli.plugin.setLocalServerProbe([&](int) {
			++probes;
			return entry;
		});

		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Disabled);
		QCOMPARE(cli.plugin.handle_check({}), Run::NoResult);
		QCOMPARE(probes, 0);
		QCOMPARE(cli.plugin.handle_check({QStringLiteral("--verbose")}), Run::InvalidArguments);

		// the own server presents a key that isn't this computer's certificate
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Optional);
		entry.state = TlsPinCollector::State::New;
		entry.spkiSha256 = QByteArray(32, 'x');
		QCOMPARE(cli.plugin.handle_check({}), Run::Failed);
		QCOMPARE(probes, 1);

		const auto rows = ConnectionSecurityStatus::check(VeyonCore::config(), {}, [&entry](int) { return entry; });
		QVERIFY(std::any_of(rows.cbegin(), rows.cend(), [](const ConnectionSecurityStatus::Row& row) {
			return row.level == ConnectionSecurityStatus::Level::Error;
		}));
	}
	// 09-ui.md §4: mocked probe, summary, confirmation for unverified hosts, Required modes
	void hardenDialog()
	{
		QStringList saved;
		int pendingAsked = 0;
		HardenDialog::Dependencies dependencies;
		dependencies.issuedHostNames = QStringList{QStringLiteral("pc01.school.example"), QStringLiteral("pc02.school.example"),
												   QStringLiteral("pc03.school.example")};
		dependencies.privileged = true;
		dependencies.probe = [](const TlsPeerVerifier::Target& target, int, const TlsClientPolicy&, const std::atomic_bool*) {
			TlsVerificationProbe::Result result{target.host};
			if (target.host.startsWith(QLatin1String("pc01")))
			{
				result.state = TlsVerificationProbe::State::Verified;
			}
			else if (target.host.startsWith(QLatin1String("pc02")))
			{
				result.state = TlsVerificationProbe::State::Rejected;
				result.error = TlsError::UntrustedCa;
				result.message = QStringLiteral("untrusted");
			}
			return result;
		};
		dependencies.applyPendingChanges = [&pendingAsked]() {
			++pendingAsked;
			return true;
		};
		dependencies.saveConfiguration = [&saved]() {
			saved.append(QString::number(int(VeyonCore::config().tlsServerMode())));
			return true;
		};

		HardenDialog dialog(dependencies);
		QCOMPARE(dialog.targetHosts().size(), 3);
		QVERIFY(dialog.applyButton()->isEnabled() == false);

		QSignalSpy finished(&dialog, &HardenDialog::testFinished);
		dialog.runTest();
		QVERIFY(finished.wait(5000));
		COMPARE_ENGLISH(dialog.summary(), QStringLiteral("1 of 3 computers verified (1 not reachable)"));
		QCOMPARE(dialog.unverifiedHosts().size(), 1);
		QVERIFY(dialog.applyButton()->isEnabled());
		figure(&dialog, QStringLiteral("harden-dialog"));

		// refusing the confirmation changes nothing
		{
			ModalDriver driver({ModalDriver::answer(QMessageBox::No)});
			QVERIFY(dialog.applyRequiredModes() == false);
			QVERIFY(driver.isDone());
		}
		QVERIFY(saved.isEmpty());
		QVERIFY(VeyonCore::config().tlsServerMode() != VeyonCore::TlsServerMode::Required);

		QString confirmation;
		{
			ModalDriver driver({ModalDriver::answer(QMessageBox::Yes, &confirmation), ModalDriver::answer(QMessageBox::Ok)});
			QVERIFY(dialog.applyRequiredModes());
			QVERIFY(driver.isDone());
		}
		QVERIFY(confirmation.contains(QStringLiteral("pc02.school.example")));
		QVERIFY(confirmation.contains(QStringLiteral("pc03")) == false);
		QCOMPARE(pendingAsked, 1);
		QCOMPARE(saved.size(), 1);
		QCOMPARE(VeyonCore::config().tlsServerMode(), VeyonCore::TlsServerMode::Required);
		QCOMPARE(VeyonCore::config().tlsClientMode(), VeyonCore::TlsClientMode::Required);

		// unprivileged: test only
		dependencies.privileged = false;
		HardenDialog unprivileged(dependencies);
		QSignalSpy unprivilegedFinished(&unprivileged, &HardenDialog::testFinished);
		unprivileged.runTest();
		QVERIFY(unprivilegedFinished.wait(5000));
		QVERIFY(unprivileged.applyButton()->isEnabled() == false);
		QVERIFY(unprivileged.applyRequiredModes() == false);

		// reached but not verified within the timeout: listed for the confirmation
		dependencies.probe = [](const TlsPeerVerifier::Target& target, int, const TlsClientPolicy&, const std::atomic_bool*) {
			return TlsVerificationProbe::Result{target.host, TlsVerificationProbe::State::TimedOut};
		};
		HardenDialog timedOut(dependencies);
		QSignalSpy timedOutFinished(&timedOut, &HardenDialog::testFinished);
		timedOut.runTest();
		QVERIFY(timedOutFinished.wait(5000));
		QCOMPARE(timedOut.unverifiedHosts().size(), 3);
		COMPARE_ENGLISH(timedOut.summary(), QStringLiteral("0 of 3 computers verified"));
	}

	// targets from the directory as Veyon Master connects: the address, with the directory's DNS name
	// (never the display name) for the name check
	void hardenDialogDirectoryTargets()
	{
		FixedObjectDirectory directory(true);
		directory.addHost(QStringLiteral("PC 1"), QStringLiteral("10.0.0.11"), QStringLiteral("pc01.school.example"));
		directory.addHost(QStringLiteral("PC 2"), QStringLiteral("10.0.0.12"));
		directory.addHost(QStringLiteral("PC 3"), QStringLiteral("pc03.school.example"));

		QList<TlsPeerVerifier::Target> probed;
		QMutex mutex;
		HardenDialog::Dependencies dependencies;
		dependencies.directory = &directory;
		dependencies.probe = [&](const TlsPeerVerifier::Target& target, int, const TlsClientPolicy&, const std::atomic_bool*) {
			const QMutexLocker locker(&mutex);
			probed.append(target);
			return TlsVerificationProbe::Result{target.host, TlsVerificationProbe::State::Verified};
		};

		HardenDialog dialog(dependencies);
		QCOMPARE(dialog.targetHosts(), QStringList({QStringLiteral("10.0.0.11"), QStringLiteral("10.0.0.12"), QStringLiteral("pc03.school.example")}));
		QSignalSpy finished(&dialog, &HardenDialog::testFinished);
		dialog.runTest();
		QVERIFY(finished.wait(5000));
		QCOMPARE(probed.size(), 3);
		QMap<QString, QString> directoryHostNames;
		for (const auto& target : std::as_const(probed))
		{
			directoryHostNames.insert(target.host, target.directoryHostName);
		}
		QCOMPARE(directoryHostNames.value(QStringLiteral("10.0.0.11")), QStringLiteral("pc01.school.example"));
		QCOMPARE(directoryHostNames.value(QStringLiteral("10.0.0.12")), QString());
		QCOMPARE(directoryHostNames.value(QStringLiteral("pc03.school.example")), QString());
		COMPARE_ENGLISH(dialog.summary(), QStringLiteral("3 of 3 computers verified"));
	}

	// 05-tls.md: plain servers (4.11) and closed ports
	void verificationProbe()
	{
		const auto policy = TlsVerificationProbe::requiredPolicy(VeyonCore::config());

		QTcpServer closed;
		QVERIFY(closed.listen(QHostAddress::LocalHost));
		const auto closedPort = closed.serverPort();
		closed.close();
		const auto unreachable = TlsVerificationProbe::probe({QStringLiteral("127.0.0.1")}, closedPort, policy, 1000);
		QCOMPARE(unreachable.state, TlsVerificationProbe::State::Unreachable);

		// accepts TCP, but never answers the TLS handshake (L7): counts as not verified
		QTcpServer silent;
		QVERIFY(silent.listen(QHostAddress::LocalHost));
		const auto timedOut = TlsVerificationProbe::probe({QStringLiteral("127.0.0.1")}, silent.serverPort(), policy, 500);
		QCOMPARE(timedOut.state, TlsVerificationProbe::State::TimedOut);
		QVERIFY(timedOut.message.isEmpty() == false);

		QTcpServer plain;
		QVERIFY(plain.listen(QHostAddress::LocalHost));
		connect(&plain, &QTcpServer::newConnection, &plain, [&plain]() {
			auto socket = plain.nextPendingConnection();
			socket->write("RFB 003.008\n");
		});
		TlsVerificationProbe::Result result;
		std::unique_ptr<QThread> thread(QThread::create([&]() {
			result = TlsVerificationProbe::probe({QStringLiteral("127.0.0.1")}, plain.serverPort(), policy, 3000);
		}));
		thread->start();
		QTRY_VERIFY_WITH_TIMEOUT(thread->isFinished(), 5000);
		QCOMPARE(result.state, TlsVerificationProbe::State::NoTls);

		// the banner arrives after the ClientHello: the handshake fails on a record that isn't TLS
		QTcpServer late;
		QVERIFY(late.listen(QHostAddress::LocalHost));
		connect(&late, &QTcpServer::newConnection, &late, [&late]() {
			auto socket = late.nextPendingConnection();
			connect(socket, &QTcpSocket::readyRead, socket, [socket]() {
				socket->readAll();
				socket->write("RFB 003.008\n");
			});
		});
		result = {};
		thread.reset(QThread::create([&]() {
			result = TlsVerificationProbe::probe({QStringLiteral("127.0.0.1")}, late.serverPort(), policy, 3000);
		}));
		thread->start();
		QTRY_VERIFY_WITH_TIMEOUT(thread->isFinished(), 5000);
		QCOMPARE(result.state, TlsVerificationProbe::State::NoTls);
		QCOMPARE(result.error, TlsError::TlsRequiredPeerPlain);
	}

	// 09-ui.md §2.3: without the authority plugin a static tab; with it the tabs and status rows
	void extensionTabs()
	{
		ConnectionSecurityPage page;
		page.setApplyPendingChangesHandler([]() { return true; });
		page.setExtension(nullptr);
		auto tabWidget = page.findChild<QTabWidget*>(QStringLiteral("tabWidget"));
		QCOMPARE(tabWidget->count(), 3);
		COMPARE_ENGLISH(tabWidget->tabText(2), QStringLiteral("Certificate authority"));

		FakeExtension extension;
		page.setExtension(&extension);
		QCOMPARE(tabWidget->count(), 4);
		QCOMPARE(extension.privileged, page.findChild<QWidget*>(QStringLiteral("importTrustBundleButton"))->isEnabled());

		page.resize(800, 700);
		page.show();
		page.updateStatus(true);
		auto group = page.findChild<QGroupBox*>(QStringLiteral("caStatusGroupBox"));
		QVERIFY(group->isVisible());
		figure(&page, QStringLiteral("status-tab-ca-host"));

		// the link of a row shows its tab
		const auto labels = group->findChildren<QLabel*>();
		const auto link = std::find_if(labels.cbegin(), labels.cend(), [](QLabel* label) {
			return label->text().contains(QStringLiteral("href"));
		});
		QVERIFY(link != labels.cend());
		Q_EMIT(*link)->linkActivated(QStringLiteral("tab"));
		QCOMPARE(tabWidget->tabText(tabWidget->currentIndex()), QStringLiteral("Enrollment requests"));

		// Reset reaches the tabs, a changed CA state creates them again
		page.resetWidgets();
		QCOMPARE(extension.resets, 1);
		extension.callbacks.caStateChanged();
		QCOMPARE(extension.createCalls, 2);
		QCOMPARE(tabWidget->count(), 5);

		page.setExtension(nullptr);
	}

	// "Enroll now" runs one step in a worker thread (09-ui.md §2.1)
	void enrollNow()
	{
		VeyonCore::config().setTlsEnrollmentUrl(QStringLiteral("https://ca.school.example:11443"));
		ConnectionSecurityPage page;
		page.setApplyPendingChangesHandler([]() { return true; });
		std::atomic_int steps{0};
		page.setEnrollmentStep([&steps]() {
			++steps;
			return PkiEnrollmentClientState{};
		});
		page.setPrivileged(true);
		page.show();
		auto button = page.findChild<QPushButton*>(QStringLiteral("enrollNowButton"));
		QVERIFY(button->isVisible());
		button->click();
		QTRY_COMPARE(steps.load(), 1);
		QTRY_VERIFY(button->isEnabled());

		page.setPrivileged(false);
		QVERIFY(button->isEnabled() == false);
		page.enrollNow();
		QTest::qWait(50);
		QCOMPARE(steps.load(), 1);
	}
};



int main(int argc, char** argv)
{
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	ConnectionSecurityUiTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "ConnectionSecurityUiTest.moc"
