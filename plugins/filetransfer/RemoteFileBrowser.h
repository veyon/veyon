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

class RemoteFileBrowser
{
public:
	static QString drivesRootToken();
	static bool hasControlCharacters(const QString& value);
	static QString resolveBrowsePath(const QString& requestedPath, const QString& homePath = {});
	static QString joinRemotePath(const QString& directoryPath, const QString& entryName);

	static bool listDirectory(const QString& requestedPath,
							  bool includeHidden,
							  QString& resolvedPath,
							  QString& parentPath,
							  QList<RemoteFileEntry>& entries,
							  QString& errorMessage,
							  const QString& homePath = {});

	static QByteArray serializeEntries(const QList<RemoteFileEntry>& entries);
	static bool deserializeEntries(const QByteArray& data, QList<RemoteFileEntry>& entries);
};
