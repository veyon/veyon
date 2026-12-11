// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiEnrollmentClientService.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "platform/ServiceDataManager.h"

#include <algorithm>


std::optional<bool> PkiServiceLocalAuthority::isCaHost()
{
	return PkiAuthority::isCaHost();
}



std::optional<Veyon::Crypto::Certificate> PkiServiceLocalAuthority::caCertificate()
{
	return m_authority.caCertificate();
}



std::optional<QStringList> PkiServiceLocalAuthority::revokedSerials(const QStringList& configured)
{
	return m_authority.effectiveRevokedSerials(configured);
}



std::optional<QByteArray> PkiServiceLocalAuthority::issueLocalHostCertificate(const VeyonConfiguration& configuration,
																			  const Veyon::Crypto::PrivateKey* key)
{
	const auto validityDays = qBound(PkiAuthority::MinimumValidityDays, configuration.tlsEnrollmentCertValidityDays(),
									 PkiAuthority::MaximumValidityDays);
	const auto result = m_authority.issueLocalHostCertificate(validityDays, std::nullopt, key);
	if (result.has_value() == false)
	{
		return std::nullopt;
	}
	return result->chainPem;
}



QString PkiServiceLocalAuthority::lastError() const
{
	return m_authority.lastError();
}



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
			  []() { ServiceDataManager::notifyServers(IpcProtocol::Event::TlsHostCredentialsChanged); }})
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

	// at least once a minute: configuration changes (trust bundle import) take effect quickly
	m_timer.start(int(std::clamp<qint64>(delaySeconds * 1000, 1000, PkiEnrollmentClientService::MaximumIntervalMs)));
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
