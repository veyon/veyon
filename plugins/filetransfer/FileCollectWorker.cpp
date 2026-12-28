// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include "FileCollectWorker.h"
#include "FileTransferPlugin.h"
#include "Paths.h"


static QStringList listFilesInDirectory(const QString& dirPath, const QList<QRegularExpression>& excludeRegExes, bool recursive,
										QSet<QString>& visitedDirectories)
{
	QStringList fileList;
	QDir dir(dirPath);

	if (!dir.exists())
		return fileList;

	// links may lead back into the tree or several times to the same directory
	const auto canonicalPath = dir.canonicalPath();
	if (canonicalPath.isEmpty() || visitedDirectories.contains(canonicalPath))
	{
		vDebug() << "skipping directory listed before" << dirPath;
		return fileList;
	}
	visitedDirectories.insert(canonicalPath);

	const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	fileList.reserve(entries.size());

	for (const QFileInfo& fi : entries)
	{
		if (fi.isReadable() == false)
		{
			vDebug() << "skipping non-readable file" << fi.fileName();
			continue;
		}

		if (FileCollectWorker::matchesAnyPattern(fi.fileName(), excludeRegExes))
		{
			vDebug() << "excluding" << fi.fileName();
		}
		else
		{
			fileList.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
		}
	}

	if (recursive)
	{
		const QFileInfoList subdirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
		for (const QFileInfo& subdirInfo : subdirs)
		{
			fileList.append(listFilesInDirectory(subdirInfo.absoluteFilePath(), excludeRegExes, true, visitedDirectories));
		}
	}

	return fileList;
}



FileCollectWorker::FileCollectWorker(FileTransferPlugin* plugin,
									 const QString& sourceDirectory,
									 const QString& filePattern,
									 bool collectRecursively) :
	QObject(plugin),
	m_configuration(plugin->configuration()),
	m_sourceDirectory(sourceDirectory.isEmpty() ?
						  VeyonCore::paths().expandPath(m_configuration.filesToCollectSourceDirectory()) :
						  (QDir::isAbsolutePath(sourceDirectory) ?
							   sourceDirectory :
							   QDir::toNativeSeparators(QDir::homePath() + QLatin1Char('/') + sourceDirectory))),
	m_filePattern(filePattern),
	m_collectRecursively(collectRecursively)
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
	m_files = listFiles(m_sourceDirectory, fileNamePatterns(m_configuration.filesToExcludeFromCollecting()), m_collectRecursively);

	m_files = filterFilesByPattern(m_files, m_filePattern);

	for (auto it = m_files.begin(); it != m_files.end();) // clazy:exclude=detaching-member
	{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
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



QStringList FileCollectWorker::listFiles(const QString& directory, const QList<QRegularExpression>& excludePatterns, bool recursive)
{
	QSet<QString> visitedDirectories;
	return listFilesInDirectory(directory, excludePatterns, recursive, visitedDirectories);
}



QStringList FileCollectWorker::splitPatterns(const QString& patterns)
{
	return QString(patterns).replace(u';', u' ').replace(u',', u' ').split(u' ', Qt::SkipEmptyParts);
}



QList<QRegularExpression> FileCollectWorker::fileNamePatterns(const QString& patterns)
{
	const auto wildcardPatterns = splitPatterns(patterns);

	QList<QRegularExpression> regExes;
	regExes.reserve(wildcardPatterns.size());

	for (const auto& wildcardPattern : wildcardPatterns)
	{
		// only '*' and '?' are wildcards, everything else (e.g. '.', '(', '[', '+') stands for itself;
		// "*.*" stands for all files, also those without a dot in their name
		const auto pattern = wildcardPattern == QLatin1String("*.*") ? QStringLiteral("*") : wildcardPattern;

		QString regExPattern;
		QString literal;
		const auto appendLiteral = [&regExPattern, &literal]() {
			// as a whole: a character may consist of two code units
			regExPattern += QRegularExpression::escape(literal);
			literal.clear();
		};

		for (const auto character : pattern)
		{
			if (character == u'*')
			{
				appendLiteral();
				regExPattern += QStringLiteral(".*");
			}
			else if (character == u'?')
			{
				appendLiteral();
				regExPattern += u'.';
			}
			else
			{
				literal += character;
			}
		}
		appendLiteral();

		const QRegularExpression regEx(QRegularExpression::anchoredPattern(regExPattern),
									   QRegularExpression::CaseInsensitiveOption |
										   QRegularExpression::DotMatchesEverythingOption);
		if (regEx.isValid())
		{
			regExes.append(regEx);
		}
		else
		{
			vWarning() << "ignoring unsupported file name pattern" << wildcardPattern;
		}
	}

	return regExes;
}



bool FileCollectWorker::matchesAnyPattern(const QString& fileName, const QList<QRegularExpression>& patterns)
{
	return std::any_of(patterns.cbegin(), patterns.cend(), [&fileName](const QRegularExpression& pattern) {
		return pattern.match(fileName).hasMatch();
	});
}



QStringList FileCollectWorker::filterFilesByPattern(const QStringList& files, const QString& pattern)
{
	const auto patterns = fileNamePatterns(pattern);
	if (patterns.isEmpty())
	{
		if (splitPatterns(pattern).isEmpty())
		{
			// no selection: all files
			return files;
		}

		// a selection was asked for, so it must not turn into all files
		vWarning() << "collecting no files since none of the file name patterns can be used:" << pattern;
		return {};
	}

	QStringList filtered;
	filtered.reserve(files.size());

	for (const auto& file : files)
	{
		if (matchesAnyPattern(QFileInfo(file).fileName(), patterns))
		{
			filtered.append(file);
		}
	}

	return filtered;
}
