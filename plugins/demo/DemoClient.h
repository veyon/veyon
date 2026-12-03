// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QObject>

#include "ComputerController.h"

class VncViewWidget;

class DemoClient : public QObject
{
	Q_OBJECT
public:
	DemoClient(const QString& host, int port, bool fullscreen, QRect viewport, QObject* parent = nullptr);
	~DemoClient() override;

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	void viewDestroyed(QObject* obj);
	void resizeToplevelWidget();

	QWidget* m_toplevel{nullptr};

	ComputerController::Pointer m_computerController;
	VncViewWidget* m_vncView{nullptr};
};
