// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QWidget>

#include "pki/ConnectionSecurityExtension.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class PkiAuthorityPlugin;

// Tab "Certificate authority" of the page "Connection security" (09-ui.md §2.3). Created for one
// of the states: no CA on this computer (explanation, trust setup wizard) or CA host (CA,
// enrollment window and policy, advanced enrollment settings). The page creates the tabs again
// when the state changes (PageCallbacks::caStateChanged).
//
// The enrollment window, the policy and the token generation are PKI state (06-pki.md §3) and
// change immediately; the advanced settings are configuration values, saved on Apply (Q5).
class CertificateAuthorityTab : public QWidget
{
	Q_OBJECT
public:
	static constexpr int StateUpdateInterval = 10000;

	CertificateAuthorityTab(PkiAuthorityPlugin& plugin, bool privileged,
							const ConnectionSecurityExtension::PageCallbacks& callbacks, QWidget* parent = nullptr);

	// CA host: the configuration values of the advanced group
	void resetWidgets();

	// CA host: CA, window, policy
	void updateState();

protected:
	void showEvent(QShowEvent* event) override;

private:
	void createNoCaWidgets();
	void createCaHostWidgets();

	void setUpTrust();
	void exportBackup();
	void exportBundle();
	void openWindow();
	void closeWindow();
	void setPolicy(int index);
	void revokeAllTokens();
	void updateNameBindingWarning();

	PkiAuthorityPlugin& m_plugin;
	const bool m_privileged;
	const ConnectionSecurityExtension::PageCallbacks m_callbacks;
	bool m_caHost = false;

	QLabel* m_caSubject = nullptr;
	QLabel* m_caFingerprint = nullptr;
	QLabel* m_caValidUntil = nullptr;
	QLabel* m_backupVerified = nullptr;
	QLabel* m_windowState = nullptr;
	QSpinBox* m_windowHours = nullptr;
	QPushButton* m_closeWindowButton = nullptr;
	QComboBox* m_policy = nullptr;
	QLabel* m_policyDescription = nullptr;
	QLabel* m_alarms = nullptr;
	QSpinBox* m_validityDays = nullptr;
	QSpinBox* m_renewBeforeDays = nullptr;
	QCheckBox* m_allowMulticastDns = nullptr;
	QCheckBox* m_allowReverseDns = nullptr;
	QCheckBox* m_suggestSourceAddress = nullptr;
	QLabel* m_nameBindingWarning = nullptr;
};
