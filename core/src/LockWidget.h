// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QPixmap>
#include <QWidget>
#ifdef Q_OS_MACOS
#include <QElapsedTimer>
#include <QHash>
#include <QLabel>
#include <QPointer>
#include <QSet>
#include <QTimer>
#endif

#include "VeyonCore.h"

#ifdef Q_OS_MACOS
class QScreen;
#endif


class VEYON_CORE_EXPORT LockWidget : public QWidget
{
	Q_OBJECT
public:
	enum Mode {
		DesktopVisible,
		BackgroundPixmap,
		NoBackground
	};

	explicit LockWidget(Mode mode, const QPixmap& background = QPixmap(), QWidget* parent = nullptr);
	~LockWidget() override;


private:
	void paintEvent(QPaintEvent*) override;

	QPixmap m_background;
	Mode m_mode;

#ifdef Q_OS_MACOS
	// makes this widget and one cover window per other screen cover all screens with their current geometries;
	// removedScreen is a screen which is about to disappear (QGuiApplication::screenRemoved())
	void updateScreenCoverage(QScreen* removedScreen = nullptr);

	QScreen* m_lockScreen{nullptr};
	QHash<QScreen*, QPointer<QLabel>> m_covers;
	QSet<QScreen*> m_knownScreens;

	// requests the activation of the application again after a delay which grows with every attempt; gives up
	// after a few attempts until the application has been active for a while again
	void scheduleActivation();

	QTimer m_activationTimer;
	QElapsedTimer m_activeSince;
	int m_activationAttempts{0};
#endif
};
