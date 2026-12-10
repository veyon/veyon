// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QWindow>

#include "VeyonConnection.h"
#include "VncConnection.h"
#include "VncViewWidget.h"


VncViewWidget::VncViewWidget(const ComputerControlInterface::Pointer& computerControlInterface,
							 QRect viewport, QWidget* parent) :
	QWidget(parent),
	VncView(computerControlInterface),
	m_forceOpaqueFramebuffer(QGuiApplication::platformName().startsWith(QLatin1String("wayland"))),
	m_isXcbPlatform(QGuiApplication::platformName() == QLatin1String("xcb"))
{
	setViewport(viewport);

	connectUpdateFunctions(this);

	connect(connection(), &VncConnection::stateChanged, this, &VncViewWidget::updateConnectionState);
	connect(&m_busyIndicatorTimer, &QTimer::timeout, this, QOverload<>::of(&QWidget::repaint));

	// set up mouse border signal timer
	m_mouseBorderSignalTimer.setSingleShot(true);
	m_mouseBorderSignalTimer.setInterval(MouseBorderSignalDelay);
	connect(&m_mouseBorderSignalTimer, &QTimer::timeout, this, &VncViewWidget::mouseAtBorder);

	// set up background color
	if (parent == nullptr)
	{
		parent = this;
	}
	QPalette pal = parent->palette();
	pal.setColor(parent->backgroundRole(), Qt::black);
	parent->setPalette(pal);

	show();

	setFocusPolicy(Qt::WheelFocus);
	setFocus();

	setAttribute(Qt::WA_OpaquePaintEvent);
	installEventFilter(this);

	setMouseTracking(true);

	updateConnectionState();
}



VncViewWidget::~VncViewWidget()
{
	// do not receive any signals during connection shutdown
	connection()->disconnect(this);
}



QSize VncViewWidget::sizeHint() const
{
	QSize availableSize{QGuiApplication::primaryScreen()->availableVirtualSize()};
	const auto* windowScreen = screen();
	if (windowScreen)
	{
		availableSize = windowScreen->availableVirtualSize();
	}

	availableSize -= window()->frameSize() - window()->size();

	const auto size = effectiveFramebufferSize();
	if (size.isEmpty())
	{
		return availableSize;
	}

	if (size.width() > availableSize.width() ||
		size.height() > availableSize.height())
	{
		return size.scaled(availableSize, Qt::KeepAspectRatio);
	}

	return size;
}



void VncViewWidget::setViewOnly(bool enabled)
{
	if (enabled == viewOnly())
	{
		return;
	}

	if (m_isXcbPlatform)
	{
		if (enabled && keyboardGrabber() == this)
		{
			releaseKeyboard();
		}
	}
	else if (enabled)
	{
		releaseKeyboard();
	}
	else
	{
		grabKeyboard();
	}

	VncView::setViewOnly(enabled);

	updateKeyboardShortcutTrapper();
}



void VncViewWidget::updateView(int x, int y, int w, int h)
{
	m_scaledImageOutdated = true;

	update(x, y, w, h);
}



QSize VncViewWidget::viewSize() const
{
	return size();
}



void VncViewWidget::setViewCursor(const QCursor& cursor)
{
	setCursor(cursor);
}



void VncViewWidget::updateGeometry()
{
	resize(effectiveFramebufferSize());

	Q_EMIT sizeHintChanged();
}



bool VncViewWidget::event(QEvent* event)
{
	switch (event->type())
	{
	case QEvent::WindowActivate:
	case QEvent::Show:
		updateKeyboardShortcutTrapper();
		break;
	case QEvent::WindowDeactivate:
	case QEvent::Hide:
		if (m_isXcbPlatform && keyboardGrabber() == this)
		{
			releaseKeyboard();
		}
		updateKeyboardShortcutTrapper();
		break;
	case QEvent::MouseButtonPress:
	case QEvent::KeyPress:
		// On X11, grabbing/releasing the keyboard generates synthetic FocusIn/FocusOut
		// (NotifyGrab/NotifyUngrab) events. Acquire the grab only on direct user input
		// in the active control window instead of on focus changes.
		if (m_isXcbPlatform &&
			viewOnly() == false &&
			isActiveWindow() &&
			keyboardGrabber() != this)
		{
			grabKeyboard();
		}
		break;
	default:
		break;
	}

	return VncView::handleEvent(event) || QWidget::event(event);
}



bool VncViewWidget::eventFilter(QObject* obj, QEvent* event)
{
	if (viewOnly())
	{
		if (event->type() == QEvent::KeyPress ||
			event->type() == QEvent::KeyRelease ||
			event->type() == QEvent::MouseButtonDblClick ||
			event->type() == QEvent::MouseButtonPress ||
			event->type() == QEvent::MouseButtonRelease ||
			event->type() == QEvent::Wheel)
		{
			return true;
		}
	}
	else if (m_isXcbPlatform &&
			 isActiveWindow() == false &&
			 (event->type() == QEvent::MouseMove ||
			  event->type() == QEvent::HoverMove ||
			  event->type() == QEvent::Wheel))
	{
		return true;
	}

	return QWidget::eventFilter(obj, event);
}



void VncViewWidget::focusInEvent(QFocusEvent* event)
{
	if (m_isXcbPlatform == false && m_viewOnlyFocus == false)
	{
		setViewOnly(false);
	}

	QWidget::focusInEvent(event);
}



void VncViewWidget::focusOutEvent(QFocusEvent* event)
{
	if (m_isXcbPlatform)
	{
		if (keyboardGrabber() == this)
		{
			releaseKeyboard();
		}

		QWidget::focusOutEvent(event);
		return;
	}

	m_viewOnlyFocus = viewOnly();

	if (viewOnly() == false)
	{
		setViewOnly(true);
	}

	QWidget::focusOutEvent(event);
}



void VncViewWidget::updateKeyboardShortcutTrapper()
{
	// the keyboard shortcut trapper may intercept keyboard input system-wide (e.g. a low-level keyboard
	// hook on Windows), so only enable it while the window is shown and active, i.e. receives keyboard input
	const auto* topLevelWidget = window();
	setKeyboardShortcutTrapperEnabled(isVisible() &&
									  topLevelWidget->isActiveWindow() &&
									  topLevelWidget->isMinimized() == false);
}



void VncViewWidget::mouseEventHandler(QMouseEvent* event)
{
	if (event == nullptr)
	{
		return;
	}

	VncView::mouseEventHandler(event);

	if (event->type() == QEvent::MouseMove)
	{
		if (event->pos().y() == 0)
		{
			if (m_mouseBorderSignalTimer.isActive() == false)
			{
				m_mouseBorderSignalTimer.start();
			}
		}
		else
		{
			m_mouseBorderSignalTimer.stop();
		}
	}
}



void VncViewWidget::paintEvent(QPaintEvent* paintEvent)
{
	QPainter p(this);
	p.setRenderHint(QPainter::SmoothPixmapTransform);

	const auto& image = connection()->image();

	if (image.isNull() || image.format() == QImage::Format_Invalid)
	{
		p.fillRect(paintEvent->rect(), Qt::black);
		drawBusyIndicator(&p);
		return;
	}

	auto source = viewport();
	if (source.isNull() || source.isEmpty())
	{
		source = {QPoint{0, 0}, image.size()};
	}

	if (isScaledView())
	{
		// QPainter shrinks with bilinear sampling, which leaves text and thin lines uneven and
		// makes them shimmer as they move; QImage::scaled() averages areas instead. The copy is
		// made again only after an update, or when the scaled size or the viewport changed.
		const auto targetSize = scaledSize();
		if (m_scaledImageOutdated || m_scaledImage.size() != targetSize || m_scaledImageSource != source)
		{
			m_scaledImage = (source == image.rect() ? image : image.copy(source))
								.scaled(targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
			m_scaledImageSource = source;
			m_scaledImageOutdated = false;
		}
		p.drawImage(0, 0, m_scaledImage);
	}
	else
	{
		p.drawImage({0, 0}, image, source);
	}

	if (m_forceOpaqueFramebuffer)
	{
		// the framebuffer is Format_RGB32 but VNC servers leave the unused byte at 0; on Wayland the
		// window surface is composited with that byte as alpha, so the remote screen showed up
		// overexposed/transparent - make the painted area opaque again
		const auto paintedSize = isScaledView() ? scaledSize() : source.size();
		p.setCompositionMode(QPainter::CompositionMode_DestinationOver);
		p.fillRect(QRect(QPoint(0, 0), paintedSize), Qt::black);
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
	}

	if (connection()->state() != VncConnection::State::Connected)
	{
		drawBusyIndicator(&p);
	}

	// draw black borders if neccessary
	const int screenWidth = scaledSize().width();
	if (screenWidth < width())
	{
		p.fillRect(screenWidth, 0, width() - screenWidth, height(), Qt::black);
	}

	const int screenHeight = scaledSize().height();
	if (screenHeight < height())
	{
		p.fillRect(0, screenHeight, width(), height() - screenHeight, Qt::black);
	}
}



void VncViewWidget::resizeEvent(QResizeEvent* event)
{
	update();

	updateLocalCursor();

	QWidget::resizeEvent(event);
}



void VncViewWidget::drawBusyIndicator(QPainter* painter)
{
	static constexpr int BusyIndicatorSize = 100;
	static constexpr int BusyIndicatorSpeed = 5;

	QRect drawingRect{
		(width() - BusyIndicatorSize) / 2,
		(height() - BusyIndicatorSize) / 2,
		BusyIndicatorSize,
		BusyIndicatorSize,
	};

	QColor color(QStringLiteral("#00acdc"));
	QConicalGradient gradient;
	gradient.setCenter(drawingRect.center());
	gradient.setAngle((360 - m_busyIndicatorState) % 360);
	gradient.setColorAt(0, color);
	color.setAlpha(0);
	gradient.setColorAt(0.75, color);
	color.setAlpha(255);
	gradient.setColorAt(1, color);

	QPen pen(QBrush(gradient), 20);
	pen.setCapStyle(Qt::RoundCap);
	painter->setPen(pen);

	painter->setRenderHint(QPainter::Antialiasing);
	painter->drawArc(drawingRect,
					 (360 - (m_busyIndicatorState % 360)) * 16, 270 * 16);

	m_busyIndicatorState += BusyIndicatorSpeed;
}



void VncViewWidget::updateConnectionState()
{
	if (connection()->state() != VncConnection::State::Connected)
	{
		m_busyIndicatorTimer.start(BusyIndicatorUpdateInterval);
	}
	else
	{
		m_busyIndicatorTimer.stop();

		resize(effectiveFramebufferSize());
	}
}
