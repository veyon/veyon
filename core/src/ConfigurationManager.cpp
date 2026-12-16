// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Configuration/LocalStore.h"
#include "ConfigurationManager.h"
#include "DirectoryBrokerClient.h"
#include "Paths.h"
#include "VeyonConfiguration.h"
#include "VeyonServiceController.h"
#include "pki/TlsConfiguration.h"
#include "platform/CoreFunctions.h"
#include "platform/NetworkFunctions.h"
#include "platform/Platform.h"



ConfigurationManager::ConfigurationManager(QObject* parent) :
	QObject(parent),
	m_configuration(VeyonCore::config())
{
}



bool ConfigurationManager::clearConfiguration()
{
	Configuration::LocalStore(Configuration::LocalStore::Scope::System).clear();

	return true;
}



bool ConfigurationManager::applyConfiguration()
{
	// update Veyon Service configuration
	if (VeyonServiceController().setAutostart(m_configuration.autostartService()) == false)
	{
		m_errorString = tr("Could not modify the autostart property for the Veyon Service.");
		return false;
	}

	auto& network = VeyonCore::platform().networkFunctions();

	if (network.configureFirewallException(VeyonCore::paths().serverFilePath(),
										   QStringLiteral("Veyon Server"),
										   m_configuration.isFirewallExceptionEnabled()) == false)
	{
		m_errorString = tr("Could not configure the firewall configuration for the Veyon Server.");
		return false;
	}

	if (network.configureFirewallException(VeyonCore::paths().workerFilePath(),
										   QStringLiteral("Veyon Worker"),
										   m_configuration.isFirewallExceptionEnabled()) == false)
	{
		m_errorString = tr("Could not configure the firewall configuration for the Veyon Worker.");
		return false;
	}

	// the enrollment server of veyon-service listens on the CA host only (TLS/Enrollment/Port);
	// unknown CA host state (no SecretStore access) leaves the exception unchanged
	const auto caHost = TlsConfiguration::isCaHost();
	if (caHost.has_value() &&
		network.configureFirewallException(VeyonServiceController::filePath(), QStringLiteral("Veyon Service"),
										   m_configuration.isFirewallExceptionEnabled() && *caHost &&
											   TlsConfiguration::hasEnrollmentServer()) == false)
	{
		m_errorString = tr("Could not configure the firewall configuration for the Veyon Service.");
		return false;
	}

	if (VeyonCore::platform().coreFunctions().applyConfiguration() == false)
	{
		m_errorString = tr("Could not apply platform-specific configuration settings.");
		return false;
	}

	return true;
}



QString ConfigurationManager::validateConfiguration(const VeyonConfiguration& configuration)
{
	// 04-directory-broker.md §3a: a central broker needs verified TLS connections between the
	// services, which are not available yet
	if (DirectoryBrokerClient::isLocalHost(configuration.directoryBrokerHost()) == false)
	{
		return tr("A central directory broker (DirectoryBroker/Host \"%1\") is not supported by this version. "
				  "Please use localhost.")
			.arg(configuration.directoryBrokerHost());
	}

	return {};
}



bool ConfigurationManager::saveConfiguration()
{
	const auto validationError = validateConfiguration(m_configuration);
	if (validationError.isEmpty() == false)
	{
		m_errorString = validationError;
		return false;
	}

	// write global configuration
	Configuration::LocalStore localStore(Configuration::LocalStore::Scope::System);
	if (localStore.isWritable() == false)
	{
		m_errorString = tr("Configuration is not writable. Please check your permissions!");
		return false;
	}

	localStore.flush(&m_configuration);
	return true;
}
