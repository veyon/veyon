// SPDX-FileCopyrightText: 2025-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>

#include "FileCollectController.h"
#include "FileTransferPlugin.h"
#include "Filesystem.h"
#include "PlatformFilesystemFunctions.h"

#include <algorithm>
#include <numeric>

namespace {

bool isPathWithinBase(const QString& path, const QString& base)
{
#ifdef Q_OS_WIN
	return path.startsWith(base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/'), Qt::CaseInsensitive);
#else
	return path.startsWith(base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/'));
#endif
}

}



QString FileCollectController::withoutHiddenComponents(const QString& relativePath)
{
	// names chosen by the computer never denote hidden files or directories such as .ssh, .config or
	// .bashrc in the destination (security review S2)
	// Filesystem::safeJoin() treats a backslash as a separator, too
	auto components = QString(relativePath).replace(QLatin1Char('\\'), QLatin1Char('/')).split(QLatin1Char('/'));
	for (auto& component : components)
	{
		if (component.startsWith(QLatin1Char('.')) && component != QLatin1String(".") && component != QLatin1String(".."))
		{
			component.prepend(QLatin1Char('_'));
		}
	}
	return components.join(QLatin1Char('/'));
}



bool FileCollectController::hasHiddenDirectory(const QString& baseDirectory, const QString& outputDirectory)
{
	// existing hidden directories below the destination (e.g. AppData on Windows, Library on macOS)
	// are never written to, also not by creating new files or directories in them (security review S2)
	const auto relativePath = QDir(baseDirectory).relativeFilePath(outputDirectory);
	if (relativePath.isEmpty() || relativePath == QLatin1String("."))
	{
		return false;
	}

	auto path = baseDirectory;
	const auto components = QDir::fromNativeSeparators(relativePath).split(QLatin1Char('/'), Qt::SkipEmptyParts);
	for (const auto& component : components)
	{
		path += QLatin1Char('/') + component;
		const QFileInfo info(path);
		if (info.exists() == false && info.isSymLink() == false)
		{
			// created by this collection from here on
			return false;
		}
		if (info.isHidden() || info.isSymLink() || info.isDir() == false)
		{
			return true;
		}
	}

	return false;
}



QString FileCollectController::unusedFilePath(const QString& filePath)
{
	// never replace a file (security review S2): a file of the same name gets a number
	static constexpr auto MaximumNumber = 1000;

	const auto isUnused = [](const QString& path) {
		const QFileInfo info(path);
		return info.exists() == false && info.isSymLink() == false;
	};

	if (isUnused(filePath))
	{
		return filePath;
	}

	const QFileInfo info(filePath);
	const auto suffix = info.completeSuffix();
	const auto baseName = info.baseName();
	for (int number = 2; number <= MaximumNumber; ++number)
	{
		// "name (2).tar.gz", or ".profile (2)" for a name without base name or suffix
		const auto candidate = info.dir().filePath(
			suffix.isEmpty() || baseName.isEmpty() ? QStringLiteral("%1 (%2)").arg(info.fileName()).arg(number) : QStringLiteral("%1 (%2).%3").arg(baseName).arg(number).arg(suffix));
		if (isUnused(candidate))
		{
			return candidate;
		}
	}

	return {};
}

FileCollectController::FileCollectController(FileTransferPlugin* plugin) :
	QObject(plugin),
	m_plugin(plugin),
	m_destinationDirectory(VeyonCore::filesystem().expandPath(plugin->configuration().collectedFilesDestinationDirectory())),
	m_collectionDirectory(configuration().collectionDirectory()),
	m_collectedFilesGroupingMode(configuration().collectedFilesGroupingMode()),
	m_collectedFilesGroupingAttributes({configuration().collectedFilesGroupingAttribute1(),
										configuration().collectedFilesGroupingAttribute2(),
										configuration().collectedFilesGroupingAttribute3()}),
	m_collectSourceDirectory(),
	m_filePattern()
{
	connect(this, &FileCollectController::collectionChanged, this, &FileCollectController::overallProgressChanged);
}



FileCollectController::~FileCollectController()
{
}



const FileTransferConfiguration& FileCollectController::configuration() const
{
	return m_plugin->configuration();
}



void FileCollectController::setCollectSourceDirectory(const QString& sourceDir)
{
	m_collectSourceDirectory = sourceDir;
}



void FileCollectController::setFilePattern(const QString& pattern)
{
	m_filePattern = pattern;
}



void FileCollectController::setSubfolderHandling(SubfolderHandling subfolderHandling)
{
	m_subfolderHandling = subfolderHandling;
}



void FileCollectController::setDestinationDirectory(const QString& destDir)
{
	m_destinationDirectory = destDir;
}



void FileCollectController::setGroupingMode(CollectedFilesGroupingMode mode)
{
	m_collectedFilesGroupingMode = mode;
}



void FileCollectController::setCollectionDirectory(CollectionDirectory dir)
{
	m_collectionDirectory = dir;
}



void FileCollectController::setSelectedFiles(const QStringList& files)
{
	m_selectedFiles = files;
}



bool FileCollectController::hasCollection(FileCollection::Id collectionId) const
{
	return std::any_of(m_collections.cbegin(), m_collections.cend(), [collectionId](const FileCollection& collection) {
		return collection.id == collectionId;
	});
}



void FileCollectController::setInterfaces(const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (isRunning() == false)
	{
		Q_EMIT collectionsAboutToChange();

		m_collections.clear();

		for (const auto& computerControlInterface : computerControlInterfaces)
		{
			if (computerControlInterface->state() == ComputerControlInterface::State::Connected &&
				computerControlInterface->userLoginName().isEmpty() == false)
			{
				FileCollection collection{};
				collection.state = FileCollection::State::Initializing;
				collection.name = computerControlInterface->userFullName().isEmpty() ?
					computerControlInterface->userLoginName() :
					computerControlInterface->userFullName();
				m_collections[computerControlInterface] = collection;
			}
		}

		Q_EMIT collectionsChanged();
	}
}



void FileCollectController::setCollectionName(const QString& collectionName)
{
	m_collectionName = collectionName;
}



QString FileCollectController::outputDirectory() const
{
	if (m_collectionName.isEmpty())
	{
		return m_destinationDirectory;
	}

	return m_destinationDirectory + QDir::separator() + m_collectionName;
}



QString FileCollectController::safeGroupingValue(QString value)
{
	// "\\\\" in the C++ literal is an escaped backslash in the regular expression
	static const QRegularExpression invalidFileNameCharacters(QStringLiteral("[\x00-\x1F<>:\"/\\\\|?*\x7F]"));
	value.replace(invalidFileNameCharacters, QStringLiteral("_"));

	while (value.endsWith(QLatin1Char('.')) || value.endsWith(QLatin1Char(' ')))
	{
		value.chop(1);
	}

	// reported by the computer: never a hidden directory such as .ssh or .config (security review S2)
	if (value.startsWith(QLatin1Char('.')))
	{
		value.prepend(QLatin1Char('_'));
	}

	return Filesystem::isSafePathComponent(value) ? value : QStringLiteral("_");
}



QString FileCollectController::outputFilePath(ComputerControlInterface::Pointer computerControlInterface,
											  const QString& remoteFileName) const
{
	const auto fileName = withoutHiddenComponents(remoteFileName);
	const auto baseDirectory = outputDirectory();
	if (m_collectedFilesGroupingMode == CollectedFilesGroupingMode::None)
	{
		return Filesystem::safeJoin(baseDirectory, fileName);
	}

	const auto groupingValues = std::accumulate(m_collectedFilesGroupingAttributes.cbegin(),
												m_collectedFilesGroupingAttributes.cend(),
												QStringList{},
												[=](QStringList attributes, CollectedFilesGroupingAttribute attribute) {
		const auto userName = VeyonCore::stripDomain(computerControlInterface->userFullName());
		const auto userNameSplitted = userName.split(QLatin1Char(' '), Qt::SkipEmptyParts);
		switch (attribute)
		{
		case CollectedFilesGroupingAttribute::None:
			break;
		case CollectedFilesGroupingAttribute::UserLoginName:
			attributes += VeyonCore::stripDomain(computerControlInterface->userLoginName());
			break;
		case CollectedFilesGroupingAttribute::FullNameOfUser:
			attributes += userName;
			break;
		case CollectedFilesGroupingAttribute::FirstPartOfUserName:
			if (userNameSplitted.isEmpty() == false)
			{
				attributes += userNameSplitted.mid(0, userNameSplitted.size() - 1).join(QLatin1Char(' '));
			}
			break;
		case CollectedFilesGroupingAttribute::LastPartOfUserName:
			if (userNameSplitted.isEmpty() == false)
			{
				attributes += userNameSplitted.constLast();
			}
			break;
		case CollectedFilesGroupingAttribute::DeviceName:
			attributes += computerControlInterface->computerName();
			break;
		}
		return attributes;
	});

	if (std::all_of(m_collectedFilesGroupingAttributes.cbegin(), m_collectedFilesGroupingAttributes.cend(),
					[](CollectedFilesGroupingAttribute attribute) { return attribute == CollectedFilesGroupingAttribute::None; }))
	{
		return Filesystem::safeJoin(baseDirectory, fileName);
	}

	// an empty value (e.g. no login name reported) still gets its own level, so the computer never
	// names a file directly in the destination directory
	const auto groupingValue = safeGroupingValue(groupingValues.join(QLatin1Char('_')));

	switch (m_collectedFilesGroupingMode)
	{
	case CollectedFilesGroupingMode::CreateSubdirectories:
		return Filesystem::safeJoin(baseDirectory, groupingValue + QLatin1Char('/') + fileName);
	case CollectedFilesGroupingMode::PrefixFilenames:
		return Filesystem::safeJoin(baseDirectory, groupingValue + QStringLiteral("_") + fileName);
	case CollectedFilesGroupingMode::None:
		break;
	}

	return {};
}



void FileCollectController::start()
{
	if (isRunning() == false && m_collections.isEmpty() == false)
	{
		// also a collection not started through the dialog (e.g. veyon-cli) gets a directory of its own
		if (m_collectionDirectory == CollectionDirectory::DateTimeSubdirectory && m_collectionName.isEmpty())
		{
			setCollectionName(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
		}

		for (auto it = m_collections.constBegin(), end = m_collections.constEnd(); it != end; ++it)
		{
			m_plugin->sendInitFileCollectionMessage(it.value(), it.key(),
													m_collectSourceDirectory, m_filePattern, m_subfolderHandling,
													m_selectedFiles);
		}

		m_running = true;

		Q_EMIT started();
	}
}



void FileCollectController::stop()
{
	if (isRunning())
	{
		m_running = false;

		// collections that are still running were cancelled: remove a partially received file and
		// mark it as failed before the dialog is notified, and drop any late transfer messages
		for (auto it = m_collections.begin(), end = m_collections.end(); it != end; ++it)
		{
			if (it->isEnded() == false)
			{
				it->cancel(tr("The collection was cancelled."));
				Q_EMIT collectionChanged(it->id);
			}
		}

		Q_EMIT finished();
		Q_EMIT overallProgressChanged();

		for (auto it = m_collections.constBegin(), end = m_collections.constEnd(); it != end; ++it)
		{
			m_plugin->sendFinishFileCollectionMessage(it.value(), it.key());
		}
	}
}



int FileCollectController::overallProgress() const
{
	return m_collections.isEmpty() ?
		0 :
		std::accumulate(
			m_collections.constBegin(),
			m_collections.constEnd(),
			0,
			[](int sum, const FileCollection& collection) -> int {
		return sum + collection.progress();
	}) / m_collections.size();
}



void FileCollectController::initCollection(ComputerControlInterface::Pointer computerControlInterface,
										   FileCollection::Id collectionId, const QStringList& files)
{
	auto collection = activeCollection(computerControlInterface, collectionId);
	if (collection == nullptr)
	{
		return;
	}

	Q_EMIT collectionAboutToInitialize(collectionId, files.size());

	collection->files = files;

	Q_EMIT collectionInitialized(collectionId);

	initiateNextFileTransfer(computerControlInterface, *collection);
}



void FileCollectController::finishFileCollection(ComputerControlInterface::Pointer computerControlInterface, FileCollection::Id collectionId)
{
	// a cancelled collection stays cancelled
	auto collection = activeCollection(computerControlInterface, collectionId);
	if (collection == nullptr)
	{
		return;
	}

	collection->state = FileCollection::State::Finished;

	Q_EMIT collectionChanged(collectionId);

	const auto allEnded = std::all_of(m_collections.cbegin(), m_collections.cend(),
									  [](const FileCollection& c) { return c.isEnded(); });
	if (allEnded)
	{
		stop();
	}
}



void FileCollectController::startFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
											  FileCollection::Id collectionId, FileCollection::TransferId transferId,
											  const QString& fileName, qint64 fileSize)
{
	auto collectionPointer = activeCollection(computerControlInterface, collectionId);
	if (collectionPointer)
	{
		auto& collection = *collectionPointer;

		if (collection.currentOutputFile)
		{
			vCritical() << "previous file transfer not finished";
			// the computer already moved on to the next file
			collection.markCurrentFileFailed(tr("The file transfer was interrupted."));
			collection.discardCurrentOutputFile();
			collection.processedFilesCount += 1;
		}

		if (fileSize < 0)
		{
			vCritical() << "rejecting file transfer with invalid file size" << fileName;
			skipFailedFile(computerControlInterface, collection, tr("The announced file size is invalid."));
			return;
		}

		const auto outputFilePath = this->outputFilePath(computerControlInterface, fileName);
		if (outputFilePath.isEmpty())
		{
			vCritical() << "rejecting file transfer with unsafe output path" << fileName;
			skipFailedFile(computerControlInterface, collection, tr("The file name is not supported on this computer."));
			return;
		}

		const auto effectiveOutputPath = QFileInfo(outputFilePath).absolutePath();
		if (hasHiddenDirectory(QDir(outputDirectory()).canonicalPath(), effectiveOutputPath))
		{
			vCritical() << "rejecting file transfer into a hidden directory" << outputFilePath;
			skipFailedFile(computerControlInterface, collection, tr("The output path contains a hidden directory."));
			return;
		}

		collection.currentOutputFile = new QFile(outputFilePath);
		if (VeyonCore::filesystem().ensurePathExists(effectiveOutputPath) == false)
		{
			vCritical() << "failed to create directory" << effectiveOutputPath;
			collection.closeCurrentOutputFile();
			skipFailedFile(computerControlInterface, collection, tr("The output directory could not be created."));
			return;
		}

		const auto canonicalBase = QDir(outputDirectory()).canonicalPath();
		const auto canonicalOutputDirectory = QDir(effectiveOutputPath).canonicalPath();
		if (canonicalBase.isEmpty() || canonicalOutputDirectory.isEmpty() ||
			(canonicalOutputDirectory != canonicalBase &&
			 isPathWithinBase(canonicalOutputDirectory, canonicalBase) == false))
		{
			vCritical() << "output path resolved outside collection directory";
			collection.closeCurrentOutputFile();
			skipFailedFile(computerControlInterface, collection, tr("The output path is outside of the collection directory."));
			return;
		}

		// an existing file is never replaced (security review S2): another name, created exclusively;
		// openFileSafely() rejects a symlink target. Replacing a checked parent directory
		// afterwards still requires local write access to the collection tree.
		const auto unusedOutputFilePath = unusedFilePath(outputFilePath);
		if (unusedOutputFilePath.isEmpty())
		{
			collection.closeCurrentOutputFile();
			skipFailedFile(computerControlInterface, collection, tr("The output file already exists."));
			return;
		}
		collection.currentOutputFile->setFileName(unusedOutputFilePath);
		if (VeyonCore::platform().filesystemFunctions().openFileSafely(
				collection.currentOutputFile,
				QFile::WriteOnly | QFile::NewOnly,
				QFile::ReadOwner | QFile::WriteOwner) == false)
		{
			vCritical() << "failed to open" << unusedOutputFilePath << "for writing";
			// not opened, so nothing to remove (the existing file may be a symlink or belong to another user)
			collection.closeCurrentOutputFile();
			skipFailedFile(computerControlInterface, collection,
						   tr("The output file could not be opened for writing. It may be a link or belong to another user."));
			return;
		}

		collection.currentOutputFilePath = unusedOutputFilePath;
		collection.currentTransferId = transferId;
		collection.currentFileSize = fileSize;
		collection.state = FileCollection::State::FileTransferRunning;

		Q_EMIT collectionChanged(collectionId);

		m_plugin->sendContinueFileTransferMessage(collection, computerControlInterface);
	}
}



void FileCollectController::continueFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
												 FileCollection::Id collectionId, FileCollection::TransferId transferId,
												 const QByteArray& dataChunk)
{
	auto collectionPointer = activeCollection(computerControlInterface, collectionId);
	if (collectionPointer)
	{
		auto& collection = *collectionPointer;
		if (collection.currentTransferId != transferId)
		{
			vCritical() << "file transfer ID does not match" << collection.currentTransferId << transferId;
			return;
		}

		if (collection.currentOutputFile)
		{
			if (dataChunk.size() > collection.currentFileSize - collection.currentOutputFile->size())
			{
				vCritical() << "file transfer exceeds announced file size" << collection.currentOutputFilePath;
				collection.discardCurrentOutputFile();
				skipFailedFile(computerControlInterface, collection, tr("The file is larger than announced."));
				return;
			}

			if (collection.currentOutputFile->write(dataChunk) != dataChunk.size())
			{
				vCritical() << "failed to write file transfer data" << collection.currentOutputFilePath;
				collection.discardCurrentOutputFile();
				skipFailedFile(computerControlInterface, collection, tr("The output file could not be written."));
				return;
			}
		}
		else
		{
			vCritical() << "transfer not started / output file not available" << transferId;
			return;
		}

		Q_EMIT collectionChanged(collectionId);

		m_plugin->sendContinueFileTransferMessage(collection, computerControlInterface);
	}
}



void FileCollectController::retryFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
											  FileCollection::Id collectionId)
{
	auto collection = activeCollection(computerControlInterface, collectionId);
	if (collection)
	{
		m_plugin->sendStartFileTransferMessage(*collection, computerControlInterface);
	}
}



void FileCollectController::skipToNextFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
												   FileCollection::Id collectionId)
{
	auto collection = activeCollection(computerControlInterface, collectionId);
	if (collection)
	{
		skipFailedFile(computerControlInterface, *collection,
					   tr("The file was skipped on the computer because it is still open in an application."));
	}
}



void FileCollectController::finishFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
											   FileCollection::Id collectionId, FileCollection::TransferId transferId)
{
	auto collectionPointer = activeCollection(computerControlInterface, collectionId);
	if (collectionPointer)
	{
		auto& collection = *collectionPointer;

		if (collection.currentTransferId != transferId)
		{
			vCritical() << "file transfer ID does not match" << collection.currentTransferId << transferId;
			return;
		}

		if (collection.currentOutputFile == nullptr)
		{
			vCritical() << "transfer not started / output file not available" << transferId;
			skipFailedFile(computerControlInterface, collection, tr("The file transfer was not started."));
			return;
		}

		collection.closeCurrentOutputFile();

		collection.processedFilesCount += 1;

		initiateNextFileTransfer(computerControlInterface, collection);
	}
}



FileCollection* FileCollectController::activeCollection(const ComputerControlInterface::Pointer& computerControlInterface,
														FileCollection::Id collectionId)
{
	const auto it = m_collections.find(computerControlInterface); // clazy:exclude=detaching-member
	if (it == m_collections.end() || it->id != collectionId)
	{
		vWarning() << "collection" << collectionId << "not found";
		return nullptr;
	}

	if (it->isEnded())
	{
		// e.g. a reply that was already on the way when the collection was cancelled
		vDebug() << "file collection canceled or finished";
		return nullptr;
	}

	return &it.value();
}



void FileCollectController::initiateNextFileTransfer(ComputerControlInterface::Pointer computerControlInterface,
													 FileCollection& collection)
{
	collection.state = FileCollection::State::ReadyForNextFileTransfer;

	Q_EMIT collectionChanged(collection.id);

	m_plugin->sendStartFileTransferMessage(collection, computerControlInterface);
}



void FileCollectController::skipFailedFile(ComputerControlInterface::Pointer computerControlInterface,
										   FileCollection& collection, const QString& reason)
{
	collection.markCurrentFileFailed(reason);
	collection.processedFilesCount += 1;

	initiateNextFileTransfer(computerControlInterface, collection);
}
