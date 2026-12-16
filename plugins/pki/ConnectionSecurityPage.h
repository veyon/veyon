// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPage.h"
#include "ConnectionSecurityStatus.h"
#include "HardenDialog.h"
#include "pki/ConnectionSecurityExtension.h"

#include <functional>

class QLabel;
class QThread;
class QTimer;

namespace Configuration {
class SecretField;
}
class ObjectDirectory;

namespace Ui {
class ConnectionSecurityPage;
}

// Configurator page "Connection security" (09-ui.md §2): the "Status" tab shows the state of this
// computer (host certificate, enrollment, modes, trust anchors, pins, on the CA host the
// certificate authority), the "Settings" tab edits the TLS modes, the credential rule, the pinned
// server keys and the revoked certificates and opens the harden dialog. The tabs of the
// certificate authority come from the ConnectionSecurityExtension (plugin pki-authority).
class ConnectionSecurityPage : public ConfigurationPage
{
	Q_OBJECT
public:
	// "Enroll now" waits at most this long for a step of veyon-service (the page waits for it on close)
	static constexpr int EnrollNowLockTimeoutMs = 30 * 1000;

	static constexpr int StatusUpdateInterval = 10000;
	// while the enrollment client is working (09-ui.md §2.1)
	static constexpr int BusyStatusUpdateInterval = 2000;
	static constexpr int LocalServerProbeTimeout = 3000;

	enum class Tab {
		Status,
		Settings,
	};

	ConnectionSecurityPage();
	~ConnectionSecurityPage() override;

	void resetWidgets() override;
	void connectWidgetsToProperties() override;
	void applyConfiguration() override;

	// shows the given tab (e.g. from the first-start info bar of the configurator)
	Q_INVOKABLE void showTab(int tab);
	// shows the tab with the given title (e.g. "Enrollment requests" of the extension)
	void showTabByTitle(const QString& title);

	// test seam: the extension (default: found among the loaded plugin objects)
	void setExtension(ConnectionSecurityExtension* extension);
	ConnectionSecurityExtension* extension() const
	{
		return m_extension;
	}

	// test seams: the configurator window's Apply (Q8) and the dependencies of the harden dialog
	using PendingChangesHandler = std::function<bool()>;
	void setApplyPendingChangesHandler(const PendingChangesHandler& handler)
	{
		m_applyPendingChanges = handler;
	}
	using EnrollmentStep = std::function<PkiEnrollmentClientState()>;
	void setEnrollmentStep(const EnrollmentStep& step)
	{
		m_enrollmentStep = step;
	}
	void setHardenProbe(const HardenDialog::Probe& probe)
	{
		m_hardenProbe = probe;
	}
	// called with the harden dialog instead of showing it modally
	using HardenDialogHook = std::function<void(HardenDialog* dialog)>;
	void setHardenDialogHook(const HardenDialogHook& hook)
	{
		m_hardenDialogHook = hook;
	}

	// Q8: asks to apply pending changes of the configurator first; false if cancelled or failed
	bool applyPendingChanges();
	// saves the configuration with the configurator's Apply (all pages); false if it failed
	bool saveConfiguration();

	void enrollNow();
	void harden();

	// TLS/PinnedFingerprints with the given entries added, replacing other pins of the same computers
	void addPinEntries(const QStringList& entries);

	// test seam: the directory for the collect dialog
	void setDirectory(ObjectDirectory* directory)
	{
		m_directory = directory;
	}

	// the configurator runs elevated, so that settings can be changed (09-ui.md §2.6); the page
	// follows SecretStore::isAvailable() unless overridden (tests, documentation figures)
	void setPrivileged(bool privileged);

	void updateStatus(bool force);

protected:
	void showEvent(QShowEvent* event) override;

private:
	void createExtensionTabs();
	void updateCaStatus();
	void populateComboBoxes();
	void updateSettingsState();
	void updatePinnedKeysTable();
	void updateRevokedSerialsList();

	void runCheck();
	void importTrustBundle();
	void collectPins();
	void addPinFromCertificateFile();
	void addPin();
	// asks before a pin replaces a different one of the same computer; false if refused or invalid
	bool confirmReplacingPin(const QString& entry);
	void removePins();
	void importRevokedSerials();

	static void showRow(QLabel* label, const ConnectionSecurityStatus::Row& row);

	Ui::ConnectionSecurityPage* ui;
	ObjectDirectory* m_directory = nullptr;
	bool m_privileged = false;
	QTimer* m_statusUpdateTimer = nullptr;
	// hidden: stages the token of an imported trust bundle, written on Apply before the configuration
	Configuration::SecretField* m_enrollmentTokenField = nullptr;
	QString m_hostCertificateFileStamp;
	TlsHostCredentials::CredentialStatus m_hostCertificateStatus;
	QStringList m_shownPinEntries;
	QStringList m_shownRevokedSerials;
	ConnectionSecurityExtension* m_extension = nullptr;
	QList<ConnectionSecurityExtension::Tab> m_extensionTabs;
	PendingChangesHandler m_applyPendingChanges;
	EnrollmentStep m_enrollmentStep;
	HardenDialog::Probe m_hardenProbe;
	HardenDialogHook m_hardenDialogHook;
	QThread* m_enrollmentThread = nullptr;
};
