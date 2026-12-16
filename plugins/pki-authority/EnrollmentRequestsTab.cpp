// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHostAddress>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "EnrollmentRequestModel.h"
#include "EnrollmentRequestsTab.h"
#include "PkiAuthorityPlugin.h"
#include "PkiAuthorityUi.h"
#include "pki/TlsPinCollector.h"

namespace {

QStringList lines(const QPlainTextEdit* edit)
{
	QStringList result;
	const auto texts = edit->toPlainText().split(QRegularExpression(QStringLiteral("[\\s,;]+")));
	for (const auto& text : texts)
	{
		if (text.isEmpty() == false)
		{
			result.append(text);
		}
	}
	return result;
}

}



EnrollmentRequestsTab::EnrollmentRequestsTab(PkiAuthorityPlugin& plugin, QWidget* parent) :
	QWidget(parent),
	m_plugin(plugin),
	m_model(new EnrollmentRequestModel(this)),
	m_view(new QTableView(this)),
	m_showAll(new QCheckBox(tr("Show all requests (also issued, denied and expired)"), this)),
	m_approveButton(new QPushButton(tr("Approve…"), this)),
	m_denyButton(new QPushButton(tr("Deny"), this)),
	m_approvalDialog(&EnrollmentRequestsTab::showApprovalDialog)
{
	setObjectName(QStringLiteral("enrollmentRequestsTab"));
	m_approveButton->setObjectName(QStringLiteral("approveButton"));
	m_denyButton->setObjectName(QStringLiteral("denyButton"));

	m_view->setModel(m_model);
	m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_view->verticalHeader()->hide();
	m_view->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	m_view->horizontalHeader()->setStretchLastSection(true);

	auto resetHostButton = new QPushButton(tr("Reset host…"), this);
	resetHostButton->setToolTip(tr("Pre-approve the next request of a reinstalled computer (valid for 24 hours)"));

	auto explanation = new QLabel(tr("Computers that can't be identified, computers with a new key and, with policy "
									 "Approve, all computers wait here until you approve or deny their request."),
								  this);
	explanation->setWordWrap(true);

	auto buttons = new QHBoxLayout;
	buttons->addWidget(m_approveButton);
	buttons->addWidget(m_denyButton);
	buttons->addWidget(resetHostButton);
	buttons->addStretch();
	buttons->addWidget(m_showAll);

	auto layout = new QVBoxLayout(this);
	layout->addWidget(explanation);
	layout->addWidget(m_view);
	layout->addLayout(buttons);

	connect(m_approveButton, &QPushButton::clicked, this, &EnrollmentRequestsTab::approveSelected);
	connect(m_denyButton, &QPushButton::clicked, this, &EnrollmentRequestsTab::denySelected);
	connect(resetHostButton, &QPushButton::clicked, this, &EnrollmentRequestsTab::resetHost);
	connect(m_showAll, &QCheckBox::toggled, this, [this](bool showAll) {
		m_model->setShowAll(showAll);
		updateButtons();
	});
	connect(m_view, &QTableView::doubleClicked, this, &EnrollmentRequestsTab::approveSelected);
	connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, &EnrollmentRequestsTab::updateButtons);

	auto timer = new QTimer(this);
	timer->start(UpdateInterval);
	connect(timer, &QTimer::timeout, this, [this]() {
		if (isVisible())
		{
			updateRequests();
		}
	});

	updateRequests();
}



void EnrollmentRequestsTab::updateRequests()
{
	auto& authority = m_plugin.operations().authority();
	const auto store = authority.requestStore();
	if (store.has_value() == false)
	{
		return;
	}

	// the selection survives the refresh
	const auto selected = selectedNumbers();
	m_model->setRequests(*store, authority.issueLog(), m_plugin.operations().now().toSecsSinceEpoch());
	for (int row = 0; row < m_model->rowCount(); ++row)
	{
		if (selected.contains(m_model->request(row)->number))
		{
			m_view->selectionModel()->select(m_model->index(row, 0),
											 QItemSelectionModel::Select | QItemSelectionModel::Rows);
		}
	}
	updateButtons();
}



void EnrollmentRequestsTab::approveSelected()
{
	// copies: the refresh timer rebuilds the model while a dialog is open
	const auto requests = selectedPendingRequests();
	if (requests.isEmpty())
	{
		return;
	}

	QStringList revokedSerials;
	if (requests.size() == 1)
	{
		const auto& request = requests.constFirst();
		const auto names = m_approvalDialog(this, request);
		if (names.has_value() == false)
		{
			return;
		}
		const auto result = m_plugin.operations().approveRequest(request.number, names->dnsNames, names->ipAddresses,
																 &revokedSerials);
		if (result.isOk() == false)
		{
			PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Approve request"), result.error);
		}
	}
	else
	{
		// several requests: only with the names as requested (09-ui.md §2.4); a changed key or an unverified
		// name needs the single request dialog with its warning
		QList<int> numbers;
		QStringList skipped;
		for (const auto& request : requests)
		{
			if (request.kind == PkiRequest::Kind::Replace || request.known == false)
			{
				skipped.append(QString::number(request.number));
			}
			else
			{
				numbers.append(request.number);
			}
		}

		auto text = tr("Issue certificates for the %n selected request(s) with the names as shown?", "",
					   int(numbers.size()));
		if (skipped.isEmpty() == false)
		{
			text = tr("Requests with a changed key or an unverified name have to be approved one at a time; "
					  "these are skipped: %1")
					   .arg(skipped.join(QStringLiteral(", "))) +
				QStringLiteral("\n\n") + text;
		}
		if (numbers.isEmpty())
		{
			PkiAuthorityUi::message(this, QMessageBox::Information, tr("Approve requests"),
									tr("Requests with a changed key or an unverified name have to be approved one "
									   "at a time."));
			return;
		}
		if (PkiAuthorityUi::message(this, QMessageBox::Question, tr("Approve requests"), text,
									QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
		{
			return;
		}
		QStringList errors;
		for (const auto number : numbers)
		{
			QStringList revoked;
			const auto result = m_plugin.operations().approveRequest(number, std::nullopt, std::nullopt, &revoked);
			revokedSerials.append(revoked);
			if (result.isOk() == false)
			{
				errors.append(tr("Request %1: %2").arg(number).arg(result.error));
			}
		}
		if (errors.isEmpty() == false)
		{
			PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Approve requests"), errors.join(QLatin1Char('\n')));
		}
	}

	showRevokedSerials(revokedSerials);
	updateRequests();
}



void EnrollmentRequestsTab::denySelected()
{
	const auto numbers = selectedNumbers();
	if (numbers.isEmpty() ||
		PkiAuthorityUi::message(this, QMessageBox::Question, tr("Deny requests"),
								tr("Deny the %n selected request(s)?", "", int(numbers.size())),
								QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return;
	}

	QStringList errors;
	for (const auto number : numbers)
	{
		const auto result = m_plugin.operations().denyRequest(number);
		if (result.isOk() == false)
		{
			errors.append(tr("Request %1: %2").arg(number).arg(result.error));
		}
	}
	if (errors.isEmpty() == false)
	{
		PkiAuthorityUi::message(this, QMessageBox::Critical, tr("Deny requests"), errors.join(QLatin1Char('\n')));
	}

	updateRequests();
}



void EnrollmentRequestsTab::resetHost()
{
	bool ok = false;
	const auto name = QInputDialog::getText(this, tr("Reset host"),
											tr("The next request of this computer (DNS name or IP address) is issued "
											   "without waiting for approval, also with a new key. Use this after "
											   "reinstalling a computer. The pre-approval is valid for 24 hours."),
											QLineEdit::Normal, {}, &ok)
						  .trimmed();
	if (ok == false || name.isEmpty())
	{
		return;
	}

	const auto result = m_plugin.operations().resetHost(name);
	PkiAuthorityUi::message(this, result.isOk() ? QMessageBox::Information : QMessageBox::Critical, tr("Reset host"),
							result.isOk() ? tr("The next request of %1 will be issued without approval.")
												.arg(TlsPinCollector::printable(name)) :
											result.error);
}



void EnrollmentRequestsTab::showEvent(QShowEvent* event)
{
	updateRequests();

	QWidget::showEvent(event);
}



QList<int> EnrollmentRequestsTab::selectedNumbers() const
{
	QList<int> numbers;
	const auto requests = selectedPendingRequests();
	for (const auto& request : requests)
	{
		numbers.append(request.number);
	}
	return numbers;
}



QList<PkiRequest> EnrollmentRequestsTab::selectedPendingRequests() const
{
	QList<PkiRequest> requests;
	const auto rows = m_view->selectionModel()->selectedRows();
	for (const auto& index : rows)
	{
		const auto request = m_model->request(index.row());
		if (request && request->state == PkiRequest::State::Pending)
		{
			requests.append(*request);
		}
	}
	return requests;
}



void EnrollmentRequestsTab::updateButtons()
{
	const auto hasPending = selectedNumbers().isEmpty() == false;
	m_approveButton->setEnabled(hasPending);
	m_denyButton->setEnabled(hasPending);
}



std::optional<EnrollmentRequestsTab::ApprovalNames> EnrollmentRequestsTab::showApprovalDialog(QWidget* parent,
																							  const PkiRequest& request)
{
	QDialog dialog(parent);
	dialog.setWindowTitle(tr("Approve request %1").arg(request.number));
	auto layout = new QVBoxLayout(&dialog);

	auto info = new QLabel(&dialog);
	info->setTextFormat(Qt::PlainText);
	info->setWordWrap(true);
	QStringList infoLines{
		tr("Claimed name: %1").arg(TlsPinCollector::printable(request.hostname)),
		tr("Identity: %1").arg(request.known ? tr("known computer") : tr("unknown computer, the name is not verified")),
		tr("Source address: %1").arg(request.sourceAddress),
		tr("Type: %1").arg(EnrollmentRequestModel::typeText(request)),
		tr("Key fingerprint: sha256:%1").arg(request.spki)};
	info->setText(infoLines.join(QLatin1Char('\n')));
	layout->addWidget(info);

	if (request.kind == PkiRequest::Kind::Replace)
	{
		auto warning = new QLabel(tr("This computer presents a new key. Approve only if you know why (e.g. it was "
									 "reinstalled). The certificates of the earlier key are revoked: %1")
									  .arg(request.affectedSerials.join(QStringLiteral(", "))),
								  &dialog);
		warning->setTextFormat(Qt::PlainText);
		warning->setWordWrap(true);
		PkiAuthorityUi::setWarningStyle(warning, true);
		layout->addWidget(warning);
	}

	auto form = new QFormLayout;
	auto dnsNames = new QPlainTextEdit(request.dnsNames.join(QLatin1Char('\n')), &dialog);
	auto ipAddresses = new QPlainTextEdit(request.ipAddresses.join(QLatin1Char('\n')), &dialog);
	dnsNames->setTabChangesFocus(true);
	ipAddresses->setTabChangesFocus(true);
	form->addRow(tr("DNS names (one per line)"), dnsNames);
	form->addRow(tr("IP addresses (one per line)"), ipAddresses);
	layout->addLayout(form);

	auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
	buttons->addButton(tr("Issue"), QDialogButtonBox::AcceptRole);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);

	while (dialog.exec() == QDialog::Accepted)
	{
		const auto dns = lines(dnsNames);
		const auto ips = lines(ipAddresses);
		if (dns == request.dnsNames && ips == request.ipAddresses)
		{
			return ApprovalNames{};
		}

		QList<QHostAddress> addresses;
		QString invalid;
		for (const auto& ip : ips)
		{
			const QHostAddress address(ip);
			if (address.isNull())
			{
				invalid = ip;
				break;
			}
			addresses.append(address);
		}
		if (invalid.isEmpty() == false)
		{
			PkiAuthorityUi::message(&dialog, QMessageBox::Critical, dialog.windowTitle(),
									tr("Invalid IP address \"%1\".").arg(TlsPinCollector::printable(invalid)));
			continue;
		}
		if (dns.isEmpty() && addresses.isEmpty())
		{
			PkiAuthorityUi::message(&dialog, QMessageBox::Critical, dialog.windowTitle(),
									tr("The certificate needs at least one DNS name or IP address."));
			continue;
		}
		return ApprovalNames{dns, addresses};
	}

	return std::nullopt;
}



void EnrollmentRequestsTab::showRevokedSerials(const QStringList& revokedSerials)
{
	if (revokedSerials.isEmpty())
	{
		return;
	}

	PkiAuthorityUi::message(this, QMessageBox::Information, tr("Certificates revoked"),
							tr("The earlier certificates of the computer have been revoked (%1) and TLS/RevokedSerials "
							   "has been saved. Distribute the updated configuration (export) so that Veyon Master "
							   "on other computers rejects them.")
								.arg(revokedSerials.join(QStringLiteral(", "))));
}
