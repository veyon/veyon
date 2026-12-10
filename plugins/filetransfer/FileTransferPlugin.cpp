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
#include "Filesystem.h"
#include "PlatformCoreFunctions.h"
#include "PlatformFilesystemFunctions.h"
#include "RemoteFileBrowser.h"
#include "RemoteFileBrowserController.h"
#include "RemoteFileBrowserDialog.h"
#include "SystemTrayIcon.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"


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
static void waitForUserInformationInCli(const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (VeyonCore::component() != VeyonCore::Component::CLI)
	{
		return;
	}

	static constexpr auto UserInformationTimeout = 10000;

	const auto userInformationPending = [&computerControlInterfaces]() {
		return std::any_of(computerControlInterfaces.cbegin(), computerControlInterfaces.cend(),
						   [](const ComputerControlInterface::Pointer& computerControlInterface) {
			return computerControlInterface->state() == ComputerControlInterface::State::Connected &&
				   computerControlInterface->userLoginName().isEmpty();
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
	for (const auto& computerControlInterface : computerControlInterfaces)
	{
		QObject::connect(computerControlInterface.data(), &ComputerControlInterface::userChanged, &eventLoop, quitIfComplete);
		QObject::connect(computerControlInterface.data(), &ComputerControlInterface::stateChanged, &eventLoop, quitIfComplete);
	}
	QTimer::singleShot(UserInformationTimeout, &eventLoop, &QEventLoop::quit);

	eventLoop.exec();
}



// in veyon-cli keep processing events until a file transfer or collection has finished, the
// connection to a computer has been lost or nothing has happened for a while; returns false if aborted
template<class Controller, typename... ActivitySignals>
static bool waitUntilFinishedInCli(Controller* controller, const ComputerControlInterfaceList& computerControlInterfaces,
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

	for (const auto& computerControlInterface : computerControlInterfaces)
	{
		QObject::connect(computerControlInterface.data(), &ComputerControlInterface::stateChanged, &eventLoop,
						 [&, computerControlInterface]() {
			if (computerControlInterface->state() != ComputerControlInterface::State::Connected)
			{
				abort(QStringLiteral("Connection to %1 lost").arg(computerControlInterface->computer().hostAddress().toString()));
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
	m_browseFilesFeature(QStringLiteral("BrowseFiles"),
						 Feature::Flag::Action | Feature::Flag::AllComponents,
						 Feature::Uid("6573024f-ed00-4b37-be89-9e760726be43"),
						 Feature::Uid(),
						 tr("Browse files"), {},
						 tr("Click this button to browse files on a remote computer and download or upload files."),
						 QStringLiteral(":/core/document-open.png")),
	m_configuration(&VeyonCore::config())
{
}



FileTransferPlugin::~FileTransferPlugin()
{
	delete m_fileTransferController;
	delete m_fileBrowserController;
}



QStringList FileTransferPlugin::sensitiveArguments(Feature::Uid featureUid) const
{
	// file contents may be confidential (e.g. exams)
	if (hasFeature(featureUid))
	{
		return sensitiveArgumentKeys({Argument::DataChunk, Argument::BrowseFileData});
	}

	return {};
}



bool FileTransferPlugin::controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
										const ComputerControlInterfaceList& computerControlInterfaces)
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
		return controlDistributeFilesFeature(operation, arguments, computerControlInterfaces);
	}

	if (featureUid == m_collectFilesFeature.uid())
	{
		return controlCollectFilesFeature(operation, arguments, computerControlInterfaces);
	}

	if (featureUid == m_browseFilesFeature.uid())
	{
		return controlBrowseFilesFeature(operation, arguments, computerControlInterfaces);
	}

	return false;
}



bool FileTransferPlugin::startFeature(VeyonMasterInterface& master, const Feature& feature,
									  const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (feature == m_distributeFilesFeature)
	{
		FileTransferUserConfiguration config(master.userConfigurationObject());

		m_lastFileTransferSourceDirectory = config.lastFileTransferSourceDirectory();
		if (m_configuration.rememberLastFileTransferSourceDirectory() == false ||
			QDir(m_lastFileTransferSourceDirectory).exists() == false)
		{
			m_lastFileTransferSourceDirectory = VeyonCore::filesystem().expandPath(m_configuration.fileTransferDefaultSourceDirectory());
		}
		const auto files = QFileDialog::getOpenFileNames(master.mainWindow(),
														 tr("Select one or more files to transfer"),
														 m_lastFileTransferSourceDirectory);

		if (files.isEmpty() == false)
		{
			config.setLastFileTransferSourceDirectory(QFileInfo(files.first()).absolutePath());

			if (controlFeature(feature.uid(), Operation::Initialize,
							   {{argToString(Argument::Files), files}}, computerControlInterfaces))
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
		if (controlFeature(feature.uid(), Operation::Initialize, {}, computerControlInterfaces))
		{
			auto dialog = new FileCollectDialog(m_fileCollectController, master.mainWindow());
			connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
			dialog->exec();
		}

		return true;
	}

	if (feature == m_browseFilesFeature)
	{
		if (controlFeature(feature.uid(), Operation::Initialize, {}, computerControlInterfaces))
		{
			if (m_fileBrowserController->interfaces().isEmpty())
			{
				QMessageBox::information(master.mainWindow(),
										 tr("Browse client files"),
										 tr("Please select at least one connected computer to browse its files."));
				return true;
			}

			RemoteFileBrowserDialog dialog(this, m_fileBrowserController, master.mainWindow());
			dialog.exec();
		}

		return true;
	}

	return false;
}



bool FileTransferPlugin::handleFeatureMessage(ComputerControlInterface::Pointer computerControlInterface, const FeatureMessage& message)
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

		FileCollectController* controller = m_fileCollectController;
		if (m_fileBrowserController && m_fileBrowserController->collectController() &&
			m_fileBrowserController->collectController()->hasCollection(collectionId))
		{
			controller = m_fileBrowserController->collectController();
		}
		if (controller == nullptr)
		{
			return true;
		}

		switch (message.command<FeatureCommand>())
		{
		case FeatureCommand::InitFileCollection:
			controller->initCollection(computerControlInterface,
									   collectionId,
									   message.argument(Argument::Files).toStringList());
			break;
		case FeatureCommand::StartFileTransfer:
			controller->startFileTransfer(computerControlInterface,
										  collectionId,
										  transferId,
										  message.argument(Argument::FileName).toString(),
										  message.argument(Argument::FileSize).toLongLong());
			break;
		case FeatureCommand::ContinueFileTransfer:
			controller->continueFileTransfer(computerControlInterface,
											 collectionId,
											 message.argument(Argument::TransferId).toUuid(),
											 message.argument(Argument::DataChunk).toByteArray());
			break;
		case FeatureCommand::FinishFileTransfer:
			controller->finishFileTransfer(computerControlInterface,
										   collectionId,
										   message.argument(Argument::TransferId).toUuid());
			break;
		case FeatureCommand::SkipFileTransfer:
			controller->skipToNextFileTransfer(computerControlInterface, collectionId);
			break;
		case FeatureCommand::RetryFileTransfer:
			controller->retryFileTransfer(computerControlInterface, collectionId);
			break;
		case FeatureCommand::FinishFileCollection:
			controller->finishFileCollection(computerControlInterface, collectionId);
			break;
		default:
			break;
		}
		return true;
	}

	if (message.featureUid() == m_browseFilesFeature.uid())
	{
		if (m_fileBrowserController == nullptr)
		{
			return true;
		}

		const auto sessionId = message.argument(Argument::BrowserSessionId).toUuid();
		switch (message.command<FeatureCommand>())
		{
		case FeatureCommand::QueryBrowseRoots:
			m_fileBrowserController->handleRootsReply(
				computerControlInterface,
				sessionId,
				message.argument(Argument::BrowseRoots).toByteArray());
			break;
		case FeatureCommand::BrowseDirectory:
			m_fileBrowserController->handleBrowseDirectoryReply(
				computerControlInterface,
				sessionId,
				message.argument(Argument::BrowserRequestId).toUuid(),
				message.argument(Argument::Success).toBool(),
				message.argument(Argument::DirectoryPath).toString(),
				message.argument(Argument::ParentDirectory).toString(),
				message.argument(Argument::DirectoryEntries).toByteArray(),
				message.argument(Argument::BrowseOffset).toInt(),
				message.argument(Argument::BrowseTotalCount).toInt(),
				message.hasArgument(Argument::BrowseIsLastPage)
					? message.argument(Argument::BrowseIsLastPage).toBool()
					: true,
				message.argument(Argument::ErrorMessage).toString());
			break;
		case FeatureCommand::BrowseFileContent:
			m_fileBrowserController->handleFilePreviewReply(
				computerControlInterface,
				sessionId,
				message.argument(Argument::Success).toBool(),
				message.argument(Argument::DirectoryPath).toString(),
				message.argument(Argument::BrowseFileData).toByteArray(),
				message.argument(Argument::BrowseFileSize).toLongLong(),
				message.argument(Argument::BrowseIsTruncated).toBool(),
				message.argument(Argument::ErrorMessage).toString());
			break;
		case FeatureCommand::DeleteRemotePath:
			m_fileBrowserController->handleDeletePathReply(
				computerControlInterface,
				sessionId,
				message.argument(Argument::Success).toBool(),
				message.argument(Argument::DirectoryPath).toString(),
				message.argument(Argument::ErrorMessage).toString());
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
		if (message.command<FeatureCommand>() == FeatureCommand::FinishFileTransfer)
		{
			VeyonCore::builtinFeatures().systemTrayIcon().showMessage(tr("File transfer"),
																	  tr("Received file %1.").arg(message.argument(Argument::FileName).toString()),
																	  server.featureWorkerManager());
		}

		// forward message to worker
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

	if (message.featureUid() == m_browseFilesFeature.uid())
	{
		pruneDeadBrowserContexts();

		const auto sessionId = message.argument(Argument::BrowserSessionId).toUuid();
		if (sessionId.isNull())
		{
			return false;
		}

		if (message.command<FeatureCommand>() == FeatureCommand::CloseFileBrowser)
		{
			const auto knownSession = m_fileBrowserContexts.remove(sessionId) > 0;

			if (m_fileBrowserContexts.isEmpty())
			{
				server.featureWorkerManager().discardPendingSessionWorkerMessages(message.featureUid());
				server.featureWorkerManager().stopWorker(message.featureUid());
				return true;
			}

			if (knownSession == false)
			{
				return true;
			}
		}
		else
		{
			m_fileBrowserContexts[sessionId] = messageContext;

			if (auto* ioDevice = messageContext.ioDevice())
			{
				if (m_watchedBrowserContextDevices.contains(ioDevice) == false)
				{
					m_watchedBrowserContextDevices.insert(ioDevice);
					QPointer<VeyonServerInterface> serverPtr(&server);
					connect(ioDevice, &QObject::destroyed, this, [this, serverPtr, ioDevice]() {
						m_watchedBrowserContextDevices.remove(ioDevice);
						for (auto it = m_fileBrowserContexts.begin(); it != m_fileBrowserContexts.end();)
						{
							if (it.value().ioDevice() == nullptr || it.value().ioDevice() == ioDevice)
							{
								it = m_fileBrowserContexts.erase(it);
							}
							else
							{
								++it;
							}
						}
						if (m_fileBrowserContexts.isEmpty() && serverPtr)
						{
							serverPtr->featureWorkerManager().discardPendingSessionWorkerMessages(m_browseFilesFeature.uid());
							serverPtr->featureWorkerManager().stopWorker(m_browseFilesFeature.uid());
						}
					});
				}
			}
		}

		// forward message to worker
		server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(message);

		return true;
	}

	return false;
}


bool FileTransferPlugin::handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message)
{
	if (message.featureUid() == m_collectFilesFeature.uid() &&
		message.hasArgument(Argument::CollectionId))
	{
		const auto collectionId = message.argument(Argument::CollectionId).toUuid();

		// forward message to master - if collectionId does not exist, default constructed MessageContext has
		// ioDevice=nullptr so sendFeatureMessageReply() will do nothing
		return server.sendFeatureMessageReply(m_fileCollectionContexts.value(collectionId), message);
	}

	if (message.featureUid() == m_browseFilesFeature.uid() &&
		message.hasArgument(Argument::BrowserSessionId))
	{
		const auto sessionId = message.argument(Argument::BrowserSessionId).toUuid();
		if (sessionId.isNull() || m_fileBrowserContexts.contains(sessionId) == false)
		{
			return false;
		}
		const auto context = m_fileBrowserContexts.value(sessionId);
		if (context.ioDevice() == nullptr)
		{
			m_fileBrowserContexts.remove(sessionId);
			return false;
		}
		return server.sendFeatureMessageReply(context, message);
	}

	return false;
}



bool FileTransferPlugin::handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	if (m_distributeFilesFeature.uid() == message.featureUid())
	{
		return handleDistributeFilesMessage(message);
	}

	if (m_collectFilesFeature.uid() == message.featureUid())
	{
		return handleCollectFilesMessage(worker, message);
	}

	if (m_browseFilesFeature.uid() == message.featureUid())
	{
		return handleBrowseFilesMessage(worker, message);
	}

	return false;
}



void FileTransferPlugin::sendStartMessage(QUuid transferId, const QString& fileName,
										  bool overwriteExistingFile, const ComputerControlInterfaceList& interfaces,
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
										 const ComputerControlInterfaceList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::ContinueFileTransfer).addArgument(Argument::TransferId, transferId).addArgument(Argument::DataChunk, data),
					   interfaces);
}



void FileTransferPlugin::sendCancelMessage(QUuid transferId,
										   const ComputerControlInterfaceList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::CancelFileTransfer).addArgument(Argument::TransferId, transferId), interfaces);
}



void FileTransferPlugin::sendFinishMessage(QUuid transferId, const QString& fileName,
										   bool openFileInApplication, const ComputerControlInterfaceList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::FinishFileTransfer).addArgument(Argument::TransferId, transferId).addArgument(Argument::FileName, fileName).addArgument(Argument::OpenFileInApplication, openFileInApplication), interfaces);
}



void FileTransferPlugin::sendOpenTransferFolderMessage(const ComputerControlInterfaceList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::OpenTransferFolder), interfaces);
}



void FileTransferPlugin::sendStopWorkerMessage(const ComputerControlInterfaceList& interfaces)
{
	sendFeatureMessage(FeatureMessage(m_distributeFilesFeature.uid(), FeatureCommand::StopWorker), interfaces);
}



void FileTransferPlugin::sendInitFileCollectionMessage(const FileCollection& collection,
													   ComputerControlInterface::Pointer computerControlInterface)
{
	computerControlInterface->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::InitFileCollection)
			.addArgument(Argument::CollectionId, collection.id));
}


void FileTransferPlugin::sendInitFileCollectionMessage(const FileCollection& collection,
													   ComputerControlInterface::Pointer computerControlInterface,
													   const QString& sourceDirectory,
													   const QString& filePattern,
													   FileCollectController::SubfolderHandling subfolderHandling,
													   const QStringList& explicitFiles)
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
	if (explicitFiles.isEmpty() == false)
	{
		msg.addArgument(Argument::Files, explicitFiles);
	}

	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendQueryBrowseRootsMessage(const QUuid& sessionId,
													   ComputerControlInterface::Pointer computerControlInterface)
{
	if (computerControlInterface.isNull())
	{
		return;
	}
	FeatureMessage msg(m_browseFilesFeature.uid(), FeatureCommand::QueryBrowseRoots);
	msg.addArgument(Argument::BrowserSessionId, sessionId);
	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendBrowseDirectoryMessage(const QUuid& sessionId,
													  ComputerControlInterface::Pointer computerControlInterface,
													  const QString& directoryPath,
													  bool includeHidden,
													  int offset,
													  const QUuid& requestId)
{
	if (computerControlInterface.isNull())
	{
		return;
	}
	FeatureMessage msg(m_browseFilesFeature.uid(), FeatureCommand::BrowseDirectory);
	msg.addArgument(Argument::BrowserSessionId, sessionId);
	msg.addArgument(Argument::DirectoryPath, directoryPath);
	msg.addArgument(Argument::IncludeHidden, includeHidden);
	msg.addArgument(Argument::BrowseOffset, offset);
	if (requestId.isNull() == false)
	{
		msg.addArgument(Argument::BrowserRequestId, requestId);
	}
	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendReadBrowseFileMessage(const QUuid& sessionId,
												   ComputerControlInterface::Pointer computerControlInterface,
												   const QString& filePath,
												   qint64 maxBytes)
{
	if (computerControlInterface.isNull())
	{
		return;
	}
	FeatureMessage msg(m_browseFilesFeature.uid(), FeatureCommand::BrowseFileContent);
	msg.addArgument(Argument::BrowserSessionId, sessionId);
	msg.addArgument(Argument::DirectoryPath, filePath);
	if (maxBytes > 0)
	{
		msg.addArgument(Argument::BrowseMaxBytes, maxBytes);
	}
	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendDeleteRemotePathMessage(const QUuid& sessionId,
													 ComputerControlInterface::Pointer computerControlInterface,
													 const QString& remotePath)
{
	if (computerControlInterface.isNull())
	{
		return;
	}
	FeatureMessage msg(m_browseFilesFeature.uid(), FeatureCommand::DeleteRemotePath);
	msg.addArgument(Argument::BrowserSessionId, sessionId);
	msg.addArgument(Argument::DirectoryPath, remotePath);
	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::sendCloseFileBrowserMessage(const QUuid& sessionId,
													   ComputerControlInterface::Pointer computerControlInterface)
{
	if (computerControlInterface.isNull())
	{
		return;
	}
	FeatureMessage msg(m_browseFilesFeature.uid(), FeatureCommand::CloseFileBrowser);
	msg.addArgument(Argument::BrowserSessionId, sessionId);
	computerControlInterface->sendFeatureMessage(msg);
}



void FileTransferPlugin::startUploadToDirectory(QWidget* parent,
												  ComputerControlInterface::Pointer computerControlInterface,
												  const QStringList& files,
												  const QString& destinationDirectory,
												  const std::function<void()>& onFinished)
{
	if (computerControlInterface.isNull() || files.isEmpty())
	{
		return;
	}

	if (controlDistributeFilesFeature(Operation::Initialize,
									  {{argToString(Argument::Files), files},
									   {argToString(Argument::DestinationDirectory), destinationDirectory}},
									  {computerControlInterface}))
	{
		auto dialog = new FileTransferDialog(m_fileTransferController, parent);
		connect(dialog, &QDialog::finished, dialog, &QDialog::deleteLater);
		if (onFinished)
		{
			connect(dialog, &QDialog::finished, this, [onFinished](int) { onFinished(); });
		}
		dialog->open();
	}
}



void FileTransferPlugin::sendFinishFileCollectionMessage(const FileCollection& collection,
														 ComputerControlInterface::Pointer computerControlInterface)
{
	computerControlInterface->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::FinishFileCollection)
			.addArgument(Argument::CollectionId, collection.id));
}



void FileTransferPlugin::sendStartFileTransferMessage(const FileCollection& collection,
													  ComputerControlInterface::Pointer computerControlInterface)
{
	computerControlInterface->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::StartFileTransfer)
			.addArgument(Argument::CollectionId, collection.id));
}



void FileTransferPlugin::sendContinueFileTransferMessage(const FileCollection& collection,
														 ComputerControlInterface::Pointer computerControlInterface)
{
	computerControlInterface->sendFeatureMessage(
		FeatureMessage(m_collectFilesFeature.uid(), FeatureCommand::ContinueFileTransfer)
			.addArgument(Argument::CollectionId, collection.id)
			.addArgument(Argument::TransferId, collection.currentTransferId));
}



QString FileTransferPlugin::destinationDirectory() const
{
	auto dir = VeyonCore::filesystem().expandPath(m_configuration.fileTransferDestinationDirectory());
	if (QDir(dir).exists() == false &&
		m_configuration.fileTransferCreateDestinationDirectory() &&
		VeyonCore::filesystem().ensurePathExists(dir) == false)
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



bool FileTransferPlugin::handleDistributeFilesMessage(const FeatureMessage& message)
{
	switch (message.command<FeatureCommand>())
	{
	case FeatureCommand::StartFileTransfer:
		m_currentFile.close();
		m_currentFile.setFileName({});
		m_currentFileName.clear();
		m_currentTransferId = QUuid();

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
				VeyonCore::filesystem().ensurePathExists(destDir) == false)
			{
				QMessageBox::critical(nullptr, tr("File transfer"),
									  tr("Could not receive the file because the destination directory could not be created."));
				return true;
			}

			m_currentFileName = Filesystem::safeJoin(destDir, message.argument(Argument::FileName).toString());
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
			m_currentFile.write(message.argument(Argument::DataChunk).toByteArray());
		}
		else
		{
			vWarning() << "received chunk for unknown transfer ID";
		}
		return true;

	case FeatureCommand::CancelFileTransfer:
		if (m_currentFile.isOpen() && message.argument(Argument::TransferId).toUuid() == m_currentTransferId)
		{
			// QFile::remove() does not work after opening via openFileSafely() (no file name)
			m_currentFile.close();
			m_currentFile.setFileName({});
			QFile::remove(m_currentFileName);
			m_currentFileName.clear();
			m_currentTransferId = QUuid();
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

		m_currentFile.close();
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
		QCoreApplication::quit();
		return true;

	default:
		break;
	}

	return false;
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
			const auto explicitFiles = message.argument(Argument::Files).toStringList();
			auto collectRecursively = m_configuration.collectFilesRecursively();
			if (message.hasArgument(Argument::CollectRecursively))
			{
				collectRecursively = message.argument(Argument::CollectRecursively).toBool();
			}
			fileCollectWorker = new FileCollectWorker(this, sourceDir, filePattern, collectRecursively, explicitFiles);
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



void FileTransferPlugin::pruneDeadBrowserContexts()
{
	for (auto it = m_fileBrowserContexts.begin(); it != m_fileBrowserContexts.end();)
	{
		if (it.value().ioDevice() == nullptr)
		{
			it = m_fileBrowserContexts.erase(it);
		}
		else
		{
			++it;
		}
	}
}



namespace {

void populateBrowseDirectoryReply(FeatureMessage& reply,
								  const Feature::Uid& featureUid,
								  const QUuid& sessionId,
								  const QUuid& requestId,
								  const QString& resolvedPath,
								  const QString& parentPath,
								  const QList<RemoteFileEntry>& entries,
								  int offset,
								  bool& isLastPage)
{
	int nextOffset = 0;
	const auto serialized = RemoteFileBrowser::serializeEntriesPage(
		entries, offset, RemoteFileBrowser::DefaultEntriesPerPage, nextOffset, isLastPage);

	reply = FeatureMessage(featureUid, FileTransferPlugin::FeatureCommand::BrowseDirectory);
	reply.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
	if (requestId.isNull() == false)
	{
		reply.addArgument(FileTransferPlugin::Argument::BrowserRequestId, requestId);
	}
	reply.addArgument(FileTransferPlugin::Argument::Success, true);
	reply.addArgument(FileTransferPlugin::Argument::DirectoryPath, resolvedPath);
	reply.addArgument(FileTransferPlugin::Argument::ParentDirectory, parentPath);
	reply.addArgument(FileTransferPlugin::Argument::DirectoryEntries, serialized);
	reply.addArgument(FileTransferPlugin::Argument::BrowseOffset, offset);
	reply.addArgument(FileTransferPlugin::Argument::BrowseTotalCount, entries.size());
	reply.addArgument(FileTransferPlugin::Argument::BrowseIsLastPage, isLastPage);
}

} // namespace



bool FileTransferPlugin::processBrowseRequest(const FeatureMessage& request,
												FeatureMessage& reply,
												const QString& homePath)
{
	const auto command = request.command<FeatureCommand>();
	const auto sessionId = request.argument(Argument::BrowserSessionId).toUuid();
	const auto browseFeatureUid = Feature::Uid("6573024f-ed00-4b37-be89-9e760726be43");

	switch (command)
	{
	case FeatureCommand::QueryBrowseRoots:
	{
		const auto roots = RemoteFileBrowser::queryRoots(homePath);
		reply = FeatureMessage(browseFeatureUid, FeatureCommand::QueryBrowseRoots);
		reply.addArgument(Argument::BrowserSessionId, sessionId);
		reply.addArgument(Argument::BrowseRoots, RemoteFileBrowser::serializeRoots(roots));
		return true;
	}

	case FeatureCommand::BrowseDirectory:
	{
		const auto requestedPath = request.argument(Argument::DirectoryPath).toString();
		const auto includeHidden = request.argument(Argument::IncludeHidden).toBool();
		const int offset = qMax(0, request.argument(Argument::BrowseOffset).toInt());
		const auto requestId = request.argument(Argument::BrowserRequestId).toUuid();

		QString resolvedPath;
		QString parentPath;
		QList<RemoteFileEntry> entries;
		QString errorMessage;

		const auto ok = RemoteFileBrowser::listDirectory(requestedPath, includeHidden,
														 resolvedPath, parentPath, entries, errorMessage, homePath);

		if (ok)
		{
			bool isLastPage = true;
			populateBrowseDirectoryReply(reply, browseFeatureUid, sessionId, requestId,
										 resolvedPath, parentPath, entries, offset, isLastPage);
		}
		else
		{
			reply = FeatureMessage(browseFeatureUid, FeatureCommand::BrowseDirectory);
			reply.addArgument(Argument::BrowserSessionId, sessionId);
			if (requestId.isNull() == false)
			{
				reply.addArgument(Argument::BrowserRequestId, requestId);
			}
			reply.addArgument(Argument::Success, false);
			reply.addArgument(Argument::ErrorMessage, errorMessage);
		}
		return true;
	}

	case FeatureCommand::BrowseFileContent:
	{
		const auto requestedPath = request.argument(Argument::DirectoryPath).toString();
		const auto maxBytes = request.argument(Argument::BrowseMaxBytes).toLongLong();

		QString resolvedPath;
		QByteArray data;
		qint64 totalSize = 0;
		bool isTruncated = false;
		QString errorMessage;

		const auto ok = RemoteFileBrowser::readFilePreview(requestedPath, maxBytes,
														   resolvedPath, data, totalSize, isTruncated,
														   errorMessage, homePath);

		reply = FeatureMessage(browseFeatureUid, FeatureCommand::BrowseFileContent);
		reply.addArgument(Argument::BrowserSessionId, sessionId);
		reply.addArgument(Argument::Success, ok);
		reply.addArgument(Argument::DirectoryPath, resolvedPath.isEmpty() ? requestedPath : resolvedPath);
		if (ok)
		{
			reply.addArgument(Argument::BrowseFileData, data);
			reply.addArgument(Argument::BrowseFileSize, totalSize);
			reply.addArgument(Argument::BrowseIsTruncated, isTruncated);
		}
		else
		{
			reply.addArgument(Argument::ErrorMessage, errorMessage);
		}
		return true;
	}

	case FeatureCommand::DeleteRemotePath:
	{
		const auto requestedPath = request.argument(Argument::DirectoryPath).toString();
		QString errorMessage;
		const auto ok = RemoteFileBrowser::deletePath(requestedPath, errorMessage, homePath);

		reply = FeatureMessage(browseFeatureUid, FeatureCommand::DeleteRemotePath);
		reply.addArgument(Argument::BrowserSessionId, sessionId);
		reply.addArgument(Argument::DirectoryPath, requestedPath);
		reply.addArgument(Argument::Success, ok);
		if (ok == false)
		{
			reply.addArgument(Argument::ErrorMessage, errorMessage);
		}
		return true;
	}

	default:
		break;
	}

	return false;
}



bool FileTransferPlugin::handleBrowseFilesMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	const auto command = message.command<FeatureCommand>();
	const auto sessionId = message.argument(Argument::BrowserSessionId).toUuid();

	if (command == FeatureCommand::CloseFileBrowser)
	{
		if (m_cachedBrowseListing.sessionId == sessionId)
		{
			m_cachedBrowseListing = {};
		}
		return true;
	}

	if (command == FeatureCommand::BrowseDirectory)
	{
		const auto requestId = message.argument(Argument::BrowserRequestId).toUuid();
		const int offset = qMax(0, message.argument(Argument::BrowseOffset).toInt());

		if (offset > 0 && requestId.isNull() == false &&
			m_cachedBrowseListing.sessionId == sessionId &&
			m_cachedBrowseListing.requestId == requestId)
		{
			bool isLastPage = true;
			FeatureMessage reply;
			populateBrowseDirectoryReply(
				reply, m_browseFilesFeature.uid(), sessionId, requestId,
				m_cachedBrowseListing.resolvedPath, m_cachedBrowseListing.parentPath,
				m_cachedBrowseListing.entries, offset, isLastPage);
			if (isLastPage)
			{
				m_cachedBrowseListing = {};
			}
			worker.sendFeatureMessageReply(reply);
			return true;
		}

		const auto requestedPath = message.argument(Argument::DirectoryPath).toString();
		const auto includeHidden = message.argument(Argument::IncludeHidden).toBool();

		QString resolvedPath;
		QString parentPath;
		QList<RemoteFileEntry> entries;
		QString errorMessage;

		if (RemoteFileBrowser::listDirectory(requestedPath, includeHidden,
											 resolvedPath, parentPath, entries, errorMessage))
		{
			bool isLastPage = true;
			FeatureMessage reply;
			populateBrowseDirectoryReply(
				reply, m_browseFilesFeature.uid(), sessionId, requestId,
				resolvedPath, parentPath, entries, offset, isLastPage);
			if (isLastPage == false && requestId.isNull() == false)
			{
				m_cachedBrowseListing = {sessionId, requestId, resolvedPath, parentPath, entries};
			}
			else
			{
				m_cachedBrowseListing = {};
			}
			worker.sendFeatureMessageReply(reply);
		}
		else
		{
			m_cachedBrowseListing = {};
			FeatureMessage reply(m_browseFilesFeature.uid(), FeatureCommand::BrowseDirectory);
			reply.addArgument(Argument::BrowserSessionId, sessionId);
			if (requestId.isNull() == false)
			{
				reply.addArgument(Argument::BrowserRequestId, requestId);
			}
			reply.addArgument(Argument::Success, false);
			reply.addArgument(Argument::ErrorMessage, errorMessage);
			worker.sendFeatureMessageReply(reply);
		}
		return true;
	}

	FeatureMessage reply;
	if (processBrowseRequest(message, reply))
	{
		worker.sendFeatureMessageReply(reply);
		return true;
	}

	return false;
}



bool FileTransferPlugin::controlDistributeFilesFeature(Operation operation, const QVariantMap& arguments,
													   const ComputerControlInterfaceList& computerControlInterfaces)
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
		m_fileTransferController->setInterfaces(computerControlInterfaces);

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
			controlDistributeFilesFeature(Operation::Initialize, arguments, computerControlInterfaces) == false)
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
			const auto finished = waitUntilFinishedInCli(m_fileTransferController, computerControlInterfaces,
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
													const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (operation == Operation::Initialize)
	{
		if (m_fileCollectController == nullptr)
		{
			m_fileCollectController = new FileCollectController(this);
		}

		m_fileCollectController->setInterfaces(computerControlInterfaces);

		return true;
	}

	if (operation == Operation::Start)
	{
		if (m_fileCollectController && m_fileCollectController->isRunning())
		{
			vCritical() << "collection already in progress";
			return false;
		}

		waitForUserInformationInCli(computerControlInterfaces);

		controlCollectFilesFeature(Operation::Initialize, arguments, computerControlInterfaces);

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
		auto success = waitUntilFinishedInCli(m_fileCollectController, computerControlInterfaces,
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



bool FileTransferPlugin::controlBrowseFilesFeature(Operation operation, const QVariantMap& arguments,
													 const ComputerControlInterfaceList& computerControlInterfaces)
{
	Q_UNUSED(arguments)

	if (operation == Operation::Initialize)
	{
		if (m_fileBrowserController == nullptr)
		{
			m_fileBrowserController = new RemoteFileBrowserController(this);
		}

		m_fileBrowserController->setInterfaces(computerControlInterfaces);
		return true;
	}

	if (operation == Operation::Stop)
	{
		if (m_fileBrowserController)
		{
			m_fileBrowserController->closeSession();
			m_fileBrowserController->deleteLater();
			m_fileBrowserController = nullptr;
		}
		return true;
	}

	return false;
}



IMPLEMENT_CONFIG_PROXY(FileTransferConfiguration)
