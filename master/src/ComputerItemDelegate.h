// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QPixmapCache>
#include <QStyledItemDelegate>

#include "ComputerController.h"

class ComputerItemDelegate : public QStyledItemDelegate
{
	Q_OBJECT
public:
	ComputerItemDelegate(bool fullLengthLabels, QObject* parent = nullptr);

	virtual void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

	QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
	void initFeaturePixmaps();
	void drawFeatureIcons(QPainter* painter, const QPoint& pos, ComputerController::Pointer controlInterface) const;
	// minimal connection security indicator (05-tls.md §4, WP7; icons follow in WP8, 09-ui.md §7)
	void drawTransportStateIcon(QPainter* painter, const QRect& rect, ComputerController::Pointer controlInterface) const;
	static QPixmap transportStatePixmap(TransportState state);

	static constexpr int OverlayIconSize = 32;
	static constexpr int OverlayIconSpacing = 4;
	static constexpr int OverlayIconsPadding = 8;
	static constexpr int OverlayIconsRadius = 6;
	static constexpr int TransportIconSize = 20;

	QMap<QUuid, QPixmap> m_featurePixmaps;
	bool m_fullLengthLabels;
};
