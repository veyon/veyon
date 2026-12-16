// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QAbstractTableModel>

#include "PkiIssueLog.h"

// The issue log of the CA host (09-ui.md §2.5), newest first.
class IssuedCertificateModel : public QAbstractTableModel
{
	Q_OBJECT
public:
	enum class Column {
		Host,
		Names,
		Serial,
		ValidUntil,
		State,
		Issued,
		NameSource,
		Count
	};

	// the serial number of the row
	static constexpr int SerialRole = Qt::UserRole;
	// int(PkiIssueLogEntry::State) of the row
	static constexpr int StateRole = Qt::UserRole + 1;

	explicit IssuedCertificateModel(QObject* parent = nullptr);

	void setEntries(const QList<PkiIssueLogEntry>& entries, qint64 now);

	const PkiIssueLogEntry* entry(int row) const;

	int rowCount(const QModelIndex& parent = {}) const override;
	int columnCount(const QModelIndex& parent = {}) const override;
	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

	// the header and the rows of `veyon-cli tls issued list --csv`, newest first
	static QStringList csvHeader();
	static QStringList csvRow(const PkiIssueLogEntry& entry);

	static QString stateText(PkiIssueLogEntry::State state);

private:
	QList<PkiIssueLogEntry> m_entries;
	qint64 m_now = 0;
};
