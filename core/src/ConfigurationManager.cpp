// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtGlobal>

#ifdef Q_OS_MACOS
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>

#include "Configuration/JsonStore.h"
#endif

#include "Configuration/LocalStore.h"
#include "ConfigurationManager.h"
#include "Filesystem.h"
#include "PlatformCoreFunctions.h"
#include "PlatformNetworkFunctions.h"
#include "VeyonConfiguration.h"
#include "VeyonServiceControl.h"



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
#ifdef Q_OS_MACOS
	// the elevated command line tool has applied the configuration as root already; applying it again as
	// ordinary user could only fail (changing the autostart mode and the firewall configuration require root)
	if (m_appliedByElevatedSave)
	{
		return true;
	}

	// update Veyon Service configuration: "veyon-cli service register" creates the LaunchDaemon, so there is
	// nothing to configure before; setStartMode() succeeds without privileges if the mode does not change and
	// reports "requires root" otherwise
	VeyonServiceControl serviceControl;
	if (serviceControl.isServiceRegistered() &&
		serviceControl.setAutostart(m_configuration.autostartService()) == false)
	{
		m_errorString = tr("Could not modify the autostart property for the Veyon Service.");
		return false;
	}
#else
	// update Veyon Service configuration
	if (VeyonServiceControl().setAutostart(m_configuration.autostartService()) == false)
	{
		m_errorString = tr("Could not modify the autostart property for the Veyon Service.");
		return false;
	}
#endif

	auto& network = VeyonCore::platform().networkFunctions();

	if (network.configureFirewallException(VeyonCore::filesystem().serverFilePath(),
										   QStringLiteral("Veyon Server"),
										   m_configuration.isFirewallExceptionEnabled()) == false)
	{
		m_errorString = tr("Could not configure the firewall configuration for the Veyon Server.");
		return false;
	}

	if (network.configureFirewallException(VeyonCore::filesystem().workerFilePath(),
										   QStringLiteral("Veyon Worker"),
										   m_configuration.isFirewallExceptionEnabled()) == false)
	{
		m_errorString = tr("Could not configure the firewall configuration for the Veyon Worker.");
		return false;
	}

	if (VeyonCore::platform().coreFunctions().applyConfiguration() == false)
	{
		m_errorString = tr("Could not apply platform-specific configuration settings.");
		return false;
	}

	return true;
}



bool ConfigurationManager::saveConfiguration()
{
	// write global configuration
	Configuration::LocalStore localStore(Configuration::LocalStore::Scope::System);
	if (localStore.isWritable() == false)
	{
#ifdef Q_OS_MACOS
		// The system-wide configuration can be written by root only and the Configurator runs as ordinary user,
		// so have the command line tool import (and apply) the configuration through the administrator dialog.
		// The file is private to the user and removed afterwards.
		if (VeyonCore::component() == VeyonCore::Component::Configurator)
		{
			QTemporaryFile configurationFile;
			if (configurationFile.open())
			{
				configurationFile.close();
				Configuration::JsonStore(Configuration::Store::Scope::System, configurationFile.fileName())
					.flush(&m_configuration);

				// do not ask for administrator privileges for a file which could not be written completely
				QFile writtenFile(configurationFile.fileName());
				const auto writtenData = writtenFile.open(QFile::ReadOnly) ? writtenFile.readAll() : QByteArray{};
				const auto written = QJsonDocument::fromJson(writtenData);

				// the command line tool only imports a file with exactly this content, so the file can not be
				// exchanged after the administrator has agreed
				const auto writtenHash = QString::fromLatin1(
					QCryptographicHash::hash(writtenData, QCryptographicHash::Sha256).toHex());

				if (written.isObject() && written.object().isEmpty() == false &&
					VeyonCore::platform().coreFunctions().runProgramAsAdmin(
						VeyonCore::filesystem().resolveExecutable(QStringLiteral("veyon-cli")),
						{QStringLiteral("config"), QStringLiteral("import"), configurationFile.fileName(),
						 QStringLiteral("--replace"), writtenHash}))
				{
					m_appliedByElevatedSave = true;
					return true;
				}
			}
		}
#endif
		m_errorString = tr("Configuration is not writable. Please check your permissions!");
		return false;
	}

	localStore.flush(&m_configuration);
	return true;
}
