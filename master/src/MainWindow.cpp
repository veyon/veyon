// SPDX-FileCopyrightText: 2004-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCloseEvent>
#include <QFileDialog>
#include <QHostAddress>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>

#include "AboutDialog.h"
#include "AccessControlProvider.h"
#include "AuthenticationCredentials.h"
#include "BuiltinFeatures.h"
#include "CheckableItemProxyModel.h"
#include "ComputerControllerListModel.h"
#include "ComputerManager.h"
#include "ComputerMonitoringModel.h"
#include "ComputerSelectPanel.h"
#include "FeatureManager.h"
#include "MainWindow.h"
#include "MonitoringMode.h"
#include "ObjectDirectory.h"
#include "ObjectDirectoryManager.h"
#include "ScreenshotManagementPanel.h"
#include "SlideshowPanel.h"
#include "SpotlightPanel.h"
#include "ToolButton.h"
#include "TransportStateInfo.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"
#include "VeyonMaster.h"
#include "platform/Platform.h"
#include "platform/UserFunctions.h"

#include "ui_MainWindow.h"


MainWindow::MainWindow(VeyonMaster& masterCore, QWidget* parent) :
	QMainWindow(parent),
	ui(new Ui::MainWindow),
	m_master(masterCore),
	m_modeGroup(new QButtonGroup(this)),
	m_securityStatusButton(new QToolButton(this)),
	m_transportInformationTimer(new QTimer(this))
{
	ui->setupUi(this);

	restoreState(QByteArray::fromBase64(m_master.userConfiguration().windowState().toUtf8()));
	restoreGeometry(QByteArray::fromBase64(m_master.userConfiguration().windowGeometry().toUtf8()));

	// add widgets to status bar
	ui->statusBar->addWidget(ui->panelButtons);
	ui->statusBar->addWidget(ui->spacerLabel1);
	ui->statusBar->addWidget(ui->filterLineEdit, 2);
	ui->statusBar->addWidget(ui->filterPoweredOnComputersButton);
	ui->statusBar->addWidget(ui->filterComputersWithLoggedOnUsersButton);
	ui->statusBar->addWidget(ui->spacerLabel2, 1);
	ui->statusBar->addWidget(ui->gridSizeSlider, 2);
	ui->statusBar->addWidget(ui->autoAdjustComputerIconSizeButton);
	ui->statusBar->addWidget(ui->spacerLabel3);
	ui->statusBar->addWidget(ui->useCustomComputerPositionsButton);
	ui->statusBar->addWidget(ui->alignComputersButton);
	ui->statusBar->addWidget(ui->spacerLabel4);
	ui->statusBar->addWidget(ui->aboutButton);

	// create all views
	auto mainSplitter = new QSplitter(Qt::Horizontal, ui->centralWidget);
	mainSplitter->setChildrenCollapsible(false);
	mainSplitter->setObjectName(QStringLiteral("MainSplitter"));

	auto monitoringSplitter = new QSplitter(Qt::Vertical, mainSplitter);
	monitoringSplitter->setChildrenCollapsible(false);
	monitoringSplitter->setObjectName(QStringLiteral("MonitoringSplitter"));

	auto slideshowSpotlightSplitter = new QSplitter(Qt::Horizontal, monitoringSplitter);
	slideshowSpotlightSplitter->setChildrenCollapsible(false);
	slideshowSpotlightSplitter->setObjectName(QStringLiteral("SlideshowSpotlightSplitter"));

	auto computerSelectPanel = new ComputerSelectPanel(m_master.computerManager());
	auto screenshotManagementPanel = new ScreenshotManagementPanel();
	auto slideshowPanel = new SlideshowPanel(m_master.userConfiguration(), ui->computerMonitoringWidget);
	auto spotlightPanel = new SpotlightPanel(m_master.userConfiguration(), ui->computerMonitoringWidget);

	slideshowSpotlightSplitter->addWidget(slideshowPanel);
	slideshowSpotlightSplitter->addWidget(spotlightPanel);
	slideshowSpotlightSplitter->setStretchFactor(slideshowSpotlightSplitter->indexOf(slideshowPanel), 1);
	slideshowSpotlightSplitter->setStretchFactor(slideshowSpotlightSplitter->indexOf(spotlightPanel), 1);

	monitoringSplitter->addWidget(slideshowSpotlightSplitter);
	monitoringSplitter->addWidget(ui->computerMonitoringWidget);
	monitoringSplitter->setStretchFactor(monitoringSplitter->indexOf(slideshowSpotlightSplitter), 1);
	monitoringSplitter->setStretchFactor(monitoringSplitter->indexOf(ui->computerMonitoringWidget), 1);

	mainSplitter->addWidget(computerSelectPanel);
	mainSplitter->addWidget(screenshotManagementPanel);
	mainSplitter->addWidget(monitoringSplitter);

	mainSplitter->setStretchFactor(mainSplitter->indexOf(monitoringSplitter), 1);


	static const QHash<QWidget*, QAbstractButton*> panelButtons{
		{computerSelectPanel, ui->computerSelectPanelButton},
		{screenshotManagementPanel, ui->screenshotManagementPanelButton},
		{slideshowPanel, ui->slideshowPanelButton},
		{spotlightPanel, ui->spotlightPanelButton}};

	for (auto it = panelButtons.constBegin(), end = panelButtons.constEnd(); it != end; ++it)
	{
		it.key()->hide();
		it.key()->installEventFilter(this);
		connect(*it, &QAbstractButton::toggled, it.key(), &QWidget::setVisible);
	}

	QList<int> splitterSizes;
	for (auto* splitter : {slideshowSpotlightSplitter, monitoringSplitter, mainSplitter})
	{
		splitter->setHandleWidth(7);
		splitter->setStyleSheet(QStringLiteral("QSplitter::handle:hover{background-color:#66a0b3;}"));

		splitter->installEventFilter(this);

		int index = 0;

		const auto splitterStates = m_master.userConfiguration().splitterStates()[splitter->objectName()].toArray();
		splitterSizes.clear();
		splitterSizes.reserve(splitterStates.size());

		for (const auto& sizeObject : splitterStates)
		{
			auto size = sizeObject.toInt();
			const auto widget = splitter->widget(index);
			const auto button = panelButtons.value(widget);

			if (widget)
			{
				if (button)
				{
					widget->setVisible(size > 0);
					button->setChecked(size > 0);
				}
				size = qAbs(size);
				if (splitter->orientation() == Qt::Horizontal)
				{
					widget->resize(size, widget->height());
				}
				else
				{
					widget->resize(widget->width(), size);
				}

				widget->setProperty(originalSizePropertyName(), widget->size());
			}
			splitterSizes.append(size);
			++index;
		}
		splitter->setSizes(splitterSizes);
	}

	const auto SplitterContentBaseSize = 500;

	if (spotlightPanel->property(originalSizePropertyName()).isNull() ||
		slideshowPanel->property(originalSizePropertyName()).isNull())
	{
		slideshowSpotlightSplitter->setSizes({SplitterContentBaseSize, SplitterContentBaseSize});
	}

	if (slideshowSpotlightSplitter->property(originalSizePropertyName()).isNull() ||
		ui->computerMonitoringWidget->property(originalSizePropertyName()).isNull())
	{
		monitoringSplitter->setSizes({SplitterContentBaseSize, SplitterContentBaseSize});
	}

	ui->centralLayout->addWidget(mainSplitter);

	if (VeyonCore::config().autoOpenComputerSelectPanel())
	{
		ui->computerSelectPanelButton->setChecked(true);
	}

	// initialize filter controls
	connect(ui->filterLineEdit, &QLineEdit::textChanged,
			this, [this](const QString& filter) { ui->computerMonitoringWidget->setSearchFilter(filter); });
	connect(ui->filterPoweredOnComputersButton, &QToolButton::toggled,
			this, [this](bool enabled) { ui->computerMonitoringWidget->setFilterPoweredOnComputers(enabled); });
	connect(ui->filterComputersWithLoggedOnUsersButton, &QToolButton::toggled,
			this, [this](bool enabled) { ui->computerMonitoringWidget->setFilterComputersWithLoggedOnUsers(enabled); });
	ui->filterPoweredOnComputersButton->setChecked(m_master.userConfiguration().filterPoweredOnComputers());
	ui->filterComputersWithLoggedOnUsersButton->setChecked(m_master.userConfiguration().filterComputersWithLoggedOnUsers());

	// initialize monitoring screen size slider
	ui->gridSizeSlider->setMinimum(ComputerMonitoringWidget::MinimumComputerScreenSize);
	ui->gridSizeSlider->setMaximum(ComputerMonitoringWidget::MaximumComputerScreenSize);

	ui->autoAdjustComputerIconSizeButton->setChecked(ui->computerMonitoringWidget->autoAdjustIconSize());

	connect(ui->gridSizeSlider, &QSlider::valueChanged,
			this, [this](int size) { ui->computerMonitoringWidget->setComputerScreenSize(size); });
	connect(ui->computerMonitoringWidget, &ComputerMonitoringWidget::computerScreenSizeAdjusted,
			ui->gridSizeSlider, &QSlider::setValue);
	connect(ui->autoAdjustComputerIconSizeButton, &QToolButton::toggled,
			this, [this](bool enabled) {
		ui->computerMonitoringWidget->setAutoAdjustIconSize(enabled);
		m_master.userConfiguration().setAutoAdjustMonitoringIconSize(enabled);
	});

	int size = ComputerMonitoringWidget::DefaultComputerScreenSize;
	if (m_master.userConfiguration().monitoringScreenSize() >= ComputerMonitoringWidget::MinimumComputerScreenSize)
	{
		size = m_master.userConfiguration().monitoringScreenSize();
	}

	ui->gridSizeSlider->setValue(size);
	ui->computerMonitoringWidget->setComputerScreenSize(size);

	// initialize computer placement controls
	auto customComputerPositionsControlMenu = new QMenu(this);
	const auto darkSuffix = VeyonCore::useDarkMode() ? QStringLiteral("-dark") : QString();
	customComputerPositionsControlMenu->addAction(QIcon(QStringLiteral(":/core/document-open%1.png").arg(darkSuffix)),
												  tr("Load computer positions"),
												  this, &MainWindow::loadComputerPositions);
	customComputerPositionsControlMenu->addAction(QIcon(QStringLiteral(":/core/document-save%1.png").arg(darkSuffix)),
												  tr("Save computer positions"),
												  this, &MainWindow::saveComputerPositions);
	ui->useCustomComputerPositionsButton->setMenu(customComputerPositionsControlMenu);

	ui->useCustomComputerPositionsButton->setChecked(m_master.userConfiguration().useCustomComputerPositions());
	connect(ui->useCustomComputerPositionsButton, &QToolButton::toggled,
			ui->computerMonitoringWidget, &ComputerMonitoringWidget::setUseCustomComputerPositions);
	connect(ui->alignComputersButton, &QToolButton::clicked,
			ui->computerMonitoringWidget, &ComputerMonitoringWidget::alignComputers);


	const auto toolButtons = findChildren<QToolButton*>();
	for (auto* btn : toolButtons)
	{
		btn->setIconSize(QSize(20, 20));
	}

	if (VeyonCore::useDarkMode())
	{
		ui->aboutButton->setIcon(QIcon(QStringLiteral(":/core/help-about-dark.png")));
		ui->filterComputersWithLoggedOnUsersButton->setIcon(QIcon(QStringLiteral(":/core/user-group-new-dark.png")));
		ui->autoAdjustComputerIconSizeButton->setIcon(QIcon(QStringLiteral(":/master/zoom-fit-best-dark.png")));
		ui->alignComputersButton->setIcon(QIcon(QStringLiteral(":/master/align-grid-dark.png")));
		ui->useCustomComputerPositionsButton->setIcon(QIcon(QStringLiteral(":/master/exchange-positions-zorder-dark.png")));
		ui->filterPoweredOnComputersButton->setIcon(QIcon(QStringLiteral(":/master/powered-on-dark.png")));
	}

	// create the main toolbar
	ui->toolBar->layout()->setSpacing(2);
	ui->toolBar->toggleViewAction()->setEnabled(false);

	addToolBar(Qt::TopToolBarArea, ui->toolBar);

	addFeaturesToToolBar();
	reloadSubFeatures();
	initTransportInformation();

	const auto monitoringModeButton = m_modeGroup->button(int(qHash(VeyonCore::builtinFeatures().monitoringMode().feature().uid()))); // clazy:exclude=qt6-qhash-signature
	if (monitoringModeButton)
	{
		monitoringModeButton->setChecked(true);
	}
}



MainWindow::~MainWindow()
{
	ui->computerMonitoringWidget->saveConfiguration();

	delete ui;
}



bool MainWindow::initAuthentication()
{
	if (VeyonCore::instance()->initAuthentication())
	{
		return true;
	}

	if (VeyonCore::config().authenticationMethod() == VeyonCore::AuthenticationMethod::KeyFileAuthentication)
	{
		QMessageBox::information(nullptr,
								 tr("Authentication impossible"),
								 tr("No authentication key files were found or your current ones "
									"are outdated. Please create new key files using Veyon "
									"Configurator. Alternatively set up logon authentication "
									"using Veyon Configurator. Otherwise you won't be "
									"able to access computers using Veyon."));
	}

	return false;
}



bool MainWindow::initAccessControl()
{
	if (VeyonCore::config().accessControlForMasterEnabled())
	{
		const auto accessingUser = VeyonCore::authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::UserLogon) ?
			VeyonCore::authenticationCredentials().logonUsername() :
			VeyonCore::platform().userFunctions().queryCurrentUserProperty(Veyon::Platform::UserFunctions::UserProperty::LoginName);
		const auto accessControlResult = VeyonCore::builtinFeatures().accessControlProvider().checkAccess(accessingUser,
																										  QHostAddress(QHostAddress::LocalHost).toString(),
																										  {});
		if (accessControlResult.access == AccessControlProvider::Access::Deny)
		{
			vWarning() << "user" << VeyonCore::authenticationCredentials().logonUsername()
					   << "is not allowed to access computers";
			QMessageBox::critical(nullptr, tr("Access denied"),
								  tr("According to the local configuration you're not allowed "
									 "to access computers in the network. Please log in with a different "
									 "account or let your system administrator check the local configuration."));
			return false;
		}
	}

	return true;
}



void MainWindow::reloadSubFeatures()
{
	for (const auto& feature : m_master.features())
	{
		auto button = ui->toolBar->findChild<QToolButton*>(feature.name());
		if (button)
		{
			addSubFeaturesToToolButton(button, feature);
		}
	}
}



void MainWindow::initTransportInformation()
{
	m_securityStatusButton->setAutoRaise(true);
	m_securityStatusButton->setCheckable(true);
	m_securityStatusButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_securityStatusButton->setIconSize(QSize(20, 20));
	m_securityStatusButton->setIcon(QIcon(TransportStateInfo::iconResource(TransportStateInfo::Icon::Plain, VeyonCore::useDarkMode())));
	m_securityStatusButton->setToolTip(tr("Show only computers without verified identity"));
	m_securityStatusButton->setObjectName(QStringLiteral("securityStatusButton"));
	m_securityStatusButton->hide();
	ui->statusBar->insertPermanentWidget(0, m_securityStatusButton);

	connect(m_securityStatusButton, &QToolButton::toggled,
			this, [this](bool enabled) { ui->computerMonitoringWidget->setFilterUnverifiedComputers(enabled); });

	// the transport of many computers changes at the start
	m_transportInformationTimer->setSingleShot(true);
	m_transportInformationTimer->setInterval(TransportInformationUpdateInterval);
	connect(m_transportInformationTimer, &QTimer::timeout, this, &MainWindow::updateTransportInformation);

	const auto scheduleUpdate = [this]() { m_transportInformationTimer->start(); };
	const auto* listModel = &m_master.computerControllerListModel();
	connect(listModel, &QAbstractItemModel::dataChanged, this,
			[scheduleUpdate](const QModelIndex&, const QModelIndex&, const QList<int>& roles) {
		if (roles.isEmpty() || roles.contains(ComputerControllerListModel::TransportStateRole))
		{
			scheduleUpdate();
		}
	});
	connect(listModel, &QAbstractItemModel::rowsInserted, this, scheduleUpdate);
	connect(listModel, &QAbstractItemModel::rowsRemoved, this, scheduleUpdate);
	connect(listModel, &QAbstractItemModel::modelReset, this, scheduleUpdate);
	// the computers the actions apply to (filter)
	const auto* monitoringModel = m_master.computerMonitoringModel();
	connect(monitoringModel, &QAbstractItemModel::rowsInserted, this, scheduleUpdate);
	connect(monitoringModel, &QAbstractItemModel::rowsRemoved, this, scheduleUpdate);
	connect(monitoringModel, &QAbstractItemModel::modelReset, this, scheduleUpdate);

	updateTransportInformation();
}



void MainWindow::updateTransportInformation()
{
	// status bar: computers without verified identity
	const auto policy = TlsClientPolicy::fromConfiguration();
	QList<TransportStateInfo::Entry> entries;
	const auto& computerControllers = m_master.allComputerControllers();
	entries.reserve(computerControllers.size());
	for (const auto& computerController : computerControllers)
	{
		entries.append({computerController->transportState(), computerController->isPlainLoopbackTransport()});
	}

	const auto text = TransportStateInfo::summaryText(TransportStateInfo::summarize(entries, policy));
	m_securityStatusButton->setText(text);
	if (text.isEmpty())
	{
		// don't keep a filter that can't be switched off
		m_securityStatusButton->setChecked(false);
	}
	m_securityStatusButton->setVisible(text.isEmpty() == false);

	// actions that need verified connection security
	const auto targetComputerControllers = m_master.filteredComputerControllers();
	for (const auto& feature : m_master.features())
	{
		if (feature.testFlag(Feature::Flag::Meta))
		{
			continue;
		}

		const auto button = ui->toolBar->findChild<ToolButton*>(feature.name());
		if (button)
		{
			button->setUnavailableReason(VeyonCore::featureManager().unavailableReason(feature.uid(), targetComputerControllers));
		}
	}
}



ComputerControllerList MainWindow::selectedComputerControllers() const
{
	return ui->computerMonitoringWidget->selectedComputerControllers();
}



void MainWindow::closeEvent(QCloseEvent* event)
{
	if (m_master.currentMode() != VeyonCore::builtinFeatures().monitoringMode().feature().uid())
	{
		const Feature& activeFeature = VeyonCore::featureManager().feature(m_master.currentMode());

		QMessageBox::information(this, tr("Feature active"),
								 tr("The feature \"%1\" is still active. Please stop it before closing Veyon.")
									 .arg(activeFeature.displayName()));
		event->ignore();
		return;
	}

	QJsonObject splitterStates;
	const auto splitters = findChildren<QSplitter*>();
	for (const auto* splitter : splitters)
	{
		const auto sizes = splitter->sizes();
		QJsonArray splitterSizes;
		int i = 0;
		int hiddenSize = 0;
		for (auto size : sizes)
		{
			auto widget = splitter->widget(i);
			const auto originalSize = widget->property(originalSizePropertyName()).toSize();
			if (widget->size().isEmpty() && originalSize.isEmpty() == false)
			{
				size = splitter->orientation() == Qt::Horizontal ? -originalSize.width() : -originalSize.height();
				hiddenSize += qAbs(size);
			}
			else
			{
				size -= hiddenSize;
			}

			splitterSizes.append(size);
			++i;
		}
		splitterStates[splitter->objectName()] = splitterSizes;
	}

	m_master.userConfiguration().setSplitterStates(splitterStates);

	m_master.userConfiguration().setWindowState(QString::fromLatin1(saveState().toBase64()));
	m_master.userConfiguration().setWindowGeometry(QString::fromLatin1(saveGeometry().toBase64()));

#ifdef Q_OS_MACOS
	// QApplication::exec() does not return when the application is quit through the menu or the Dock, so the
	// destructors which save the state on the other platforms never run
	auto* computerTreeModel = qobject_cast<CheckableItemProxyModel*>(m_master.computerManager().computerTreeModel());
	if (computerTreeModel)
	{
		m_master.userConfiguration().setCheckedDirectoryObjects(computerTreeModel->saveStates());
	}

	m_master.userConfiguration().flushStore();
#endif

	QMainWindow::closeEvent(event);
}



bool MainWindow::eventFilter(QObject* object, QEvent* event)
{
	if (event->type() == QEvent::Resize)
	{
		const auto widget = qobject_cast<QWidget*>(object);
		const auto resizeEvent = static_cast<QResizeEvent*>(event);

		if (resizeEvent->oldSize().isEmpty() == false)
		{
			widget->setProperty(originalSizePropertyName(), resizeEvent->oldSize());
		}
	}

	return QMainWindow::eventFilter(object, event);
}



void MainWindow::keyPressEvent(QKeyEvent* event)
{
	switch (event->key())
	{
	case Qt::Key_F5:
		VeyonCore::objectDirectoryManager().configuredDirectory()->update();
		m_master.computerControllerListModel().reload();
		event->accept();
		break;
	case Qt::Key_F11:
		QWidget::setWindowState(QWidget::windowState() ^ Qt::WindowFullScreen);
		event->accept();
		break;
	default:
		QMainWindow::keyPressEvent(event);
		break;
	}
}



void MainWindow::showAboutDialog()
{
	AboutDialog(this).exec();
}



void MainWindow::addFeaturesToToolBar()
{
	for (const auto& feature : m_master.features())
	{
		if (feature.testFlag(Feature::Flag::Meta))
		{
			continue;
		}

		auto btn = new ToolButton(QIcon(feature.iconUrl()),
								  feature.displayName(),
								  feature.displayNameActive(),
								  feature.description(),
								  feature.shortcut());
		connect(btn, &QToolButton::clicked, this, [=, this]() {
			m_master.runFeature(feature);
			updateModeButtonGroup();
			if (feature.testFlag(Feature::Flag::Mode))
			{
				reloadSubFeatures();
			}
		});
		btn->setObjectName(feature.name());
		btn->addTo(ui->toolBar);

		if (feature.testFlag(Feature::Flag::Mode))
		{
			btn->setCheckable(true);
			m_modeGroup->addButton(btn, buttonId(feature));
		}
	}
}



void MainWindow::addSubFeaturesToToolButton(QToolButton* button, const Feature& parentFeature)
{
	if (button->menu())
	{
		button->menu()->close();
		button->menu()->deleteLater();
		button->setMenu(nullptr);
	}

	const auto parentFeatureIsMode = parentFeature.testFlag(Feature::Flag::Mode);
	const auto subFeatures = m_master.subFeatures(parentFeature.uid());

	if (subFeatures.isEmpty() ||
		(parentFeatureIsMode && button->isChecked()))
	{
		return;
	}

	auto menu = new QMenu(button);
	menu->setObjectName(parentFeature.name());
	menu->setToolTipsVisible(true);

	for (const auto& subFeature : subFeatures)
	{
		auto action = menu->addAction(QIcon(subFeature.iconUrl()), subFeature.displayName(),
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
									  subFeature.shortcut(),
#endif
									  this, [=, this]() {
			m_master.runFeature(subFeature);
			if (parentFeatureIsMode)
			{
				if (subFeature.testFlag(Feature::Flag::Option) == false)
				{
					button->setChecked(true);
				}
				reloadSubFeatures();
			}
		}
#if QT_VERSION < QT_VERSION_CHECK(6, 3, 0)
									  ,
									  subFeature.shortcut()
#endif
		);
		action->setToolTip(subFeature.description());
		action->setObjectName(subFeature.uid().toString());

		if (subFeature.testFlag(Feature::Flag::Option))
		{
			action->setCheckable(true);
			action->setChecked(subFeature.testFlag(Feature::Flag::Checked));
		}
	}

	button->setMenu(menu);
	button->setPopupMode(ToolButton::InstantPopup);
}



void MainWindow::updateModeButtonGroup()
{
	const auto& monitoringMode = VeyonCore::builtinFeatures().monitoringMode().feature();

	if (m_master.currentMode() == monitoringMode.uid())
	{
		m_modeGroup->button(buttonId(monitoringMode))->setChecked(true);
	}
}



void MainWindow::loadComputerPositions()
{
	if (const auto fileName = QFileDialog::getOpenFileName(this, tr("Load computer positions"),
														   QDir::homePath(), tr("JSON files (*.json)"));
		!fileName.isEmpty())
	{
		if (QFile file(fileName); file.open(QFile::ReadOnly))
		{
			const auto& computerPositionsProperty = m_master.userConfiguration().computerPositionsProperty();
			const auto config = QJsonDocument::fromJson(file.readAll()).object();
			const auto uiConfig = config[computerPositionsProperty.parentKey()].toObject();
			const auto computerPositions = uiConfig[computerPositionsProperty.key()].toObject()[QStringLiteral("JsonStoreArray")].toArray();

			ui->computerMonitoringWidget->loadPositions(computerPositions);
			ui->computerMonitoringWidget->setUseCustomComputerPositions(true);
			ui->computerMonitoringWidget->doItemsLayout();
		}
	}
}



void MainWindow::saveComputerPositions()
{
	if (const auto fileName = QFileDialog::getSaveFileName(this, tr("Save computer positions"),
														   QDir::homePath(), tr("JSON files (*.json)"));
		!fileName.isEmpty())
	{
		if (QFile file(fileName); file.open(QFile::WriteOnly | QFile::Truncate))
		{
			const auto& computerPositionsProperty = m_master.userConfiguration().computerPositionsProperty();

			// create structure identical to UserConfiguration so file with positions can be used as template for UserConfiguration
			QJsonObject computerPositions;
			computerPositions[QStringLiteral("JsonStoreArray")] = ui->computerMonitoringWidget->savePositions();
			QJsonObject uiConfig;
			uiConfig[computerPositionsProperty.key()] = computerPositions;
			QJsonObject config;
			config[computerPositionsProperty.parentKey()] = uiConfig;
			file.write(QJsonDocument(config).toJson());
		}
	}
}
