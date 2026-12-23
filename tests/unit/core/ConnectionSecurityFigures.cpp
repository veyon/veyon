// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Renders the connection security UI of the configurator (09-ui.md §2, §5, §6, WP8a) with sample
// data to PNG files for the visual review, in a light and a dark palette:
//
//   ConnectionSecurityFigures <output directory>
//
// Uses the offscreen platform, an in-memory SecretStore and the in-memory configuration only
// (cleared, never saved); certificates are generated at run time.

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLayout>
#include <QLocale>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include "Configuration/Object.h"
#include "Configuration/SecretField.h"
#include "Configuration/SecretPropertyRegistry.h"
#include "Configuration/UiMapping.h"
#include "ConnectionSecurityInfoBar.h"
#include "ConnectionSecurityPage.h"
#include "ConnectionSecurityStatus.h"
#include "FigureLanguage.h"
#include "PinCollectDialog.h"
#include "PinEntryDialog.h"
#include "SecretStore.h"
#include "TlsHostCredentials.h"
#include "TlsTestHostCredentials.h"
#include "VeyonConfiguration.h"

#include <functional>
#include <map>

#include "ui_GeneralConfigurationPage.h"

namespace {

using Configuration::SecretReference;
using Veyon::Crypto::SecureBuffer;

class MemorySecrets : public SecretStore::Backend
{
public:
	std::optional<SecureBuffer> readSecret(const QString& key) override
	{
		const auto it = m_secrets.find(key);
		return it == m_secrets.end() ? std::optional<SecureBuffer>{} : it->second.clone();
	}

	bool writeSecret(const QString& key, const SecureBuffer& value) override
	{
		m_secrets[key] = value.clone();
		return true;
	}

	bool removeSecret(const QString& key) override
	{
		m_secrets.erase(key);
		return true;
	}

	QStringList secretKeys() override
	{
		QStringList keys;
		for (const auto& entry : m_secrets)
		{
			keys.append(entry.first);
		}
		return keys;
	}

	// like the real backends: the default can't report absence (shown as "stored, but not readable")
	std::optional<bool> secretExists(const QString& key) override
	{
		return m_secrets.find(key) != m_secrets.end();
	}

	bool prepareStorage() override
	{
		return true;
	}

	bool isAvailable() override
	{
		return true;
	}

	std::map<QString, SecureBuffer> m_secrets;
};

MemorySecrets secrets;

void setPrivileged(bool privileged)
{
	SecretStore::setTestBackend(privileged ? &secrets : nullptr,
								privileged ? VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::SecretStore) :
											 VeyonCore::InitializationFlags());
}

QPalette darkPalette()
{
	QPalette palette;
	palette.setColor(QPalette::Window, QColor(0x2d, 0x2d, 0x30));
	palette.setColor(QPalette::WindowText, QColor(0xe6, 0xe6, 0xe6));
	palette.setColor(QPalette::Base, QColor(0x1e, 0x1e, 0x1e));
	palette.setColor(QPalette::AlternateBase, QColor(0x35, 0x35, 0x38));
	palette.setColor(QPalette::ToolTipBase, QColor(0x19, 0x8c, 0xb3));
	palette.setColor(QPalette::ToolTipText, Qt::white);
	palette.setColor(QPalette::Text, QColor(0xe6, 0xe6, 0xe6));
	palette.setColor(QPalette::Button, QColor(0x3a, 0x3a, 0x3d));
	palette.setColor(QPalette::ButtonText, QColor(0xe6, 0xe6, 0xe6));
	palette.setColor(QPalette::BrightText, Qt::red);
	palette.setColor(QPalette::Highlight, QColor(0x2a, 0x82, 0xda));
	palette.setColor(QPalette::HighlightedText, Qt::white);
	palette.setColor(QPalette::PlaceholderText, QColor(0x90, 0x90, 0x90));
	palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(0x80, 0x80, 0x80));
	palette.setColor(QPalette::Disabled, QPalette::Text, QColor(0x80, 0x80, 0x80));
	palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x80, 0x80, 0x80));
	return palette;
}

QByteArray sampleKey(const QString& name)
{
	return QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256);
}

QString sampleFingerprint(const QString& name)
{
	return QStringLiteral("sha256:") + QString::fromLatin1(sampleKey(name).toHex());
}

class FigureRenderer
{
public:
	// replacements: texts shown in labels and what the figures show instead;
	// forbiddenTexts: texts no figure may show (e.g. temporary paths), checked before each figure is saved
	FigureRenderer(const QString& outputDirectory, const QString& scheme, const QList<QPair<QString, QString>>& replacements,
				   const QStringList& forbiddenTexts) :
		m_outputDirectory(outputDirectory),
		m_scheme(scheme),
		m_replacements(replacements),
		m_forbiddenTexts(forbiddenTexts)
	{
	}

	// crop: the part the documentation shows, saved as "<name>-crop-<scheme>.png" in addition
	void render(QWidget* widget, const QString& name, int width, const std::function<QRect()>& crop = {}) const
	{
		widget->resize(width, widget->sizeHint().height());
		widget->show();
		QApplication::processEvents();
		replaceTexts(widget);
		QApplication::processEvents();
		auto height = widget->sizeHint().height();
		if (widget->layout() && widget->layout()->hasHeightForWidth())
		{
			height = widget->layout()->totalHeightForWidth(width);
		}
		widget->resize(width, std::max(height, widget->minimumSizeHint().height()));
		QApplication::processEvents();
		replaceTexts(widget);
		QApplication::processEvents();
		checkTexts(widget, name);
		const auto fileName = QDir(m_outputDirectory).filePath(QStringLiteral("%1-%2.png").arg(name, m_scheme));
		if (widget->grab().save(fileName) == false)
		{
			qCritical() << "could not write" << fileName;
		}
		if (crop)
		{
			const auto cropFileName = QDir(m_outputDirectory).filePath(QStringLiteral("%1-crop-%2.png").arg(name, m_scheme));
			const auto rect = FigureLanguage::cropRect(widget, crop());
			if (rect.isEmpty() || widget->grab(rect).save(cropFileName) == false)
			{
				qCritical() << "could not write" << cropFileName;
			}
		}
		widget->hide();
	}

private:
	void replaceTexts(QWidget* widget) const
	{
		const auto labels = widget->findChildren<QLabel*>();
		for (auto label : labels)
		{
			auto text = label->text();
			for (const auto& [from, to] : m_replacements)
			{
				text.replace(from, to);
			}
			if (text != label->text())
			{
				label->setText(text);
			}
		}
	}

	void checkTexts(QWidget* widget, const QString& name) const
	{
		const auto labels = widget->findChildren<QLabel*>();
		for (auto label : labels)
		{
			for (const auto& text : m_forbiddenTexts)
			{
				if (label->text().contains(text))
				{
					qFatal("figure %s would show \"%s\"", qUtf8Printable(name), qUtf8Printable(text));
				}
			}
		}
	}

	const QString m_outputDirectory;
	const QString m_scheme;
	const QList<QPair<QString, QString>> m_replacements;
	const QStringList m_forbiddenTexts;
};

struct HostCredentials
{
	QString certificateFile;
	SecureBuffer keyDer;
};

HostCredentials writeHostCredentials(const QTemporaryDir& directory, const QString& name, const Veyon::Crypto::PrivateKey& key,
									 const Veyon::Crypto::Certificate& certificate)
{
	auto encoded = TlsTestHostCredentials::encode(key, {certificate});
	const auto fileName = directory.filePath(name);
	QFile file(fileName);
	if (file.open(QFile::WriteOnly) == false || file.write(encoded.certificateChainPem) != encoded.certificateChainPem.size())
	{
		qFatal("could not write certificate");
	}
	return {fileName, std::move(encoded.privateKeyDer)};
}

void renderStatus(const FigureRenderer& renderer, const QString& name, bool privileged)
{
	setPrivileged(privileged);
	ConnectionSecurityPage page;
	page.resetWidgets();
	page.showTab(int(ConnectionSecurityPage::Tab::Status));
	// the documentation shows the tab down to its buttons
	renderer.render(&page, name, 760, [&page]() {
		const auto button = page.findChild<QWidget*>(QStringLiteral("importTrustBundleButton"));
		if (button == nullptr)
		{
			return QRect();
		}
		return QRect(0, 0, page.width(), FigureLanguage::childRect(&page, button).bottom() + 8);
	});
	setPrivileged(true);
}

void renderSettings(const FigureRenderer& renderer, const QString& name, bool privileged)
{
	ConnectionSecurityPage page;
	page.setPrivileged(privileged);
	page.resetWidgets();
	page.showTab(int(ConnectionSecurityPage::Tab::Settings));
	renderer.render(&page, name, 760);
}

void renderCollectDialog(const FigureRenderer& renderer)
{
	QList<TlsPin> configuredPins;
	configuredPins.append({QStringLiteral("pc02.school.example"), sampleKey(QStringLiteral("pc02-old"))});
	configuredPins.append({QStringLiteral("pc03.school.example"), sampleKey(QStringLiteral("pc03"))});

	const auto entry = [](const QString& host, const QString& keyName, TlsPinCollector::CertificateKind kind) {
		TlsPinCollector::Entry entry{host};
		entry.peerAddress = host;
		entry.pinHost = host;
		entry.spkiSha256 = sampleKey(keyName);
		entry.kind = kind;
		entry.state = TlsPinCollector::State::New;
		return entry;
	};
	using Kind = TlsPinCollector::CertificateKind;

	TlsPinCollector::Entry unreachable{QStringLiteral("pc05.school.example")};
	unreachable.message = QStringLiteral("Connection refused");
	TlsPinCollector::Entry noTls{QStringLiteral("pc06.school.example")};
	noTls.state = TlsPinCollector::State::NoTls;

	PinCollectDialog dialog(nullptr, configuredPins);
	dialog.setHosts({QStringLiteral("pc01.school.example"), QStringLiteral("pc02.school.example"),
					 QStringLiteral("pc03.school.example"), QStringLiteral("pc05.school.example"),
					 QStringLiteral("pc06.school.example")});
	dialog.setNetworkRanges(QStringLiteral("10.0.0.16/28"));
	dialog.showResults({entry(QStringLiteral("pc01.school.example"), QStringLiteral("pc01"), Kind::SelfSigned),
						entry(QStringLiteral("pc02.school.example"), QStringLiteral("pc02-new"), Kind::SelfSigned),
						entry(QStringLiteral("pc03.school.example"), QStringLiteral("pc03"), Kind::CaIssued),
						entry(QStringLiteral("10.0.0.23"), QStringLiteral("10.0.0.23"), Kind::SelfSigned), unreachable, noTls},
					   13);
	renderer.render(&dialog, QStringLiteral("collect-dialog"), 900);
}

void renderPinEntryDialog(const FigureRenderer& renderer)
{
	PinEntryDialog dialog(QStringLiteral("pc01.school.example"), sampleFingerprint(QStringLiteral("pc01")));
	renderer.render(&dialog, QStringLiteral("pin-entry-dialog"), 760);
}

void renderInfoBar(const FigureRenderer& renderer)
{
	VeyonCore::config().clear();
	VeyonCore::config().setAuthenticationMethod(VeyonCore::AuthenticationMethod::LogonAuthentication);

	QWidget window;
	auto layout = new QVBoxLayout(&window);
	auto infoBar = new ConnectionSecurityInfoBar(&window);
	infoBar->updateFromConfiguration(VeyonCore::config());
	infoBar->show();
	layout->addWidget(infoBar);
	layout->addStretch();
	renderer.render(&window, QStringLiteral("first-start-bar"), 900);
}

void renderSecretFields(const FigureRenderer& renderer)
{
	Configuration::Object configuration;
	QList<const Configuration::TypedProperty<SecretReference>*> properties;
	for (int index = 0; index < 5; ++index)
	{
		const auto key = QStringLiteral("Password%1").arg(index);
		const auto secretKey = QStringLiteral("figures/password%1").arg(index);
		(void)Configuration::SecretPropertyRegistry::add({QStringLiteral("Figures"), key, secretKey, false},
														 Plugin::Uid{QStringLiteral("f1c0ffee-0000-4000-8000-000000000001")},
														 QStringLiteral("Figures"));
		properties.append(new Configuration::TypedProperty<SecretReference>(
			&configuration, key, QStringLiteral("Figures"), SecretReference::defaultValue(secretKey),
			Configuration::Property::Flag::Standard));
	}

	secrets.m_secrets[QStringLiteral("figures/password1")] = SecureBuffer::fromByteArray("secret");
	properties.at(2)->setVariantValue(QStringLiteral("AAAAB3NzaC1yc2EAAAADAQABAAABAQ"));

	QWidget window;
	auto layout = new QFormLayout(&window);
	const QStringList titles{QStringLiteral("Not set:"), QStringLiteral("Stored securely:"), QStringLiteral("Legacy value:"),
							 QStringLiteral("Changed, not applied yet:"), QStringLiteral("Without administrator privileges:")};
	for (int index = 0; index < properties.size(); ++index)
	{
		auto field = new Configuration::SecretField(&window);
		setPrivileged(index != 4);
		Configuration::UiMapping::initWidgetFromProperty(*properties.at(index), field);
		setPrivileged(true);
		if (index == 3)
		{
			field->setPendingSecret(SecureBuffer::fromByteArray("new secret"));
		}
		layout->addRow(titles.at(index), field);
	}

	renderer.render(&window, QStringLiteral("secretfield-states"), 640);
}

void renderDirectoryAccess(const FigureRenderer& renderer)
{
	QWidget page;
	Ui::GeneralConfigurationPage ui;
	ui.setupUi(&page);

	// the groups changed by WP8a: the Logon authentication warning and "Directory access"
	for (auto groupBox : {ui.groupBox_11, ui.groupBox_12, ui.groupBox_2, ui.groupBox_7})
	{
		groupBox->hide();
	}
	ui.authenticationMethod->setCurrentIndex(0);
	ui.directoryBrokerMode->setCurrentIndex(int(VeyonCore::DirectoryBrokerMode::Auto));
	ui.logonAuthenticationWarningLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; }")
														  .arg(page.palette().color(QPalette::Window).lightness() < 128 ?
																   QStringLiteral("#ffb74d") :
																   QStringLiteral("#b35c00")));
	// the documentation shows "Directory access" only
	renderer.render(&page, QStringLiteral("directory-access"), 760, [&page, &ui]() {
		const auto top = FigureLanguage::childRect(&page, ui.groupBox).bottom() + 1;
		const auto bottom = FigureLanguage::childRect(&page, ui.directoryAccessGroupBox).bottom() + 2;
		return QRect(0, top, page.width(), bottom - top + 1);
	});
}

}



int main(int argc, char** argv)
{
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
	// English with US dates or the language of VEYON_FIGURES_LANGUAGE, see FigureLanguage.h
	FigureLanguage::setDefaultLocale();

	const auto outputDirectory = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QDir::currentPath();
	QDir().mkpath(outputDirectory);

	new VeyonCore(&app, VeyonCore::Component::Configurator, QStringLiteral("ConnectionSecurityFigures"),
				  VeyonCore::minimalInitialization());
	if (FigureLanguage::loadTranslations() == false)
	{
		return 1;
	}
	setPrivileged(true);

	QTemporaryDir directory;
	const auto now = QDateTime::currentDateTimeUtc();

	// this computer after the upgrade: self-signed certificate, no trust anchor
	const auto hostKey = TlsTestHostCredentials::generateKey();
	const auto selfSigned = writeHostCredentials(directory, QStringLiteral("host-cert.pem"), hostKey,
												 TlsTestHostCredentials::createCertificate(hostKey, now, -5 * 60,
																						   3650LL * 24 * 60 * 60));

	// a configured setup: CA-issued certificate (expiring soon), CA, pins
	const auto caKey = PkiTestCertificates::generateKey();
	const auto caCertificate = PkiTestCertificates::createCa(caKey, QStringLiteral("Veyon CA Example School"), now);
	const auto enrolledKey = TlsTestHostCredentials::generateKey();
	const auto enrolled = writeHostCredentials(directory, QStringLiteral("enrolled-cert.pem"), enrolledKey,
											   TlsTestHostCredentials::createCertificate(enrolledKey, now, -5 * 60, 40LL * 24 * 60 * 60,
																						 &caKey, QStringLiteral("Veyon CA Example School")));

	for (const auto& scheme : {QStringLiteral("light"), QStringLiteral("dark")})
	{
		QApplication::setPalette(scheme == QLatin1String("dark") ? darkPalette() : QApplication::style()->standardPalette());
		// the certificate files are written to a temporary directory, so the status shows them as a custom
		// path ("File: …"): the figures show the default location, for which this line doesn't appear
		const auto fileLine = [](const HostCredentials& credentials) {
			return ConnectionSecurityStatus::tr("File: %1")
					   .arg(QDir::toNativeSeparators(QFileInfo(credentials.certificateFile).absoluteFilePath())) +
				QLatin1Char('\n');
		};
		const FigureRenderer renderer(outputDirectory, scheme, {{fileLine(selfSigned), {}}, {fileLine(enrolled), {}}},
									  {QDir::toNativeSeparators(QFileInfo(directory.path()).absoluteFilePath()),
									   QDir::toNativeSeparators(directory.path())});

		VeyonCore::config().clear();
		VeyonCore::config().setTlsHostCertificateFile(selfSigned.certificateFile);
		secrets.m_secrets[QStringLiteral("tls/hostKey")] = selfSigned.keyDer.clone();
		renderStatus(renderer, QStringLiteral("status-self-signed"), true);
		renderStatus(renderer, QStringLiteral("status-unprivileged"), false);

		VeyonCore::config().setTlsPinnedFingerprints({QStringLiteral("pc01.school.example=") + sampleFingerprint(QStringLiteral("pc01")),
													  QStringLiteral("10.0.0.23=") + sampleFingerprint(QStringLiteral("10.0.0.23")),
													  sampleFingerprint(QStringLiteral("bare"))});
		VeyonCore::config().setTlsRevokedSerials({QStringLiteral("1f3a"), QStringLiteral("04d2")});
		renderSettings(renderer, QStringLiteral("settings"), true);

		// before the setup: the credential rule sends passwords to unverified computers
		VeyonCore::config().setTlsPinnedFingerprints({});
		renderSettings(renderer, QStringLiteral("settings-unprivileged"), false);

		VeyonCore::config().clear();
		VeyonCore::config().setTlsHostCertificateFile(enrolled.certificateFile);
		secrets.m_secrets[QStringLiteral("tls/hostKey")] = enrolled.keyDer.clone();
		VeyonCore::config().setTlsCaCertificate(QString::fromUtf8(caCertificate.toPem()));
		VeyonCore::config().setTlsServerMode(VeyonCore::TlsServerMode::Required);
		VeyonCore::config().setTlsClientMode(VeyonCore::TlsClientMode::Required);
		VeyonCore::config().setTlsPinnedFingerprints({QStringLiteral("pc01.school.example=") + sampleFingerprint(QStringLiteral("pc01")),
													  sampleFingerprint(QStringLiteral("bare"))});
		renderStatus(renderer, QStringLiteral("status-configured"), true);

		renderCollectDialog(renderer);
		renderPinEntryDialog(renderer);
		renderInfoBar(renderer);
		renderSecretFields(renderer);
		renderDirectoryAccess(renderer);
	}

	setPrivileged(false);

	return 0;
}
