// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "TransportSummaryButton.h"
#include "VeyonCore.h"


TransportSummaryButton::TransportSummaryButton(QWidget* parent) :
	QToolButton(parent)
{
	setObjectName(QStringLiteral("securityStatusButton"));
	setAutoRaise(true);
	setCheckable(true);
	setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	setIconSize(QSize(20, 20));
	setIcon(QIcon(TransportStateInfo::iconResource(TransportStateInfo::Icon::Unverified, VeyonCore::useDarkMode())));
	setToolTip(tr("Show only computers without verified identity"));
	hide();
}



void TransportSummaryButton::setSummary(const TransportStateInfo::Summary& summary)
{
	const auto text = TransportStateInfo::summaryText(summary);
	setText(text);
	if (text.isEmpty())
	{
		// don't keep a filter that can't be switched off
		setChecked(false);
	}
	setVisible(text.isEmpty() == false);
}
