// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QPixmap>
#include <QSettings>

#include "ConnectionSecurityInfoBar.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"

#include "ui_ConnectionSecurityInfoBar.h"

namespace {

constexpr auto DismissedAtKey = QLatin1String("ConnectionSecurityInfo/DismissedAt");

QSettings userSettings()
{
	// a file of its own, not the user scope of the Veyon configuration (Configuration::LocalStore)
	return QSettings(QSettings::UserScope, QCoreApplication::organizationName(), QStringLiteral("Veyon Configurator"));
}

}



ConnectionSecurityInfoBar::ConnectionSecurityInfoBar(QWidget* parent) :
	QFrame(parent),
	ui(new Ui::ConnectionSecurityInfoBar)
{
	ui->setupUi(this);

	const auto isDark = palette().color(QPalette::Window).lightness() < 128;
	ui->iconLabel->setPixmap(QPixmap(isDark ? QStringLiteral(":/core/help-about-dark.png") : QStringLiteral(":/core/help-about.png")));
	setStyleSheet(isDark ? QStringLiteral("ConnectionSecurityInfoBar { background-color: #1d3a52; border: 1px solid #3d6d96; "
										  "border-radius: 3px; } ConnectionSecurityInfoBar QLabel { color: #e3f0fb; }") :
						   QStringLiteral("ConnectionSecurityInfoBar { background-color: #e3f0fb; border: 1px solid #8fbce6; "
										  "border-radius: 3px; } ConnectionSecurityInfoBar QLabel { color: #10304d; }"));

	connect(ui->setUpButton, &QPushButton::clicked, this, &ConnectionSecurityInfoBar::setUpRequested);
	connect(ui->notNowButton, &QPushButton::clicked, this, &ConnectionSecurityInfoBar::dismiss);

	hide();
}



ConnectionSecurityInfoBar::~ConnectionSecurityInfoBar()
{
	delete ui;
}



void ConnectionSecurityInfoBar::update(const VeyonConfiguration& configuration)
{
	// with the policy Never no password is sent (Logon fails instead)
	ui->textLabel->setText(text(configuration.authenticationMethod() == VeyonCore::AuthenticationMethod::LogonAuthentication &&
								TlsConfiguration::credentialPolicy(configuration) != VeyonCore::TlsCredentialPolicy::Never));
	setVisible(shouldShow(configuration, dismissedAt()));
}



bool ConnectionSecurityInfoBar::isSetUpNeeded(const VeyonConfiguration& configuration)
{
	return configuration.tlsCaCertificate().trimmed().isEmpty() && configuration.tlsPinnedFingerprints().isEmpty() &&
		TlsConfiguration::serverMode(configuration) != VeyonCore::TlsServerMode::Disabled;
}



bool ConnectionSecurityInfoBar::shouldShow(const VeyonConfiguration& configuration, const QDateTime& dismissedAt,
										   const QDateTime& now)
{
	if (isSetUpNeeded(configuration) == false)
	{
		return false;
	}

	// a dismissal in the future (clock changed) does not hide the bar for longer than DismissDays
	return dismissedAt.isValid() == false || dismissedAt > now || dismissedAt.daysTo(now) >= DismissDays;
}



QString ConnectionSecurityInfoBar::text(bool logonAuthentication)
{
	auto text = tr("Connection security is not set up. Veyon connections are not protected against "
				   "eavesdropping and fake computers.");
	if (logonAuthentication)
	{
		text += QLatin1Char(' ') + tr("Logon passwords are sent to computers whose identity has not been verified "
									  "until the setup is done.");
	}
	return text;
}



QDateTime ConnectionSecurityInfoBar::dismissedAt()
{
	return QDateTime::fromString(userSettings().value(DismissedAtKey).toString(), Qt::ISODate);
}



void ConnectionSecurityInfoBar::setDismissedAt(const QDateTime& dateTime)
{
	auto settings = userSettings();
	settings.setValue(DismissedAtKey, dateTime.toUTC().toString(Qt::ISODate));
}



void ConnectionSecurityInfoBar::dismiss()
{
	setDismissedAt(QDateTime::currentDateTimeUtc());
	hide();
}
