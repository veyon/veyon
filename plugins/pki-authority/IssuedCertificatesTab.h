// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSortFilterProxyModel;
class QTableView;
class IssuedCertificateModel;
class PkiAuthorityPlugin;
class PkiRequestStore;

// Tab "Issued certificates" of the CA host (09-ui.md §2.5): the issue log with text and state
// filters, revocation (TLS/RevokedSerials is saved right away, Q5), CSV export and a banner with
// the alarms of 06-pki.md §9 (renewals of one computer from different addresses) and the number
// of certificates expiring within ExpiryWarningDays.
class IssuedCertificatesTab : public QWidget
{
	Q_OBJECT
public:
	static constexpr int UpdateInterval = 10000;
	static constexpr int ExpiryWarningDays = 60;

	struct Alarm
	{
		QString name;
		QStringList sourceAddresses;
	};

	IssuedCertificatesTab(PkiAuthorityPlugin& plugin, QWidget* parent = nullptr);

	void updateEntries();

	IssuedCertificateModel* model() const
	{
		return m_model;
	}
	QTableView* view() const
	{
		return m_view;
	}
	QLabel* banner() const
	{
		return m_banner;
	}

	void setTextFilter(const QString& text);
	// -1: all states, else int(PkiIssueLogEntry::State)
	void setStateFilter(int state);

	void revokeSelected();
	// removes the superseded entries of the selected computer from the issue log (06-pki.md §11.2)
	// and offers the still valid ones for TLS/RevokedSerials
	void compactSelected();
	void exportCsv(const QString& fileName);

	// names renewed from more than one source address (06-pki.md §9)
	static QList<Alarm> renewalAlarms(const PkiRequestStore& store);
	// note about pins for the names (06-pki.md §11.3), empty if there are none; also for the CA tab
	static QString pinsNote(const QStringList& names);

protected:
	void showEvent(QShowEvent* event) override;

private:
	void revokeAndResetHost();
	void updateButtons();
	void showRevokedSerials(const QStringList& revokedSerials);
	// the name and every name of a certificate sharing it
	QStringList namesOfHost(const QString& name);

	PkiAuthorityPlugin& m_plugin;
	IssuedCertificateModel* m_model;
	QSortFilterProxyModel* m_proxyModel;
	QTableView* m_view;
	QLabel* m_banner;
	QPushButton* m_revokeAndResetButton;
	QLineEdit* m_filter;
	QComboBox* m_state;
	QPushButton* m_revokeButton;
	QPushButton* m_compactButton;
	QList<Alarm> m_alarms;
};
