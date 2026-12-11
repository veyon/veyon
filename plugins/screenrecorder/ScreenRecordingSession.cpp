// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - recording session

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QThread>

#include "ScreenRecordingSession.h"
#include "VeyonAdapter.h"
#include "VncConnection.h"


static QString buildFileNameBase(const QString& computerName, const QString& userLoginName)
{
	auto name = ScreenRecordingSession::sanitizeFileName(computerName);

	const auto user = ScreenRecordingSession::sanitizeFileName(VeyonAdapter::stripDomain(userLoginName));
	if (user.isEmpty() == false)
	{
		name += QLatin1Char('_') + user;
	}

	return name + QLatin1Char('_') + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
}



static void removeEmptyFile(const QString& filePath)
{
	const QFileInfo fileInfo(filePath);
	if (filePath.isEmpty() == false && fileInfo.isFile() && fileInfo.size() == 0)
	{
		QFile::remove(fileInfo.absoluteFilePath());
	}
}



ScreenRecordingSession::ScreenRecordingSession(const ComputerControlInterface::Pointer& computerControlInterface,
											   const Settings& settings, QThread* encoderThread, QObject* parent) :
	QObject(parent),
	m_computer(computerControlInterface->computer()),
	m_computerName(computerControlInterface->computerName()),
	m_userLoginName(computerControlInterface->userLoginName()),
	m_settings(settings),
	m_encoderThread(encoderThread),
	m_pendingFrames(VideoEncoder::PendingFrameCounter::create(0))
{
	connect(&m_captureTimer, &QTimer::timeout, this, &ScreenRecordingSession::captureFrame);

	m_updateIntervalTimer.setInterval(UpdateIntervalRefreshInterval);
	connect(&m_updateIntervalTimer, &QTimer::timeout, this, [this]() {
		applyUpdateInterval();
		if (--m_updateIntervalRefreshes <= 0)
		{
			m_updateIntervalTimer.stop();
		}
	});
}



ScreenRecordingSession::~ScreenRecordingSession()
{
	if (m_started && m_finished == false)
	{
		stopAndWait();
	}
}



void ScreenRecordingSession::start()
{
	if (m_started)
	{
		return;
	}

	m_started = true;

	reserveOutputFile();

	// a dedicated connection in live mode delivers complete frames in the quality configured
	// for remote access, regardless of what the main window does with its own connection
	m_controlInterface = ComputerControlInterface::Pointer::create(m_computer);

	connect(m_controlInterface.data(), &ComputerControlInterface::framebufferUpdated, this, [this]() {
		m_frameChanged = true;
	});
	connect(m_controlInterface.data(), &ComputerControlInterface::stateChanged,
			this, &ScreenRecordingSession::handleStateChanged);

	m_controlInterface->start({}, ComputerControlInterface::UpdateMode::Live);

	m_startTime.start();
	m_captureTimer.start(1000 / qBound(1, m_settings.frameRate, 60));
}



void ScreenRecordingSession::stop()
{
	if (m_stopping || m_started == false)
	{
		return;
	}

	m_stopping = true;
	m_captureTimer.stop();
	m_updateIntervalTimer.stop();

	if (m_encoder)
	{
		// let the video end at the time of stopping
		if (m_controlInterface &&
			m_controlInterface->state() == ComputerControlInterface::State::Connected &&
			m_controlInterface->hasValidFramebuffer())
		{
			const auto frame = m_controlInterface->framebuffer();
			if (frame.size() == m_frameSize && frameGapExceeded() == false)
			{
				m_pendingFrames->ref();
				QMetaObject::invokeMethod(m_encoder, [encoder = m_encoder, frame]() {
					encoder->writeFrame(frame);
				});
			}
		}

		finishEncoder();
	}

	if (m_outputFiles.isEmpty())
	{
		m_statusMessage = tr("no screen content has been received (%1)").arg(connectionStateDescription());
	}

	if (m_controlInterface)
	{
		m_controlInterface->disconnect(this);
		m_controlInterface->stop();
		m_controlInterface.clear();
	}

	if (m_outputFiles.isEmpty())
	{
		// nothing has been recorded at all
		removeEmptyFile(m_reservedFile);
	}

	// never emit finished() from within stop()
	QTimer::singleShot(0, this, &ScreenRecordingSession::checkFinished);
}



void ScreenRecordingSession::stopAndWait()
{
	stop();

	const auto encoders = m_activeEncoders;
	m_activeEncoders.clear();

	for (auto encoder : encoders)
	{
		encoder->disconnect(this);
		if (m_encoderThread && m_encoderThread->isRunning() && QThread::currentThread() != m_encoderThread)
		{
			QMetaObject::invokeMethod(encoder, [encoder]() {
				encoder->finishAndWait();
			}, Qt::BlockingQueuedConnection);
		}
		removeEmptyFile(encoder->outputFile());
		encoder->deleteLater();
	}

	checkFinished();
}



QString ScreenRecordingSession::sanitizeFileName(const QString& name)
{
	static const QRegularExpression unsupportedCharacters{QStringLiteral("[^\\p{L}\\p{N}.\\-]+"),
														  QRegularExpression::UseUnicodePropertiesOption};
	static const QRegularExpression surroundingSeparators{QStringLiteral("^[_.]+|[_.]+$")};

	auto sanitized = name.trimmed();
	sanitized.replace(unsupportedCharacters, QStringLiteral("_"));
	sanitized.remove(surroundingSeparators);

	return sanitized.left(64);
}



void ScreenRecordingSession::captureFrame()
{
	if (m_stopping || m_controlInterface.isNull())
	{
		return;
	}

	if (m_controlInterface->state() != ComputerControlInterface::State::Connected ||
		m_controlInterface->hasValidFramebuffer() == false)
	{
		if (m_framesCaptured == 0 && m_startTime.hasExpired(ConnectTimeout))
		{
			fail(tr("No screen content has been received from the computer (%1).").arg(connectionStateDescription()));
		}
		else if (m_encoder && frameGapExceeded())
		{
			// the computer stays away: finalize the video file now, recording continues in a
			// new file as soon as the computer is back
			vInfo() << m_computerName << "is not reachable, finishing the current video file";
			finishEncoder();
		}
		return;
	}

	const auto frame = m_controlInterface->framebuffer();
	if (frame.isNull() || frame.width() < MinimumFrameSize || frame.height() < MinimumFrameSize)
	{
		return;
	}

	if (m_encoder && (frame.size() != m_frameSize || frameGapExceeded()))
	{
		// the screen resolution has changed or recording has been interrupted for too long:
		// continue in a new video file
		finishEncoder();
	}

	if (m_encoder == nullptr)
	{
		if (startEncoder(frame.size()) == false)
		{
			return;
		}
		m_frameChanged = true;
	}

	if (m_frameChanged == false && m_lastFrameTime.isValid() && m_lastFrameTime.hasExpired(KeepAliveInterval) == false)
	{
		return;
	}

	if (m_pendingFrames->loadRelaxed() >= MaximumPendingFrames)
	{
		// the encoder thread is busy - try again with the next tick
		return;
	}

	m_frameChanged = false;
	m_lastFrameTime.start();
	m_lastFrameSystemTime = QDateTime::currentMSecsSinceEpoch();
	++m_framesCaptured;

	m_pendingFrames->ref();
	QMetaObject::invokeMethod(m_encoder, [encoder = m_encoder, frame]() {
		encoder->writeFrame(frame);
	});
}



bool ScreenRecordingSession::startEncoder(QSize frameSize)
{
	VideoEncoder::Settings encoderSettings;
	encoderSettings.ffmpegPath = m_settings.ffmpegPath;
	encoderSettings.outputFile = nextOutputFile();
	encoderSettings.frameSize = frameSize;
	encoderSettings.frameRate = m_settings.frameRate;
	encoderSettings.maximumVideoWidth = m_settings.maximumVideoWidth;
	encoderSettings.encoderArguments = m_settings.encoderArguments;

	vInfo() << "recording screen of" << m_computerName << frameSize << "to" << encoderSettings.outputFile;

	auto encoder = new VideoEncoder(encoderSettings, m_pendingFrames);
	encoder->moveToThread(m_encoderThread);

	connect(encoder, &VideoEncoder::finished, this, [this, encoder](bool success, const QString& details) {
		handleEncoderFinished(encoder, success, details);
	});

	QMetaObject::invokeMethod(encoder, [encoder]() {
		encoder->start();
	});

	m_encoder = encoder;
	m_activeEncoders.append(encoder);
	m_frameSize = frameSize;
	m_lastFrameSystemTime = 0;
	m_outputFiles.append(encoderSettings.outputFile);

	return true;
}



void ScreenRecordingSession::finishEncoder()
{
	if (m_encoder)
	{
		QMetaObject::invokeMethod(m_encoder, [encoder = m_encoder]() {
			encoder->finish();
		});
		m_encoder = nullptr;
	}
}



void ScreenRecordingSession::handleEncoderFinished(VideoEncoder* encoder, bool success, const QString& details)
{
	if (m_activeEncoders.removeAll(encoder) == 0)
	{
		// has been taken care of already
		return;
	}

	if (encoder == m_encoder)
	{
		m_encoder = nullptr;
	}

	encoder->deleteLater();

	if (success)
	{
		if (details.isEmpty() == false)
		{
			vDebug() << m_computerName << details;
		}
	}
	else
	{
		vWarning() << "encoding failed for" << m_computerName << details;
		removeEmptyFile(encoder->outputFile());
		if (m_errorMessage.isEmpty())
		{
			m_errorMessage = details;
		}

		if (m_stopping == false)
		{
			Q_EMIT failed();
			stop();
			return;
		}
	}

	checkFinished();
}



void ScreenRecordingSession::handleStateChanged()
{
	if (m_controlInterface && m_controlInterface->state() == ComputerControlInterface::State::Connected)
	{
		// the control interface resets the update interval on its own while establishing the
		// connection, so apply it a few times
		m_updateIntervalRefreshes = UpdateIntervalRefreshCount;
		m_updateIntervalTimer.start();
		applyUpdateInterval();
	}
}



void ScreenRecordingSession::applyUpdateInterval()
{
	if (m_controlInterface.isNull() ||
		m_controlInterface->state() != ComputerControlInterface::State::Connected)
	{
		return;
	}

	// there's no point in receiving more screen updates than frames are recorded - this limits
	// the network and CPU load caused by a recording on both sides
	const auto updateInterval = 1000 / qBound(1, m_settings.frameRate, 60);

	if (m_controlInterface->vncConnection())
	{
		m_controlInterface->vncConnection()->setFramebufferUpdateInterval(updateInterval);
	}

	VeyonAdapter::setMinimumFramebufferUpdateInterval(m_controlInterface, updateInterval);
}



void ScreenRecordingSession::fail(const QString& errorMessage)
{
	if (m_stopping)
	{
		return;
	}

	vWarning() << m_computerName << errorMessage;

	if (m_errorMessage.isEmpty())
	{
		m_errorMessage = errorMessage;
	}

	Q_EMIT failed();
	stop();
}



void ScreenRecordingSession::checkFinished()
{
	if (m_stopping && m_finished == false && m_activeEncoders.isEmpty())
	{
		m_finished = true;
		collectRecordedFiles();
		Q_EMIT finished();
	}
}



void ScreenRecordingSession::collectRecordedFiles()
{
	// Do not take FFmpeg's word for it: only files which really exist and contain data count as
	// recorded (security software can block or redirect the write access of other programs).
	QStringList missingFiles;

	m_recordedFiles.clear();

	for (const auto& filePath : std::as_const(m_outputFiles))
	{
		const QFileInfo fileInfo(filePath);
		if (fileInfo.isFile() && fileInfo.size() > 0)
		{
			m_recordedFiles.append({QDir::toNativeSeparators(fileInfo.absoluteFilePath()), fileInfo.size()});
		}
		else
		{
			removeEmptyFile(filePath);
			missingFiles.append(QDir::toNativeSeparators(filePath));
		}
	}

	if (missingFiles.isEmpty() == false)
	{
		vWarning() << m_computerName << "video files missing or empty:" << missingFiles;

		if (m_errorMessage.isEmpty())
		{
			m_errorMessage = tr("The video file %1 has not been written.").arg(missingFiles.constFirst());
		}
	}
}



void ScreenRecordingSession::reserveOutputFile()
{
	// Computers can have identical names (e.g. if the names of the logged-on users are displayed
	// instead) and all recordings started together carry the same time. As FFmpeg creates the
	// video file some time later, a unique name has to be reserved right now.
	const QDir outputDirectory(m_settings.outputDirectory);
	const auto base = buildFileNameBase(m_computerName, m_userLoginName);

	m_fileNameBase = base;

	for (int index = 1; index <= MaximumFileNameIndex; ++index)
	{
		const auto candidate = index > 1 ? QStringLiteral("%1_%2").arg(base).arg(index) : base;
		const auto filePath = outputDirectory.absoluteFilePath(candidate + QStringLiteral(".mp4"));

		QFile file(filePath);
		if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
		{
			file.close();
			m_fileNameBase = candidate;
			m_reservedFile = filePath;
			return;
		}

		if (QFileInfo::exists(filePath) == false)
		{
			// the directory is not writable - FFmpeg will fail and report this
			return;
		}
	}
}



QString ScreenRecordingSession::nextOutputFile()
{
	const QDir outputDirectory(m_settings.outputDirectory);

	if (m_outputFiles.isEmpty())
	{
		// has been reserved by reserveOutputFile()
		return QDir::toNativeSeparators(outputDirectory.absoluteFilePath(m_fileNameBase + QStringLiteral(".mp4")));
	}

	for (int index = m_outputFiles.count() + 1;; ++index)
	{
		const auto filePath = outputDirectory.absoluteFilePath(
			QStringLiteral("%1_part%2.mp4").arg(m_fileNameBase).arg(index));
		if (QFileInfo::exists(filePath) == false)
		{
			return QDir::toNativeSeparators(filePath);
		}
	}
}



bool ScreenRecordingSession::frameGapExceeded() const
{
	if (m_lastFrameSystemTime <= 0)
	{
		// no frame has been written to the current video file yet
		return false;
	}

	// FFmpeg timestamps the frames with the system time, so that's the clock which matters here
	const auto gap = QDateTime::currentMSecsSinceEpoch() - m_lastFrameSystemTime;

	return gap > MaximumFrameGap || gap < -MaximumClockStepBack;
}



QString ScreenRecordingSession::connectionStateDescription() const
{
	if (m_controlInterface.isNull())
	{
		return tr("not connected");
	}

	switch (m_controlInterface->state())
	{
	case ComputerControlInterface::State::Connected: return tr("connected, but no screen content available");
	case ComputerControlInterface::State::HostOffline: return tr("computer is offline");
	case ComputerControlInterface::State::HostNameResolutionFailed: return tr("host name could not be resolved");
	case ComputerControlInterface::State::ServerNotRunning: return tr("Veyon Service is not running");
	case ComputerControlInterface::State::AuthenticationFailed: return tr("authentication failed");
	case ComputerControlInterface::State::AccessControlFailed: return tr("access denied");
	default: break;
	}

	return tr("not connected");
}
