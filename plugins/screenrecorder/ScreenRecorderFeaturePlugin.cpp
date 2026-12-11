// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardPaths>
#include <QToolButton>
#include <QUrl>

#include "ComputerControlInterface.h"
#include "Filesystem.h"
#include "ScreenRecorderConfigurationPage.h"
#include "ScreenRecorderFeaturePlugin.h"
#include "ScreenRecordingSession.h"
#include "SessionUserFolders.h"
#include "VeyonAdapter.h"
#include "VeyonMasterInterface.h"


ScreenRecorderFeaturePlugin::ScreenRecorderFeaturePlugin(QObject* parent) :
	QObject(parent),
	m_configuration(&VeyonAdapter::configuration()),
	m_screenRecorderFeature(QStringLiteral("ScreenRecorder"),
							Feature::Flag::Action | Feature::Flag::Master,
							Feature::Uid("47d29e38-efc6-439a-8377-878b0f2497c1"),
							Feature::Uid(),
							tr("Screen recording"), {},
							tr("Use this function to record the screens of computers to video files."),
							QStringLiteral(":/screenrecorder/screen-recorder.png")),
	m_startRecordingFeature(QStringLiteral("StartScreenRecording"),
							Feature::Flag::Action | Feature::Flag::Master,
							Feature::Uid("13ebecf3-43e3-46ba-b868-e15202bac727"),
							m_screenRecorderFeature.uid(),
							tr("Start recording"), {},
							tr("Start recording the screens. The videos are saved on this computer."),
							QStringLiteral(":/screenrecorder/media-record.png")),
	m_stopRecordingFeature(QStringLiteral("StopScreenRecording"),
						   Feature::Flag::Action | Feature::Flag::Master,
						   Feature::Uid("49fce068-5f9c-47ef-b5d9-dbab10efbcae"),
						   m_screenRecorderFeature.uid(),
						   tr("Stop recording"), {},
						   tr("Stop recording the screens and finish the video files."),
						   QStringLiteral(":/screenrecorder/media-stop.png")),
	m_showRecordingsFeature(QStringLiteral("ShowScreenRecordings"),
							Feature::Flag::Action | Feature::Flag::Master,
							Feature::Uid("1a709a1b-4a0f-4f2e-9593-1744da209164"),
							m_screenRecorderFeature.uid(),
							tr("Open recordings folder"), {},
							tr("Open the folder containing the recorded videos."),
							QStringLiteral(":/screenrecorder/folder-videos.png")),
	m_features({m_screenRecorderFeature, m_startRecordingFeature, m_stopRecordingFeature, m_showRecordingsFeature})
{
	m_encoderThread.setObjectName(QStringLiteral("ScreenRecorderEncoder"));

	m_errorReportTimer.setSingleShot(true);
	m_errorReportTimer.setInterval(ErrorReportDelay);
	connect(&m_errorReportTimer, &QTimer::timeout, this, &ScreenRecorderFeaturePlugin::reportErrors);

	if (QCoreApplication::instance())
	{
		// finalize all video files properly when Veyon Master is closed
		connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
				this, &ScreenRecorderFeaturePlugin::stopAllRecordings);
	}
}



ScreenRecorderFeaturePlugin::~ScreenRecorderFeaturePlugin()
{
	stopAllRecordings();

	if (m_encoderThread.isRunning())
	{
		m_encoderThread.quit();
		m_encoderThread.wait();
	}
}



bool ScreenRecorderFeaturePlugin::controlFeature(Feature::Uid featureUid, Operation operation,
												 const QVariantMap& arguments,
												 const ComputerControlInterfaceList& computerControlInterfaces)
{
	Q_UNUSED(arguments)

	if (hasFeature(featureUid) == false || VeyonAdapter::isMaster() == false)
	{
		return false;
	}

	const auto isRecordingFeature = featureUid == m_screenRecorderFeature.uid() ||
		featureUid == m_startRecordingFeature.uid();

	if (isRecordingFeature && operation == Operation::Start)
	{
		return startRecording(computerControlInterfaces).started > 0;
	}

	if ((isRecordingFeature && operation == Operation::Stop) ||
		(featureUid == m_stopRecordingFeature.uid() && operation == Operation::Start))
	{
		return stopRecording(computerControlInterfaces).isEmpty() == false;
	}

	return false;
}



bool ScreenRecorderFeaturePlugin::startFeature(VeyonMasterInterface& master, const Feature& feature,
											   const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (hasFeature(feature.uid()) == false)
	{
		return false;
	}

	m_master = &master;

	if (feature == m_showRecordingsFeature)
	{
		showRecordingsDirectory();
		return true;
	}

	// the main button only acts as a toggle if the menu entries have been disabled
	const auto stop = feature == m_stopRecordingFeature ||
		(feature == m_screenRecorderFeature && isRecording(computerControlInterfaces));

	if (stop)
	{
		finishAndReport(stopRecording(computerControlInterfaces));
		return true;
	}

	const auto result = startRecording(computerControlInterfaces);

	if (result.error.isEmpty() == false)
	{
		QMessageBox::critical(mainWindow(), tr("Screen recording"), result.error);
		return false;
	}

	QStringList messages;
	if (result.started > 0)
	{
		messages.append(tr("Recording has been started for %n computer(s).", nullptr, result.started));
	}
	if (result.alreadyRecording > 0)
	{
		messages.append(tr("%n computer(s) are being recorded already.", nullptr, result.alreadyRecording));
	}
	if (result.notConnected > 0)
	{
		messages.append(tr("%n computer(s) are not connected and have been skipped.", nullptr, result.notConnected));
	}
	if (messages.isEmpty())
	{
		messages.append(tr("There are no computers to record."));
	}
	if (result.started > 0)
	{
		messages.append(QStringLiteral("\n") + tr("The videos are being saved to:\n%1").arg(result.directory) +
						(result.note.isEmpty() ? QString() : QStringLiteral("\n\n") + result.note) +
						QStringLiteral("\n\n") +
						tr("Use \"Stop recording\" to finish the videos."));
	}

	if (result.started > 0)
	{
		QMessageBox::information(mainWindow(), tr("Screen recording"), messages.join(QLatin1Char('\n')));
	}
	else
	{
		QMessageBox::warning(mainWindow(), tr("Screen recording"), messages.join(QLatin1Char('\n')));
	}

	return result.started > 0;
}



bool ScreenRecorderFeaturePlugin::stopFeature(VeyonMasterInterface& master, const Feature& feature,
											  const ComputerControlInterfaceList& computerControlInterfaces)
{
	Q_UNUSED(master)
	Q_UNUSED(feature)
	Q_UNUSED(computerControlInterfaces)

	return false;
}



ConfigurationPage* ScreenRecorderFeaturePlugin::createConfigurationPage()
{
	return new ScreenRecorderConfigurationPage(m_configuration);
}



ScreenRecorderFeaturePlugin::StartResult ScreenRecorderFeaturePlugin::startRecording(
	const ComputerControlInterfaceList& computerControlInterfaces)
{
	StartResult result;

	if (computerControlInterfaces.isEmpty())
	{
		return result;
	}

	ScreenRecordingSession::Settings settings;
	settings.ffmpegPath = findFfmpeg();
	const auto location = resolveOutputLocation();
	settings.outputDirectory = location.directory;
	result.directory = location.directory;
	result.note = location.note;
	settings.frameRate = qBound(1, m_configuration.frameRate(), 30);
	settings.maximumVideoWidth = qMax(0, m_configuration.maximumVideoWidth());
	settings.encoderArguments = QProcess::splitCommand(m_configuration.encoderArguments());

	if (settings.ffmpegPath.isEmpty())
	{
		result.error = tr("The FFmpeg program required for recording videos could not be found.\n\n"
						  "Please download FFmpeg (https://ffmpeg.org/download.html) and copy the file \"%1\" "
						  "to the Veyon program directory (%2). Alternatively set the path to the program "
						  "file on the \"Screen recorder\" page in Veyon Configurator.")
			.arg(QStringLiteral("ffmpeg") + VeyonAdapter::executableSuffix(),
				 QDir::toNativeSeparators(QCoreApplication::applicationDirPath()));
		return result;
	}

	if (settings.encoderArguments.isEmpty())
	{
		result.error = tr("No encoder arguments have been configured for the screen recorder.");
		return result;
	}

	result.error = checkOutputDirectory(settings.outputDirectory);
	if (result.error.isEmpty() == false)
	{
		return result;
	}

	m_recordingLocation = location;

	if (m_encoderThread.isRunning() == false)
	{
		m_encoderThread.start();
	}

	for (const auto& controlInterface : computerControlInterfaces)
	{
		if (controlInterface.isNull())
		{
			continue;
		}

		const auto key = sessionKey(controlInterface->computer());
		if (m_sessions.contains(key))
		{
			++result.alreadyRecording;
			continue;
		}

		if (controlInterface->state() != ComputerControlInterface::State::Connected)
		{
			++result.notConnected;
			continue;
		}

		auto session = new ScreenRecordingSession(controlInterface, settings, &m_encoderThread, this);
		connect(session, &ScreenRecordingSession::failed, this, [this, session]() {
			handleSessionFailed(session);
		});
		connect(session, &ScreenRecordingSession::finished, this, [this, session]() {
			handleSessionFinished(session);
		});

		m_sessions.insert(key, session);
		session->start();

		++result.started;
	}

	updateToolButton();

	return result;
}



ScreenRecorderFeaturePlugin::SessionList ScreenRecorderFeaturePlugin::stopRecording(
	const ComputerControlInterfaceList& computerControlInterfaces)
{
	SessionList stopped;

	for (const auto& controlInterface : computerControlInterfaces)
	{
		if (controlInterface.isNull())
		{
			continue;
		}

		auto session = m_sessions.take(sessionKey(controlInterface->computer()));
		if (session)
		{
			m_finishingSessions.append(session);
			session->stop();
			stopped.append(session);
		}
	}

	updateToolButton();

	return stopped;
}



ScreenRecorderFeaturePlugin::SessionList ScreenRecorderFeaturePlugin::stopAllSessions()
{
	const auto sessions = m_sessions.values();
	m_sessions.clear();

	for (auto session : sessions)
	{
		m_finishingSessions.append(session);
		session->stop();
	}

	updateToolButton();

	return sessions;
}



void ScreenRecorderFeaturePlugin::finishAndReport(const SessionList& stoppedSessions)
{
	if (m_awaitedSessions.isEmpty() == false)
	{
		// a report is pending already (should not happen as its progress dialog is modal)
		return;
	}

	// FFmpeg needs a moment for finishing the video files - wait for it so the report can tell
	// what has really been written
	m_awaitedResults.clear();
	for (auto session : stoppedSessions)
	{
		if (m_finishingSessions.contains(session))
		{
			m_awaitedSessions.append(session);
		}
	}

	if (m_awaitedSessions.isEmpty() == false)
	{
		QProgressDialog progressDialog(tr("Finishing the video files..."), {}, 0, 0, mainWindow());
		progressDialog.setWindowTitle(tr("Screen recording"));
		progressDialog.setWindowModality(Qt::WindowModal);
		progressDialog.setCancelButton(nullptr);
		progressDialog.setMinimumDuration(ProgressDialogDelay);

		QEventLoop eventLoop;
		connect(this, &ScreenRecorderFeaturePlugin::awaitedSessionsFinished, &eventLoop, &QEventLoop::quit);
		QTimer::singleShot(FinishWaitTimeout, &eventLoop, &QEventLoop::quit);
		eventLoop.exec();

		progressDialog.reset();
	}

	if (m_shuttingDown)
	{
		return;
	}

	const auto unfinished = int(m_awaitedSessions.count());
	const auto results = m_awaitedResults;
	m_awaitedSessions.clear();
	m_awaitedResults.clear();

	showStopResult(int(stoppedSessions.count()), unfinished, results);
}



void ScreenRecorderFeaturePlugin::showStopResult(int stopped, int unfinished, const QList<SessionResult>& results)
{
	// Veyon only passes the selected computers or the ones currently displayed, so recordings
	// of other computers (e.g. hidden by a filter) have to be reachable in a different way
	const auto remaining = int(m_sessions.count());

	if (stopped <= 0 && remaining <= 0)
	{
		QMessageBox::information(mainWindow(), tr("Screen recording"),
								 tr("No screens are being recorded at the moment."));
		return;
	}

	const QLocale locale;
	const auto location = m_recordingLocation.directory.isEmpty() ? resolveOutputLocation() : m_recordingLocation;
	const auto directory = location.directory;

	QStringList fileList;
	QStringList failures;
	QStringList emptyRecordings;
	QStringList details;
	qint64 totalSize = 0;
	int fileCount = 0;

	details.append(QStringLiteral("Screen recorder plugin %1 for Veyon %2")
					   .arg(version().toString(), VeyonAdapter::applicationVersion()));
	details.append(QStringLiteral("Directory: %1").arg(directory));
	details.append(QStringLiteral("Veyon Master is run by: %1").arg(SessionUserFolders::processUserName()));
	if (const auto sessionUser = SessionUserFolders::query(); sessionUser.isValid())
	{
		details.append(QStringLiteral("Logged-on user: %1 (%2)").arg(sessionUser.userName(),
			sessionUser.directory(SessionUserFolders::Folder::Profile)));
	}
	details.append(QStringLiteral("FFmpeg: %1").arg(QDir::toNativeSeparators(findFfmpeg())));

	for (const auto& result : results)
	{
		details.append(QStringLiteral("\n%1: %2 frame(s) captured").arg(result.computerName).arg(result.framesCaptured));

		for (const auto& file : result.files)
		{
			++fileCount;
			totalSize += file.size;
			if (fileCount <= MaximumListedFiles)
			{
				fileList.append(QStringLiteral("%1 (%2)").arg(QFileInfo(file.filePath).fileName(),
															  locale.formattedDataSize(file.size, 1, QLocale::DataSizeTraditionalFormat)));
			}
			details.append(QStringLiteral("  %1 (%2 bytes)").arg(file.filePath).arg(file.size));
		}

		if (result.errorMessage.isEmpty() == false)
		{
			failures.append(QStringLiteral("%1: %2").arg(result.computerName, result.errorMessage));
			details.append(QStringLiteral("  Error: %1").arg(result.errorMessage));
		}
		else if (result.files.isEmpty())
		{
			emptyRecordings.append(QStringLiteral("%1: %2").arg(result.computerName, result.statusMessage));
			details.append(QStringLiteral("  No video: %1").arg(result.statusMessage));
		}
	}

	if (fileCount > MaximumListedFiles)
	{
		fileList.append(tr("... and %n more", nullptr, fileCount - MaximumListedFiles));
	}

	const auto shortened = [this](QStringList list) {
		list.removeDuplicates();
		if (list.count() > MaximumListedComputers)
		{
			const auto omitted = int(list.count()) - MaximumListedComputers;
			list = list.mid(0, MaximumListedComputers);
			list.append(tr("... and %n more", nullptr, omitted));
		}
		return list.join(QLatin1Char('\n'));
	};

	QStringList messages;
	if (stopped > 0)
	{
		messages.append(tr("Recording has been stopped for %n computer(s).", nullptr, stopped));
	}
	if (remaining > 0)
	{
		messages.append(tr("%n recording(s) are still running for computers which are not selected or "
						   "currently not displayed.", nullptr, remaining));
	}
	if (fileCount > 0)
	{
		messages.append(QStringLiteral("\n") +
						tr("%n video file(s) (%1) have been saved in:\n%2", nullptr, fileCount)
							.arg(locale.formattedDataSize(totalSize, 1, QLocale::DataSizeTraditionalFormat), directory) +
						QStringLiteral("\n\n") + fileList.join(QLatin1Char('\n')));
		if (location.note.isEmpty() == false)
		{
			messages.append(QStringLiteral("\n") + location.note);
		}
	}
	else if (stopped > 0 && unfinished <= 0)
	{
		messages.append(QStringLiteral("\n") + tr("No video has been recorded."));
	}
	if (emptyRecordings.isEmpty() == false)
	{
		messages.append(QStringLiteral("\n") +
						tr("Nothing has been recorded for %n computer(s):", nullptr, int(emptyRecordings.count())) +
						QStringLiteral("\n") + shortened(emptyRecordings));
	}
	if (failures.isEmpty() == false)
	{
		QString failureMessage = tr("Screen recording has failed for %n computer(s):", nullptr, int(failures.count())) +
			QStringLiteral("\n") + shortened(failures);
		if (fileCount <= 0)
		{
			failureMessage += QStringLiteral("\n\n") + accessHint();
		}
		messages.append(QStringLiteral("\n") + failureMessage);
	}
	if (unfinished > 0)
	{
		messages.append(QStringLiteral("\n") +
						tr("The video files of %n computer(s) are still being finished.", nullptr, unfinished));
	}

	if (failures.isEmpty() == false || emptyRecordings.isEmpty() == false)
	{
		vWarning() << details;
	}

	const auto successful = failures.isEmpty() && (fileCount > 0 || stopped <= 0 || unfinished > 0);

	QMessageBox messageBox(successful ? QMessageBox::Information : QMessageBox::Warning,
						   tr("Screen recording"), messages.join(QLatin1Char('\n')),
						   QMessageBox::Ok, mainWindow());
	if (results.isEmpty() == false)
	{
		messageBox.setDetailedText(details.join(QLatin1Char('\n')));
	}
	const auto stopAllButton = remaining > 0 ?
		messageBox.addButton(tr("Stop all recordings"), QMessageBox::ActionRole) : nullptr;
	const auto openButton = fileCount > 0 || unfinished > 0 ?
		messageBox.addButton(tr("Open folder"), QMessageBox::ActionRole) : nullptr;
	messageBox.setDefaultButton(QMessageBox::Ok);
	messageBox.exec();

	if (stopAllButton && messageBox.clickedButton() == stopAllButton)
	{
		finishAndReport(stopAllSessions());
	}
	else if (openButton && messageBox.clickedButton() == openButton)
	{
		showRecordingsDirectory();
	}
}



void ScreenRecorderFeaturePlugin::stopAllRecordings()
{
	const auto sessions = m_sessions.values() + m_finishingSessions;
	m_sessions.clear();
	m_finishingSessions.clear();

	// nobody is going to read a report any more
	m_shuttingDown = true;
	m_awaitedSessions.clear();
	m_awaitedResults.clear();
	Q_EMIT awaitedSessionsFinished();

	// let all encoders finish in parallel before waiting for each of them
	for (auto session : sessions)
	{
		session->disconnect(this);
		session->stop();
	}

	for (auto session : sessions)
	{
		session->stopAndWait();
		delete session;
	}
}



bool ScreenRecorderFeaturePlugin::isRecording(const ComputerControlInterfaceList& computerControlInterfaces) const
{
	for (const auto& controlInterface : computerControlInterfaces)
	{
		if (controlInterface && m_sessions.contains(sessionKey(controlInterface->computer())))
		{
			return true;
		}
	}

	return false;
}



void ScreenRecorderFeaturePlugin::handleSessionFailed(ScreenRecordingSession* session)
{
	// the session stops on its own and emits finished() afterwards
	const auto key = m_sessions.key(session);
	if (key.isEmpty() == false)
	{
		m_sessions.remove(key);
		m_finishingSessions.append(session);
	}

	session->setProperty(ErrorReportedProperty, true);
	m_pendingErrors.append(QStringLiteral("%1: %2").arg(session->computerName(), session->errorMessage()));
	m_errorReportTimer.start();

	updateToolButton();
}



void ScreenRecorderFeaturePlugin::handleSessionFinished(ScreenRecordingSession* session)
{
	const auto key = m_sessions.key(session);
	if (key.isEmpty() == false)
	{
		m_sessions.remove(key);
	}
	m_finishingSessions.removeAll(session);

	if (m_awaitedSessions.removeAll(session) > 0)
	{
		// the outcome (including errors) is part of the report shown after stopping
		m_awaitedResults.append({session->computerName(), session->recordedFiles(), session->statusMessage(),
								 session->errorMessage(), session->framesCaptured()});
		if (m_awaitedSessions.isEmpty())
		{
			Q_EMIT awaitedSessionsFinished();
		}
	}
	else if (session->errorMessage().isEmpty() == false &&
			 session->property(ErrorReportedProperty).toBool() == false)
	{
		// an error occurred while finishing the video file
		m_pendingErrors.append(QStringLiteral("%1: %2").arg(session->computerName(), session->errorMessage()));
		m_errorReportTimer.start();
	}

	session->deleteLater();

	updateToolButton();
}



void ScreenRecorderFeaturePlugin::reportErrors()
{
	if (m_pendingErrors.isEmpty())
	{
		return;
	}

	static constexpr auto MaximumErrors = 5;

	auto errors = m_pendingErrors;
	m_pendingErrors.clear();

	// computers can have identical names, so count before removing duplicate messages
	const auto count = errors.count();
	errors.removeDuplicates();

	// FFmpeg could not create the video file
	const auto outputFileError = errors.join(QLatin1Char(' ')).contains(QStringLiteral("opening output"), Qt::CaseInsensitive) ||
		errors.join(QLatin1Char(' ')).contains(QStringLiteral("Permission denied"), Qt::CaseInsensitive);

	if (errors.count() > MaximumErrors)
	{
		const auto omitted = errors.count() - MaximumErrors;
		errors = errors.mid(0, MaximumErrors);
		errors.append(tr("... and %n more", nullptr, omitted));
	}

	vWarning() << errors;

	// several recordings can fail at once, so show one non-blocking message for all of them
	auto messageBox = new QMessageBox(QMessageBox::Warning, tr("Screen recording"),
									  tr("Screen recording has failed for %n computer(s):", nullptr, count) +
										  QStringLiteral("\n\n") + errors.join(QStringLiteral("\n\n")) +
										  (outputFileError ? QStringLiteral("\n\n") + accessHint() : QString()),
									  QMessageBox::Ok, mainWindow());
	messageBox->setAttribute(Qt::WA_DeleteOnClose);
	messageBox->setModal(false);
	messageBox->show();
}



void ScreenRecorderFeaturePlugin::updateToolButton()
{
	const auto window = mainWindow();
	if (window == nullptr)
	{
		return;
	}

	// reflect the number of active recordings in the toolbar
	const auto button = window->findChild<QToolButton*>(m_screenRecorderFeature.name());
	if (button)
	{
		const auto count = m_sessions.count();
		button->setIcon(QIcon(count > 0 ? QStringLiteral(":/screenrecorder/screen-recorder-active.png") :
										  m_screenRecorderFeature.iconUrl()));
		button->setText(count > 0 ? tr("Recording (%1)").arg(count) : m_screenRecorderFeature.displayName());
	}
}



void ScreenRecorderFeaturePlugin::showRecordingsDirectory()
{
	// show the folder the current recordings are saved to
	const auto directory = m_sessions.isEmpty() || m_recordingLocation.directory.isEmpty() ?
		resolveOutputLocation().directory : m_recordingLocation.directory;

	const auto error = checkOutputDirectory(directory);
	if (error.isEmpty() == false)
	{
		QMessageBox::warning(mainWindow(), tr("Screen recording"), error);
		return;
	}

	if (QDesktopServices::openUrl(QUrl::fromLocalFile(directory)) == false)
	{
		QMessageBox::information(mainWindow(), tr("Screen recording"),
								 tr("The videos are saved to:\n%1").arg(directory));
	}
}



QString ScreenRecorderFeaturePlugin::checkOutputDirectory(const QString& directory) const
{
	const auto reason = outputDirectoryProblem(directory);
	if (reason.isEmpty())
	{
		return {};
	}

	vWarning() << directory << reason;

	return tr("The directory for recordings cannot be used:\n%1\n\nReason: %2.").arg(directory, reason) +
		QStringLiteral("\n\n") + accessHint();
}



QString ScreenRecorderFeaturePlugin::outputDirectoryProblem(const QString& directory) const
{
	QString reason;

	if (directory.trimmed().isEmpty())
	{
		reason = tr("no directory has been configured");
	}
	else if (VeyonAdapter::ensurePathExists(directory) == false || QDir(directory).exists() == false)
	{
		reason = tr("the directory does not exist and could not be created");
	}
	else
	{
		// The file attributes do not tell whether a directory is writable on Windows (and security
		// software may deny access on a per-program basis), so simply try.
		QFile testFile(QDir(directory).absoluteFilePath(
			QStringLiteral("veyon-screenrecorder-test-%1.tmp").arg(QCoreApplication::applicationPid())));
		testFile.remove();

		if (testFile.open(QIODevice::WriteOnly) == false || testFile.write("test") != 4 || testFile.flush() == false)
		{
			reason = tr("no files can be created in it (%1)").arg(testFile.errorString());
		}
		else if (QFileInfo::exists(testFile.fileName()) == false)
		{
			reason = tr("files written to it do not show up");
		}

		testFile.close();
		testFile.remove();
	}

	return reason;
}



QString ScreenRecorderFeaturePlugin::accessHint()
{
	return tr("Security software can block programs from writing to folders such as Documents, Pictures and "
			  "Videos (e.g. \"Controlled folder access\" in Windows Security). In that case either allow "
			  "veyon-master.exe and ffmpeg.exe there, or choose a different directory for recordings on the "
			  "\"Screen recorder\" page in Veyon Configurator.");
}



ScreenRecorderFeaturePlugin::OutputLocation ScreenRecorderFeaturePlugin::resolveOutputLocation() const
{
	const auto configuredDirectory = m_configuration.outputDirectory();
	const auto ownDirectory = VeyonAdapter::expandPath(configuredDirectory);

	// Veyon Master can be run by a different user than the one logged on to the desktop (e.g. via
	// "Run as administrator" with an administrator account). Personal folders such as %VIDEOS%
	// then have to refer to the logged-on user - nobody else is going to look for the videos.
	const auto sessionUser = SessionUserFolders::query();
	if (sessionUser.isValid() == false)
	{
		return {ownDirectory, {}};
	}

	bool personalFolder = false;
	const auto sessionDirectory = VeyonAdapter::expandPath(
		sessionUser.expandVariables(configuredDirectory, &personalFolder));
	if (personalFolder == false)
	{
		// a fixed directory has been configured
		return {ownDirectory, {}};
	}

	const auto sessionDirectoryProblem = outputDirectoryProblem(sessionDirectory);
	if (sessionDirectoryProblem.isEmpty())
	{
		return {sessionDirectory, {}};
	}

	auto processUser = SessionUserFolders::processUserName();
	if (processUser.isEmpty())
	{
		processUser = tr("unknown");
	}

	vWarning() << "Veyon Master is run by" << processUser << "and cannot use the directory" << sessionDirectory
			   << "of the logged-on user" << sessionUser.userName() << sessionDirectoryProblem;

	// second choice: the folder for videos shared by all users of this computer
	static const auto videosVariable = QStringLiteral("%VIDEOS%");
	const auto publicVideosDirectory = SessionUserFolders::publicVideosDirectory();
	if (configuredDirectory.contains(videosVariable) && publicVideosDirectory.isEmpty() == false)
	{
		const auto publicDirectory = VeyonAdapter::expandPath(
			QString(configuredDirectory).replace(videosVariable, publicVideosDirectory));
		if (outputDirectoryProblem(publicDirectory).isEmpty())
		{
			return {publicDirectory,
					tr("Note: Veyon Master is being run as user \"%1\" and cannot write to the folders of \"%2\", "
					   "who is logged on to this computer. The videos are therefore saved to the public videos "
					   "folder, which all users of this computer can open.").arg(processUser, sessionUser.userName())};
		}
	}

	return {ownDirectory,
			tr("Note: Veyon Master is being run as user \"%1\", so the videos are saved to the folders of this "
			   "user. \"%2\", who is logged on to this computer, may not be able to open them. Please set a "
			   "directory which both users can access on the \"Screen recorder\" page in Veyon Configurator.")
				.arg(processUser, sessionUser.userName())};
}



QString ScreenRecorderFeaturePlugin::findFfmpeg() const
{
	const auto configuredPath = VeyonAdapter::expandPath(m_configuration.ffmpegPath().trimmed());
	if (configuredPath.isEmpty() == false)
	{
		const QFileInfo fileInfo(configuredPath);
		if (fileInfo.isFile())
		{
			return fileInfo.absoluteFilePath();
		}

		// allow specifying the directory containing the program or just its name as well
		const auto found = fileInfo.isDir() ?
			QStandardPaths::findExecutable(QStringLiteral("ffmpeg"), {fileInfo.absoluteFilePath()}) :
			QStandardPaths::findExecutable(configuredPath);
		if (found.isEmpty() == false)
		{
			return found;
		}

		vWarning() << "configured FFmpeg program" << configuredPath << "not found";
	}

	const auto applicationDirectory = QCoreApplication::applicationDirPath();
	const auto bundled = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"),
														{applicationDirectory,
														 applicationDirectory + QStringLiteral("/ffmpeg"),
														 applicationDirectory + QStringLiteral("/ffmpeg/bin")});
	if (bundled.isEmpty() == false)
	{
		return bundled;
	}

	return QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
}



QWidget* ScreenRecorderFeaturePlugin::mainWindow() const
{
	return m_master ? m_master->mainWindow() : nullptr;
}



QString ScreenRecorderFeaturePlugin::sessionKey(const Computer& computer)
{
	return computer.networkObjectUid().isNull() ?
		computer.hostName() :
		computer.networkObjectUid().toString();
}


IMPLEMENT_CONFIG_PROXY(ScreenRecorderConfiguration)
