// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QEventLoop>
#include <QHostInfo>
#include <QTimer>

#include "PkiEnrollmentService.h"
#include "TlsHostCredentials.h"
#include "VeyonConfiguration.h"
#include "platform/ServiceDataManager.h"

// named instead of anonymous: unique within unity builds
namespace PkiEnrollmentServicePrivate {

// QHostInfo without a timeout of its own: wait in a local event loop (worker thread)
std::optional<QHostInfo> lookup(const QString& nameOrAddress, int timeoutMs)
{
	QEventLoop loop;
	std::optional<QHostInfo> result;
	QObject context;
	const auto id = QHostInfo::lookupHost(nameOrAddress, &context, [&](const QHostInfo& info) {
		result = info;
		loop.quit();
	});
	QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
	loop.exec();
	if (result.has_value() == false)
	{
		QHostInfo::abortHostLookup(id);
	}
	return result;
}



PkiEnrollmentHandler::Settings settings(const VeyonConfiguration& configuration)
{
	PkiEnrollmentHandler::Settings settings;
	settings.nameBinding.allowMulticastDns = configuration.tlsEnrollmentAllowMulticastDns();
	settings.nameBinding.allowReverseDns = configuration.tlsEnrollmentAllowReverseDns();
	settings.suggestSourceAddressForUnknownHosts = configuration.tlsEnrollmentSuggestSourceAddressForUnknownHosts();
	settings.validityDays = qBound(PkiAuthority::MinimumValidityDays, configuration.tlsEnrollmentCertValidityDays(),
								   PkiAuthority::MaximumValidityDays);
	settings.configuredRevokedSerials = configuration.tlsRevokedSerials();
	return settings;
}

} // namespace PkiEnrollmentServicePrivate



std::optional<DirectoryObjectList> PkiServiceNameResolver::hosts()
{
	if (m_hostsExpiry.hasExpired() == false)
	{
		// also a failure, for a short time: requests must not block the worker one after another
		if (m_hostsValid)
		{
			return m_hosts;
		}
		return std::nullopt;
	}

	const auto hosts = ServiceDataManager::queryDirectoryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::None,
																 {}, DirectoryTimeoutMs);
	m_hostsValid = hosts.has_value();
	if (hosts.has_value() == false)
	{
		m_hosts.clear();
		m_hostsExpiry.setRemainingTime(FailureCacheMs);
		return std::nullopt;
	}

	m_hosts = *hosts;
	m_hostsExpiry.setRemainingTime(HostCacheMs);
	return m_hosts;
}



std::optional<QList<QHostAddress>> PkiServiceNameResolver::lookupHost(const QString& name)
{
	const auto info = PkiEnrollmentServicePrivate::lookup(name, DnsTimeoutMs);
	if (info.has_value() == false || info->error() != QHostInfo::NoError)
	{
		return std::nullopt;
	}
	return info->addresses();
}



QString PkiServiceNameResolver::lookupAddress(const QHostAddress& address)
{
	const auto info = PkiEnrollmentServicePrivate::lookup(address.toString(), DnsTimeoutMs);
	if (info.has_value() == false || info->error() != QHostInfo::NoError || info->hostName() == address.toString())
	{
		return {};
	}
	return info->hostName();
}



PkiEnrollmentService::PkiEnrollmentService(QObject* parent) :
	QObject(parent)
{
	m_thread.setObjectName(QStringLiteral("PkiEnrollmentService"));
}



PkiEnrollmentService::~PkiEnrollmentService()
{
	stop();
}



void PkiEnrollmentService::start()
{
	if (m_thread.isRunning())
	{
		return;
	}

	auto* worker = new PkiEnrollmentServiceWorker;
	worker->moveToThread(&m_thread);
	connect(&m_thread, &QThread::finished, worker, &QObject::deleteLater);
	connect(&m_thread, &QThread::started, worker, [worker]() {
		auto* timer = new QTimer(worker);
		QObject::connect(timer, &QTimer::timeout, worker, &PkiEnrollmentServiceWorker::check);
		timer->start(CheckIntervalMs);
		worker->check();
	});
	m_thread.start();
}



void PkiEnrollmentService::stop()
{
	if (m_thread.isRunning())
	{
		m_thread.quit();
		m_thread.wait();
	}
}



PkiEnrollmentServiceWorker::PkiEnrollmentServiceWorker(QObject* parent) :
	QObject(parent)
{
}



PkiEnrollmentServiceWorker::~PkiEnrollmentServiceWorker()
{
	m_server.reset();
}



void PkiEnrollmentServiceWorker::check()
{
	const auto isCaHost = PkiAuthority::isCaHost();
	if (isCaHost.has_value() == false)
	{
		// SecretStore unavailable for now: keep the current state
		return;
	}
	if (*isCaHost == false)
	{
		stopServer(QStringLiteral("this computer is not the CA host"));
		return;
	}

	// a configuration of its own: this thread must not share VeyonCore::config() with the main thread
	VeyonConfiguration configuration;
	const auto settings = PkiEnrollmentServicePrivate::settings(configuration);

	PkiAuthority authority;
	const auto credentials = loadCredentials(configuration, authority, settings.configuredRevokedSerials);
	if (credentials.has_value() == false)
	{
		return;
	}

	const auto port = configuration.tlsEnrollmentPort();
	if (port < 1 || port > 65535)
	{
		stopServer(QStringLiteral("invalid port %1").arg(port));
		return;
	}

	if (m_server && m_server->serverPort() != port)
	{
		stopServer(QStringLiteral("port changed"));
	}

	if (m_server == nullptr)
	{
		// the CA key is read only here, not with every check or request
		if (authority.checkCaKey() == false)
		{
			stopServer(QStringLiteral("the CA key is missing or doesn't match the CA certificate"));
			return;
		}
		auto server = std::make_unique<PkiEnrollmentServer>(m_resolver, settings);
		if (server->start(QHostAddress::Any, quint16(port), credentials->chain, credentials->key) == false)
		{
			return;
		}
		m_server = std::move(server);
		m_waitingReason.clear();
	}
	else
	{
		m_server->setSettings(settings);
		if (credentials->leafDer != m_leafDer)
		{
			vInfo() << "pki: host certificate of the enrollment server changed";
			m_server->setCredentials(credentials->chain, credentials->key);
		}
	}
	m_leafDer = credentials->leafDer;

	warnAboutNameBinding(authority, settings);
}



void PkiEnrollmentServiceWorker::warnAboutNameBinding(PkiAuthority& authority,
													  const PkiEnrollmentHandler::Settings& settings)
{
	// any device of the local network can answer mDNS and reverse DNS queries: with policy Auto it
	// gets a certificate for the name it claims (06-pki.md §7.2); logged once per change
	const auto state = authority.state();
	const auto insecure = state.has_value() && state->policy == PkiState::Policy::Auto &&
		(settings.nameBinding.allowMulticastDns || settings.nameBinding.allowReverseDns);
	if (insecure && m_nameBindingWarned == false)
	{
		vWarning() << "pki: policy Auto with mDNS or reverse DNS names (TLS/Enrollment/AllowMulticastDns, "
					  "TLS/Enrollment/AllowReverseDns): any device of the local network can claim names; use "
					  "policy Approve";
	}
	m_nameBindingWarned = insecure;
}



std::optional<PkiEnrollmentServiceWorker::Credentials> PkiEnrollmentServiceWorker::loadCredentials(
	const VeyonConfiguration& configuration, PkiAuthority& authority, const QStringList& configuredRevokedSerials)
{
	using Veyon::Crypto::Certificate;

	const auto now = QDateTime::currentDateTimeUtc();
	const auto caCertificate = authority.caCertificate();
	const auto encoded = TlsHostCredentials::load(configuration, now);
	const auto credentials = encoded.has_value() ? TlsHostCredentials::fromEncoded(*encoded, now) : std::nullopt;
	const auto chain = encoded.has_value() ? Certificate::chainFromPem(encoded->certificateChainPem) : std::nullopt;
	if (caCertificate.has_value() == false || credentials.has_value() == false || chain.has_value() == false ||
		chain->isEmpty())
	{
		stopServer(QStringLiteral("no usable host credentials"));
		return std::nullopt;
	}

	// a certificate of this CA, within its validity period, not revoked (Q3)
	const auto& leaf = chain->constFirst();
	if (leaf.isSignedBy(caCertificate->publicKey()) == false || leaf.isCa())
	{
		stopServer(QStringLiteral("the host certificate is not issued by this CA"));
		return std::nullopt;
	}
	if (now < leaf.notBefore() || now > leaf.notAfter())
	{
		stopServer(QStringLiteral("the host certificate is not valid now"));
		return std::nullopt;
	}

	const auto revoked = authority.effectiveRevokedSerials(configuredRevokedSerials);
	if (revoked.has_value() == false)
	{
		stopServer(QStringLiteral("can't read the issue log: %1").arg(authority.lastError()));
		return std::nullopt;
	}
	const auto serial = PkiIssueLog::normalizedSerial(leaf.serialNumberHex());
	for (const auto& revokedSerial : *revoked)
	{
		if (PkiIssueLog::normalizedSerial(revokedSerial) == serial)
		{
			stopServer(QStringLiteral("the host certificate is revoked"));
			return std::nullopt;
		}
	}

	return Credentials{credentials->certificateChain(), credentials->privateKey(), leaf.toDer()};
}



void PkiEnrollmentServiceWorker::stopServer(const QString& reason)
{
	if (m_server)
	{
		vInfo() << "pki: stopping the enrollment server:" << reason;
		m_server.reset();
		m_leafDer.clear();
	}
	else if (reason != m_waitingReason)
	{
		vInfo() << "pki: enrollment server not started:" << reason;
	}
	m_waitingReason = reason;
}
