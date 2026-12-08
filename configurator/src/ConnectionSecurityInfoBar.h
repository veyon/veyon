// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QFrame>

class VeyonConfiguration;

namespace Ui {
class ConnectionSecurityInfoBar;
}

// Info bar of the configurator's main window after the upgrade to 4.12 (09-ui.md §5): shown while
// connection security is not set up (no CA, no pins, TLS not disabled), unless the user chose
// "Not now" less than DismissDays ago (per-user setting).
class ConnectionSecurityInfoBar : public QFrame
{
	Q_OBJECT
public:
	static constexpr int DismissDays = 30;

	explicit ConnectionSecurityInfoBar(QWidget* parent = nullptr);
	~ConnectionSecurityInfoBar() override;

	// shows or hides the bar for the current configuration and the stored dismissal
	void updateFromConfiguration(const VeyonConfiguration& configuration);

	[[nodiscard]] static bool isSetUpNeeded(const VeyonConfiguration& configuration);
	[[nodiscard]] static bool shouldShow(const VeyonConfiguration& configuration, const QDateTime& dismissedAt,
										 const QDateTime& now = QDateTime::currentDateTimeUtc());
	[[nodiscard]] static QString text(bool logonAuthentication);

	// per-user, not part of the Veyon configuration
	static QDateTime dismissedAt();
	static void setDismissedAt(const QDateTime& dateTime);

Q_SIGNALS:
	void setUpRequested();

private:
	void dismiss();

	Ui::ConnectionSecurityInfoBar* ui;
};
