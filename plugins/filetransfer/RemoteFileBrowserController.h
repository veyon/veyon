// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QObject>
#include <QStringList>
#include <QUuid>

#include "ComputerControlInterface.h"
#include "RemoteFileBrowser.h"

class FileCollectController;
class FileTransferPlugin;

// clazy:excludeall=ctor-missing-parent-argument
class RemoteFileBrowserController : public QObject
{
	Q_OBJECT
public:
	explicit RemoteFileBrowserController(FileTransferPlugin* plugin, QObject* parent = nullptr);
	~RemoteFileBrowserController() override;

	void setInterfaces(const ComputerControlInterfaceList& computerControlInterfaces);
	const ComputerControlInterfaceList& interfaces() const
	{
		return m_interfaces;
	}

	void setActiveInterface(const ComputerControlInterface::Pointer& interface);
	ComputerControlInterface::Pointer activeInterface() const
	{
		return m_activeInterface;
	}

	QUuid sessionId() const
	{
		return m_sessionId;
	}

	const QString& currentPath() const
	{
		return m_currentPath;
	}

	const QString& parentPath() const
	{
		return m_parentPath;
	}

	bool includeHidden() const
	{
		return m_includeHidden;
	}

	void setIncludeHidden(bool includeHidden);

	const QList<RemoteFileEntry>& entries() const
	{
		return m_entries;
	}

	const QList<RemoteRootEntry>& roots() const
	{
		return m_roots;
	}

	bool canGoBack() const
	{
		return m_historyIndex > 0;
	}

	bool canGoForward() const
	{
		return m_historyIndex >= 0 && m_historyIndex < m_history.size() - 1;
	}

	FileCollectController* collectController() const
	{
		return m_collectController;
	}

	void queryRoots();
	void browseDirectory(const QString& path = {});
	void goBack();
	void goForward();
	void navigateUp();
	void refresh();
	void closeSession();

	void readFilePreview(const QString& remotePath, qint64 maxBytes = RemoteFileBrowser::DefaultMaxPreviewBytes);
	void deleteRemotePath(const QString& remotePath);

	void downloadFiles(const QStringList& fileNames, const QString& localDestinationDir);
	void downloadFilesFromDirectory(const QString& sourceDirectory,
									const QStringList& fileNames,
									const QString& localDestinationDir);
	void cancelDownload();
	bool isDownloading() const;

	void handleRootsReply(const ComputerControlInterface::Pointer& computerControlInterface,
						  const QUuid& sessionId,
						  const QByteArray& serializedRoots);

	void handleBrowseDirectoryReply(const ComputerControlInterface::Pointer& computerControlInterface,
									const QUuid& sessionId,
									const QUuid& requestId,
									bool success,
									const QString& resolvedPath,
									const QString& parentPath,
									const QByteArray& serializedEntries,
									int offset,
									int totalCount,
									bool isLastPage,
									const QString& errorMessage);

	void handleFilePreviewReply(const ComputerControlInterface::Pointer& computerControlInterface,
								const QUuid& sessionId,
								bool success,
								const QString& filePath,
								const QByteArray& data,
								qint64 totalSize,
								bool isTruncated,
								const QString& errorMessage);

	void handleDeletePathReply(const ComputerControlInterface::Pointer& computerControlInterface,
							   const QUuid& sessionId,
							   bool success,
							   const QString& remotePath,
							   const QString& errorMessage);

Q_SIGNALS:
	void rootsLoaded();
	void browsingStarted();
	void browsingProgress(int loadedCount, int totalCount);
	void directoryLoaded();
	void previewStarted(const QString& filePath);
	void filePreviewLoaded(const QString& filePath, const QByteArray& data, qint64 totalSize, bool isTruncated);
	void deleteFinished(const QString& remotePath);
	void errorOccurred(const QString& message);
	void downloadStarted();
	void downloadProgressChanged(int progress);
	void downloadFinished(int failedCount, bool cancelled);

private:
	enum class PendingNavigation
	{
		Normal,
		Back,
		Forward,
	};

	void startBrowseRequest(const QString& path, PendingNavigation navMode, int historyIndex);
	void resetPendingListing();

	FileTransferPlugin* m_plugin;
	FileCollectController* m_collectController = nullptr;
	ComputerControlInterfaceList m_interfaces;
	ComputerControlInterface::Pointer m_activeInterface;
	QUuid m_sessionId = QUuid::createUuid();
	QString m_currentPath;
	QString m_parentPath;
	bool m_includeHidden = false;
	QList<RemoteRootEntry> m_roots;
	QList<RemoteFileEntry> m_entries;

	QStringList m_history;
	int m_historyIndex = -1;
	PendingNavigation m_pendingNavigation = PendingNavigation::Normal;
	int m_pendingHistoryIndex = -1;

	QUuid m_pendingRequestId;
	QString m_pendingResolvedPath;
	QString m_pendingParentPath;
	int m_pendingOffset = 0;
	QList<RemoteFileEntry> m_pendingEntries;
};
