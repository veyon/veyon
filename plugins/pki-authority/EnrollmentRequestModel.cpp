// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QColor>

#include "EnrollmentRequestModel.h"
#include "PkiAuthorityPlugin.h"
#include "pki/TlsPinCollector.h"



EnrollmentRequestModel::EnrollmentRequestModel(QObject* parent) :
	QAbstractTableModel(parent)
{
}



void EnrollmentRequestModel::setRequests(const PkiRequestStore& store, const std::optional<PkiIssueLog>& issueLog, qint64 now)
{
	m_allRequests = store.requests();
	m_now = now;
	m_spkiBySerial.clear();
	if (issueLog.has_value())
	{
		for (const auto& entry : issueLog->entries())
		{
			m_spkiBySerial.insert(entry.serial, entry.spki);
		}
	}
	rebuild();
}



void EnrollmentRequestModel::setShowAll(bool showAll)
{
	m_showAll = showAll;
	rebuild();
}



const PkiRequest* EnrollmentRequestModel::request(int row) const
{
	return row >= 0 && row < m_requests.size() ? &m_requests.at(row) : nullptr;
}



int EnrollmentRequestModel::rowCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(m_requests.size());
}



int EnrollmentRequestModel::columnCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(Column::Count);
}



QVariant EnrollmentRequestModel::data(const QModelIndex& index, int role) const
{
	const auto request = this->request(index.row());
	if (request == nullptr)
	{
		return {};
	}

	const auto column = Column(index.column());
	const auto keyChanged = request->kind == PkiRequest::Kind::Replace && request->state == PkiRequest::State::Pending;

	if (role == NumberRole)
	{
		return request->number;
	}

	if (role == Qt::ForegroundRole)
	{
		if (column == Column::Type && keyChanged)
		{
			return QColor(0xe6, 0x51, 0x00);
		}
		if (column == Column::ClaimedName && request->known == false)
		{
			return QColor(0xb3, 0x5c, 0x00);
		}
		return {};
	}

	if (role == Qt::ToolTipRole)
	{
		if (column == Column::Type && request->kind == PkiRequest::Kind::Replace)
		{
			QStringList fingerprints;
			for (const auto& serial : request->affectedSerials)
			{
				const auto spki = m_spkiBySerial.value(serial);
				fingerprints.append(tr("Serial %1: sha256:%2").arg(serial, spki.isEmpty() ? tr("unknown") : spki));
			}
			return QString(tr("The computer presents a new key. Approving revokes the certificates of the earlier key:") +
						   QLatin1Char('\n') + fingerprints.join(QLatin1Char('\n')) + QLatin1Char('\n') +
						   tr("New key: sha256:%1").arg(request->spki));
		}
		if (column == Column::KeyFingerprint)
		{
			return QString(QStringLiteral("sha256:") + request->spki);
		}
		if (column == Column::ClaimedName && request->known == false)
		{
			return tr("The name could not be verified (unknown computer): check it before approving.");
		}
		return {};
	}

	if (role != Qt::DisplayRole)
	{
		return {};
	}

	switch (column)
	{
	case Column::Number: return request->number;
	case Column::Requested: return PkiAuthorityPlugin::displayDateTime(request->createdAt);
	case Column::ClaimedName:
	{
		const auto name = TlsPinCollector::printable(request->hostname);
		return request->known ? name : tr("%1 (unverified)").arg(name);
	}
	case Column::CertificateNames:
		return TlsPinCollector::printable((request->dnsNames + request->ipAddresses).join(QLatin1Char(' ')));
	case Column::SourceAddress: return request->sourceAddress;
	case Column::Type: return typeText(*request);
	case Column::KeyFingerprint: return request->spki.left(SpkiPrefixLength);
	case Column::Age: return PkiAuthorityPlugin::age(request->createdAt, m_now);
	case Column::State:
		switch (request->state)
		{
		case PkiRequest::State::Pending: return tr("pending");
		case PkiRequest::State::Issued: return tr("issued");
		case PkiRequest::State::Denied: return tr("denied");
		case PkiRequest::State::Expired: return tr("expired");
		}
		break;
	case Column::Count: break;
	}

	return {};
}



QVariant EnrollmentRequestModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
	{
		return QAbstractTableModel::headerData(section, orientation, role);
	}

	switch (Column(section))
	{
	case Column::Number: return tr("No.");
	case Column::Requested: return tr("Requested");
	case Column::ClaimedName: return tr("Claimed name");
	case Column::CertificateNames: return tr("Certificate names");
	case Column::SourceAddress: return tr("Source address");
	case Column::Type: return tr("Type");
	case Column::KeyFingerprint: return tr("Key fingerprint");
	case Column::Age: return tr("Age");
	case Column::State: return tr("State");
	case Column::Count: break;
	}

	return {};
}



QString EnrollmentRequestModel::typeText(const PkiRequest& request)
{
	switch (request.kind)
	{
	case PkiRequest::Kind::New:
		return request.known ? tr("known – pending by policy") : tr("new unknown computer");
	case PkiRequest::Kind::Replace: return tr("replace – key changed");
	case PkiRequest::Kind::Renew: return tr("renewal (incomplete issue log)");
	}

	return {};
}



void EnrollmentRequestModel::rebuild()
{
	beginResetModel();
	m_requests.clear();
	// newest first
	for (auto it = m_allRequests.crbegin(); it != m_allRequests.crend(); ++it)
	{
		if (m_showAll || it->state == PkiRequest::State::Pending)
		{
			m_requests.append(*it);
		}
	}
	endResetModel();
}
