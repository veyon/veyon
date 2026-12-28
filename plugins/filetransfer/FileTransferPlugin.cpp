// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>

#include <QApplication>
#include <QDesktopServices>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>

#include "BuiltinFeatures.h"
#include "CommandLineIO.h"
#include "FeatureWorkerManager.h"
#include "FileCollectDialog.h"
#include "FileCollectWorker.h"
#include "FileTransferConfigurationPage.h"
#include "FileTransferController.h"
#include "FileTransferDialog.h"
#include "FileTransferPlugin.h"
#include "FileTransferUserConfiguration.h"
#include "Paths.h"
#include "SystemTrayIcon.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"
#include "platform/CoreFunctions.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"


// Resolve a path relative to the active user's home directory.
// Absolute paths (starting with /) are returned as-is.
// Relative paths are prefixed with the user's home directory.
// Empty paths are returned as-is.
static QString resolvePathToHome(const QString& path)
{
	if (path.isEmpty())
		return path;
	if (QDir::isAbsolutePath(path))
		return path;
	return QDir::toNativeSeparators(QDir::homePath() + QLatin1Char('/') + path);
}



// veyon-cli runs no event loop after starting a feature, so the replies of the computers wouldn't be
// processed and the program would exit right away; wait for the user information required for
// collecting files
static void waitForUserInformationInCli(const ComputerControllerList& computerControllers)
{
	if (VeyonCore::component() != VeyonCore::Component::CLI)
	{
		return;
	}

	static constexpr auto UserInformationTimeout = 10000;

	const auto userInformationPending = [&computerControllers]() {
		return std::any_of(computerControllers.cbegin(), computerControllers.cend(),
						   [](const ComputerController::Pointer& computerController) {
			return computerController->state() == ComputerController::State::Connected &&
				   computerController->userLoginName().isEmpty();
		});
	};

	if (userInformationPending() == false)
	{
		return;
	}

	QEventLoop eventLoop;
	const auto quitIfComplete = [&]() {
		if (userInformationPending() == false)
		{
			eventLoop.quit();
		}
	};
	for (const auto& computerController : computerControllers)
	{
		QObject::connect(computerController.data(), &ComputerController::userChanged, &eventLoop, quitIfComplete);
		QObject::connect(computerController.data(), &ComputerController::stateChanged, &eventLoop, quitIfComplete);
	}
	QTimer::singleShot(UserInformationTimeout, &eventLoop, &QEventLoop::quit);

	eventLoop.exec();
}



// in veyon-cli keep processing events until a file transfer or collection has finished, the
// connection to a computer has been lost or nothing has happened for a while; returns false if aborted
template<class Controller, typename... ActivitySignals>
static bool waitUntilFinishedInCli(Controller* controller, const ComputerControllerList& computerControllers,
								   ActivitySignals... activitySignals)
{
	if (VeyonCore::component() != VeyonCore::Component::CLI || controller == nullptr || controller->isRunning() == false)
	{
		return true;
	}

	// generous since a user may have to close an application still having a file to collect open
	static constexpr auto InactivityTimeout = 60 * 1000;

	QPointer<Controller> guard(controller);
	QEventLoop eventLoop;
	bool aborted = false;

	const auto abort = [&](const QString& reason) {
		if (aborted)
		{
			return;
		}
		CommandLineIO::error(reason);
		aborted = true;
		if (guard && guard->isRunning())
		{
			guard->stop();
		}
		eventLoop.quit();
	};

	QObject::connect(controller, &Controller::finished, &eventLoop, &QEventLoop::quit);

	QTimer inactivityTimer;
	inactivityTimer.setSingleShot(true);
	QObject::connect(&inactivityTimer, &QTimer::timeout, &eventLoop, [&]() { abort(QStringLiteral("No progress - giving up")); });
	(QObject::connect(controller, activitySignals, &inactivityTimer, [&]() { inactivityTimer.start(InactivityTimeout); }), ...);

	for (const auto& computerController : computerControllers)
	{
		QObject::connect(computerController.data(), &ComputerController::stateChanged, &eventLoop,
						 [&, computerController]() {
			if (computerController->state() != ComputerController::State::Connected)
			{
				abort(QStringLiteral("Connection to %1 lost").arg(computerController->computer().hostAddress().toString()));
			}
		});
	}

	inactivityTimer.start(InactivityTimeout);
	eventLoop.exec();

	return aborted == false;
}



static bool hasControlCharacters(const QString& value)
{
	for (const auto character : value)
	{
		if (character.unicode() < 0x20 || character.unicode() == 0x7f)
		{
			return true;
		}
	}

	return false;
}


FileTransferPlugin::FileTransferPlugin(QObject* parent) :
	QObject(parent),
	m_distributeFilesFeature(QStringLiteral("DistributeFiles"),
							 Feature::Flag::Action | Feature::Flag::AllComponents,
							 Feature::Uid("4a70bd5a-fab2-4a4b-a92a-a1e81d2b75ed"),
							 Feature::Uid(),
							 tr("Distribute"), {},
							 tr("Click this button to distribute files from your computer to all computers."),
							 QStringLiteral(":/filetransfer/distribute-files.png")),
	m_collectFilesFeature(QStringLiteral("FileCollect"),
						  Feature::Flag::Action | Feature::Flag::AllComponents,
						  Feature::Uid("5a14c971-e93c-457f-97a0-0b8f1058a58e"),
						  Feature::Uid(),
						  tr("Collect"), {},
						  tr("Click this button to collect files from all computers to your computer."),
						  QStringLiteral(":/filetransfer/collect-files.png")),
	m_configuration(&VeyonCore::config())
{
}



FileTransferPlugin::~FileTransferPlugin()
{
	delete m_fileTransferController;
}



QStringList FileTransferPlugin::sensitiveArguments(Feature::Uid featureUid) const
{
	// file contents may be confidential (e.g. exams)
	if (hasFeature(featureUid))
	{
		return sensitiveArgumentKeys({Argument::DataChunk});
	}

	return {};
}



bool FileTransferPlugin::controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
										const ComputerControllerList& computerControllers)
{
	// distributing and collecting files reads and writes local files of the calling process; never in
	// veyon-service (WebAPI), which runs as root/SYSTEM and would read or write files there for any
	// network client (security review S3)
	if ((featureUid == m_distributeFilesFeature.uid() || featureUid == m_collectFilesFeature.uid()) &&
		VeyonCore::component() != VeyonCore::Component::Master && VeyonCore::component() != VeyonCore::Component::CLI)
	{
		vWarning() << "file transfer features are not available in component" << VeyonCore::component();
		return false;
	}

	if (featureUid == m_distributeFilesFeature.uid())
	{
		return controlDistributeFilesFeature(operation, arguments, computerControllers);
	}

	if (featureUid == m_collectFilesFeature.uid())
	{
		return controlCollectFilesFeature(operation, arguments, computerControllers);
	}

	return false;
}



bool FileTransferPlugin::startFeature(VeyonMasterInterface& master, const Feature& feature,
									  const ComputerControllerList& computerControllers)
{
	if (feature == m_distributeFilesFeature)
	{
		FileTransferUserConfiguration config(master.userConfigurationObject());

		m_lastFileTransferSourceDirectory = config.lastFileTransferSourceDirectory();
		if (m_configuration.rememberLastFileTransferSourceDirectory() == false ||
			QDir(m_lastFileTransferSourceDirectory).exists() == false)
		{
			m_lastFileTransferSourceDirectory = VeyonCore::paths().expandPath(m_configuration.fileTransferDefaultSourceDirectory());
		}
		const auto files = QFileDialog::getOpenFileNames(master.mainWindow(),
														 tr("Select one or more files to transfer"),
														 m_lastFileTransferSourceDirectory);

		if (files.isEmpty() == false)
		{
			config.setLastFileTransferSourceDirectory(QFileInfo(files.first()).absolutePath());

			if (controlFeature(feature.uid(), Operation::Initialize,
							   {{argToString(Argument::Files), files}}, computerControllers))
			{
				auto dialog = new FileTransferDialog(m_fileTransferController, master.mainWindow());
				connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
				dialog->open();
			}
		}

		return true;
	}

	if (feature == m_collectFilesFeature)
	{
		if (controlFeature(feature.uid(), Operation::Initialize, {}, computerControllers))
		{
			auto dialog = new FileCollectDialog(m_fileCollectController, master.mainWindow());
			connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
			dialog->exec();
		}

		return true;
	}

	return false;
}



bool FileTransferPlugin::handleFeatureMessage(ComputerController::Pointer computerController, const FeatureMessage& message)
{
	if (message.featureUid() == m_collectFilesFeature.uid())
	{
		// replies of a computer without a collection having been started here
		if (m_fileCollectController == nullptr)
		{
			return true;
		}

		const auto collectionId = message.argument(Argument::CollectionId).toUuid();
		const auto transferId = message.argument(Argument::TransferId).toUuid();

		switch (message.command<FeatureCommand>())
		{
		case FeatureCommand::InitFileCollection:
			m_fileCollectController->initCollection(computerController,
													collectionId,
													message.argument(Argument::Files).toStringList());
			break;
		case FeatureCommand::StartFileTransfer:
			m_fileCollectController->startFileTransfer(computerController,
													   collectionId,
													   transferId,
													   message.argument(Argument::FileName).toString(),
													   message.argument(Argument::FileSize).toLongLong());
			break;
		case FeatureCommand::ContinueFileTransfer:
			m_fileCollectController->continueFileTransfer(computerController,
														  collectionId,
														  message.argument(Argument::TransferId).toUuid(),
														  message.argument(Argument::DataChunk).toByteArray());
			break;
		case FeatureCommand::FinishFileTransfer:
			m_fileCollectController->finishFileTransfer(computerController,
														collectionId,
														message.argument(Argument::TransferId).toUuid());
			break;
		case FeatureCommand::SkipFileTransfer:
			m_fileCollectController->skipToNextFileTransfer(computerController, collectionId);
			break;
		case FeatureCommand::RetryFileTransfer:
			m_fileCollectController->retryFileTransfer(computerController, collectionId);
			break;
		case FeatureCommand::FinishFileCollection:
			m_fileCollectController->finishFileCollection(computerController, collectionId);
			break;
		default:
			break;
		}
		return true;
	}

	return false;
}



bool FileTransferPlugin::handleFeatureMessage(VeyonServerInterface& server,
											  const MessageContext& messageContext,
											  const FeatureMessage& message)
{
	Q_UNUSED(messageContext)

	if (message.featureUid() == m_distributeFilesFeature.uid())
	{
		// forward message to worker, which confirms every file it received completely
		server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(message);

		return true;
	}

	if (message.featureUid() == m_collectFilesFeature.uid())
	{
		const auto collectionId = message.argument(Argument::CollectionId).toUuid();

		if (message.command<FeatureCommand>() == FeatureCommand::FinishFileCollection)
		{
			const auto knownCollection = m_fileCollectionContexts.remove(collectionId) > 0;

			// stop the worker here rather than letting it quit on its own so that a subsequent
			// collection reliably starts a new worker
			if (m_fileCollectionContexts.isEmpty())
			{
				server.featureWorkerManager().discardPendingSessionWorkerMessages(message.featureUid());
				server.featureWorkerManager().stopWorker(message.featureUid());
				return true;
			}

			// don't start a worker just for finishing an unknown collection
			if (knownCollection == false)
			{
				return true;
			}
		}
		else if (m_fileCollectionContexts.contains(collectionId) == false)
		{
			m_fileCollectionContexts[collectionId] = messageContext;
		}

		// forward message to worker
		server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(message);

		return true;
	}

	return false;
}


bool FileTransferPlugin::handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message)
{
	if (message.featureUid() == m_distributeFilesFeature.uid())
	{
		if (message.command<FeatureCommand>() == FeatureCommand::FinishFileTransfer)
		{
			VeyonCore::builtinFeatures().systemTrayIcon().showMessage(tr("File transfer"),
																	  tr("Received file %1.").arg(message.argument(Argument::FileName).toString()),
																	  server.featureWorkerManager());
		}

		return true;
	}

	if (message.featureUid() == m_collectFilesFeature.uid() &&
		message.hasArgument(Argument::CollectionId))
	{
		const auto collectionId = message.argument(Argument::CollectionId).toUuid();

		// forward message to master - if collectionId does not exist, default constructed MessageContext has
		// ioDevice=nullptr so sendFeatureMessageReply() will do nothing
		return server.sendFeatureMessageReply(m_fileCollectionContexts.value(collectionId), message);
	}

	return false;
}



bool FileTransferPlugin::handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	if (m_distributeFilesFeature.uid() == message.featureUid())
	{
		return handleDistributeFilesMessage(worker, message);
	}

	if (m_collectFilesFeature.uid() == message.featureUid())
	{
		return handleCollectFilesMessage(worker, message);
	}

	return false;
}



void FileTransferPlugin::sendStartMessage(QUuid transferId, const QString& fileName,
										  bool overwriteExistingFile, const ComputerControllerList& interfaces,
										  const QString& destinationDirectory)
{
	FeatureMessage msg(m_distributeFilesFeature.uid(), FeatureCommand::StartFileTransfer);
	msg.addArgument(Argument::TransferId, transferId);
	msg.addArgument(Argument::FileName, fileName);
	msg.addArgument(Argument::OverwriteExistingFile, overwriteExistingFile);

	if (destinationDirectory.isEmpty() == false)
	{
		msg.addArgument(Argument::DestinationDirectory, destinationDirectory);
	}

	sendFeatureMessage(msg, interfaces);
}



void FileTransferPlugin::sendDataMessage(QUuid transferId, const QByteArray& data,
										 const ComputerControllerList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::ContinueFileTransfer).addArgument(Argument::TransferId, transferId).addArgument(Argument::DataChunk, data),
					   interfaces);
}



void FileTransferPlugin::sendCancelMessage(QUuid transferId,
										   const ComputerControllerList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::CancelFileTransfer).addArgument(Argument::TransferId, transferId), interfaces);
}



void FileTransferPlugin::sendFinishMessage(QUuid transferId, const QString& fileName,
										   bool openFileInApplication, const ComputerControllerList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::FinishFileTransfer).addArgument(Argument::TransferId, transferId).addArgument(Argument::FileName, fileName).addArgument(Argument::OpenFileInApplication, openFileInApplication), interfaces);
}



void FileTransferPlugin::sendOpenTransferFolderMessage(const ComputerControllerList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::OpenTransferFolder), interfaces);
}



void FileTransferPlugin::sendStopWorkerMessage(const ComputerControllerList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::StopWorker), interfaces);
}



void FileTransferPlugin::sendInitFileCollectionMessage(const FileCollection& collection,
													   ComputerController::Pointer computerController)
{
	computerController->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::InitFileCollection)
			.addArgument(Argument::CollectionId, collection.id));
}


void FileTransferPlugin::sendInitFileCollectionMessage(const FileCollection& collection,
													   ComputerController::Pointer computerController,
													   const QString& sourceDirectory,
													   const QString& filePattern,
													   FileCollectController::SubfolderHandling subfolderHandling)
{
	FeatureMessage msg(m_collectFilesFeature.uid(), FeatureCommand::InitFileCollection);
	msg.addArgument(Argument::CollectionId, collection.id);

	if (sourceDirectory.isEmpty() == false)
	{
		msg.addArgument(Argument::SourceDirectory, sourceDirectory);
	}
	if (filePattern.isEmpty() == false)
	{
		msg.addArgument(Argument::FilePattern, filePattern);
	}
	if (subfolderHandling != FileCollectController::SubfolderHandling::Default)
	{
		msg.addArgument(Argument::CollectRecursively,
						subfolderHandling == FileCollectController::SubfolderHandling::Recursive);
	}

	computerController->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendFinishFileCollectionMessage(const FileCollection& collection,
														 ComputerController::Pointer computerController)
{
	computerController->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::FinishFileCollection)
			.addArgument(Argument::CollectionId, collection.id));
}



void FileTransferPlugin::sendStartFileTransferMessage(const FileCollection& collection,
													  ComputerController::Pointer computerController)
{
	computerController->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::StartFileTransfer)
			.addArgument(Argument::CollectionId, collection.id));
}



void FileTransferPlugin::sendContinueFileTransferMessage(const FileCollection& collection,
														 ComputerController::Pointer computerController)
{
	computerController->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::ContinueFileTransfer)
			.addArgument(Argument::CollectionId, collection.id)
			.addArgument(Argument::TransferId, collection.currentTransferId));
}



QString FileTransferPlugin::destinationDirectory() const
{
	auto dir = VeyonCore::paths().expandPath(m_configuration.fileTransferDestinationDirectory());
	if (QDir(dir).exists() == false &&
		m_configuration.fileTransferCreateDestinationDirectory() &&
		VeyonCore::paths().ensurePathExists(dir) == false)
	{
		return QDir::homePath();
	}

	return dir;
}



FileTransferPlugin::LockedFileAction FileTransferPlugin::queryLockedFileAction(const QString& fileName)
{
	qApp->setQuitOnLastWindowClosed(false);

	const auto processId = VeyonCore::platform().filesystemFunctions().findFileLockingProcess(fileName);
	const auto applicationName = VeyonCore::platform().coreFunctions().getApplicationName(processId);

	QMessageBox lockedFileNotification(QMessageBox::Warning,
									   tr("File transfer"),
									   (applicationName.isEmpty() ?
											tr("The file %1 is to be collected, but is still open in an application.").arg(fileName) :
											tr("The file %1 is to be collected, but is still open in the application <b>%2</b>.").arg(fileName, applicationName)) +
										   QLatin1Char(' ') +
										   tr("Please save your changes and close the program so that the transfer can be completed."),
									   QMessageBox::Retry | QMessageBox::Ignore);

	VeyonCore::platform().coreFunctions().raiseWindow(&lockedFileNotification, true);

	if (lockedFileNotification.exec() == QMessageBox::Retry)
	{
		return LockedFileAction::RetryOpeningLockedFile;
	}

	QMessageBox confirmDialog(QMessageBox::Question,
							  tr("File transfer"),
							  tr("Are you sure you want to skip transferring the file %1?").arg(fileName, QString{}), QMessageBox::Yes | QMessageBox::No);

	VeyonCore::platform().coreFunctions().raiseWindow(&confirmDialog, true);

	if (confirmDialog.exec() == QMessageBox::Yes)
	{
		return LockedFileAction::SkipLockedFile;
	}

	return LockedFileAction::RetryOpeningLockedFile;
}



ConfigurationPage* FileTransferPlugin::createConfigurationPage()
{
	return new FileTransferConfigurationPage(m_configuration);
}



bool FileTransferPlugin::handleDistributeFilesMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	switch (message.command<FeatureCommand>())
	{
	case FeatureCommand::StartFileTransfer:
		// a file whose transfer was never finished is incomplete
		discardCurrentFile();
		m_currentFileName.clear();

		{
			QString destDir;
			if (message.hasArgument(Argument::DestinationDirectory))
			{
				const auto customDestinationDirectory = message.argument(Argument::DestinationDirectory).toString();
				if (m_configuration.allowCustomDestinationDirectory())
				{
					if (hasControlCharacters(customDestinationDirectory))
					{
						vWarning() << "rejecting custom file transfer destination directory with control characters";
						QMessageBox::critical(nullptr, tr("File transfer"),
											  tr("Could not receive the file because the destination directory is invalid."));
						return true;
					}

					destDir = resolvePathToHome(customDestinationDirectory);
					vInfo() << "using custom file transfer destination directory from master" << destDir;
				}
				else
				{
					vInfo() << "ignoring custom file transfer destination directory due to configuration";
				}
			}
			if (destDir.isEmpty())
			{
				destDir = destinationDirectory();
			}
			if (QDir(destDir).exists() == false &&
				VeyonCore::paths().ensurePathExists(destDir) == false)
			{
				QMessageBox::critical(nullptr, tr("File transfer"),
									  tr("Could not receive the file because the destination directory could not be created."));
				return true;
			}

			m_currentFileName = Paths::safeJoin(destDir, message.argument(Argument::FileName).toString());
			if (m_currentFileName.isEmpty())
			{
				QMessageBox::critical(nullptr, tr("File transfer"),
									  tr("Could not receive the file because its name is invalid."));
				return true;
			}
		}
		m_currentFile.setFileName(m_currentFileName);
		if (m_currentFile.exists() && message.argument(Argument::OverwriteExistingFile).toBool() == false)
		{
			QMessageBox::critical(nullptr, tr("File transfer"),
								  tr("Could not receive file %1 as it already exists.").arg(m_currentFile.fileName()));
			return true;
		}

		if (VeyonCore::platform().filesystemFunctions().openFileSafely(
				&m_currentFile,
				QFile::WriteOnly | QFile::Truncate,
				QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther))
		{
			m_currentTransferId = message.argument(Argument::TransferId).toUuid();
		}
		else
		{
			QMessageBox::critical(nullptr, tr("File transfer"),
								  tr("Could not receive file %1 as it could not be opened for writing!").arg(m_currentFileName));
		}
		return true;

	case FeatureCommand::ContinueFileTransfer:
		if (m_currentFile.isOpen() && message.argument(Argument::TransferId).toUuid() == m_currentTransferId)
		{
			const auto dataChunk = message.argument(Argument::DataChunk).toByteArray();
			// flushed so that a full disk or an exceeded quota shows up here
			if (m_currentFile.write(dataChunk) != dataChunk.size() || m_currentFile.flush() == false)
			{
				// no truncated file under the final name; further chunks of this transfer are ignored
				discardUnwrittenFile();
			}
		}
		else
		{
			vWarning() << "received chunk for unknown transfer ID";
		}
		return true;

	case FeatureCommand::CancelFileTransfer:
		if (m_currentFile.isOpen() && message.argument(Argument::TransferId).toUuid() == m_currentTransferId)
		{
			discardCurrentFile();
			m_currentFileName.clear();
		}
		else
		{
			vWarning() << "received chunk for unknown transfer ID";
		}
		return true;

	case FeatureCommand::FinishFileTransfer:
		if (m_currentFile.isOpen() == false ||
			message.argument(Argument::TransferId).toUuid() != m_currentTransferId)
		{
			vWarning() << "received finish message for unknown transfer ID";
			return true;
		}

		// some file systems (e.g. network shares with quotas) report a failed write only now
		if (m_currentFile.flush() == false)
		{
			discardUnwrittenFile();
			return true;
		}
		m_currentFile.close();
		if (m_currentFile.error() != QFile::NoError)
		{
			vCritical() << "failed to write file" << m_currentFileName << m_currentFile.errorString();
			QFile::remove(m_currentFileName);
			m_currentFile.setFileName({});
			m_currentTransferId = QUuid();
			showWriteError(m_currentFileName);
			return true;
		}

		// the server tells the user about every file that arrived completely
		worker.sendFeatureMessageReply(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::FinishFileTransfer)
										   .addArgument(Argument::FileName, QFileInfo(m_currentFileName).fileName()));

		if (message.argument(Argument::OpenFileInApplication).toBool())
		{
			QDesktopServices::openUrl(QUrl::fromLocalFile(m_currentFileName));
		}
		m_currentFile.setFileName({});
		m_currentTransferId = QUuid();
		return true;

	case FeatureCommand::OpenTransferFolder:
		QDesktopServices::openUrl(QUrl::fromLocalFile(destinationDirectory()));
		return true;

	case FeatureCommand::StopWorker:
		discardCurrentFile();
		QCoreApplication::quit();
		return true;

	default:
		break;
	}

	return false;
}



void FileTransferPlugin::discardUnwrittenFile()
{
	vCritical() << "failed to write file transfer data" << m_currentFileName << m_currentFile.errorString();

	const auto fileName = m_currentFileName;
	discardCurrentFile();
	showWriteError(fileName);
}



void FileTransferPlugin::showWriteError(const QString& fileName)
{
	// a full disk affects all remaining files of the distribution as well
	if (m_writeErrorShown)
	{
		return;
	}
	m_writeErrorShown = true;

	QMessageBox::critical(nullptr, tr("File transfer"),
						  tr("Could not receive file %1 as it could not be opened for writing!").arg(fileName));
}



void FileTransferPlugin::discardCurrentFile()
{
	if (m_currentFile.isOpen())
	{
		// QFile::remove() does not work after opening via openFileSafely() (no file name)
		m_currentFile.close();
		QFile::remove(m_currentFileName);
	}

	m_currentFile.setFileName({});
	m_currentTransferId = QUuid();
}



bool FileTransferPlugin::handleCollectFilesMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	const auto command = message.command<FeatureCommand>();
	const auto collectionId = message.argument(Argument::CollectionId).toUuid();
	const auto transferId = message.argument(Argument::TransferId).toUuid();

	auto fileCollectWorker = m_fileCollectWorkers.value(collectionId);

	FeatureMessage reply(m_collectFilesFeature.uid(), command);
	if (collectionId.isNull() == false)
	{
		reply.addArgument(Argument::CollectionId, collectionId);
	}

	switch (command)
	{
	case FeatureCommand::InitFileCollection:
		if (fileCollectWorker == nullptr)
		{
			const auto sourceDir = message.argument(Argument::SourceDirectory).toString();
			const auto filePattern = message.argument(Argument::FilePattern).toString();
			auto collectRecursively = m_configuration.collectFilesRecursively();
			if (message.hasArgument(Argument::CollectRecursively))
			{
				collectRecursively = message.argument(Argument::CollectRecursively).toBool();
			}
			fileCollectWorker = new FileCollectWorker(this, sourceDir, filePattern, collectRecursively);
			m_fileCollectWorkers[collectionId] = fileCollectWorker;
		}
		worker.sendFeatureMessageReply(reply.addArgument(Argument::Files, fileCollectWorker->files()));
		return true;

	case FeatureCommand::StartFileTransfer:
		if (fileCollectWorker)
		{
			const auto [state, fileName] = fileCollectWorker->startNextTransfer();
			switch (state)
			{
			case FileCollectWorker::TransferState::Started:
				worker.sendFeatureMessageReply(reply
												   .addArgument(Argument::TransferId, fileCollectWorker->currentTransferId())
												   .addArgument(Argument::FileName, fileCollectWorker->currentFileName())
												   .addArgument(Argument::FileSize, fileCollectWorker->currentFileSize()));
				break;
			case FileCollectWorker::TransferState::AllFinished:
				worker.sendFeatureMessageReply(reply.setCommand(FeatureCommand::FinishFileCollection));
				break;
			case FileCollectWorker::TransferState::WaitingForLockedFile:
				switch (queryLockedFileAction(QDir::toNativeSeparators(fileName)))
				{
				case LockedFileAction::SkipLockedFile:
					fileCollectWorker->skipToNextFile();
					worker.sendFeatureMessageReply(reply.setCommand(FeatureCommand::SkipFileTransfer));
					break;
				case LockedFileAction::RetryOpeningLockedFile:
					worker.sendFeatureMessageReply(reply.setCommand(FeatureCommand::RetryFileTransfer));
					break;
				}
				break;
			}
			return true;
		}
		break;

	case FeatureCommand::ContinueFileTransfer:
		if (fileCollectWorker && fileCollectWorker->currentTransferId() == transferId)
		{
			if (fileCollectWorker->currentFileAtEnd())
			{
				worker.sendFeatureMessageReply(reply
												   .setCommand(FeatureCommand::FinishFileTransfer)
												   .addArgument(Argument::TransferId, transferId));
			}
			else
			{
				worker.sendFeatureMessageReply(reply
												   .addArgument(Argument::TransferId, transferId)
												   .addArgument(Argument::DataChunk, fileCollectWorker->readNextChunk()));
			}
			return true;
		}
		break;

	case FeatureCommand::CancelFileTransfer:
		if (fileCollectWorker)
		{
			fileCollectWorker->cancelCurrentTransfer();
			worker.sendFeatureMessageReply(reply);
			return true;
		}
		break;

	case FeatureCommand::FinishFileCollection:
		if (fileCollectWorker)
		{
			m_fileCollectWorkers.remove(collectionId);
			fileCollectWorker->deleteLater();
			return true;
		}
		break;

	default:
		break;
	}

	vCritical() << "unhandled command" << command << "or invalid file collectionID" << collectionId;

	return false;
}



bool FileTransferPlugin::controlDistributeFilesFeature(Operation operation, const QVariantMap& arguments,
													   const ComputerControllerList& computerControllers)
{
	if (operation == Operation::Initialize)
	{
		auto files = arguments.value(argToString(Argument::Files)).toStringList();
		if (files.isEmpty())
		{
			return false;
		}

		for (auto& file : files)
		{
			QFileInfo fileInfo(file);
			if (fileInfo.dir() == QDir::current())
			{
				file = fileInfo.fileName();
			}
		}

		if (m_fileTransferController == nullptr)
		{
			m_fileTransferController = new FileTransferController(this);
			if (VeyonCore::component() == VeyonCore::Component::CLI)
			{
				connect(m_fileTransferController, &FileTransferController::errorOccurred, this,
						[](const QString& errorMessage) { CommandLineIO::error(errorMessage); });
			}
		}

		m_fileTransferController->setFiles(files);
		m_fileTransferController->setInterfaces(computerControllers);

		// Set custom destination directory if provided
		if (arguments.contains(argToString(Argument::DestinationDirectory)))
		{
			m_fileTransferController->setDestinationDirectory(
				arguments.value(argToString(Argument::DestinationDirectory)).toString());
		}

		return true;
	}

	if (operation == Operation::Start)
	{
		// files given directly when starting (e.g. via veyon-cli)
		if (arguments.contains(argToString(Argument::Files)) &&
			controlDistributeFilesFeature(Operation::Initialize, arguments, computerControllers) == false)
		{
			if (VeyonCore::component() == VeyonCore::Component::CLI)
			{
				CommandLineIO::error(QStringLiteral("No files to distribute specified"));
			}
			return false;
		}

		if (m_fileTransferController)
		{
			bool errorOccurred = false;
			const auto errorConnection = connect(m_fileTransferController, &FileTransferController::errorOccurred,
												 this, [&errorOccurred]() { errorOccurred = true; });

			m_fileTransferController->start();
			// progressChanged() is emitted periodically, even without progress
			const auto finished = waitUntilFinishedInCli(m_fileTransferController, computerControllers,
														 &FileTransferController::dataChunkSent);

			disconnect(errorConnection);

			return finished && errorOccurred == false;
		}

		if (VeyonCore::component() == VeyonCore::Component::CLI)
		{
			CommandLineIO::error(QStringLiteral("No files to distribute specified"));
			return false;
		}

		return true;
	}

	if (operation == Operation::Stop)
	{
		if (m_fileTransferController)
		{
			m_fileTransferController->stop();
		}

		return true;
	}

	return false;
}



bool FileTransferPlugin::controlCollectFilesFeature(Operation operation, const QVariantMap& arguments,
													const ComputerControllerList& computerControllers)
{
	if (operation == Operation::Initialize)
	{
		if (m_fileCollectController == nullptr)
		{
			m_fileCollectController = new FileCollectController(this);
		}

		m_fileCollectController->setInterfaces(computerControllers);

		return true;
	}

	if (operation == Operation::Start)
	{
		if (m_fileCollectController && m_fileCollectController->isRunning())
		{
			vCritical() << "collection already in progress";
			return false;
		}

		waitForUserInformationInCli(computerControllers);

		controlCollectFilesFeature(Operation::Initialize, arguments, computerControllers);

		if (m_fileCollectController->collections().isEmpty())
		{
			if (VeyonCore::component() == VeyonCore::Component::CLI)
			{
				CommandLineIO::error(QStringLiteral("No computer with a logged on user to collect files from"));
			}
			vWarning() << "no computer with logged on user to collect files from";
			return false;
		}

		m_fileCollectController->start();
		auto success = waitUntilFinishedInCli(m_fileCollectController, computerControllers,
											  &FileCollectController::overallProgressChanged,
											  &FileCollectController::collectionChanged);

		if (VeyonCore::component() == VeyonCore::Component::CLI && m_fileCollectController)
		{
			for (const auto& collection : m_fileCollectController->collections())
			{
				if (collection.failedFiles.isEmpty() == false)
				{
					success = false;
				}
				if (collection.isCancelled())
				{
					success = false;
					CommandLineIO::error(QStringLiteral("Collecting files from %1 cancelled: %2").arg(collection.name, collection.cancelReason));
				}
				for (auto it = collection.failedFiles.constBegin(), end = collection.failedFiles.constEnd(); it != end; ++it)
				{
					CommandLineIO::error(QStringLiteral("File %1 of %2 not collected: %3").arg(collection.files.value(it.key()), collection.name, it.value()));
				}
			}
		}

		return success;
	}

	if (operation == Operation::Stop)
	{
		if (m_fileCollectController)
		{
			m_fileCollectController->stop();
			m_fileCollectController->deleteLater();
			m_fileCollectController = nullptr;
		}

		return true;
	}

	return false;
}



IMPLEMENT_CONFIG_PROXY(FileTransferConfiguration)
