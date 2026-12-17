// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QColor>

#include "IssuedCertificateModel.h"
#include "PkiAuthorityPlugin.h"
#include "pki/TlsPinCollector.h"



IssuedCertificateModel::IssuedCertificateModel(QObject* parent) :
	QAbstractTableModel(parent)
{
}



void IssuedCertificateModel::setEntries(const QList<PkiIssueLogEntry>& entries, qint64 now)
{
	beginResetModel();
	m_entries.clear();
	m_entries.reserve(entries.size());
	for (auto it = entries.crbegin(); it != entries.crend(); ++it)
	{
		m_entries.append(*it);
	}
	m_now = now;
	endResetModel();
}



const PkiIssueLogEntry* IssuedCertificateModel::entry(int row) const
{
	return row >= 0 && row < m_entries.size() ? &m_entries.at(row) : nullptr;
}



int IssuedCertificateModel::rowCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(m_entries.size());
}



int IssuedCertificateModel::columnCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(Column::Count);
}



QVariant IssuedCertificateModel::data(const QModelIndex& index, int role) const
{
	const auto entry = this->entry(index.row());
	if (entry == nullptr)
	{
		return {};
	}

	const auto column = Column(index.column());
	const auto expired = entry->notAfter <= m_now;

	switch (role)
	{
	case SerialRole: return entry->serial;
	case StateRole: return int(entry->state);
	case Qt::ForegroundRole:
		if (entry->state == PkiIssueLogEntry::State::Revoked)
		{
			return QColor(0xc6, 0x28, 0x28);
		}
		if (entry->state == PkiIssueLogEntry::State::Superseded || expired)
		{
			return QColor(0x80, 0x80, 0x80);
		}
		return {};
	case Qt::ToolTipRole:
		return tr("Key fingerprint: sha256:%1\nApprover: %2\nSource address: %3")
			.arg(entry->spki, TlsPinCollector::printable(entry->approver),
				 entry->sourceAddress.isEmpty() ? tr("this computer") : entry->sourceAddress);
	case Qt::DisplayRole: break;
	default: return {};
	}

	switch (column)
	{
	case Column::Host:
		return TlsPinCollector::printable(entry->dnsNames.isEmpty() ? entry->ipAddresses.value(0) : entry->dnsNames.constFirst());
	case Column::Names: return TlsPinCollector::printable((entry->dnsNames + entry->ipAddresses).join(QLatin1Char(' ')));
	case Column::Serial: return entry->serial;
	case Column::ValidUntil:
		return expired ? tr("%1 (expired)").arg(PkiAuthorityPlugin::displayDateTime(entry->notAfter)) : PkiAuthorityPlugin::displayDateTime(entry->notAfter);
	case Column::State: return stateText(entry->state);
	case Column::Issued:
		// renewals are issued by "renew" (06-pki.md §9)
		return entry->approver == QLatin1String("renew") ? tr("%1 (renewal)").arg(PkiAuthorityPlugin::displayDateTime(entry->issuedAt)) : PkiAuthorityPlugin::displayDateTime(entry->issuedAt);
	case Column::NameSource: return PkiIssueLogEntry::nameSourceName(entry->nameSource);
	case Column::Count: break;
	}

	return {};
}



QVariant IssuedCertificateModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
	{
		return QAbstractTableModel::headerData(section, orientation, role);
	}

	switch (Column(section))
	{
	case Column::Host: return tr("Host");
	case Column::Names: return tr("Names/addresses");
	case Column::Serial: return tr("Serial");
	case Column::ValidUntil: return tr("Valid until");
	case Column::State: return tr("State");
	case Column::Issued: return tr("Issued / last renewal");
	case Column::NameSource: return tr("Name source");
	case Column::Count: break;
	}

	return {};
}



QStringList IssuedCertificateModel::csvHeader()
{
	return {tr("Serial"), tr("Names"), tr("State"), tr("Valid until"), tr("Issued"), tr("Approver"),
			tr("Name source"), tr("Source address"), tr("Key fingerprint")};
}



QStringList IssuedCertificateModel::csvRow(const PkiIssueLogEntry& entry)
{
	return {entry.serial,
			(entry.dnsNames + entry.ipAddresses).join(QLatin1Char(' ')),
			PkiIssueLogEntry::stateName(entry.state),
			PkiAuthorityPlugin::dateTime(entry.notAfter),
			PkiAuthorityPlugin::dateTime(entry.issuedAt),
			TlsPinCollector::printable(entry.approver),
			PkiIssueLogEntry::nameSourceName(entry.nameSource),
			entry.sourceAddress,
			entry.spki};
}



QString IssuedCertificateModel::stateText(PkiIssueLogEntry::State state)
{
	switch (state)
	{
	case PkiIssueLogEntry::State::Issued: return tr("issued");
	case PkiIssueLogEntry::State::Superseded: return tr("superseded");
	case PkiIssueLogEntry::State::Revoked: return tr("revoked");
	}

	return {};
}
