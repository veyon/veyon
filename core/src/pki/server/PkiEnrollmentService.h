// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDeadlineTimer>
#include <QThread>

#include "PkiEnrollmentServer.h"

// resolver of the service: directory via the directory broker of the running service
// (ServiceDataManager), DNS via QHostInfo; blocking with timeouts, for the worker thread
class PkiServiceNameResolver : public PkiNameResolver
{
public:
	static constexpr int DirectoryTimeoutMs = 20 * 1000;
	static constexpr int DnsTimeoutMs = 5 * 1000;
	// one paged query per interval instead of several per request (broker client rate limit)
	static constexpr int HostCacheMs = 30 * 1000;
	static constexpr int FailureCacheMs = 10 * 1000;

	std::optional<DirectoryObjectList> hosts() override;
	std::optional<QList<QHostAddress>> lookupHost(const QString& name) override;
	QString lookupAddress(const QHostAddress& address) override;

private:
	DirectoryObjectList m_hosts;
	QDeadlineTimer m_hostsExpiry{0};
	bool m_hostsValid = false;
};



// Enrollment server of veyon-service on the CA host (06-pki.md §6, design of WP11d §2): runs in a
// thread of its own (the main thread of the service runs the platform's session management), checks
// every minute whether this computer is the CA host and listens only then, with a CA-issued, valid
// and not revoked host certificate (maintainer decision Q3: never with the self-signed default
// certificate, which the enrolling host couldn't verify).
class PkiEnrollmentService : public QObject
{
	Q_OBJECT
public:
	static constexpr int CheckIntervalMs = 60 * 1000;

	explicit PkiEnrollmentService(QObject* parent = nullptr);
	~PkiEnrollmentService() override;

	void start();
	void stop();

private:
	QThread m_thread;
};



// lives in the thread of PkiEnrollmentService
class PkiEnrollmentServiceWorker : public QObject
{
	Q_OBJECT
public:
	explicit PkiEnrollmentServiceWorker(QObject* parent = nullptr);
	~PkiEnrollmentServiceWorker() override;

	void check();

private:
	struct Credentials
	{
		QList<QSslCertificate> chain;
		QSslKey key;
		QByteArray leafDer;
	};

	std::optional<Credentials> loadCredentials(const VeyonConfiguration& configuration, PkiAuthority& authority,
											   const QStringList& configuredRevokedSerials);
	void stopServer(const QString& reason);
	void warnAboutNameBinding(PkiAuthority& authority, const PkiEnrollmentHandler::Settings& settings);

	PkiServiceNameResolver m_resolver;
	std::unique_ptr<PkiEnrollmentServer> m_server;
	QByteArray m_leafDer;
	QString m_waitingReason;
	bool m_nameBindingWarned = false;
};
