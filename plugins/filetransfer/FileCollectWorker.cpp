// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFileInfo>

#include "FileCollectWorker.h"
#include "FileTransferPlugin.h"
#include "Filesystem.h"


static QStringList listFilesInDirectory(const QString& dirPath, const QList<QRegularExpression>& excludeRegExes, bool recursive = false)
{
	QStringList fileList;
	QDir dir(dirPath);

	if (!dir.exists())
		return fileList;

	const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	fileList.reserve(entries.size());

	for (const QFileInfo& fi : entries)
	{
		if (fi.isReadable() == false)
		{
			vDebug() << "skipping non-readable file" << fi.fileName();
			continue;
		}

		bool exclude = false;
		for (const auto& excludeRegEx : excludeRegExes)
		{
			if (excludeRegEx.match(fi.fileName()).hasMatch())
			{
				vDebug() << "excluding" << fi.fileName() << "as it matches" << excludeRegEx;
				exclude = true;
				break;
			}
		}

		if (exclude == false)
		{
			fileList.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
		}
	}

	if (recursive)
	{
		const QFileInfoList subdirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
		for (const QFileInfo& subdirInfo : subdirs)
		{
			fileList.append(listFilesInDirectory(subdirInfo.absoluteFilePath(), excludeRegExes, true));
		}
	}

	return fileList;
}



FileCollectWorker::FileCollectWorker(FileTransferPlugin* plugin,
									 const QString& sourceDirectory,
									 const QString& filePattern,
									 bool collectRecursively,
									 const QStringList& explicitFiles) :
	QObject(plugin),
	m_configuration(plugin->configuration()),
	m_sourceDirectory(sourceDirectory.isEmpty() ?
						  VeyonCore::filesystem().expandPath(m_configuration.filesToCollectSourceDirectory()) :
						  (QDir::isAbsolutePath(sourceDirectory) ?
							   sourceDirectory :
							   QDir::toNativeSeparators(QDir::homePath() + QLatin1Char('/') + sourceDirectory))),
	m_filePattern(filePattern),
	m_collectRecursively(collectRecursively || m_configuration.collectFilesRecursively()),
	m_explicitFiles(explicitFiles)
{
	if (m_sourceDirectory.endsWith(QDir::separator()) == false)
	{
		m_sourceDirectory.append(QDir::separator());
	}

	initFiles();
}



FileCollectWorker::~FileCollectWorker()
{
}



QPair<FileCollectWorker::TransferState, QString> FileCollectWorker::startNextTransfer()
{
	const auto newFileIndex = m_currentFileIndex + 1;

	if (newFileIndex >= m_files.count())
	{
		m_currentTransferId = FileCollection::TransferId{};
		return {TransferState::AllFinished, {}};
	}

	m_currentTransferId = QUuid::createUuid();
	m_currentFile.close();
	m_currentFile.setFileName(m_sourceDirectory + std::as_const(m_files)[newFileIndex]);
	if (m_currentFile.open(QFile::ReadOnly))
	{
		m_currentFileIndex = newFileIndex;
		return {TransferState::Started, m_currentFile.fileName()};
	}

	return {TransferState::WaitingForLockedFile, m_currentFile.fileName()};
}



void FileCollectWorker::skipToNextFile()
{
	m_currentFileIndex++;
}



void FileCollectWorker::cancelCurrentTransfer()
{
	m_currentFile.close();
	m_currentTransferId = FileCollection::TransferId{};
}



QByteArray FileCollectWorker::readNextChunk()
{
	return m_currentFile.read(ChunkSize);
}



bool FileCollectWorker::currentFileAtEnd() const
{
	return m_currentFile.atEnd();
}



void FileCollectWorker::initFiles()
{
	if (m_explicitFiles.isEmpty() == false)
	{
		m_files.clear();
		for (const auto& fileName : std::as_const(m_explicitFiles))
		{
			if (Filesystem::isSafePathComponent(fileName) == false)
			{
				vWarning() << "rejecting unsafe explicit file name" << fileName;
				continue;
			}
			const QFileInfo fi(m_sourceDirectory + fileName);
			if (fi.exists() && fi.isFile() && fi.isReadable())
			{
				m_files.append(fileName);
			}
		}
		return;
	}

	m_files = listFilesInDirectory(m_sourceDirectory, excludeRegExes(), m_collectRecursively);

	m_files = filterFilesByPattern(m_files, m_filePattern);

	for (auto it = m_files.begin(); it != m_files.end();) // clazy:exclude=detaching-member
	{
#ifdef Q_OS_WIN
		const auto caseSensitivity = Qt::CaseInsensitive;
#else
		const auto caseSensitivity = Qt::CaseSensitive;
#endif
		if (it->startsWith(m_sourceDirectory, caseSensitivity))
		{
			*it = it->mid(m_sourceDirectory.size());
			++it;
		}
		else
		{
			it = m_files.erase(it);
		}
	}

	// move files which currently can't be opened (i.e. locked files) to the end so that
	// all readable files are collected first
	std::stable_partition(m_files.begin(), m_files.end(), [&](const QString& fileName) {
		return QFile(m_sourceDirectory + fileName).open(QFile::ReadOnly);
	});
}



QList<QRegularExpression> FileCollectWorker::excludeRegExes() const
{
	const auto excludePatterns = m_configuration.filesToExcludeFromCollecting().replace(u';', u' ').replace(u',', u' ').split(u' ', Qt::SkipEmptyParts);

	QList<QRegularExpression> regExes;
	std::transform(excludePatterns.begin(), excludePatterns.end(),
				   std::back_inserter(regExes),
				   [](const QString& pattern) {
		return QRegularExpression(QString(pattern).replace(u'*', QStringLiteral(".*")),
								  QRegularExpression::CaseInsensitiveOption);
	});

	return regExes;
}



QStringList FileCollectWorker::filterFilesByPattern(const QStringList& files, const QString& pattern) const
{
	if (pattern.isEmpty())
	{
		return files;
	}

	auto patternStr = pattern;
	const auto globPatterns = patternStr.replace(u';', u' ')
								  .replace(u',', u' ')
								  .split(u' ', Qt::SkipEmptyParts);
	if (globPatterns.isEmpty())
	{
		return files;
	}

	QList<QRegularExpression> regExes;
	std::transform(globPatterns.begin(), globPatterns.end(),
				   std::back_inserter(regExes),
				   [](const QString& glob) {
		return QRegularExpression(QString(glob).replace(u'*', QStringLiteral(".*")),
								  QRegularExpression::CaseInsensitiveOption);
	});

	QStringList filtered;
	filtered.reserve(files.size());

	for (const auto& file : files)
	{
		const auto fileName = QFileInfo(file).fileName();
		bool matched = false;
		for (const auto& re : regExes)
		{
			if (re.match(fileName).hasMatch())
			{
				matched = true;
				break;
			}
		}
		if (matched)
		{
			filtered.append(file);
		}
	}

	return filtered;
}
