// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "IssuedCertificateModel.h"
#include "IssuedCertificatesTab.h"
#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "pki/TlsPinCollector.h"

namespace {

// text in any column and the state
class IssuedCertificateFilterModel : public QSortFilterProxyModel
{
public:
	using QSortFilterProxyModel::QSortFilterProxyModel;

	void setState(int state)
	{
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
		beginFilterChange();
		m_state = state;
		endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
		m_state = state;
		invalidateFilter();
#endif
	}

protected:
	bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override
	{
		const auto index = sourceModel()->index(sourceRow, 0, sourceParent);
		if (m_state >= 0 && index.data(IssuedCertificateModel::StateRole).toInt() != m_state)
		{
			return false;
		}
		return QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent);
	}

private:
	int m_state = -1;
};

}



IssuedCertificatesTab::IssuedCertificatesTab(PkiAuthorityPlugin& plugin, QWidget* parent) :
	QWidget(parent),
	m_plugin(plugin),
	m_model(new IssuedCertificateModel(this)),
	m_proxyModel(new IssuedCertificateFilterModel(this)),
	m_view(new QTableView(this)),
	m_banner(new QLabel(this)),
	m_revokeAndResetButton(new QPushButton(tr("Revoke and reset host…"), this)),
	m_filter(new QLineEdit(this)),
	m_state(new QComboBox(this)),
	m_revokeButton(new QPushButton(tr("Revoke…"), this)),
	m_compactButton(new QPushButton(tr("Remove superseded…"), this))
{
	setObjectName(QStringLiteral("issuedCertificatesTab"));
	m_banner->setObjectName(QStringLiteral("bannerLabel"));
	m_revokeButton->setObjectName(QStringLiteral("revokeButton"));
	m_compactButton->setObjectName(QStringLiteral("compactButton"));
	m_compactButton->setToolTip(tr("Removes the superseded certificates of the selected computer from the issue log"));

	m_proxyModel->setSourceModel(m_model);
	m_proxyModel->setFilterKeyColumn(-1);
	m_proxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);

	m_view->setModel(m_proxyModel);
	m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_view->setSelectionMode(QAbstractItemView::SingleSelection);
	m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_view->verticalHeader()->hide();
	m_view->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	m_view->horizontalHeader()->setStretchLastSection(true);

	m_banner->setWordWrap(true);
	m_banner->setTextFormat(Qt::PlainText);
	m_banner->hide();
	m_revokeAndResetButton->hide();

	m_filter->setPlaceholderText(tr("Filter"));
	m_filter->setClearButtonEnabled(true);
	m_state->addItem(tr("All states"), -1);
	for (const auto state : {PkiIssueLogEntry::State::Issued, PkiIssueLogEntry::State::Superseded,
							 PkiIssueLogEntry::State::Revoked})
	{
		m_state->addItem(IssuedCertificateModel::stateText(state), int(state));
	}

	auto exportButton = new QPushButton(tr("Export list (CSV)…"), this);

	auto bannerLayout = new QHBoxLayout;
	bannerLayout->addWidget(m_banner, 1);
	bannerLayout->addWidget(m_revokeAndResetButton);

	auto filterLayout = new QHBoxLayout;
	filterLayout->addWidget(m_filter, 1);
	filterLayout->addWidget(m_state);

	auto buttons = new QHBoxLayout;
	buttons->addWidget(m_revokeButton);
	buttons->addWidget(m_compactButton);
	buttons->addStretch();
	buttons->addWidget(exportButton);

	auto layout = new QVBoxLayout(this);
	layout->addLayout(bannerLayout);
	layout->addLayout(filterLayout);
	layout->addWidget(m_view);
	layout->addLayout(buttons);

	connect(m_filter, &QLineEdit::textChanged, this, &IssuedCertificatesTab::setTextFilter);
	connect(m_state, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int index) { setStateFilter(m_state->itemData(index).toInt()); });
	connect(m_revokeButton, &QPushButton::clicked, this, &IssuedCertificatesTab::revokeSelected);
	connect(m_compactButton, &QPushButton::clicked, this, &IssuedCertificatesTab::compactSelected);
	connect(m_revokeAndResetButton, &QPushButton::clicked, this, &IssuedCertificatesTab::revokeAndResetHost);
	connect(exportButton, &QPushButton::clicked, this, [this]() {
		const auto fileName = QFileDialog::getSaveFileName(this, tr("Export list"), QStringLiteral("veyon-certificates.csv"),
														   tr("CSV files (*.csv);;All files (*)"));
		if (fileName.isEmpty() == false)
		{
			exportCsv(fileName);
		}
	});
	connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, &IssuedCertificatesTab::updateButtons);

	auto timer = new QTimer(this);
	timer->start(UpdateInterval);
	connect(timer, &QTimer::timeout, this, [this]() {
		if (isVisible())
		{
			updateEntries();
		}
	});

	updateEntries();
}



void IssuedCertificatesTab::updateEntries()
{
	auto& authority = m_plugin.operations().authority();
	const auto log = authority.issueLog();
	if (log.has_value() == false)
	{
		m_banner->setText(tr("The issue log can't be read: %1").arg(authority.lastError()));
		PkiAuthorityUi::setWarningStyle(m_banner, true);
		m_banner->show();
		return;
	}

	const auto selectedSerial = m_view->selectionModel()->selectedRows().value(0).data(IssuedCertificateModel::SerialRole).toString();
	const auto now = m_plugin.operations().now().toSecsSinceEpoch();
	m_model->setEntries(log->entries(), now);
	for (int row = 0; row < m_proxyModel->rowCount(); ++row)
	{
		const auto index = m_proxyModel->index(row, 0);
		if (selectedSerial.isEmpty() == false && index.data(IssuedCertificateModel::SerialRole).toString() == selectedSerial)
		{
			m_view->selectionModel()->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
		}
	}

	int expiring = 0;
	for (const auto& entry : log->entries())
	{
		if (entry.state == PkiIssueLogEntry::State::Issued && entry.notAfter > now &&
			entry.notAfter - now < qint64(ExpiryWarningDays) * 24 * 60 * 60)
		{
			++expiring;
		}
	}

	const auto store = authority.requestStore();
	m_alarms = store.has_value() ? renewalAlarms(*store) : QList<Alarm>{};

	QStringList lines;
	for (const auto& alarm : std::as_const(m_alarms))
	{
		lines.append(tr("%1 renewed its certificate from different addresses (%2): the key of the computer may have "
						"been copied. Revoke its certificates and reset the host if you don't know why.")
						 .arg(TlsPinCollector::printable(alarm.name), alarm.sourceAddresses.join(QStringLiteral(", "))));
	}
	if (expiring > 0)
	{
		lines.append(tr("%n certificate(s) expire within %1 days. Computers renew their certificates automatically; "
						"check computers that are switched off for a long time.",
						"", expiring)
						 .arg(ExpiryWarningDays));
	}
	m_banner->setText(lines.join(QLatin1Char('\n')));
	PkiAuthorityUi::setWarningStyle(m_banner, m_alarms.isEmpty() == false);
	m_banner->setVisible(lines.isEmpty() == false);
	m_revokeAndResetButton->setVisible(m_alarms.isEmpty() == false);

	updateButtons();
}



void IssuedCertificatesTab::setTextFilter(const QString& text)
{
	m_proxyModel->setFilterFixedString(text);
}



void IssuedCertificatesTab::setStateFilter(int state)
{
	static_cast<IssuedCertificateFilterModel*>(m_proxyModel)->setState(state);
}



void IssuedCertificatesTab::revokeSelected()
{
	const auto index = m_view->selectionModel()->selectedRows().value(0);
	const auto entryPointer = m_model->entry(m_proxyModel->mapToSource(index).row());
	if (entryPointer == nullptr || entryPointer->state == PkiIssueLogEntry::State::Revoked)
	{
		return;
	}
	// copy: the refresh timer rebuilds the model while the confirmation is open
	const auto entry = *entryPointer;

	if (PkiAuthorityUi::message(this, QMessageBox::Warning, tr("Revoke certificate"),
								tr("Revoke the certificate %1 of %2? Veyon Master rejects the computer with this "
								   "certificate once the updated configuration has been distributed; the computer "
								   "needs a new certificate (reset host).")
										.arg(entry.serial, TlsPinCollector::printable((entry.dnsNames + entry.ipAddresses).join(QStringLiteral(", ")))) +
									pinsNote(entry.dnsNames + entry.ipAddresses),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	QStringList revokedSerials;
	const auto result = m_plugin.operations().revoke(entry.serial, &revokedSerials);
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Revoke certificate"), result.error);
	}
	showRevokedSerials(revokedSerials);
	updateEntries();
}



void IssuedCertificatesTab::exportCsv(const QString& fileName)
{
	auto& authority = m_plugin.operations().authority();
	const auto log = authority.issueLog();
	if (log.has_value() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Export list"), authority.lastError());
		return;
	}

	QStringList lines{PkiAuthorityOperations::csvLine(IssuedCertificateModel::csvHeader())};
	for (auto it = log->entries().crbegin(); it != log->entries().crend(); ++it)
	{
		lines.append(PkiAuthorityOperations::csvLine(IssuedCertificateModel::csvRow(*it)));
	}

	QSaveFile file(fileName);
	if (file.open(QFile::WriteOnly | QFile::Truncate) == false ||
		file.write((lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n")).toUtf8()) < 0 || file.commit() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Export list"),
								tr("Could not write %1: %2").arg(fileName, file.errorString()));
	}
}



QList<IssuedCertificatesTab::Alarm> IssuedCertificatesTab::renewalAlarms(const PkiRequestStore& store)
{
	QMap<QString, QStringList> sourcesByName;
	for (const auto& record : store.renewals())
	{
		for (const auto& name : record.names)
		{
			auto& sources = sourcesByName[name];
			if (sources.contains(record.sourceAddress) == false)
			{
				sources.append(record.sourceAddress);
			}
		}
	}

	QList<Alarm> alarms;
	QStringList seenSources;
	for (auto it = sourcesByName.cbegin(); it != sourcesByName.cend(); ++it)
	{
		// one alarm per computer (a certificate has several names)
		const auto sources = it.value().join(QLatin1Char(','));
		if (it.value().size() > 1 && seenSources.contains(sources) == false)
		{
			seenSources.append(sources);
			alarms.append({it.key(), it.value()});
		}
	}
	return alarms;
}



void IssuedCertificatesTab::showEvent(QShowEvent* event)
{
	updateEntries();

	QWidget::showEvent(event);
}



void IssuedCertificatesTab::revokeAndResetHost()
{
	if (m_alarms.isEmpty())
	{
		return;
	}

	const auto name = m_alarms.constFirst().name;
	if (PkiAuthorityUi::message(this, QMessageBox::Warning, tr("Revoke and reset host"),
								tr("Revoke all certificates of %1 and pre-approve its next request? Reinstall Veyon on "
								   "the computer or let it request a new certificate.")
										.arg(TlsPinCollector::printable(name)) +
									pinsNote(namesOfHost(name)),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	// before revoking: a refused approver would leave the host revoked without pre-approval
	auto result = m_plugin.operations().checkApprover();
	QStringList revokedSerials;
	if (result.isOk())
	{
		result = m_plugin.operations().revoke(name, &revokedSerials);
	}
	if (result.isOk())
	{
		result = m_plugin.operations().resetHost(name);
	}
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Revoke and reset host"), result.error);
	}
	showRevokedSerials(revokedSerials);
	updateEntries();
}



void IssuedCertificatesTab::compactSelected()
{
	const auto index = m_view->selectionModel()->selectedRows().value(0);
	const auto entryPointer = m_model->entry(m_proxyModel->mapToSource(index).row());
	if (entryPointer == nullptr)
	{
		return;
	}
	// the first DNS name stands for the computer: compactIssueLog() takes the entries sharing it (an
	// address may have belonged to another computer, so entries with addresses only are left out)
	if (entryPointer->dnsNames.isEmpty())
	{
		return;
	}
	const auto name = entryPointer->dnsNames.constFirst();

	if (PkiAuthorityUi::message(this, QMessageBox::Question, tr("Remove superseded certificates"),
								tr("Remove all superseded certificates with the name %1 from the issue log, e.g. after "
								   "many renewals filled it? They can't be revoked through the issue log afterwards.")
									.arg(TlsPinCollector::printable(name)),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	PkiAuthority::Compaction compaction;
	auto result = m_plugin.operations().compactIssueLog(name, false, &compaction);
	if (result.isOk() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Remove superseded certificates"), result.error);
		updateEntries();
		return;
	}

	if (compaction.unexpiredSerials.isEmpty())
	{
		PkiAuthorityUi::message(this, QMessageBox::Information, tr("Remove superseded certificates"),
								tr("%n superseded certificate(s) removed from the issue log.", nullptr, compaction.removedEntries));
	}
	else if (PkiAuthorityUi::message(this, QMessageBox::Question, tr("Remove superseded certificates"),
									 tr("%n superseded certificate(s) removed from the issue log.", nullptr, compaction.removedEntries) +
										 QLatin1Char(' ') +
										 tr("These of them are still valid: %1. Add them to TLS/RevokedSerials? Do so if "
											"their keys may be in other hands (renewals the computer didn't make).")
											 .arg(compaction.unexpiredSerials.join(QStringLiteral(", "))),
									 QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes)
	{
		result = m_plugin.operations().writeRevokedSerials(compaction.unexpiredSerials);
		if (result.isOk() == false)
		{
			// they are no longer in the issue log: the admin has to add them on the page Connection security
			PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Remove superseded certificates"),
									result.error + QStringLiteral("\n\n") +
										tr("Add these serial numbers to TLS/RevokedSerials on the page Connection "
										   "security: %1")
											.arg(compaction.unexpiredSerials.join(QStringLiteral(", "))));
		}
		else
		{
			showRevokedSerials(compaction.unexpiredSerials);
		}
	}

	updateEntries();
}



QStringList IssuedCertificatesTab::namesOfHost(const QString& name)
{
	QStringList names{name};
	const auto log = m_plugin.operations().authority().issueLog();
	if (log.has_value())
	{
		for (const auto& entry : log->entries())
		{
			const auto entryNames = entry.dnsNames + entry.ipAddresses;
			if (entryNames.contains(name))
			{
				for (const auto& entryName : entryNames)
				{
					if (names.contains(entryName) == false)
					{
						names.append(entryName);
					}
				}
			}
		}
	}
	return names;
}



QString IssuedCertificatesTab::pinsNote(const QStringList& names)
{
	const auto pins = PkiAuthorityOperations::pinnedEntriesForNames(names);
	if (pins.isEmpty())
	{
		return {};
	}

	return QStringLiteral("\n\n") +
		tr("TLS/PinnedFingerprints has pins for these names: %1. Revocation doesn't affect a pin of a self-signed "
		   "key: remove or replace these pins on the page Connection security (pinned keys) and distribute the "
		   "configuration.")
			.arg(TlsPinCollector::printable(pins.join(QStringLiteral(", "))));
}



void IssuedCertificatesTab::updateButtons()
{
	const auto index = m_view->selectionModel()->selectedRows().value(0);
	const auto entry = index.isValid() ? m_model->entry(m_proxyModel->mapToSource(index).row()) : nullptr;
	m_revokeButton->setEnabled(entry && entry->state != PkiIssueLogEntry::State::Revoked);
	m_compactButton->setEnabled(entry && entry->dnsNames.isEmpty() == false);
}



void IssuedCertificatesTab::showRevokedSerials(const QStringList& revokedSerials)
{
	if (revokedSerials.isEmpty())
	{
		return;
	}

	PkiAuthorityUi::message(this, QMessageBox::Information, tr("Certificates revoked"),
							tr("Revoked: %1. TLS/RevokedSerials has been saved. Distribute the updated configuration "
							   "(export) so that Veyon Master on other computers rejects the certificate.")
								.arg(revokedSerials.join(QStringLiteral(", "))));
}
