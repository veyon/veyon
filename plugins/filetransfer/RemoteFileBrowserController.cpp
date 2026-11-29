// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "FileCollectController.h"
#include "FileTransferPlugin.h"
#include "RemoteFileBrowserController.h"

RemoteFileBrowserController::RemoteFileBrowserController(FileTransferPlugin* plugin, QObject* parent) :
	QObject(parent),
	m_plugin(plugin)
{
}



RemoteFileBrowserController::~RemoteFileBrowserController()
{
	closeSession();
	if (m_collectController)
	{
		m_collectController->stop();
		m_collectController->deleteLater();
		m_collectController = nullptr;
	}
}



void RemoteFileBrowserController::setInterfaces(const ComputerControlInterfaceList& computerControlInterfaces)
{
	m_interfaces.clear();
	for (const auto& controlInterface : computerControlInterfaces)
	{
		if (controlInterface && controlInterface->state() == ComputerControlInterface::State::Connected)
		{
			m_interfaces.append(controlInterface);
		}
	}

	if (m_interfaces.contains(m_activeInterface) == false)
	{
		m_activeInterface = m_interfaces.isEmpty() ? ComputerControlInterface::Pointer{} : m_interfaces.first();
	}
}



void RemoteFileBrowserController::setActiveInterface(const ComputerControlInterface::Pointer& interface)
{
	if (m_activeInterface == interface)
	{
		return;
	}

	closeSession();
	m_activeInterface = interface;
	m_sessionId = QUuid::createUuid();
	m_currentPath.clear();
	m_parentPath.clear();
	m_entries.clear();
	browseDirectory({});
}



void RemoteFileBrowserController::setIncludeHidden(bool includeHidden)
{
	if (m_includeHidden != includeHidden)
	{
		m_includeHidden = includeHidden;
		refresh();
	}
}



void RemoteFileBrowserController::browseDirectory(const QString& path)
{
	if (m_activeInterface.isNull() || m_activeInterface->state() != ComputerControlInterface::State::Connected)
	{
		Q_EMIT errorOccurred(tr("No connected computer selected."));
		return;
	}

	Q_EMIT browsingStarted();
	m_plugin->sendBrowseDirectoryMessage(m_sessionId, m_activeInterface, path, m_includeHidden);
}



void RemoteFileBrowserController::navigateUp()
{
	if (m_parentPath.isEmpty() == false)
	{
		browseDirectory(m_parentPath);
	}
}



void RemoteFileBrowserController::refresh()
{
	browseDirectory(m_currentPath);
}



void RemoteFileBrowserController::closeSession()
{
	if (m_activeInterface && m_activeInterface->state() == ComputerControlInterface::State::Connected)
	{
		m_plugin->sendCloseFileBrowserMessage(m_sessionId, m_activeInterface);
	}
}



void RemoteFileBrowserController::downloadFiles(const QStringList& fileNames, const QString& localDestinationDir)
{
	if (m_activeInterface.isNull() || fileNames.isEmpty() || localDestinationDir.isEmpty())
	{
		return;
	}

	if (isDownloading())
	{
		return;
	}

	if (m_collectController)
	{
		m_collectController->deleteLater();
		m_collectController = nullptr;
	}

	m_collectController = new FileCollectController(m_plugin);
	m_collectController->setInterfaces({m_activeInterface});
	m_collectController->setCollectionDirectory(FileCollectController::CollectionDirectory::DestinationDirectory);
	m_collectController->setGroupingMode(FileCollectController::CollectedFilesGroupingMode::None);
	m_collectController->setDestinationDirectory(localDestinationDir);
	m_collectController->setCollectSourceDirectory(m_currentPath);
	m_collectController->setSubfolderHandling(FileCollectController::SubfolderHandling::NonRecursive);
	m_collectController->setSelectedFiles(fileNames);

	connect(m_collectController, &FileCollectController::overallProgressChanged, this, [this]() {
		if (m_collectController)
		{
			Q_EMIT downloadProgressChanged(m_collectController->overallProgress());
		}
	});

	connect(m_collectController, &FileCollectController::finished, this, [this]() {
		int failedCount = 0;
		bool cancelled = false;
		if (m_collectController)
		{
			for (const auto& collection : m_collectController->collections())
			{
				failedCount += collection.notCollectedFilesCount();
				cancelled |= collection.isCancelled();
			}
		}
		Q_EMIT downloadFinished(failedCount, cancelled);
	});

	Q_EMIT downloadStarted();
	m_collectController->start();
}



void RemoteFileBrowserController::cancelDownload()
{
	if (m_collectController && m_collectController->isRunning())
	{
		m_collectController->stop();
	}
}



bool RemoteFileBrowserController::isDownloading() const
{
	return m_collectController && m_collectController->isRunning();
}



void RemoteFileBrowserController::handleBrowseDirectoryReply(const ComputerControlInterface::Pointer& computerControlInterface,
															 const QUuid& sessionId,
															 bool success,
															 const QString& resolvedPath,
															 const QString& parentPath,
															 const QByteArray& serializedEntries,
															 const QString& errorMessage)
{
	if (computerControlInterface != m_activeInterface || sessionId != m_sessionId)
	{
		return;
	}

	if (success == false)
	{
		Q_EMIT errorOccurred(errorMessage.isEmpty() ? tr("Failed to list remote directory.") : errorMessage);
		return;
	}

	QList<RemoteFileEntry> entries;
	if (RemoteFileBrowser::deserializeEntries(serializedEntries, entries) == false)
	{
		Q_EMIT errorOccurred(tr("Received invalid directory listing from client."));
		return;
	}

	m_currentPath = resolvedPath;
	m_parentPath = parentPath;
	m_entries = entries;
	Q_EMIT directoryLoaded();
}
