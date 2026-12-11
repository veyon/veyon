// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ConfigurationPage.h"
#include "ConnectionSecurityStatus.h"

class QLabel;
class QTimer;

namespace Configuration {
class SecretField;
}
class ObjectDirectory;

namespace Ui {
class ConnectionSecurityPage;
}

// Configurator page "Connection security" (09-ui.md §2): the "Status" tab shows the state of this
// computer (host certificate, modes, trust anchors, pins), the "Settings" tab edits the TLS modes,
// the credential rule, the pinned server keys and the revoked certificates. Enrollment (WP11e) and
// the CA tabs and the harden dialog (WP11f) are not part of this page yet.
class ConnectionSecurityPage : public ConfigurationPage
{
	Q_OBJECT
public:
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
};
