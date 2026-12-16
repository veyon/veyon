// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QAbstractTableModel>

#include "PkiIssueLog.h"
#include "PkiRequestStore.h"

// The enrollment requests of the CA host (09-ui.md §2.4), pending only unless showAll. Claimed
// names of unknown computers are marked unverified; a replace request ("key changed") shows the
// key fingerprints of the certificates it replaces. All strings from requests are untrusted and
// shown as plain, printable text.
class EnrollmentRequestModel : public QAbstractTableModel
{
	Q_OBJECT
public:
	enum class Column {
		Number,
		Requested,
		ClaimedName,
		CertificateNames,
		SourceAddress,
		Type,
		KeyFingerprint,
		Age,
		State,
		Count
	};

	static constexpr int SpkiPrefixLength = 16;
	// Qt::UserRole: the request number
	static constexpr int NumberRole = Qt::UserRole;

	explicit EnrollmentRequestModel(QObject* parent = nullptr);

	// issueLog: for the fingerprints of replaced certificates (may be missing)
	void setRequests(const PkiRequestStore& store, const std::optional<PkiIssueLog>& issueLog, qint64 now);

	void setShowAll(bool showAll);
	bool showAll() const
	{
		return m_showAll;
	}

	const PkiRequest* request(int row) const;

	int rowCount(const QModelIndex& parent = {}) const override;
	int columnCount(const QModelIndex& parent = {}) const override;
	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

	static QString typeText(const PkiRequest& request);

private:
	void rebuild();

	QList<PkiRequest> m_allRequests;
	QList<PkiRequest> m_requests;
	QHash<QString, QString> m_spkiBySerial;
	qint64 m_now = 0;
	bool m_showAll = false;
};
