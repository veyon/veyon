// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "DirectoryBrokerClient.h"
#include "Plugin.h"
#include "VeyonCore.h"

class ObjectDirectory;
class ObjectDirectoryPluginInterface;
class PluginInterface;

class VEYON_CORE_EXPORT ObjectDirectoryManager : public QObject
{
	Q_OBJECT
public:
	explicit ObjectDirectoryManager(QObject* parent = nullptr);

	QMap<Plugin::Uid, QString> availableDirectories();

	// always in this process (e.g. for the directory broker service)
	ObjectDirectory* createDirectory(Plugin::Uid uid, QObject* parent);

	// in this process or broker-backed, depending on DirectoryBroker/Mode and the component
	// (04-directory-broker.md §2)
	ObjectDirectory* configuredDirectory();

	using BrokerClientProvider = std::function<std::shared_ptr<DirectoryBrokerClient>()>;
	static ObjectDirectory* createDirectory(ObjectDirectoryPluginInterface* plugin,
											DirectoryBrokerClient::Placement placement,
											const BrokerClientProvider& brokerClientProvider,
											QObject* parent);

private:
	ObjectDirectoryPluginInterface* directoryPlugin(Plugin::Uid uid) const;

	QMap<PluginInterface*, ObjectDirectoryPluginInterface*> m_directoryPluginInterfaces{};
	ObjectDirectory* m_configuredDirectory{nullptr};
};
