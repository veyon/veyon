// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ObjectDirectoryManager.h"
#include "ObjectDirectoryPluginInterface.h"
#include "PluginManager.h"
#include "RemoteObjectDirectory.h"
#include "VeyonConfiguration.h"


ObjectDirectoryManager::ObjectDirectoryManager(QObject* parent) :
	QObject(parent),
	m_directoryPluginInterfaces(),
	m_configuredDirectory(nullptr)
{
	for (auto pluginObject : std::as_const(VeyonCore::pluginManager().pluginObjects()))
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto directoryPluginInterface = qobject_cast<ObjectDirectoryPluginInterface*>(pluginObject);

		if (pluginInterface && directoryPluginInterface)
		{
			m_directoryPluginInterfaces[pluginInterface] = directoryPluginInterface;
		}
	}
}



QMap<Plugin::Uid, QString> ObjectDirectoryManager::availableDirectories()
{
	QMap<Plugin::Uid, QString> items;

	for (auto it = m_directoryPluginInterfaces.constBegin(), end = m_directoryPluginInterfaces.constEnd(); it != end; ++it)
	{
		items[it.key()->uid()] = it.value()->directoryName();
	}

	return items;
}



ObjectDirectory* ObjectDirectoryManager::configuredDirectory()
{
	if (m_configuredDirectory == nullptr)
	{
		const auto plugin = directoryPlugin(VeyonCore::config().objectDirectoryPlugin());
		if (plugin == nullptr)
		{
			vCritical() << "no directory plugin available";
			return nullptr;
		}

		m_configuredDirectory = createDirectory(plugin, DirectoryBrokerClient::configuredPlacement(plugin->requiresSecrets()),
												&DirectoryBrokerClient::configuredClient, this);
	}

	return m_configuredDirectory;
}



ObjectDirectory* ObjectDirectoryManager::createDirectory(ObjectDirectoryPluginInterface* plugin,
														 DirectoryBrokerClient::Placement placement,
														 const BrokerClientProvider& brokerClientProvider,
														 QObject* parent)
{
	if (placement == DirectoryBrokerClient::Placement::Broker)
	{
		// the plugin's directory (and its credentials) is never instantiated in this process
		return new RemoteObjectDirectory(brokerClientProvider(), parent);
	}

	return plugin ? plugin->createObjectDirectory(parent) : nullptr;
}



ObjectDirectoryPluginInterface* ObjectDirectoryManager::directoryPlugin(Plugin::Uid uid) const
{
	for (auto it = m_directoryPluginInterfaces.constBegin(), end = m_directoryPluginInterfaces.constEnd(); it != end; ++it)
	{
		if (it.key()->uid() == uid)
		{
			return it.value();
		}
	}

	for (auto it = m_directoryPluginInterfaces.constBegin(), end = m_directoryPluginInterfaces.constEnd(); it != end; ++it)
	{
		if (it.key()->flags().testFlag(Plugin::ProvidesDefaultImplementation))
		{
			return it.value();
		}
	}

	return nullptr;
}



ObjectDirectory* ObjectDirectoryManager::createDirectory(Plugin::Uid uid, QObject* parent)
{
	for (auto it = m_directoryPluginInterfaces.constBegin(), end = m_directoryPluginInterfaces.constEnd(); it != end; ++it)
	{
		if (it.key()->uid() == uid)
		{
			auto directory = it.value()->createObjectDirectory(parent);
			if (directory)
			{
				return directory;
			}
		}
	}

	for (auto it = m_directoryPluginInterfaces.constBegin(), end = m_directoryPluginInterfaces.constEnd(); it != end; ++it)
	{
		if (it.key()->flags().testFlag(Plugin::ProvidesDefaultImplementation))
		{
			auto defaultDirectory = it.value()->createObjectDirectory(parent);
			if (defaultDirectory)
			{
				return defaultDirectory;
			}
		}
	}

	vCritical() << "no default plugin available! requested plugin:" << uid;
	return nullptr;
}
