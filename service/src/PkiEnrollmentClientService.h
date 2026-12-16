// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QThread>
#include <QTimer>

#include <optional>

#include "PkiLocalAuthority.h"
#include "pki/PkiEnrollmentClient.h"

// Enrollment client of veyon-service (06-pki.md §10, WP11e): runs PkiEnrollmentClient in a thread of
// its own (the main thread of the service runs the platform's session management), at least once a
// minute, so that an imported trust bundle takes effect without a restart of the service
class PkiEnrollmentClientService : public QObject
{
	Q_OBJECT
public:
	static constexpr int MaximumIntervalMs = 60 * 1000;
	static constexpr int DirectoryTimeoutMs = 20 * 1000;

	explicit PkiEnrollmentClientService(QObject* parent = nullptr);
	~PkiEnrollmentClientService() override;

	void start();
	void stop();

private:
	QThread m_thread;
};



// lives in the thread of PkiEnrollmentClientService
class PkiEnrollmentClientWorker : public QObject
{
	Q_OBJECT
public:
	explicit PkiEnrollmentClientWorker(QObject* parent = nullptr);

	void run();

private:
	// TLS/Enrollment/ServerNameCheck IpTargetPolicy (AcceptCaSignedWithHostname): DNS name of the
	// only authoritative directory entry with this address
	static QString directoryHostName(const QHostAddress& address);
	// notifies running servers if the installed CA-issued certificate has changed since the last
	// run, also by another process (configurator or veyon-cli issuing locally on the CA host)
	void checkInstalledCertificate(const VeyonConfiguration& configuration);

	QTimer m_timer;
	PkiEnrollmentHttpTransport m_transport;
	PkiLocalAuthority m_localAuthority;
	PkiEnrollmentClient m_client;
	bool m_serverNameCheckWarningLogged = false;
	std::optional<QString> m_installedCertificate;
	// notify once more with the next run: a server whose GetTlsHostKey failed tries again
	bool m_notifyAgain = false;
};
