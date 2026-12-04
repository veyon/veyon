// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QAbstractTableModel>

#include "pki/TlsPinCollector.h"

// Result table of the collect dialog (09-ui.md §2.2, 05-tls.md §5.5): one row per probed computer
// with its key, certificate kind and state. Rows that can be pinned are checkable; new keys are
// checked, changed keys ("differs") are unchecked and highlighted, so that a changed key is only
// accepted deliberately.
class PinCollectModel : public QAbstractTableModel
{
	Q_OBJECT
public:
	enum class Column {
		Computer,
		Fingerprint,
		Certificate,
		State,
		Count,
	};

	explicit PinCollectModel(QObject* parent = nullptr);

	void setEntries(const QList<TlsPinCollector::Entry>& entries);

	const QList<TlsPinCollector::Entry>& entries() const
	{
		return m_entries;
	}

	// the checked rows (only rows which can be pinned can be checked)
	QList<TlsPinCollector::Entry> checkedEntries() const;

	[[nodiscard]] static bool isCheckable(const TlsPinCollector::Entry& entry);
	[[nodiscard]] static bool isCheckedByDefault(const TlsPinCollector::Entry& entry);

	[[nodiscard]] static QString stateText(TlsPinCollector::State state);
	[[nodiscard]] static QString kindText(TlsPinCollector::CertificateKind kind);
	[[nodiscard]] static QString changedKeyWarning();

	int rowCount(const QModelIndex& parent = QModelIndex()) const override;
	int columnCount(const QModelIndex& parent = QModelIndex()) const override;
	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
	bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;
	Qt::ItemFlags flags(const QModelIndex& index) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

Q_SIGNALS:
	void checkedEntriesChanged();

private:
	QList<TlsPinCollector::Entry> m_entries;
	QList<bool> m_checked;
};
