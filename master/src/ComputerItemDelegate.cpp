// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QPainter>

#include "ComputerControllerListModel.h"
#include "ComputerItemDelegate.h"
#include "FeatureManager.h"


ComputerItemDelegate::ComputerItemDelegate(bool fullLengthLabels, QObject* parent) :
	QStyledItemDelegate(parent),
	m_fullLengthLabels(fullLengthLabels)
{
	initFeaturePixmaps();
}



void ComputerItemDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
	QStyledItemDelegate::paint(painter, option, index);

	if (index.isValid() && index.model())
	{
		const auto controlInterface =
			index.model()->data(index, ComputerControllerListModel::ControlInterfaceRole).value<ComputerController::Pointer>();
		drawFeatureIcons(painter, option.rect.topLeft(), controlInterface);
		drawTransportStateIcon(painter, option.rect, controlInterface);
	}
}



QSize ComputerItemDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
	QStyleOptionViewItem opt = option;
	const auto style = QApplication::style();

	if (m_fullLengthLabels && index.model())
	{
		QSize maxSize;
		for (int i = 0; i < index.model()->rowCount(); ++i)
		{
			initStyleOption(&opt, index.model()->index(i, 0));
			const auto rowSize = style->sizeFromContents(QStyle::CT_ItemViewItem, &opt, QSize(), nullptr);
			maxSize = maxSize.expandedTo(rowSize);
		}
		return maxSize;
	}

	initStyleOption(&opt, index);
	const auto size = style->sizeFromContents(QStyle::CT_ItemViewItem, &opt, QSize(), nullptr);

	return {std::min(size.width(), option.decorationSize.width()), size.height()};
}



void ComputerItemDelegate::initFeaturePixmaps()
{
	for (const auto& feature : VeyonCore::featureManager().features())
	{
		if (feature.testFlag(Feature::Flag::Master) && !feature.iconUrl().isEmpty())
		{
			m_featurePixmaps[feature.uid()] = QIcon(feature.iconUrl()).pixmap(QSize(OverlayIconSize, OverlayIconSize));
		}
	}
}



void ComputerItemDelegate::drawTransportStateIcon(QPainter* painter, const QRect& rect,
												  ComputerController::Pointer controlInterface) const
{
	if (painter == nullptr || controlInterface.isNull() ||
		controlInterface->transportState() == TransportState::Unknown ||
		controlInterface->isPlainLoopbackTransport())
	{
		return;
	}

	const auto pixmap = transportStatePixmap(controlInterface->transportState());
	painter->drawPixmap(QPoint(rect.right() - OverlayIconsPadding - TransportIconSize, rect.top() + OverlayIconsPadding), pixmap);
}



QPixmap ComputerItemDelegate::transportStatePixmap(TransportState state)
{
	const auto key = QStringLiteral("veyon-transport-state-%1").arg(int(state));
	QPixmap pixmap;
	if (QPixmapCache::find(key, &pixmap))
	{
		return pixmap;
	}

	// colour and symbol per state: verified, encrypted but unverified, unencrypted, failed
	QColor color;
	QString symbol;
	switch (state)
	{
	case TransportState::Unknown: return {};
	case TransportState::TlsVerified:
		color = QColor(39, 174, 96);
		symbol = QStringLiteral("\u2713");
		break;
	case TransportState::TlsUnverified:
		color = QColor(41, 128, 185);
		symbol = QStringLiteral("?");
		break;
	case TransportState::Plain:
	case TransportState::PlainFallback:
		color = QColor(243, 156, 18);
		symbol = QStringLiteral("!");
		break;
	case TransportState::Failed:
		color = QColor(218, 68, 83);
		symbol = QStringLiteral("\u2715");
		break;
	}

	pixmap = QPixmap(TransportIconSize, TransportIconSize);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(QPen(Qt::white, 1.5));
	painter.setBrush(color);
	painter.drawEllipse(QRectF(1, 1, TransportIconSize - 2, TransportIconSize - 2));
	auto font = painter.font();
	font.setBold(true);
	font.setPixelSize(TransportIconSize * 2 / 3);
	painter.setFont(font);
	painter.drawText(QRect(0, 0, TransportIconSize, TransportIconSize), Qt::AlignCenter, symbol);
	painter.end();

	QPixmapCache::insert(key, pixmap);
	return pixmap;
}



void ComputerItemDelegate::drawFeatureIcons(QPainter* painter, const QPoint& pos, ComputerController::Pointer controlInterface) const
{
	if (painter &&
		controlInterface &&
		controlInterface->state() == ComputerController::State::Connected)
	{
		auto count = 0;
		for (const auto& feature : controlInterface->activeFeatures())
		{
			if (m_featurePixmaps.contains(feature))
			{
				count++;
			}
		}

		if (count == 0)
		{
			return;
		}

		int x = pos.x() + OverlayIconsPadding;
		const int y = pos.y() + OverlayIconsPadding;

		painter->setRenderHint(QPainter::Antialiasing);
		painter->setBrush(QColor(255, 255, 255, 192));
		painter->setPen(QColor(25, 140, 179));
		painter->drawRoundedRect(QRect(x, y, count * (OverlayIconSize + OverlayIconSpacing), OverlayIconSize),
								 OverlayIconsRadius, OverlayIconsRadius);

		for (const auto& feature : controlInterface->activeFeatures())
		{
			const auto it = m_featurePixmaps.find(feature);
			if (it != m_featurePixmaps.constEnd())
			{
				painter->drawPixmap(QPoint(x, y), *it);
				x += OverlayIconSize + OverlayIconSpacing;
			}
		}
	}
}
