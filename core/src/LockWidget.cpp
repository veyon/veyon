// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QLabel>
#include <QPainter>
#include <QScreen>
#include <QTimer>
#include <QWindow>

#include "LockWidget.h"
#include "platform/CoreFunctions.h"
#include "platform/InputDeviceFunctions.h"
#include "platform/Platform.h"

#ifdef Q_OS_MACOS
#include <array>

static const Qt::WindowFlags LockWindowFlags = Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;

// delays (ms) of the attempts to become the active application again and the time the application has to stay
// active before a new series of attempts is allowed
static constexpr std::array ActivationDelays{100, 250, 500, 1000, 2000, 4000};
static constexpr qint64 StableActivationTime = 5000;
#endif


LockWidget::LockWidget(Mode mode, const QPixmap& background, QWidget* parent) :
	QWidget(parent, Qt::X11BypassWindowManagerHint),
	m_background(background),
	m_mode(mode)
{
	auto leftMostScreen = QGuiApplication::primaryScreen();
	int minimumX = 0;
	const auto screens = QGuiApplication::screens();
	for (auto* screen : screens)
	{
		if (screen->geometry().x() < minimumX)
		{
			minimumX = screen->geometry().x();
			leftMostScreen = screen;
		}
	}

	if (mode == DesktopVisible)
	{
		m_background = leftMostScreen->grabWindow(0);
	}

	VeyonCore::platform().coreFunctions().setSystemUiState(false);
	VeyonCore::platform().inputDeviceFunctions().disableInputDevices();

	setWindowTitle({});

#ifdef Q_OS_MACOS
	// a window can't span multiple displays on macOS and showFullScreen() would move it to a separate space,
	// so show a frameless window on the first screen and cover every other screen with a plain window
	setWindowFlags(LockWindowFlags);
	if (leftMostScreen)
	{
		setGeometry(leftMostScreen->geometry());
	}

	// The settings made by setSystemUiState() are only in effect while this application is the active one and
	// nothing brings it back once another application has become active. So request the activation again in this
	// case and apply the settings again whenever it is granted. Another application (a second lock or demo window
	// of another worker process, a dialog of the system) may claim the activation as persistently, therefore the
	// number of attempts is limited (see scheduleActivation()); this window covers the screen in any case.
	m_activationTimer.setSingleShot(true);
	connect(&m_activationTimer, &QTimer::timeout, this, [this]() {
		if (QGuiApplication::applicationState() != Qt::ApplicationActive)
		{
			++m_activationAttempts;
			VeyonCore::platform().coreFunctions().raiseWindow(this, true);
			// the request may be refused without any notification
			scheduleActivation();
		}
	});

	connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
		if (state == Qt::ApplicationActive)
		{
			m_activeSince.start();
			VeyonCore::platform().coreFunctions().setSystemUiState(false);
			return;
		}

		if (m_activeSince.isValid() && m_activeSince.elapsed() >= StableActivationTime)
		{
			m_activationAttempts = 0;
		}
		m_activeSince.invalidate();

		scheduleActivation();
	});

	show();
	VeyonCore::platform().coreFunctions().raiseWindow(this, true);

	if (QGuiApplication::applicationState() == Qt::ApplicationActive)
	{
		m_activeSince.start();
	}
	else
	{
		// the activation is granted asynchronously - or not at all
		scheduleActivation();
	}

	// cover the other screens and keep all screens covered when displays are attached, detached or rearranged
	// while the screen is locked (raises this widget again after having shown a cover)
	m_lockScreen = leftMostScreen;
	updateScreenCoverage();

	connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen* screen) {
		updateScreenCoverage(screen);
	});

	// a display attached (or woken up) while the screen is locked must not stay uncovered
	connect(qGuiApp, &QGuiApplication::screenAdded, this, [this]() {
		updateScreenCoverage();

		// the geometry of a new screen is not necessarily final when it is announced
		for (const auto delay : {300, 1000})
		{
			QTimer::singleShot(delay, this, [this]() { updateScreenCoverage(); });
		}
	});

	// hiding the menu bar (setSystemUiState()) makes AppKit shrink windows shortly after they are shown,
	// so apply the screen geometries again once that has happened
	for (const auto delay : {300, 1000})
	{
		QTimer::singleShot(delay, this, [this]() { updateScreenCoverage(); });
	}
#else
#ifdef Q_OS_LINUX
	show();
#endif
	move(leftMostScreen->geometry().topLeft());
#ifndef Q_OS_LINUX
	showFullScreen();
#endif
	windowHandle()->setScreen(leftMostScreen);
	setFixedSize(leftMostScreen->virtualSize());

	VeyonCore::platform().coreFunctions().raiseWindow(this, true);
#ifdef Q_OS_LINUX
	showFullScreen();
#endif
#endif

	setFocusPolicy(Qt::StrongFocus);
	setFocus();
	grabMouse();
	grabKeyboard();
	setCursor(Qt::BlankCursor);
	QGuiApplication::setOverrideCursor(Qt::BlankCursor);

	QCursor::setPos(mapToGlobal(QPoint(0, 0)));
}



LockWidget::~LockWidget()
{
	VeyonCore::platform().inputDeviceFunctions().enableInputDevices();
	VeyonCore::platform().coreFunctions().setSystemUiState(true);

	QGuiApplication::restoreOverrideCursor();
}



#ifdef Q_OS_MACOS
void LockWidget::scheduleActivation()
{
	if (m_activationTimer.isActive())
	{
		return;
	}

	if (m_activationAttempts >= int(ActivationDelays.size()))
	{
		if (m_activationAttempts == int(ActivationDelays.size()))
		{
			++m_activationAttempts;
			vWarning() << "the application did not stay active, giving up to request the activation";
		}
		return;
	}

	m_activationTimer.start(ActivationDelays[size_t(m_activationAttempts)]);
}



void LockWidget::updateScreenCoverage(QScreen* removedScreen)
{
	// screenRemoved() is emitted before Qt moves the windows of the removed screen to another screen
	auto screens = QGuiApplication::screens();
	screens.removeAll(removedScreen);

	// drop everything which belongs to a screen that does not exist any longer
	for (auto it = m_covers.begin(); it != m_covers.end();)
	{
		if (screens.contains(it.key()))
		{
			++it;
			continue;
		}

		if (it.value())
		{
			it.value()->hide();
			it.value()->deleteLater();
		}
		it = m_covers.erase(it);
	}

	m_knownScreens.intersect(QSet<QScreen*>(screens.cbegin(), screens.cend()));

	if (screens.isEmpty())
	{
		m_lockScreen = nullptr;
		return;
	}

	bool raise = false;

	if (screens.contains(m_lockScreen) == false)
	{
		// the screen of this widget is gone (or there was none): take over another one together with the
		// picture of its cover
		m_lockScreen = screens.constFirst();

		const QPointer<QLabel> cover = m_covers.take(m_lockScreen);
		if (cover && m_mode == DesktopVisible)
		{
			m_background = cover->pixmap(Qt::ReturnByValue);
		}

		if (windowHandle())
		{
			windowHandle()->setScreen(m_lockScreen);
		}
		setGeometry(m_lockScreen->geometry());
		update();

		if (cover)
		{
			cover->hide();
			cover->deleteLater();
		}

		raise = true;
	}
	else
	{
		setGeometry(m_lockScreen->geometry());
	}

	for (auto* screen : std::as_const(screens))
	{
		if (m_knownScreens.contains(screen) == false)
		{
			// resolution or arrangement changed while the screen is locked
			m_knownScreens.insert(screen);
			connect(screen, &QScreen::geometryChanged, this, [this]() { updateScreenCoverage(); });
		}

		if (screen == m_lockScreen)
		{
			continue;
		}

		QPointer<QLabel> cover = m_covers.value(screen);
		if (cover)
		{
			cover->setGeometry(screen->geometry());
			continue;
		}

		// the covers are children of this widget and therefore destroyed with it
		cover = new QLabel(this, LockWindowFlags);
		cover->setAttribute(Qt::WA_ShowWithoutActivating);
		cover->setAutoFillBackground(true);
		cover->setPalette(QPalette(QColor(64, 64, 64)));
		if (m_mode == DesktopVisible)
		{
			cover->setPixmap(screen->grabWindow(0));
		}
		cover->setCursor(Qt::BlankCursor);

		// create the native window and assign it to its screen so that it can't appear on another screen first
		cover->winId();
		if (cover->windowHandle())
		{
			cover->windowHandle()->setScreen(screen);
		}
		cover->setGeometry(screen->geometry());
		cover->show();
		VeyonCore::platform().coreFunctions().raiseWindow(cover, true);

		m_covers.insert(screen, cover);
		raise = true;
	}

	if (raise)
	{
		// keep this widget, which has grabbed mouse and keyboard, the active window
		VeyonCore::platform().coreFunctions().raiseWindow(this, true);
	}
}
#endif



void LockWidget::paintEvent(QPaintEvent* event)
{
	Q_UNUSED(event);

	QPainter p(this);
	switch (m_mode)
	{
	case DesktopVisible:
		p.drawPixmap(0, 0, m_background);
		break;

	case BackgroundPixmap:
		p.fillRect(rect(), QColor(64, 64, 64));
		p.drawPixmap((width() - m_background.width()) / 2,
					 (height() - m_background.height()) / 2,
					 m_background);
		break;

	default:
		break;
	}
}
