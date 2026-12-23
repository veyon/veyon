// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QAbstractListModel>
#include <QApplication>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <QToolTip>
#include <QTreeView>
#include <QVBoxLayout>
#include <QtTest>

#include "ComputerControllerListModel.h"
#include "ComputerItemDelegate.h"
#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerMessage.h"
#include "DirectoryTreeModel.h"
#include "FigureLanguage.h"
#include "RemoteObjectDirectory.h"
#include "ToolButton.h"
#include "TransportStateInfo.h"
#include "TransportSummaryButton.h"
#include "VeyonConfiguration.h"
#include "pki/TlsError.h"

// Renders the connection security UI of the master with sample data for the visual check of the
// maintainer (09-ui.md §0): tiles in every transport state, tooltips, the status bar, the disabled
// UserLogin action and the busy and error items of the directory. The images go to the directory in
// VEYON_SCREENSHOT_DIR (a temporary directory by default); the real configuration is not used.
class MasterScreenshotsTest : public QObject
{
	Q_OBJECT
private:
	struct Sample
	{
		QString name;
		TransportState state;
		TlsError error;
		bool ownServerLoopback;
	};

	// the tiles of the sample room
	static QList<Sample> samples()
	{
		return {
			{QStringLiteral("pc01"), TransportState::TlsVerified, TlsError::None, false},
			{QStringLiteral("pc02"), TransportState::TlsUnverified, TlsError::None, false},
			{QStringLiteral("pc03"), TransportState::Plain, TlsError::None, false},
			{QStringLiteral("pc04"), TransportState::TlsEphemeral, TlsError::None, false},
			{QStringLiteral("pc05"), TransportState::Failed, TlsError::TlsRequiredPeerPlain, false},
			{QStringLiteral("pc06"), TransportState::Failed, TlsError::CredentialsRefused, false},
			{QStringLiteral("pc07"), TransportState::Failed, TlsError::PinMismatch, false},
			{QStringLiteral("pc08"), TransportState::Failed, TlsError::Expired, false},
			{QStringLiteral("pc09"), TransportState::Plain, TlsError::None, true},
			{QStringLiteral("pc10"), TransportState::Unknown, TlsError::None, false},
		};
	}

	// the tooltip as ComputerControllerListModel::computerToolTipRole() composes it
	static QString tooltip(const Sample& sample)
	{
		const auto stateText = sample.error != TlsError::None || sample.state == TransportState::Failed ?
			TransportStateInfo::failureText(sample.error) :
			tr("Online and connected");
		const auto connection = TransportStateInfo::toolTip(sample.state, sample.error).toHtmlEscaped();
		return QStringLiteral("<b>%1</b><br>%2<br>%3<br>%4%5")
			.arg(stateText.toHtmlEscaped(), tr("Name: %1").arg(sample.name), tr("Location: %1").arg(QStringLiteral("Room 101")),
				 tr("IP address: %1").arg(QStringLiteral("192.0.2.%1").arg(sample.name.right(2).toInt())),
				 connection.isEmpty() ? QString() : QStringLiteral("<br>") + connection);
	}

	static QImage screen(int seed)
	{
		QImage image(256, 144, QImage::Format_ARGB32);
		QPainter painter(&image);
		painter.fillRect(image.rect(), QColor::fromHsv((seed * 47) % 360, 60, 190));
		painter.fillRect(QRect(20, 16, 150, 90), QColor(250, 250, 250));
		painter.fillRect(QRect(20, 16, 150, 12), QColor::fromHsv((seed * 47) % 360, 160, 140));
		painter.fillRect(QRect(0, 128, 256, 16), QColor(40, 44, 52));
		return image;
	}

	class SampleModel : public QAbstractListModel
	{
	public:
		explicit SampleModel(const QList<Sample>& samples, QObject* parent) :
			QAbstractListModel(parent),
			m_samples(samples)
		{
		}

		int rowCount(const QModelIndex& parent = {}) const override
		{
			return parent.isValid() ? 0 : int(m_samples.size());
		}

		QVariant data(const QModelIndex& index, int role) const override
		{
			const auto& sample = m_samples.value(index.row());
			switch (role)
			{
			case Qt::DisplayRole: return sample.name;
			case Qt::DecorationRole: return screen(index.row() + 1);
			case Qt::ToolTipRole: return tooltip(sample);
			case ComputerControllerListModel::TransportStateRole: return QVariant::fromValue(sample.state);
			case ComputerControllerListModel::TransportIconRole:
				return int(TransportStateInfo::icon(sample.state, sample.error, sample.ownServerLoopback));
			default: break;
			}
			return {};
		}

	private:
		QList<Sample> m_samples;
	};

	// answers never (busy) or with an error (failed)
	class FakeBrokerClient : public DirectoryBrokerClient
	{
	public:
		explicit FakeBrokerClient(bool answerWithError) :
			m_answerWithError(answerWithError)
		{
		}

		Reply request(const QString&, const QVariantMap&) override
		{
			return DirectoryBrokerMessage::error(0, DirectoryBrokerProtocol::Error::Unavailable);
		}

		void requestAsync(const QString&, const QVariantMap&, const ReplyHandler& handler) override
		{
			if (m_answerWithError)
			{
				QTimer::singleShot(0, [handler]() {
					handler(DirectoryBrokerMessage::error(1, DirectoryBrokerProtocol::Error::Unavailable,
														  QCoreApplication::translate("DirectoryBrokerConnectionClient", "the Veyon Server of this computer is not running")));
				});
			}
		}

	private:
		const bool m_answerWithError;
	};

	QString m_outputDirectory;
	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;

	void setScheme(bool dark)
	{
		VeyonCore::config().setUiColorScheme(dark ? VeyonCore::UiColorScheme::Dark : VeyonCore::UiColorScheme::Light);

		QPalette palette;
		if (dark)
		{
			palette.setColor(QPalette::Window, QColor(49, 54, 59));
			palette.setColor(QPalette::WindowText, QColor(239, 240, 241));
			palette.setColor(QPalette::Base, QColor(35, 38, 41));
			palette.setColor(QPalette::AlternateBase, QColor(49, 54, 59));
			palette.setColor(QPalette::Text, QColor(239, 240, 241));
			palette.setColor(QPalette::Button, QColor(49, 54, 59));
			palette.setColor(QPalette::ButtonText, QColor(239, 240, 241));
			palette.setColor(QPalette::ToolTipBase, QColor(49, 54, 59));
			palette.setColor(QPalette::ToolTipText, QColor(239, 240, 241));
			palette.setColor(QPalette::Highlight, QColor(61, 174, 233));
			palette.setColor(QPalette::PlaceholderText, QColor(160, 160, 160));
		}
		else
		{
			palette = QApplication::style()->standardPalette();
		}
		QApplication::setPalette(palette);
	}

	static QString suffix(bool dark)
	{
		return dark ? QStringLiteral("dark") : QStringLiteral("light");
	}

	// crop: the part the documentation shows, saved as "<name>-crop-<scheme>.png" in addition
	void save(QWidget* widget, const QString& name, bool dark, const QWidget* crop = nullptr, int cropMargin = 0)
	{
		widget->setAttribute(Qt::WA_DontShowOnScreen);
		widget->show();
		QCoreApplication::processEvents();
		const auto image = widget->grab().toImage();
		QVERIFY(image.isNull() == false);
		QVERIFY2(image.save(QDir(m_outputDirectory).filePath(QStringLiteral("%1-%2.png").arg(name, suffix(dark)))),
				 qPrintable(name));
		if (crop)
		{
			const auto rect = FigureLanguage::childRect(widget, crop, cropMargin);
			QVERIFY(rect.isEmpty() == false);
			QVERIFY(widget->grab(rect)
						.save(QDir(m_outputDirectory).filePath(QStringLiteral("%1-crop-%2.png").arg(name, suffix(dark)))));
		}
	}

	// the tooltip as shown by Qt
	void saveToolTip(QWidget* anchor, const QString& text, const QString& name, bool dark)
	{
		QToolTip::showText(anchor->mapToGlobal(QPoint(10, 10)), text, anchor);
		QCoreApplication::processEvents();
		QWidget* tipLabel = nullptr;
		for (auto widget : QApplication::topLevelWidgets())
		{
			if (widget->inherits("QTipLabel") && widget->isVisible())
			{
				tipLabel = widget;
			}
		}
		if (tipLabel == nullptr)
		{
			// e.g. the minimal platform plugin shows no tooltips
			qWarning() << "tooltip" << name << "not shown, no image";
			return;
		}
		QVERIFY(tipLabel->grab().toImage().save(QDir(m_outputDirectory).filePath(QStringLiteral("%1-%2.png").arg(name, suffix(dark)))));
		QToolTip::hideText();
	}

	QWidget* addCaptioned(QVBoxLayout* layout, QWidget* widget, const QString& caption)
	{
		auto label = new QLabel(caption);
		label->setWordWrap(true);
		layout->addWidget(label);
		layout->addWidget(widget);
		return widget;
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		FigureLanguage::setDefaultLocale();
		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("MasterScreenshotsTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::Plugins) |
								   VeyonCore::InitializationFlag::Managers | VeyonCore::InitializationFlag::Features |
								   VeyonCore::InitializationFlag::LegacyCrypto);
		QVERIFY(FigureLanguage::loadTranslations());

		m_outputDirectory = qEnvironmentVariable("VEYON_SCREENSHOT_DIR", m_temporaryDirectory.filePath(QStringLiteral("screenshots")));
		QVERIFY(QDir().mkpath(m_outputDirectory));
		qInfo() << "screenshots in" << m_outputDirectory;

		QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
	}

	void cleanupTestCase()
	{
		delete m_core;
		m_core = nullptr;
	}

	// every transport state on a tile
	void tiles_data()
	{
		QTest::addColumn<bool>("dark");
		QTest::newRow("light") << false;
		QTest::newRow("dark") << true;
	}

	void tiles()
	{
		QFETCH(bool, dark);
		setScheme(dark);

		const auto sampleList = samples();
		QWidget window;
		auto layout = new QVBoxLayout(&window);
		auto view = new QListView;
		view->setViewMode(QListView::IconMode);
		view->setResizeMode(QListView::Adjust);
		view->setMovement(QListView::Static);
		view->setIconSize(QSize(256, 144));
		view->setSpacing(10);
		view->setUniformItemSizes(true);
		view->setItemDelegate(new ComputerItemDelegate(false, view));
		view->setModel(new SampleModel(sampleList, view));
		view->setMinimumSize(1400, 420);
		auto palette = view->palette();
		palette.setColor(QPalette::Base, dark ? QColor(35, 38, 41) : QColor(255, 255, 255));
		view->setPalette(palette);
		layout->addWidget(new QLabel(tr("pc01 verified, pc02 encrypted not verified, pc03 unencrypted, pc04 temporary key, "
										"pc05 needs an update, pc06 password not sent, pc07 pin mismatch, pc08 expired, "
										"pc09 plain own computer (no icon), pc10 not connected (no icon)")));
		layout->addWidget(view);
		save(&window, QStringLiteral("tiles"), dark, view);

		// tooltips of two states
		saveToolTip(&window, tooltip(sampleList.at(1)), QStringLiteral("tooltip-unverified"), dark);
		saveToolTip(&window, tooltip(sampleList.at(6)), QStringLiteral("tooltip-security-problem"), dark);
		saveToolTip(&window, tooltip(sampleList.at(5)), QStringLiteral("tooltip-password-not-sent"), dark);
	}

	// a single tile with a security problem and its state text
	void securityProblemTile_data()
	{
		tiles_data();
	}

	void securityProblemTile()
	{
		QFETCH(bool, dark);
		setScheme(dark);

		QWidget window;
		auto layout = new QVBoxLayout(&window);
		auto view = new QListView;
		view->setViewMode(QListView::IconMode);
		view->setMovement(QListView::Static);
		view->setIconSize(QSize(256, 144));
		view->setItemDelegate(new ComputerItemDelegate(false, view));
		view->setModel(new SampleModel({samples().at(6)}, view));
		view->setFixedSize(300, 220);
		layout->addWidget(view);
		layout->addWidget(new QLabel(TransportStateInfo::failureText(TlsError::PinMismatch)));
		save(&window, QStringLiteral("tile-security-problem"), dark);
	}

	// the status bar summary, as in the main window
	void statusBar_data()
	{
		tiles_data();
	}

	void statusBar()
	{
		QFETCH(bool, dark);
		setScheme(dark);

		QWidget window;
		auto layout = new QVBoxLayout(&window);
		layout->setContentsMargins(0, 0, 0, 0);

		const QList<QPair<QString, TransportStateInfo::Summary>> variants{
			{tr("no unverified computers: hidden"), {0, 0}},
			{tr("unverified computers, passwords are sent"), {3, 0}},
			{tr("unverified computers, some refuse passwords"), {5, 2}},
			{tr("filter active"), {5, 2}},
		};
		auto index = 0;
		const QWidget* summaryButton = nullptr;
		for (const auto& variant : variants)
		{
			layout->addWidget(new QLabel(variant.first));
			auto statusBar = new QStatusBar;
			statusBar->setSizeGripEnabled(false);
			statusBar->addWidget(new QLabel(tr("[computer filter and size controls]")), 1);
			auto button = new TransportSummaryButton;
			statusBar->addPermanentWidget(button);
			button->setSummary(variant.second);
			button->setChecked(++index == variants.size());
			layout->addWidget(statusBar);
			if (index == 3)
			{
				// the documentation shows the summary of the third variant
				summaryButton = button;
			}
			QCOMPARE(button->isVisibleTo(&window), variant.second.withoutVerifiedIdentity > 0);
		}
		window.setMinimumWidth(900);
		save(&window, QStringLiteral("status-bar"), dark, summaryButton, 4);
	}

	// UserLogin for computers the credential rule refuses
	void userLoginDisabled_data()
	{
		tiles_data();
	}

	void userLoginDisabled()
	{
		QFETCH(bool, dark);
		setScheme(dark);

		const QString iconDirectory = QStringLiteral(VEYON_SOURCE_DIR "/plugins/usersessioncontrol/");
		QWidget window;
		auto layout = new QHBoxLayout(&window);
		const auto reason = tr("Requires verified connection security");
		auto login = new ToolButton(QIcon(iconDirectory + QStringLiteral("login-user.png")), tr("Log in"), {},
									tr("Click this button to log in a specific user on all computers."));
		auto logoff = new ToolButton(QIcon(iconDirectory + QStringLiteral("logout-user.png")), tr("Log off"), {},
									 tr("Click this button to log off users from all computers."));
		login->setUnavailableReason(reason);
		logoff->setUnavailableReason({});
		layout->addWidget(login);
		layout->addWidget(logoff);
		QVERIFY(login->isEnabled() == false);
		QVERIFY(logoff->isEnabled());
		QCOMPARE(login->unavailableReason(), reason);
		save(&window, QStringLiteral("user-login-disabled"), dark);

		saveToolTip(&window, reason, QStringLiteral("user-login-disabled-tooltip"), dark);
	}

	// the directory tree while the directory service connects and after it failed, with Retry
	void directoryItems_data()
	{
		tiles_data();
	}

	void directoryItems()
	{
		QFETCH(bool, dark);
		setScheme(dark);

		for (const auto failed : {false, true})
		{
			RemoteObjectDirectory directory(std::make_shared<FakeBrokerClient>(failed), nullptr);
			DirectoryTreeModel model(&directory);
			QWidget window;
			auto layout = new QVBoxLayout(&window);
			auto tree = new QTreeView;
			tree->setModel(&model);
			tree->setFixedSize(480, 120);
			layout->addWidget(tree);
			auto retry = new QPushButton(tr("Retry"));
			retry->setVisible(false);
			QObject::connect(&directory, &RemoteObjectDirectory::statusChanged, retry,
							 [&directory, retry]() { retry->setVisible(directory.status() == RemoteObjectDirectory::Status::Failed); });
			layout->addWidget(retry);

			directory.update();
			if (failed)
			{
				QTRY_COMPARE(directory.status(), RemoteObjectDirectory::Status::Failed);
				VERIFY_ENGLISH(directory.errorString().contains(QLatin1String("not running")));
			}
			else
			{
				QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
			}
			QCoreApplication::processEvents();
			QCOMPARE(model.rowCount(), 1);
			const auto text = model.data(model.index(0, 0)).toString();
			VERIFY2_ENGLISH(text.contains(failed ? QLatin1String("not running") : QLatin1String("Connecting to directory service")), qPrintable(text));
			save(&window, failed ? QStringLiteral("directory-error") : QStringLiteral("directory-busy"), dark);
		}
	}
};

int main(int argc, char** argv)
{
	// keep a platform chosen by the caller (MinGW Qt has no offscreen plugin)
	if (qEnvironmentVariableIsSet("QT_QPA_PLATFORM") == false)
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}

	QApplication app(argc, argv);
	MasterScreenshotsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "MasterScreenshotsTest.moc"
