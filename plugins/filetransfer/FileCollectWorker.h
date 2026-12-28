// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QRegularExpression>

#include "FileCollection.h"

class FileTransferConfiguration;
class FileTransferPlugin;

// clazy:excludeall=ctor-missing-parent-argument
class FileCollectWorker : public QObject
{
	Q_OBJECT
public:
	enum class TransferState {
		Started,
		WaitingForLockedFile,
		AllFinished
	};

	explicit FileCollectWorker(FileTransferPlugin* plugin,
							   const QString& sourceDirectory = {},
							   const QString& filePattern = {},
							   bool collectRecursively = false);
	~FileCollectWorker() override;

	FileCollection::TransferId currentTransferId() const
	{
		return m_currentTransferId;
	}

	QString currentFileName() const
	{
		return m_files.value(m_currentFileIndex);
	}

	qint64 currentFileSize() const
	{
		return m_currentFile.size();
	}

	const QStringList& files() const
	{
		return m_files;
	}

	QPair<TransferState, QString> startNextTransfer();
	void skipToNextFile();
	void cancelCurrentTransfer();

	QByteArray readNextChunk();
	bool currentFileAtEnd() const;

	// File name patterns separated by ';', ',' or spaces. A pattern stands for whole file names, without
	// regard to case; '*' (any characters) and '?' (one character) are its only wildcards.
	// "*.*" stands for all files.
	static QList<QRegularExpression> fileNamePatterns(const QString& patterns);
	static bool matchesAnyPattern(const QString& fileName, const QList<QRegularExpression>& patterns);
	// the files whose names match one of the patterns; all files without a pattern, none if patterns
	// are given but none of them can be used
	static QStringList filterFilesByPattern(const QStringList& files, const QString& pattern);

	// the readable files of a directory (native absolute paths) whose names match none of the patterns,
	// with the files of its subdirectories if requested; every directory is listed once, whatever
	// links lead to it
	static QStringList listFiles(const QString& directory, const QList<QRegularExpression>& excludePatterns, bool recursive);

private:
	void initFiles();
	static QStringList splitPatterns(const QString& patterns);

	static constexpr int ChunkSize = 256 * 1024;

	const FileTransferConfiguration& m_configuration;
	QString m_sourceDirectory;
	QString m_filePattern;
	bool m_collectRecursively;

	QStringList m_files;
	int m_currentFileIndex = -1;
	FileCollection::TransferId m_currentTransferId;
	QFile m_currentFile;
};
