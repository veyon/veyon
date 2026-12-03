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
	m_roots.clear();
	m_entries.clear();
	m_history.clear();
	m_historyIndex = -1;
	resetPendingListing();
	queryRoots();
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



void RemoteFileBrowserController::queryRoots()
{
	if (m_activeInterface.isNull() || m_activeInterface->state() != ComputerControlInterface::State::Connected)
	{
		return;
	}

	m_plugin->sendQueryBrowseRootsMessage(m_sessionId, m_activeInterface);
}



void RemoteFileBrowserController::browseDirectory(const QString& path)
{
	startBrowseRequest(path, PendingNavigation::Normal, -1);
}



void RemoteFileBrowserController::goBack()
{
	if (canGoBack() == false)
	{
		return;
	}

	const int targetIndex = m_historyIndex - 1;
	startBrowseRequest(m_history.at(targetIndex), PendingNavigation::Back, targetIndex);
}



void RemoteFileBrowserController::goForward()
{
	if (canGoForward() == false)
	{
		return;
	}

	const int targetIndex = m_historyIndex + 1;
	startBrowseRequest(m_history.at(targetIndex), PendingNavigation::Forward, targetIndex);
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



void RemoteFileBrowserController::readFilePreview(const QString& remotePath, qint64 maxBytes)
{
	if (m_activeInterface.isNull() || m_activeInterface->state() != ComputerControlInterface::State::Connected)
	{
		Q_EMIT errorOccurred(tr("No connected computer selected."));
		return;
	}

	if (remotePath.isEmpty())
	{
		return;
	}

	Q_EMIT previewStarted(remotePath);
	m_plugin->sendReadBrowseFileMessage(m_sessionId, m_activeInterface, remotePath, maxBytes);
}



void RemoteFileBrowserController::deleteRemotePath(const QString& remotePath)
{
	if (m_activeInterface.isNull() || m_activeInterface->state() != ComputerControlInterface::State::Connected)
	{
		Q_EMIT errorOccurred(tr("No connected computer selected."));
		return;
	}

	if (remotePath.isEmpty())
	{
		return;
	}

	m_plugin->sendDeleteRemotePathMessage(m_sessionId, m_activeInterface, remotePath);
}



void RemoteFileBrowserController::downloadFiles(const QStringList& fileNames, const QString& localDestinationDir)
{
	downloadFilesFromDirectory(m_currentPath, fileNames, localDestinationDir);
}



void RemoteFileBrowserController::downloadFilesFromDirectory(const QString& sourceDirectory,
															 const QStringList& fileNames,
															 const QString& localDestinationDir)
{
	if (m_activeInterface.isNull() || sourceDirectory.isEmpty() || fileNames.isEmpty() || localDestinationDir.isEmpty())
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
	m_collectController->setCollectSourceDirectory(sourceDirectory);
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



void RemoteFileBrowserController::handleRootsReply(const ComputerControlInterface::Pointer& computerControlInterface,
												   const QUuid& sessionId,
												   const QByteArray& serializedRoots)
{
	if (computerControlInterface != m_activeInterface || sessionId != m_sessionId)
	{
		return;
	}

	QList<RemoteRootEntry> roots;
	if (RemoteFileBrowser::deserializeRoots(serializedRoots, roots))
	{
		m_roots = roots;
		Q_EMIT rootsLoaded();
	}
}



void RemoteFileBrowserController::handleBrowseDirectoryReply(const ComputerControlInterface::Pointer& computerControlInterface,
															 const QUuid& sessionId,
															 const QUuid& requestId,
															 bool success,
															 const QString& resolvedPath,
															 const QString& parentPath,
															 const QByteArray& serializedEntries,
															 int offset,
															 int totalCount,
															 bool isLastPage,
															 const QString& errorMessage)
{
	if (computerControlInterface != m_activeInterface || sessionId != m_sessionId)
	{
		return;
	}

	if (requestId.isNull() == false && requestId != m_pendingRequestId)
	{
		return;
	}

	if (success == false)
	{
		resetPendingListing();
		Q_EMIT errorOccurred(errorMessage.isEmpty() ? tr("Failed to list remote directory.") : errorMessage);
		return;
	}

	if (offset != m_pendingOffset)
	{
		return;
	}

	QList<RemoteFileEntry> pageEntries;
	if (RemoteFileBrowser::deserializeEntries(serializedEntries, pageEntries) == false)
	{
		resetPendingListing();
		Q_EMIT errorOccurred(tr("Received invalid directory listing from client."));
		return;
	}

	if (offset == 0)
	{
		m_pendingResolvedPath = resolvedPath;
		m_pendingParentPath = parentPath;
	}

	m_pendingEntries.append(pageEntries);

	if (isLastPage == false && pageEntries.isEmpty() == false)
	{
		m_pendingOffset = m_pendingEntries.size();
		Q_EMIT browsingProgress(m_pendingOffset, totalCount);
		m_plugin->sendBrowseDirectoryMessage(m_sessionId, m_activeInterface,
											 m_pendingResolvedPath.isEmpty() ? resolvedPath : m_pendingResolvedPath,
											 m_includeHidden, m_pendingOffset, m_pendingRequestId);
		return;
	}

	const QString finalPath = m_pendingResolvedPath.isEmpty() ? resolvedPath : m_pendingResolvedPath;
	const QString finalParent = m_pendingParentPath.isEmpty() ? parentPath : m_pendingParentPath;

	if ((m_pendingNavigation == PendingNavigation::Back || m_pendingNavigation == PendingNavigation::Forward) &&
		m_pendingHistoryIndex >= 0 && m_pendingHistoryIndex < m_history.size())
	{
		m_historyIndex = m_pendingHistoryIndex;
		m_history[m_historyIndex] = finalPath;
	}
	else if (m_historyIndex < 0 || (m_historyIndex < m_history.size() && m_history.at(m_historyIndex) != finalPath))
	{
		while (m_history.size() > m_historyIndex + 1)
		{
			m_history.removeLast();
		}
		m_history.append(finalPath);
		m_historyIndex = m_history.size() - 1;
	}

	m_currentPath = finalPath;
	m_parentPath = finalParent;
	m_entries = std::move(m_pendingEntries);
	resetPendingListing();
	Q_EMIT directoryLoaded();
}



void RemoteFileBrowserController::handleFilePreviewReply(const ComputerControlInterface::Pointer& computerControlInterface,
														 const QUuid& sessionId,
														 bool success,
														 const QString& filePath,
														 const QByteArray& data,
														 qint64 totalSize,
														 bool isTruncated,
														 const QString& errorMessage)
{
	if (computerControlInterface != m_activeInterface || sessionId != m_sessionId)
	{
		return;
	}

	if (success == false)
	{
		Q_EMIT errorOccurred(errorMessage.isEmpty() ? tr("Failed to read remote file.") : errorMessage);
		return;
	}

	Q_EMIT filePreviewLoaded(filePath, data, totalSize, isTruncated);
}



void RemoteFileBrowserController::handleDeletePathReply(const ComputerControlInterface::Pointer& computerControlInterface,
														const QUuid& sessionId,
														bool success,
														const QString& remotePath,
														const QString& errorMessage)
{
	if (computerControlInterface != m_activeInterface || sessionId != m_sessionId)
	{
		return;
	}

	if (success == false)
	{
		Q_EMIT errorOccurred(errorMessage.isEmpty() ? tr("Failed to delete remote path.") : errorMessage);
		return;
	}

	Q_EMIT deleteFinished(remotePath);
	refresh();
}



void RemoteFileBrowserController::startBrowseRequest(const QString& path, PendingNavigation navMode, int historyIndex)
{
	if (m_activeInterface.isNull() || m_activeInterface->state() != ComputerControlInterface::State::Connected)
	{
		Q_EMIT errorOccurred(tr("No connected computer selected."));
		return;
	}

	m_pendingNavigation = navMode;
	m_pendingHistoryIndex = historyIndex;
	m_pendingRequestId = QUuid::createUuid();
	m_pendingResolvedPath.clear();
	m_pendingParentPath.clear();
	m_pendingOffset = 0;
	m_pendingEntries.clear();

	Q_EMIT browsingStarted();
	m_plugin->sendBrowseDirectoryMessage(m_sessionId, m_activeInterface, path, m_includeHidden, 0, m_pendingRequestId);
}



void RemoteFileBrowserController::resetPendingListing()
{
	m_pendingNavigation = PendingNavigation::Normal;
	m_pendingHistoryIndex = -1;
	m_pendingRequestId = QUuid();
	m_pendingResolvedPath.clear();
	m_pendingParentPath.clear();
	m_pendingOffset = 0;
	m_pendingEntries.clear();
}
