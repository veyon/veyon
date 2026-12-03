// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QList>
#include <QString>

struct RemoteFileEntry
{
	QString name;
	qint64 size = 0;
	bool isDir = false;
	QDateTime modified;

	bool operator==(const RemoteFileEntry& other) const
	{
		return name == other.name &&
			size == other.size &&
			isDir == other.isDir &&
			modified == other.modified;
	}
};

struct RemoteRootEntry
{
	QString name;
	QString path;
	QString type;

	bool operator==(const RemoteRootEntry& other) const
	{
		return name == other.name &&
			path == other.path &&
			type == other.type;
	}
};

class RemoteFileBrowser
{
public:
	static constexpr int DefaultEntriesPerPage = 500;
	static constexpr qint64 DefaultMaxPreviewBytes = 2 * 1024 * 1024;
	static constexpr qint64 MaxSafePreviewBytes = 15 * 1024 * 1024;

	static QString drivesRootToken();
	static bool hasControlCharacters(const QString& value);
	static QString resolveBrowsePath(const QString& requestedPath, const QString& homePath = {});
	static QString joinRemotePath(const QString& directoryPath, const QString& entryName);
	static QString remoteFileName(const QString& remotePath);
	static QString remoteParentDirectory(const QString& remotePath);

	static QList<RemoteRootEntry> queryRoots(const QString& homePath = {});
	static QByteArray serializeRoots(const QList<RemoteRootEntry>& roots);
	static bool deserializeRoots(const QByteArray& data, QList<RemoteRootEntry>& roots);

	static bool listDirectory(const QString& requestedPath,
							  bool includeHidden,
							  QString& resolvedPath,
							  QString& parentPath,
							  QList<RemoteFileEntry>& entries,
							  QString& errorMessage,
							  const QString& homePath = {});

	static QByteArray serializeEntries(const QList<RemoteFileEntry>& entries);
	static QByteArray serializeEntriesPage(const QList<RemoteFileEntry>& entries,
										   int offset,
										   int maxEntries,
										   int& nextOffset,
										   bool& isLastPage);
	static bool deserializeEntries(const QByteArray& data, QList<RemoteFileEntry>& entries);

	static bool readFilePreview(const QString& requestedPath,
								qint64 maxBytes,
								QString& resolvedPath,
								QByteArray& data,
								qint64& totalSize,
								bool& isTruncated,
								QString& errorMessage,
								const QString& homePath = {});

	static bool deletePath(const QString& requestedPath,
						   QString& errorMessage,
						   const QString& homePath = {});
};
