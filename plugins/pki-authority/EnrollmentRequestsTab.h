// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QWidget>

#include <functional>
#include <optional>

class QCheckBox;
class QHostAddress;
class QPushButton;
class QTableView;
class EnrollmentRequestModel;
class PkiAuthorityPlugin;
struct PkiRequest;

// Tab "Enrollment requests" of the CA host (09-ui.md §2.4): pending requests, refreshed every 10 s;
// approve (names editable for a single request), deny and reset host act immediately.
class EnrollmentRequestsTab : public QWidget
{
	Q_OBJECT
public:
	static constexpr int UpdateInterval = 10000;

	// names of a single approval (test seam; default: a dialog with editable names); std::nullopt:
	// cancelled; the names are std::nullopt if unchanged
	struct ApprovalNames
	{
		std::optional<QStringList> dnsNames;
		std::optional<QList<QHostAddress>> ipAddresses;
	};
	using ApprovalDialog = std::function<std::optional<ApprovalNames>(QWidget* parent, const PkiRequest& request)>;

	EnrollmentRequestsTab(PkiAuthorityPlugin& plugin, QWidget* parent = nullptr);

	void updateRequests();

	void setApprovalDialog(const ApprovalDialog& dialog)
	{
		m_approvalDialog = dialog;
	}

	EnrollmentRequestModel* model() const
	{
		return m_model;
	}

	QTableView* view() const
	{
		return m_view;
	}

	void approveSelected();
	void denySelected();
	void resetHost();

protected:
	void showEvent(QShowEvent* event) override;

private:
	QList<int> selectedNumbers() const;
	QList<PkiRequest> selectedPendingRequests() const;
	void updateButtons();
	static std::optional<ApprovalNames> showApprovalDialog(QWidget* parent, const PkiRequest& request);
	void showRevokedSerials(const QStringList& revokedSerials);

	PkiAuthorityPlugin& m_plugin;
	EnrollmentRequestModel* m_model;
	QTableView* m_view;
	QCheckBox* m_showAll;
	QPushButton* m_approveButton;
	QPushButton* m_denyButton;
	ApprovalDialog m_approvalDialog;
};
