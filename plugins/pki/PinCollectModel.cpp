// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QColor>

#include "PinCollectModel.h"


PinCollectModel::PinCollectModel(QObject* parent) :
	QAbstractTableModel(parent)
{
}



void PinCollectModel::setEntries(const QList<TlsPinCollector::Entry>& entries)
{
	beginResetModel();
	m_entries = entries;
	m_checked.clear();
	m_checked.reserve(m_entries.size());
	for (const auto& entry : std::as_const(m_entries))
	{
		m_checked.append(isCheckedByDefault(entry));
	}
	endResetModel();

	Q_EMIT checkedEntriesChanged();
}



QList<TlsPinCollector::Entry> PinCollectModel::checkedEntries() const
{
	QList<TlsPinCollector::Entry> entries;
	for (int row = 0; row < m_entries.size(); ++row)
	{
		if (m_checked.at(row) && isCheckable(m_entries.at(row)))
		{
			entries.append(m_entries.at(row));
		}
	}
	return entries;
}



bool PinCollectModel::isCheckable(const TlsPinCollector::Entry& entry)
{
	return entry.acceptable && entry.pinHost.isEmpty() == false && entry.spkiSha256.isEmpty() == false &&
		(entry.state == TlsPinCollector::State::New || entry.state == TlsPinCollector::State::Differs);
}



bool PinCollectModel::isCheckedByDefault(const TlsPinCollector::Entry& entry)
{
	return isCheckable(entry) && entry.checkedByDefault && entry.state == TlsPinCollector::State::New;
}



QString PinCollectModel::stateText(TlsPinCollector::State state)
{
	switch (state)
	{
	case TlsPinCollector::State::New: return tr("new");
	case TlsPinCollector::State::Matches: return tr("matches");
	case TlsPinCollector::State::Differs: return tr("differs");
	case TlsPinCollector::State::Conflict: return tr("conflict");
	case TlsPinCollector::State::Unusable: return tr("cannot be pinned");
	case TlsPinCollector::State::NoTls: return tr("no TLS");
	case TlsPinCollector::State::Unreachable: return tr("unreachable");
	}
	return {};
}



QString PinCollectModel::kindText(TlsPinCollector::CertificateKind kind)
{
	switch (kind)
	{
	case TlsPinCollector::CertificateKind::Unknown: return {};
	case TlsPinCollector::CertificateKind::SelfSigned: return tr("self-signed");
	case TlsPinCollector::CertificateKind::CaIssued: return tr("CA-issued");
	case TlsPinCollector::CertificateKind::Ephemeral: return tr("temporary");
	}
	return {};
}



QString PinCollectModel::changedKeyWarning()
{
	return tr("The key of this computer changed – reinstalled or attack? Accept only if you know why.");
}



int PinCollectModel::rowCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(m_entries.size());
}



int PinCollectModel::columnCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(Column::Count);
}



QVariant PinCollectModel::data(const QModelIndex& index, int role) const
{
	if (index.isValid() == false || index.row() >= m_entries.size())
	{
		return {};
	}

	const auto& entry = m_entries.at(index.row());
	const auto column = Column(index.column());

	switch (role)
	{
	case Qt::DisplayRole:
		switch (column)
		{
		case Column::Computer:
		{
			// the pin host (the name the pin is bound to) and, if different, where it was reached
			const auto host = TlsPinCollector::printable(entry.host);
			if (entry.pinHost.isEmpty() || entry.pinHost == host)
			{
				return host;
			}
			return QStringLiteral("%1 (%2)").arg(entry.pinHost, host);
		}
		case Column::Fingerprint: return entry.spkiSha256.isEmpty() ? QString{} : entry.fingerprint();
		case Column::Certificate: return kindText(entry.kind);
		case Column::State: return stateText(entry.state);
		case Column::Count: break;
		}
		break;
	case Qt::CheckStateRole:
		if (column == Column::Computer && isCheckable(entry))
		{
			return m_checked.at(index.row()) ? Qt::Checked : Qt::Unchecked;
		}
		break;
	case Qt::ToolTipRole:
	{
		QStringList lines;
		if (entry.state == TlsPinCollector::State::Differs)
		{
			lines.append(changedKeyWarning());
		}
		if (entry.directoryName.isEmpty() == false)
		{
			lines.append(tr("Directory name: %1").arg(TlsPinCollector::printable(entry.directoryName)));
		}
		if (entry.message.isEmpty() == false)
		{
			lines.append(TlsPinCollector::printable(entry.message));
		}
		if (lines.isEmpty() == false)
		{
			// QToolTip guesses the format from the first line, which may be a name from the network or
			// the directory: always rich text with every line escaped
			QStringList escapedLines;
			escapedLines.reserve(lines.size());
			for (const auto& line : std::as_const(lines))
			{
				escapedLines.append(line.toHtmlEscaped());
			}
			return QStringLiteral("<qt>%1</qt>").arg(escapedLines.join(QStringLiteral("<br>")));
		}
		break;
	}
	case Qt::BackgroundRole:
		if (entry.state == TlsPinCollector::State::Differs)
		{
			return QColor(255, 170, 80, 110);
		}
		if (entry.state == TlsPinCollector::State::Conflict)
		{
			return QColor(230, 60, 60, 90);
		}
		break;
	default:
		break;
	}

	return {};
}



bool PinCollectModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
	if (index.isValid() == false || index.row() >= m_entries.size() || role != Qt::CheckStateRole ||
		Column(index.column()) != Column::Computer || isCheckable(m_entries.at(index.row())) == false)
	{
		return false;
	}

	m_checked[index.row()] = value.toInt() == Qt::Checked;
	Q_EMIT dataChanged(index, index, {Qt::CheckStateRole});
	Q_EMIT checkedEntriesChanged();

	return true;
}



Qt::ItemFlags PinCollectModel::flags(const QModelIndex& index) const
{
	auto flags = QAbstractTableModel::flags(index);
	if (index.isValid() && index.row() < m_entries.size() && Column(index.column()) == Column::Computer &&
		isCheckable(m_entries.at(index.row())))
	{
		flags |= Qt::ItemIsUserCheckable;
	}
	return flags;
}



QVariant PinCollectModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
	{
		return {};
	}

	switch (Column(section))
	{
	case Column::Computer: return tr("Computer");
	case Column::Fingerprint: return tr("Fingerprint");
	case Column::Certificate: return tr("Certificate");
	case Column::State: return tr("State");
	case Column::Count: break;
	}

	return {};
}
