// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiEnrollmentClientService.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "platform/ServiceDataManager.h"

#include <algorithm>


PkiEnrollmentClientService::PkiEnrollmentClientService(QObject* parent) :
	QObject(parent)
{
	m_thread.setObjectName(QStringLiteral("PkiEnrollmentClientService"));
}



PkiEnrollmentClientService::~PkiEnrollmentClientService()
{
	stop();
}



void PkiEnrollmentClientService::start()
{
	if (m_thread.isRunning())
	{
		return;
	}

	auto* worker = new PkiEnrollmentClientWorker;
	worker->moveToThread(&m_thread);
	connect(&m_thread, &QThread::finished, worker, &QObject::deleteLater);
	connect(&m_thread, &QThread::started, worker, &PkiEnrollmentClientWorker::run);
	m_thread.start();
}



void PkiEnrollmentClientService::stop()
{
	if (m_thread.isRunning())
	{
		// also ends a request in progress (QThread::quit() exits nested event loops)
		m_thread.quit();
		m_thread.wait();
	}
}



PkiEnrollmentClientWorker::PkiEnrollmentClientWorker(QObject* parent) :
	QObject(parent),
	m_timer(this),
	m_transport(&PkiEnrollmentClientWorker::directoryHostName),
	m_client({&m_transport, &m_localAuthority, {}, {}, {},
			  // running servers with a temporary or self-signed certificate switch to the new one
			  []() { ServiceDataManager::notifyServers(IpcProtocol::Event::TlsHostCredentialsChanged); },
			  // never waits for `veyon-cli tls enroll` or "Enroll now": retries after BusyRetrySeconds
			  0})
{
	m_timer.setSingleShot(true);
	connect(&m_timer, &QTimer::timeout, this, &PkiEnrollmentClientWorker::run);
}



void PkiEnrollmentClientWorker::run()
{
	// a configuration of its own: this thread must not share VeyonCore::config() with the main thread
	const VeyonConfiguration configuration;

	if (m_serverNameCheckWarningLogged == false &&
		TlsConfiguration::enrollmentServerNameCheck(configuration) == VeyonCore::TlsEnrollmentServerNameCheck::IpTargetPolicy)
	{
		vWarning() << "tls: enrollment: TLS/Enrollment/ServerNameCheck is IpTargetPolicy - the enrollment server may be"
				   << "verified by a name from the directory or reverse DNS instead of the name in TLS/Enrollment/Url";
		m_serverNameCheckWarningLogged = true;
	}

	const auto delaySeconds = m_client.step(configuration);

	checkInstalledCertificate(configuration);

	// at least once a minute: configuration changes (trust bundle import) take effect quickly
	m_timer.start(int(std::clamp<qint64>(delaySeconds * 1000, 1000, PkiEnrollmentClientService::MaximumIntervalMs)));
}



void PkiEnrollmentClientWorker::checkInstalledCertificate(const VeyonConfiguration& configuration)
{
	// the certificate file is public; key, validity and fingerprint tell a replaced certificate
	const auto installed = TlsHostCredentials::status(configuration, QDateTime::currentDateTimeUtc(), false);
	const auto identity = installed.kind == TlsHostCredentials::CertificateKind::CaIssued ? QStringLiteral("%1 %2 %3")
																								.arg(installed.spkiFingerprint)
																								.arg(installed.notBefore.toSecsSinceEpoch())
																								.arg(installed.notAfter.toSecsSinceEpoch()) :
																							QString{};

	// servers compare it with the certificate in use themselves: a further notification for a
	// server that switched already (or after an enrollment of this service) does nothing
	if (m_installedCertificate.has_value() && *m_installedCertificate != identity && identity.isEmpty() == false)
	{
		vDebug() << "tls: the installed host certificate has changed - notifying the servers";
		ServiceDataManager::notifyServers(IpcProtocol::Event::TlsHostCredentialsChanged);
		m_notifyAgain = true;
	}
	else if (m_notifyAgain)
	{
		ServiceDataManager::notifyServers(IpcProtocol::Event::TlsHostCredentialsChanged);
		m_notifyAgain = false;
	}

	m_installedCertificate = identity;
}



QString PkiEnrollmentClientWorker::directoryHostName(const QHostAddress& address)
{
	// the complete host list, compared locally (the attribute queries of the directories resolve
	// host names via DNS)
	const auto hosts = ServiceDataManager::queryDirectoryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::None,
																 {}, PkiEnrollmentClientService::DirectoryTimeoutMs);
	if (hosts.has_value() == false)
	{
		return {};
	}

	const auto normalizedAddress = TlsPeerVerifier::normalizedHost(address.toString());
	QString name;
	int matches = 0;
	for (const auto& host : *hosts)
	{
		if (host.isAddressAuthoritative() &&
			TlsPeerVerifier::normalizedHost(host.hostAddress()) == normalizedAddress)
		{
			name = host.dnsHostName();
			++matches;
		}
	}

	return matches == 1 ? name : QString{};
}
