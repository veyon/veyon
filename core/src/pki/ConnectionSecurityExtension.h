// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "PkiEnrollmentClient.h"

#include <optional>

class QWidget;

// The certificate authority part of the configurator page "Connection security" (09-ui.md §2.3-§3),
// implemented by the authority plugin (pki-authority, which links veyon-pki-authority and is loaded
// in veyon-cli and veyon-configurator only, 06-pki.md §1). The page (plugin pki) finds it among the
// loaded plugin objects; without it the page shows that this build can't act as CA.
class ConnectionSecurityExtension
{
public:
	struct Tab
	{
		QString title;
		QWidget* widget = nullptr;
	};

	struct StatusRow
	{
		enum class Level {
			Normal,
			Warning,
			Error,
		};

		QString label;
		QString text;
		Level level = Level::Normal;
	};

	virtual ~ConnectionSecurityExtension() = default;

	// tabs after "Settings": "Certificate authority", on the CA host also "Enrollment requests"
	// and "Issued certificates"; privileged: the SecretStore is available
	virtual QList<Tab> createTabs(QWidget* parent, bool privileged) = 0;

	// the trust setup wizard (09-ui.md §3); true if a certificate authority was created
	virtual bool runTrustSetupWizard(QWidget* parent) = 0;

	// CA host: the names of the current certificates (issued, not expired), e.g. for the harden
	// dialog (09-ui.md §4); std::nullopt elsewhere or on errors
	virtual std::optional<QStringList> issuedHostNames() = 0;

	// CA host: the local authority for "Enroll now" in this process (06-pki.md §11.1); nullptr
	// elsewhere
	virtual PkiEnrollmentClient::LocalAuthority* localAuthority() = 0;

	// CA host: rows of the Status tab (enrollment window, policy, pending requests, alarms)
	virtual QList<StatusRow> caStatusRows() = 0;
};

#define ConnectionSecurityExtension_iid "io.veyon.Veyon.Plugins.ConnectionSecurityExtension"

Q_DECLARE_INTERFACE(ConnectionSecurityExtension, ConnectionSecurityExtension_iid)
