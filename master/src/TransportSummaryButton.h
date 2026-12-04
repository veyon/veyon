// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QToolButton>

#include "TransportStateInfo.h"

// Status bar item "N computers without verified identity[, M refuse logon passwords]" (09-ui.md §7):
// hidden when all computers are verified, checked while the list is filtered to these computers
class TransportSummaryButton : public QToolButton
{
	Q_OBJECT
public:
	explicit TransportSummaryButton(QWidget* parent = nullptr);

	void setSummary(const TransportStateInfo::Summary& summary);
};
