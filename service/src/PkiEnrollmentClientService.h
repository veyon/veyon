// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QThread>
#include <QTimer>

#include "PkiAuthority.h"
#include "pki/PkiEnrollmentClient.h"

// PkiAuthority of the CA host for the enrollment client (06-pki.md §10, §11.1): the CA host issues
// its own certificate locally
class PkiServiceLocalAuthority : public PkiEnrollmentClient::LocalAuthority
{
public:
	std::optional<bool> isCaHost() override;
	std::optional<Veyon::Crypto::Certificate> caCertificate() override;
	std::optional<QStringList> revokedSerials(const QStringList& configured) override;
	std::optional<QByteArray> issueLocalHostCertificate(const VeyonConfiguration& configuration,
														const Veyon::Crypto::PrivateKey* key) override;
	QString lastError() const override;

private:
	PkiAuthority m_authority;
};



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

	QTimer m_timer;
	PkiEnrollmentHttpTransport m_transport;
	PkiServiceLocalAuthority m_localAuthority;
	PkiEnrollmentClient m_client;
	bool m_serverNameCheckWarningLogged = false;
};
