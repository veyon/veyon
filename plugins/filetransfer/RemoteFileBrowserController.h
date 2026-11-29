// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QObject>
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

	FileCollectController* collectController() const
	{
		return m_collectController;
	}

	void browseDirectory(const QString& path = {});
	void navigateUp();
	void refresh();
	void closeSession();

	void downloadFiles(const QStringList& fileNames, const QString& localDestinationDir);
	void cancelDownload();
	bool isDownloading() const;

	void handleBrowseDirectoryReply(const ComputerControlInterface::Pointer& computerControlInterface,
									const QUuid& sessionId,
									bool success,
									const QString& resolvedPath,
									const QString& parentPath,
									const QByteArray& serializedEntries,
									const QString& errorMessage);

Q_SIGNALS:
	void browsingStarted();
	void directoryLoaded();
	void errorOccurred(const QString& message);
	void downloadStarted();
	void downloadProgressChanged(int progress);
	void downloadFinished(int failedCount, bool cancelled);

private:
	FileTransferPlugin* m_plugin;
	FileCollectController* m_collectController = nullptr;
	ComputerControlInterfaceList m_interfaces;
	ComputerControlInterface::Pointer m_activeInterface;
	QUuid m_sessionId = QUuid::createUuid();
	QString m_currentPath;
	QString m_parentPath;
	bool m_includeHidden = false;
	QList<RemoteFileEntry> m_entries;
};
