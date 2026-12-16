// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QStorageInfo>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "TlsDefaultHostCertificate.h"
#include "TrustSetupWizard.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TlsPinCollector.h"
#include "pki/TrustBundle.h"

namespace {

QLabel* textLabel(const QString& text, QWidget* parent)
{
	auto label = new QLabel(text, parent);
	label->setWordWrap(true);
	return label;
}

// whether the file is on the system drive (09-ui.md §3.3: a backup there is lost with the computer)
bool isOnSystemDrive(const QString& fileName)
{
	const auto directory = QFileInfo(fileName).absolutePath();
	const QStorageInfo storage(directory);
	if (storage.isValid() == false)
	{
		return false;
	}
#ifdef Q_OS_WIN
	const auto systemDrive = qEnvironmentVariable("SystemDrive", QStringLiteral("C:"));
	return storage.rootPath().startsWith(systemDrive, Qt::CaseInsensitive);
#else
	return storage.device() == QStorageInfo::root().device();
#endif
}



class ScopeWizardPage : public QWizardPage
{
public:
	explicit ScopeWizardPage(QWidget* parent) :
		QWizardPage(parent),
		m_organization(new QLineEdit(this)),
		m_caName(new QLineEdit(this)),
		m_certificateName(new QLabel(this))
	{
		setTitle(TrustSetupWizard::tr("Scope"));
		setSubTitle(TrustSetupWizard::tr("Which computers should trust this certificate authority?"));

		auto layout = new QVBoxLayout(this);
		auto group = new QButtonGroup(this);
		const QList<std::pair<QString, QString>> scopes{
			{TrustSetupWizard::tr("One class / room"),
			 TrustSetupWizard::tr("Any number of teacher computers can use the certificate authority of one room.")},
			{TrustSetupWizard::tr("Whole school"),
			 TrustSetupWizard::tr("One certificate authority for all rooms; a dedicated administrator computer is "
								  "recommended.")},
			{TrustSetupWizard::tr("Several schools (authority)"),
			 TrustSetupWizard::tr("Set up the certificate authority on a dedicated administrator computer that is "
								  "backed up and reachable from all schools.")},
		};
		for (int i = 0; i < scopes.size(); ++i)
		{
			auto radio = new QRadioButton(scopes.at(i).first, this);
			radio->setChecked(i == 0);
			group->addButton(radio, i);
			layout->addWidget(radio);
			auto description = textLabel(scopes.at(i).second, this);
			description->setContentsMargins(24, 0, 0, 6);
			layout->addWidget(description);
		}

		m_organization->setObjectName(QStringLiteral("organizationLineEdit"));
		m_organization->setMaxLength(PkiAuthority::MaximumOrganizationLength);
		m_caName->setObjectName(QStringLiteral("caNameLineEdit"));
		m_caName->setMaxLength(PkiAuthority::MaximumCaNameLength);
		m_certificateName->setTextFormat(Qt::PlainText);

		auto form = new QFormLayout;
		form->addRow(TrustSetupWizard::tr("Organisation"), m_organization);
		form->addRow(TrustSetupWizard::tr("CA name"), m_caName);
		form->addRow(QString{}, m_certificateName);
		layout->addSpacing(12);
		layout->addLayout(form);
		layout->addStretch();

		registerField(QStringLiteral("organization*"), m_organization);
		registerField(QStringLiteral("caName*"), m_caName);

		// prefilled from the organisation until edited
		connect(m_organization, &QLineEdit::textChanged, this, [this](const QString& text) {
			if (m_caNameEdited == false)
			{
				m_caName->setText(text.left(PkiAuthority::MaximumCaNameLength));
			}
		});
		connect(m_caName, &QLineEdit::textEdited, this, [this]() { m_caNameEdited = true; });
		connect(m_caName, &QLineEdit::textChanged, this, [this](const QString& text) {
			m_certificateName->setText(TrustSetupWizard::tr("Certificate name: Veyon CA %1").arg(text.trimmed()));
		});
		m_certificateName->setText(TrustSetupWizard::tr("Certificate name: Veyon CA %1").arg(QString{}));
	}

	bool isComplete() const override
	{
		return m_organization->text().trimmed().isEmpty() == false && m_caName->text().trimmed().isEmpty() == false;
	}

private:
	QLineEdit* m_organization;
	QLineEdit* m_caName;
	QLabel* m_certificateName;
	bool m_caNameEdited = false;
};



class CaHostWizardPage : public QWizardPage
{
public:
	explicit CaHostWizardPage(QWidget* parent) :
		QWizardPage(parent),
		m_url(new QLineEdit(this)),
		m_warning(textLabel({}, this))
	{
		setTitle(TrustSetupWizard::tr("Certificate authority on this computer"));
		setSubTitle(TrustSetupWizard::tr("This computer will issue certificates. The other computers request them "
										 "from the enrollment address."));

		const auto identity = TlsDefaultHostCertificate::currentHostIdentity();
		QStringList addresses;
		for (const auto& address : identity.ipAddresses)
		{
			addresses.append(address.toString());
		}

		auto hostName = new QLabel(identity.fullyQualifiedDomainName.isEmpty() ? identity.hostName : identity.fullyQualifiedDomainName,
								   this);
		hostName->setTextFormat(Qt::PlainText);
		auto addressLabel = textLabel(addresses.join(QStringLiteral(", ")), this);
		addressLabel->setTextFormat(Qt::PlainText);

		m_url->setObjectName(QStringLiteral("enrollmentUrlLineEdit"));
		m_warning->setObjectName(QStringLiteral("nameWarningLabel"));
		m_warning->setTextFormat(Qt::PlainText);
		PkiAuthorityUi::setWarningStyle(m_warning);

		auto form = new QFormLayout;
		form->addRow(TrustSetupWizard::tr("Computer name"), hostName);
		form->addRow(TrustSetupWizard::tr("Addresses"), addressLabel);
		form->addRow(TrustSetupWizard::tr("Enrollment address"), m_url);

		auto layout = new QVBoxLayout(this);
		layout->addLayout(form);
		layout->addWidget(m_warning);
#ifdef Q_OS_WIN
		layout->addWidget(textLabel(TrustSetupWizard::tr("The Windows firewall exception of the Veyon Service is added "
														 "for the enrollment port when the settings are saved."),
									this));
#else
		layout->addWidget(textLabel(TrustSetupWizard::tr("Allow incoming connections to TCP port %1 (enrollment) in "
														 "the firewall of this computer.")
										.arg(VeyonCore::config().tlsEnrollmentPort()),
									this));
#endif
		layout->addStretch();

		registerField(QStringLiteral("enrollmentUrl*"), m_url);
		connect(m_url, &QLineEdit::textChanged, this, [this](const QString& url) {
			m_warning->setText(TrustSetupWizard::nameWarning(url));
			m_warning->setVisible(m_warning->text().isEmpty() == false);
		});
	}

	void initializePage() override
	{
		if (m_url->text().isEmpty())
		{
			m_url->setText(PkiAuthorityOperations::defaultEnrollmentUrl());
		}
	}

	bool isComplete() const override
	{
		return TrustBundle::normalizedEnrollmentUrl(m_url->text()).isEmpty() == false;
	}

private:
	QLineEdit* m_url;
	QLabel* m_warning;
};



class BackupWizardPage : public QWizardPage
{
public:
	explicit BackupWizardPage(TrustSetupWizard* wizard) :
		QWizardPage(wizard),
		m_wizard(wizard),
		m_passphrase(new PassphraseWidget(this)),
		m_fileName(new QLineEdit(this)),
		m_fileWarning(textLabel({}, this)),
		m_createButton(new QPushButton(TrustSetupWizard::tr("Create backup"), this)),
		m_status(textLabel({}, this)),
		m_stored(new QCheckBox(TrustSetupWizard::tr("I have stored the backup and the passphrase in a safe place"), this))
	{
		setTitle(TrustSetupWizard::tr("Backup of the CA key"));
		setSubTitle(TrustSetupWizard::tr("Without the backup a lost or reinstalled computer means setting up trust "
										 "again on all computers. The key is created now and stored only after the "
										 "backup has been verified."));

		m_fileName->setObjectName(QStringLiteral("backupFileLineEdit"));
		m_createButton->setObjectName(QStringLiteral("createBackupButton"));
		m_stored->setObjectName(QStringLiteral("backupStoredCheckBox"));
		m_status->setObjectName(QStringLiteral("backupStatusLabel"));
		m_status->setTextFormat(Qt::PlainText);
		m_fileWarning->setTextFormat(Qt::PlainText);
		PkiAuthorityUi::setWarningStyle(m_fileWarning);
		m_fileWarning->hide();

		auto browseButton = new QPushButton(TrustSetupWizard::tr("Browse…"), this);
		auto fileLayout = new QHBoxLayout;
		fileLayout->addWidget(m_fileName, 1);
		fileLayout->addWidget(browseButton);

		auto form = new QFormLayout;
		form->addRow(m_passphrase);
		form->addRow(TrustSetupWizard::tr("Backup file"), fileLayout);
		form->addRow(QString{}, m_fileWarning);

		auto createLayout = new QHBoxLayout;
		createLayout->addWidget(m_createButton);
		createLayout->addWidget(m_status, 1);

		auto layout = new QVBoxLayout(this);
		layout->addLayout(form);
		layout->addLayout(createLayout);
		layout->addWidget(m_stored);
		layout->addStretch();

		connect(browseButton, &QPushButton::clicked, this, [this]() {
			const auto fileName = QFileDialog::getSaveFileName(this, TrustSetupWizard::tr("Backup file"),
															   m_fileName->text(),
															   TrustSetupWizard::tr("CA key backups (*.json);;All files (*)"));
			if (fileName.isEmpty() == false)
			{
				m_fileName->setText(QDir::toNativeSeparators(fileName));
			}
		});
		connect(m_fileName, &QLineEdit::textChanged, this, [this](const QString& fileName) {
			m_fileWarning->setText(fileName.isEmpty() == false && isOnSystemDrive(fileName) ?
									   TrustSetupWizard::tr("The file is on the system drive of this computer. Copy it "
															"to a USB stick or another computer afterwards.") :
									   QString{});
			m_fileWarning->setVisible(m_fileWarning->text().isEmpty() == false);
			resetVerification();
		});
		connect(m_passphrase, &PassphraseWidget::changed, this, [this]() { resetVerification(); });
		connect(m_createButton, &QPushButton::clicked, this, [this]() { createBackup(); });
		connect(m_stored, &QCheckBox::toggled, this, &QWizardPage::completeChanged);
	}

	void initializePage() override
	{
		// first: setting the file name resets the status
		if (m_fileName->text().isEmpty())
		{
			m_fileName->setText(QDir::toNativeSeparators(QDir::home().filePath(QStringLiteral("veyon-ca-backup.json"))));
		}
		// the key is created on entering the page, in memory only
		if (m_wizard->preparedCa().has_value() == false)
		{
			QApplication::setOverrideCursor(Qt::WaitCursor);
			const auto prepared = m_wizard->prepareCa();
			QApplication::restoreOverrideCursor();
			if (prepared == false)
			{
				m_status->setText(TrustSetupWizard::tr("The key could not be created: %1")
									  .arg(m_wizard->plugin().operations().authority().lastError()));
				PkiAuthorityUi::setWarningStyle(m_status, true);
			}
		}
		updateButtons();
	}

	void cleanupPage() override
	{
		// Back: a new key is created when the page is entered again (e.g. another CA name)
		resetVerification();
		m_wizard->discardPreparedCa();
		m_passphrase->clear();
	}

	bool isComplete() const override
	{
		return m_wizard->backupVerifiedAt().has_value() && m_stored->isChecked();
	}

	PassphraseWidget* passphraseWidget() const
	{
		return m_passphrase;
	}

private:
	void resetVerification()
	{
		// unconditionally: the widgets must never show a verification of another key (but keep the
		// reason why no key could be created)
		m_wizard->setBackupVerifiedAt(std::nullopt);
		if (m_wizard->preparedCa().has_value())
		{
			m_status->clear();
			PkiAuthorityUi::setWarningStyle(m_status, false);
		}
		m_stored->setChecked(false);
		updateButtons();
		Q_EMIT completeChanged();
	}

	void updateButtons()
	{
		m_createButton->setEnabled(m_wizard->preparedCa().has_value() && m_passphrase->isAcceptable() &&
								   m_fileName->text().trimmed().isEmpty() == false);
		m_stored->setEnabled(m_wizard->backupVerifiedAt().has_value());
	}

	void createBackup()
	{
		const auto& prepared = m_wizard->preparedCa();
		if (prepared.has_value() == false)
		{
			return;
		}

		const auto fileName = QDir::fromNativeSeparators(m_fileName->text().trimmed());
		if (QFileInfo::exists(fileName) &&
			PkiAuthorityUi::message(this, QMessageBox::Question, title(),
									TrustSetupWizard::tr("The file %1 exists. Replace it?").arg(fileName),
									QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
		{
			return;
		}

		QApplication::setOverrideCursor(Qt::WaitCursor);
		PkiAuthorityOperations::Result result;
		const auto verifiedAt = m_wizard->plugin().operations().writeVerifiedBackup(
			*prepared, fileName, m_passphrase->passphrase(), m_wizard->plugin().kdf(), &result);
		QApplication::restoreOverrideCursor();

		if (verifiedAt.has_value() == false)
		{
			m_status->setText(result.error);
			PkiAuthorityUi::setWarningStyle(m_status, true);
		}
		else
		{
			m_wizard->setBackupVerifiedAt(verifiedAt);
			m_status->setText(TrustSetupWizard::tr("Backup verified ✓"));
			m_status->setStyleSheet({});
		}
		updateButtons();
		Q_EMIT completeChanged();
	}

	TrustSetupWizard* m_wizard;
	PassphraseWidget* m_passphrase;
	QLineEdit* m_fileName;
	QLabel* m_fileWarning;
	QPushButton* m_createButton;
	QLabel* m_status;
	QCheckBox* m_stored;
};



class EnrollmentWizardPage : public QWizardPage
{
public:
	explicit EnrollmentWizardPage(QWidget* parent) :
		QWizardPage(parent)
	{
		setTitle(TrustSetupWizard::tr("Enrollment"));
		setSubTitle(TrustSetupWizard::tr("How computers get their certificates."));

		const auto& configuration = VeyonCore::config();

		auto autoPolicy = new QRadioButton(TrustSetupWizard::tr("Auto – computers known from the directory or DNS get "
																"their certificates right away"),
										   this);
		autoPolicy->setChecked(true);
		auto approvePolicy = new QRadioButton(TrustSetupWizard::tr("Approve – every request waits for an administrator"),
											  this);
		approvePolicy->setObjectName(QStringLiteral("approvePolicyRadioButton"));

		auto hours = new QSpinBox(this);
		hours->setRange(PkiAuthorityOperations::MinimumWindowHours, PkiAuthorityOperations::MaximumWindowHours);
		hours->setValue(PkiAuthorityOperations::DefaultWindowHours);
		hours->setSuffix(TrustSetupWizard::tr(" hours"));

		auto advanced = new QGroupBox(TrustSetupWizard::tr("Advanced"), this);
		auto validityDays = new QSpinBox(advanced);
		validityDays->setRange(PkiAuthority::MinimumValidityDays, PkiAuthority::MaximumValidityDays);
		validityDays->setValue(qBound(PkiAuthority::MinimumValidityDays, configuration.tlsEnrollmentCertValidityDays(),
									  PkiAuthority::MaximumValidityDays));
		validityDays->setSuffix(TrustSetupWizard::tr(" days"));
		auto renewBeforeDays = new QSpinBox(advanced);
		renewBeforeDays->setRange(TrustBundle::MinimumRenewBeforeDays, TrustBundle::MaximumRenewBeforeDays);
		renewBeforeDays->setValue(TlsConfiguration::enrollmentRenewBeforeDays(configuration));
		renewBeforeDays->setSuffix(TrustSetupWizard::tr(" days"));
		auto multicastDns = new QCheckBox(TrustSetupWizard::tr("Accept mDNS (.local) names"), advanced);
		multicastDns->setChecked(configuration.tlsEnrollmentAllowMulticastDns());
		auto reverseDns = new QCheckBox(TrustSetupWizard::tr("Accept reverse DNS names"), advanced);
		reverseDns->setChecked(configuration.tlsEnrollmentAllowReverseDns());
		auto warning = textLabel(TrustSetupWizard::tr("Any device on the local network can answer these queries. Use "
													  "policy Approve."),
								 advanced);
		PkiAuthorityUi::setWarningStyle(warning);
		const auto updateWarning = [=]() {
			warning->setVisible(multicastDns->isChecked() || reverseDns->isChecked());
			PkiAuthorityUi::setWarningStyle(warning, autoPolicy->isChecked());
		};
		connect(multicastDns, &QCheckBox::toggled, this, updateWarning);
		connect(reverseDns, &QCheckBox::toggled, this, updateWarning);
		connect(autoPolicy, &QRadioButton::toggled, this, updateWarning);
		updateWarning();

		auto advancedLayout = new QFormLayout(advanced);
		advancedLayout->addRow(TrustSetupWizard::tr("Certificate validity"), validityDays);
		advancedLayout->addRow(TrustSetupWizard::tr("Renewal before expiry"), renewBeforeDays);
		advancedLayout->addRow(multicastDns);
		advancedLayout->addRow(reverseDns);
		advancedLayout->addRow(warning);

		auto form = new QFormLayout;
		form->addRow(TrustSetupWizard::tr("Open the enrollment window for"), hours);

		auto layout = new QVBoxLayout(this);
		layout->addWidget(autoPolicy);
		layout->addWidget(approvePolicy);
		layout->addSpacing(12);
		layout->addLayout(form);
		layout->addWidget(textLabel(TrustSetupWizard::tr("Computers can request certificates while the window is "
														 "open. Renewals work at any time."),
									this));
		layout->addWidget(advanced);
		layout->addStretch();

		registerField(QStringLiteral("approvePolicy"), approvePolicy);
		registerField(QStringLiteral("windowHours"), hours);
		registerField(QStringLiteral("validityDays"), validityDays);
		registerField(QStringLiteral("renewBeforeDays"), renewBeforeDays);
		registerField(QStringLiteral("allowMulticastDns"), multicastDns);
		registerField(QStringLiteral("allowReverseDns"), reverseDns);
	}
};



class RolloutWizardPage : public QWizardPage
{
public:
	explicit RolloutWizardPage(QWidget* parent) :
		QWizardPage(parent)
	{
		setTitle(TrustSetupWizard::tr("Rollout"));
		setSubTitle(TrustSetupWizard::tr("Introduce connection security without disrupting lessons."));
		// the CA is stored on the next page: no way back from there
		setCommitPage(true);
		setButtonText(QWizard::CommitButton, TrustSetupWizard::tr("Create"));

		auto recommended = new QRadioButton(TrustSetupWizard::tr("Recommended: accept TLS and unencrypted connections "
																 "(Optional) and connect with TLS (default)"),
											this);
		recommended->setObjectName(QStringLiteral("recommendedModesRadioButton"));
		recommended->setChecked(true);
		auto keep = new QRadioButton(TrustSetupWizard::tr("Keep the current settings"), this);
		keep->setObjectName(QStringLiteral("keepModesRadioButton"));

		auto layout = new QVBoxLayout(this);
		layout->addWidget(textLabel(TrustSetupWizard::tr("Now the computers request their certificates while all "
														 "connections keep working. Once all computers are enrolled, "
														 "use \"Harden (require verified TLS)…\" on the Settings tab."),
									this));
		layout->addWidget(recommended);
		layout->addWidget(keep);
		layout->addStretch();

		registerField(QStringLiteral("recommendedModes"), recommended);
	}
};



class CreateWizardPage : public QWizardPage
{
public:
	explicit CreateWizardPage(TrustSetupWizard* wizard) :
		QWizardPage(wizard),
		m_wizard(wizard),
		m_steps(new QListWidget(this)),
		m_status(textLabel({}, this)),
		m_retryButton(new QPushButton(TrustSetupWizard::tr("Retry"), this))
	{
		setTitle(TrustSetupWizard::tr("Create"));
		setSubTitle(TrustSetupWizard::tr("The certificate authority is stored and the settings are saved."));

		m_steps->setObjectName(QStringLiteral("stepsListWidget"));
		m_status->setObjectName(QStringLiteral("createStatusLabel"));
		m_status->setTextFormat(Qt::PlainText);
		m_retryButton->setObjectName(QStringLiteral("retryButton"));
		m_retryButton->hide();

		for (const auto& text : {TrustSetupWizard::tr("Store the certificate authority"),
								 TrustSetupWizard::tr("Issue the certificate of this computer"),
								 TrustSetupWizard::tr("Open the enrollment window"), TrustSetupWizard::tr("Save the settings")})
		{
			m_steps->addItem(QStringLiteral("○ ") + text);
		}

		auto retryLayout = new QHBoxLayout;
		retryLayout->addWidget(m_retryButton);
		retryLayout->addStretch();

		auto layout = new QVBoxLayout(this);
		layout->addWidget(m_steps);
		layout->addWidget(m_status);
		layout->addLayout(retryLayout);

		connect(m_retryButton, &QPushButton::clicked, this, [this]() { run(); });
		connect(wizard, &TrustSetupWizard::stepChanged, this, [this](int step, bool done, const QString& error) {
			auto item = m_steps->item(step);
			auto text = item->text().mid(2);
			const auto colon = text.indexOf(QStringLiteral(" – "));
			if (colon > 0)
			{
				text = text.left(colon);
			}
			item->setText((done ? QStringLiteral("✓ ") : QStringLiteral("✗ ")) + text +
						  (error.isEmpty() ? QString{} : QStringLiteral(" – ") + error));
			item->setForeground(done ? palette().text() : QBrush(QColor(0xc6, 0x28, 0x28)));
		});
	}

	void initializePage() override
	{
		QTimer::singleShot(0, this, [this]() { run(); });
	}

	bool isComplete() const override
	{
		return m_done;
	}

private:
	void run()
	{
		m_retryButton->hide();
		m_status->clear();
		QApplication::setOverrideCursor(Qt::WaitCursor);
		m_done = m_wizard->runSteps();
		QApplication::restoreOverrideCursor();

		if (m_done)
		{
			m_status->setText(TrustSetupWizard::tr("The certificate authority has been set up."));
			m_status->setStyleSheet({});
		}
		else
		{
			m_status->setText(m_wizard->isCaCreated() ?
								  TrustSetupWizard::tr("The certificate authority has been stored, but a step failed. "
													   "Fix the cause and retry; the certificate authority and its "
													   "backup stay valid.") :
								  TrustSetupWizard::tr("The certificate authority could not be stored. Nothing has "
													   "been changed."));
			PkiAuthorityUi::setWarningStyle(m_status, true);
			m_retryButton->show();
		}
		Q_EMIT completeChanged();
	}

	TrustSetupWizard* m_wizard;
	QListWidget* m_steps;
	QLabel* m_status;
	QPushButton* m_retryButton;
	bool m_done = false;
};



class DistributeWizardPage : public QWizardPage
{
public:
	explicit DistributeWizardPage(TrustSetupWizard* wizard) :
		QWizardPage(wizard),
		m_wizard(wizard),
		m_status(textLabel({}, this))
	{
		setTitle(TrustSetupWizard::tr("Distribute"));
		setSubTitle(TrustSetupWizard::tr("Import the trust bundle on all Veyon computers."));

		auto exportButton = new QPushButton(TrustSetupWizard::tr("Export trust bundle…"), this);
		exportButton->setObjectName(QStringLiteral("exportBundleButton"));
		m_status->setTextFormat(Qt::PlainText);

		auto exportLayout = new QHBoxLayout;
		exportLayout->addWidget(exportButton);
		exportLayout->addWidget(m_status, 1);

		auto layout = new QVBoxLayout(this);
		layout->addLayout(exportLayout);
		layout->addWidget(textLabel(
			TrustSetupWizard::tr("Import the trust bundle on the other computers in one of these ways:\n"
								 "• Veyon Configurator: Connection security → Status → Import trust bundle…\n"
								 "• veyon-cli tls bundle import <file>\n"
								 "• your software distribution or group policy (installer option /TrustBundle=)\n\n"
								 "The bundle contains the enrollment token: distribute it through a channel students "
								 "can't read, like a password.\n\n"
								 "Start with the controlled computers and update the teacher computers (Veyon Master) "
								 "last: logon passwords are then only sent to verified computers.\n\n"
								 "Enrolled computers need no further steps; they renew their certificates "
								 "automatically."),
			this));
		layout->addStretch();

		connect(exportButton, &QPushButton::clicked, this, [this]() {
			const auto fileName = QFileDialog::getSaveFileName(
				this, TrustSetupWizard::tr("Export trust bundle"), QLatin1String(PkiAuthorityOperations::DefaultBundleFileName),
				TrustSetupWizard::tr("Trust bundles (*.json);;All files (*)"));
			if (fileName.isEmpty() == false && m_wizard->exportTrustBundle(fileName))
			{
				m_status->setText(TrustSetupWizard::tr("Written: %1").arg(QDir::toNativeSeparators(fileName)));
			}
		});
	}

	bool validatePage() override
	{
		// Q7: finishing without a bundle is possible (CA tab, veyon-cli tls bundle create)
		return m_wizard->isBundleExported() ||
			PkiAuthorityUi::message(this, QMessageBox::Warning, title(),
									TrustSetupWizard::tr("No trust bundle has been exported. You can export it later "
														 "on the tab \"Certificate authority\". Finish anyway?"),
									QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes;
	}

private:
	TrustSetupWizard* m_wizard;
	QLabel* m_status;
};

}



TrustSetupWizard::TrustSetupWizard(PkiAuthorityPlugin& plugin, QWidget* parent) :
	QWizard(parent),
	m_plugin(plugin)
{
	setObjectName(QStringLiteral("TrustSetupWizard"));
	setWindowTitle(tr("Set up classroom trust"));
	setWizardStyle(QWizard::ModernStyle);
	setOption(QWizard::NoBackButtonOnLastPage);
	setOption(QWizard::NoCancelButtonOnLastPage);

	setPage(ScopePage, new ScopeWizardPage(this));
	setPage(CaHostPage, new CaHostWizardPage(this));
	setPage(BackupPage, new BackupWizardPage(this));
	setPage(EnrollmentPage, new EnrollmentWizardPage(this));
	setPage(RolloutPage, new RolloutWizardPage(this));
	setPage(CreatePage, new CreateWizardPage(this));
	setPage(DistributePage, new DistributeWizardPage(this));
}



TrustSetupWizard::~TrustSetupWizard() = default;



bool TrustSetupWizard::prepareCa()
{
	PkiAuthority::CaParameters parameters;
	parameters.name = caName();
	parameters.organization = field(QStringLiteral("organization")).toString().trimmed();

	m_preparedCa = m_plugin.operations().authority().prepareCa(parameters);
	m_backupVerifiedAt.reset();
	return m_preparedCa.has_value();
}



void TrustSetupWizard::discardPreparedCa()
{
	m_preparedCa.reset();
	m_backupVerifiedAt.reset();
}



bool TrustSetupWizard::runSteps()
{
	for (int step = 0; step < int(Step::Count); ++step)
	{
		if (m_stepsDone[step])
		{
			continue;
		}
		m_stepError.clear();
		m_stepsDone[step] = runStep(Step(step));
		Q_EMIT stepChanged(step, m_stepsDone[step], m_stepError);
		if (m_stepsDone[step] == false)
		{
			return false;
		}
	}

	// the prepared key and the backup passphrase are not needed any more
	m_preparedCa.reset();
	static_cast<BackupWizardPage*>(page(BackupPage))->passphraseWidget()->clear();
	return true;
}



bool TrustSetupWizard::exportTrustBundle(const QString& fileName)
{
	const auto result = m_plugin.operations().writeTrustBundle(fileName, useRecommendedModes());
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Export trust bundle"), result.error);
		return false;
	}

	m_bundleExported = true;
	return true;
}



QString TrustSetupWizard::caName() const
{
	return field(QStringLiteral("caName")).toString().trimmed();
}



PkiState::Policy TrustSetupWizard::policy() const
{
	return field(QStringLiteral("approvePolicy")).toBool() ? PkiState::Policy::Approve : PkiState::Policy::Auto;
}



bool TrustSetupWizard::useRecommendedModes() const
{
	return field(QStringLiteral("recommendedModes")).toBool();
}



QString TrustSetupWizard::nameWarning(const QString& enrollmentUrl)
{
	const auto url = TrustBundle::normalizedEnrollmentUrl(enrollmentUrl);
	if (url.isEmpty())
	{
		return tr("The enrollment address must have the form https://<host name>:<port>.");
	}

	const auto host = QUrl(url).host();
	if (QHostAddress(host).isNull() == false)
	{
		// 06-pki.md §11.1: the certificate of this computer has no IP addresses
		return tr("The certificate of this computer contains no IP addresses: the other computers can't verify the "
				  "enrollment server at an IP address. Use the DNS name of this computer.");
	}
	if (host.endsWith(QLatin1String(".local")))
	{
		return tr("Names ending in .local are resolved by mDNS, which any device on the local network can answer. "
				  "Use a DNS name if possible.");
	}
	if (host.contains(QLatin1Char('.')) == false)
	{
		return tr("A name without domain only works if all computers resolve it (e.g. same DNS search domain). Use "
				  "the full DNS name if possible.");
	}
	return {};
}



void TrustSetupWizard::reject()
{
	if (isCaCreated() && currentId() == CreatePage &&
		PkiAuthorityUi::message(this, QMessageBox::Warning, windowTitle(),
								tr("The certificate authority has been stored, but the setup isn't complete. You can "
								   "finish it later (veyon-cli tls). Close the wizard anyway?"),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	QWizard::reject();
}



bool TrustSetupWizard::isPreparedCaStored()
{
	if (m_preparedCa.has_value() == false || TlsConfiguration::isCaHost().value_or(false) == false)
	{
		return false;
	}
	const auto caCertificate = m_plugin.operations().authority().caCertificate();
	return caCertificate.has_value() && *caCertificate == m_preparedCa->certificate;
}



bool TrustSetupWizard::runStep(Step step)
{
	auto& operations = m_plugin.operations();
	auto& configuration = VeyonCore::config();
	const auto url = field(QStringLiteral("enrollmentUrl")).toString().trimmed();

	PkiAuthorityOperations::Result result;
	switch (step)
	{
	case Step::CreateCa:
	{
		// the settings of the wizard, set only once the CA is stored: a failed step leaves no pending
		// changes in the configurator
		const auto applySettings = [this, &configuration]() {
			configuration.setTlsEnrollmentCertValidityDays(field(QStringLiteral("validityDays")).toInt());
			configuration.setTlsEnrollmentRenewBeforeDays(field(QStringLiteral("renewBeforeDays")).toInt());
			configuration.setTlsEnrollmentAllowMulticastDns(field(QStringLiteral("allowMulticastDns")).toBool());
			configuration.setTlsEnrollmentAllowReverseDns(field(QStringLiteral("allowReverseDns")).toBool());
			if (useRecommendedModes())
			{
				// at least Optional/Prefer, stricter settings are kept
				configuration.setTlsServerMode(std::max(TlsConfiguration::serverMode(configuration), VeyonCore::TlsServerMode::Optional));
				configuration.setTlsClientMode(std::max(TlsConfiguration::clientMode(configuration), VeyonCore::TlsClientMode::Prefer));
			}
		};

		// also if reading the CA back failed in an earlier attempt
		m_caStored = m_caStored || isPreparedCaStored();

		if (m_caStored)
		{
			// a retry after the CA was stored only writes the configuration again
			applySettings();
			result = operations.configureCaHost(url);
		}
		else if (TlsConfiguration::isCaHost().value_or(false))
		{
			// another CA appeared meanwhile (e.g. veyon-cli tls ca create): the backup doesn't belong to it
			result = {PkiAuthorityOperations::Status::Failed,
					  tr("This computer is the certificate authority already, with another key than the one of the "
						 "backup.")};
		}
		else if (m_preparedCa.has_value() == false || m_backupVerifiedAt.has_value() == false)
		{
			result = {PkiAuthorityOperations::Status::Failed, tr("The backup has not been verified.")};
		}
		else
		{
			result = operations.createCa(*m_preparedCa, *m_backupVerifiedAt, policy(), url);
			m_caStored = isPreparedCaStored();
			if (m_caStored)
			{
				applySettings();
				if (result.isOk())
				{
					result = operations.configureCaHost(url);
				}
			}
		}
		// the CA is stored even if saving the configuration failed: the step is retried as a whole
		// (configureCaHost()), the CA itself is never removed
		break;
	}
	case Step::LocalCertificate:
		if (TlsConfiguration::serverMode(configuration) == VeyonCore::TlsServerMode::Disabled)
		{
			m_stepError = tr("skipped: TLS is disabled for incoming connections");
			return true;
		}
		result = operations.issueLocalCertificate(configuration);
		break;
	case Step::OpenWindow: result = operations.setEnrollmentWindow(field(QStringLiteral("windowHours")).toInt()); break;
	case Step::SaveSettings: result = operations.saveConfiguration(); break;
	case Step::Count: break;
	}

	if (result.isOk() == false)
	{
		m_stepError = result.error;
		return false;
	}
	return true;
}
