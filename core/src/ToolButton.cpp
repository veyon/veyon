// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QAction>
#include <QEvent>
#include <QTimer>
#include <QToolBar>
#include <QToolTip>

#include "ToolButton.h"

bool ToolButton::s_toolTipsDisabled = false;
bool ToolButton::s_iconOnlyMode = false;


ToolButton::ToolButton(const QIcon& icon,
					   const QString& label,
					   const QString& altLabel,
					   const QString& description,
					   const QKeySequence& shortcut) :
	m_icon(icon),
	m_label(label),
	m_altLabel(altLabel),
	m_descr(description)
{
	setShortcut(shortcut);

	setIcon(icon);
	setText(label);
	setAutoRaise(true);
	setToolButtonStyle(Qt::ToolButtonStyle::ToolButtonTextUnderIcon);

	if (m_altLabel.length() > 0)
	{
		connect(this, &ToolButton::toggled, this, [this](bool checked) {
			setText(checked ? m_altLabel : m_label);
		});
	}
}



void ToolButton::setIconOnlyMode(QWidget* mainWindow, bool enabled)
{
	s_iconOnlyMode = enabled;
	const auto toolButtons = mainWindow->findChildren<ToolButton*>();
	for (auto toolButton : toolButtons)
	{
		toolButton->setToolButtonStyle(enabled ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextUnderIcon);
	}
}



void ToolButton::addTo(QToolBar* toolBar)
{
	auto action = toolBar->addWidget(this);
	action->setText(m_label);
}



void ToolButton::setUnavailableReason(const QString& reason)
{
	m_unavailableReason = reason;
	setEnabled(reason.isEmpty());
}



bool ToolButton::event(QEvent* event)
{
	// tooltips are shown by enterEvent(), also for a disabled button with its reason; the standard
	// tooltip would show the text a second time (or although tooltips are disabled)
	if (event->type() == QEvent::ToolTip)
	{
		if (s_toolTipsDisabled == false && isEnabled() == false && m_unavailableReason.isEmpty() == false &&
			QToolTip::isVisible() == false)
		{
			// a disabled button may get no enter event, depending on the platform
			QToolTip::showText(mapToGlobal(QPoint(width() / 2, height())), toolTipText(), this);
		}
		return true;
	}

	return QToolButton::event(event);
}



QString ToolButton::toolTipText() const
{
	if (m_unavailableReason.isEmpty() == false)
	{
		return s_iconOnlyMode ? QStringLiteral("%1\n%2").arg(text(), m_unavailableReason) : m_unavailableReason;
	}
	if (s_iconOnlyMode || m_descr.isEmpty())
	{
		return text();
	}
	return m_descr;
}



#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void ToolButton::enterEvent(QEnterEvent* event)
#else
void ToolButton::enterEvent(QEvent* event)
#endif
{
	if (!s_toolTipsDisabled)
	{
		QToolTip::showText(mapToGlobal(QPoint(width() / 2, height())), toolTipText(), this);
	}

	QToolButton::enterEvent(event);
}



void ToolButton::leaveEvent(QEvent* event)
{
	if (checkForLeaveEvent())
	{
		QToolButton::leaveEvent(event);
	}
}



void ToolButton::mousePressEvent(QMouseEvent* event)
{
	QToolTip::hideText();
	QToolButton::mousePressEvent(event);
}



QSize ToolButton::sizeHint() const
{
	const auto sh = QToolButton::sizeHint();
	return QSize(std::max<int>(sh.height() * 1.3, sh.width()), sh.height());
}



bool ToolButton::checkForLeaveEvent()
{
	if (QRect(mapToGlobal(QPoint(0, 0)), size()).contains(QCursor::pos()))
	{
		QTimer::singleShot(20, this, &ToolButton::checkForLeaveEvent);
	}
	else
	{
		QToolTip::hideText();
		return true;
	}

	return false;
}
