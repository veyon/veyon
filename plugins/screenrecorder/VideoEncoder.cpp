// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - video encoder

#include <QDebug>
#include <QDir>
#include <QFileInfo>

#include "VideoEncoder.h"


VideoEncoder::VideoEncoder(const Settings& settings, const PendingFrameCounter& pendingFrames, QObject* parent) :
	QObject(parent),
	m_settings(settings),
	m_pendingFrames(pendingFrames)
{
}



VideoEncoder::~VideoEncoder()
{
	if (m_process && m_process->state() != QProcess::NotRunning)
	{
		// should never happen as the encoder is always finished before - don't leave a stray
		// process behind though
		m_process->disconnect(this);
		m_process->kill();
		m_process->waitForFinished(3000);
	}
}



QStringList VideoEncoder::ffmpegArguments(const Settings& settings)
{
	const auto frameRate = QString::number(qBound(1, settings.frameRate, 60));

	// Frames are only written when the screen content has changed, so FFmpeg has to timestamp
	// them with the time of arrival. The rate of the raw input stream only defines the resolution
	// of these timestamps (1 ms) - the fps filter converts everything to a constant frame rate
	// by duplicating frames, which costs next to nothing in the encoded video.
	const auto width = settings.maximumVideoWidth > 0 ?
		QStringLiteral("min(iw\\,%1)").arg(qMax(16, settings.maximumVideoWidth)) :
		QStringLiteral("iw");

	// H.264 with 4:2:0 chroma subsampling requires even dimensions
	const auto filters = QStringLiteral("setpts=PTS-STARTPTS,fps=%1,scale=w=trunc(%2/2)*2:h=-2:flags=bilinear,"
										"format=yuv420p")
		.arg(frameRate, width);

	QStringList arguments{
		QStringLiteral("-hide_banner"),
		QStringLiteral("-loglevel"),
		QStringLiteral("warning"),
		QStringLiteral("-nostats"),
		QStringLiteral("-y"),
		QStringLiteral("-f"),
		QStringLiteral("rawvideo"),
		QStringLiteral("-pixel_format"),
		QStringLiteral("bgr0"),
		QStringLiteral("-video_size"),
		QStringLiteral("%1x%2").arg(settings.frameSize.width()).arg(settings.frameSize.height()),
		QStringLiteral("-framerate"),
		QStringLiteral("1000"),
		QStringLiteral("-use_wallclock_as_timestamps"),
		QStringLiteral("1"),
		QStringLiteral("-i"),
		QStringLiteral("pipe:0"),
		QStringLiteral("-an"),
		QStringLiteral("-vf"),
		filters,
	};

	arguments += settings.encoderArguments;

	arguments += {
		// one key frame every 5 seconds: allows seeking and bounds the loss if the file is not
		// finalized properly
		QStringLiteral("-g"),
		QString::number(qBound(1, settings.frameRate, 60) * 5),
		// fragmented MP4 remains playable even if the recording is not finished properly, as long
		// as every completed fragment is written to disk immediately
		QStringLiteral("-movflags"),
		QStringLiteral("+frag_keyframe+empty_moov+default_base_moof"),
		QStringLiteral("-flush_packets"),
		QStringLiteral("1"),
		QStringLiteral("-f"),
		QStringLiteral("mp4"),
		settings.outputFile,
	};

	return arguments;
}



void VideoEncoder::start()
{
	if (m_process)
	{
		return;
	}

	m_process = new QProcess(this);
	m_process->setProgram(m_settings.ffmpegPath);
	m_process->setArguments(ffmpegArguments(m_settings));
	m_process->setStandardOutputFile(QProcess::nullDevice());
	m_process->setProcessChannelMode(QProcess::SeparateChannels);
	m_process->setReadChannel(QProcess::StandardError);

	connect(m_process, &QProcess::readyReadStandardError, this, &VideoEncoder::readProcessOutput);
	connect(m_process, &QProcess::errorOccurred, this, &VideoEncoder::handleProcessError);
	connect(m_process, &QProcess::finished, this, &VideoEncoder::handleProcessFinished);
	connect(m_process, &QProcess::bytesWritten, this, [this]() {
		// FFmpeg is still reading its input
		m_stallTimer.invalidate();
	});

	m_finishTimer = new QTimer(this);
	m_finishTimer->setSingleShot(true);
	connect(m_finishTimer, &QTimer::timeout, this, [this]() {
		if (m_process->state() != QProcess::NotRunning)
		{
			abort(QStringLiteral("FFmpeg did not finish in time"));
		}
	});

	m_process->start(QIODevice::ReadWrite);
}



void VideoEncoder::writeFrame(const QImage& frame)
{
	m_pendingFrames->deref();

	if (m_process == nullptr || m_finishing || m_finishedReported ||
		m_process->state() == QProcess::NotRunning)
	{
		return;
	}

	if (frame.size() != m_settings.frameSize)
	{
		++m_framesDropped;
		return;
	}

	const auto frameBytes = qint64(m_settings.frameSize.width()) * m_settings.frameSize.height() * 4;

	// never queue up more than a few frames in memory if FFmpeg is too slow
	if (m_process->bytesToWrite() > MaximumBufferedFrames * frameBytes)
	{
		++m_framesDropped;

		// dropping frames is fine while FFmpeg is busy, but not if it does not read anything at all
		if (m_stallTimer.isValid() == false)
		{
			m_stallTimer.start();
		}
		else if (m_stallTimer.hasExpired(StallTimeout))
		{
			abort(QStringLiteral("FFmpeg does not process any video data"));
		}
		return;
	}

	const auto image = (frame.format() == QImage::Format_RGB32 || frame.format() == QImage::Format_ARGB32) ?
		frame :
		frame.convertToFormat(QImage::Format_RGB32);

	writeImage(image);

	++m_framesWritten;

	// FFmpeg needs at least two frames to produce a video, see finish()
	m_firstFrame = m_framesWritten == 1 ? image : QImage{};
}



void VideoEncoder::writeImage(const QImage& image)
{
	const auto frameBytes = qint64(image.width()) * image.height() * 4;

	if (image.bytesPerLine() == image.width() * 4)
	{
		m_process->write(reinterpret_cast<const char*>(image.constBits()), frameBytes);
	}
	else
	{
		for (int y = 0; y < image.height(); ++y)
		{
			m_process->write(reinterpret_cast<const char*>(image.constScanLine(y)), qint64(image.width()) * 4);
		}
	}
}



void VideoEncoder::finish()
{
	if (m_finishing)
	{
		return;
	}

	m_finishing = true;

	if (m_process == nullptr)
	{
		reportFinished(false, QStringLiteral("encoder has not been started"));
		return;
	}

	if (m_process->state() == QProcess::NotRunning)
	{
		// start failure or exit has been or will be reported by the signal handlers
		return;
	}

	if (m_framesWritten == 1 && m_firstFrame.isNull() == false)
	{
		// a single frame does not make a video
		writeImage(m_firstFrame);
		++m_framesWritten;
	}
	m_firstFrame = {};

	// pending data is written before the channel gets closed - FFmpeg finalizes the file as soon
	// as it reaches the end of its input
	m_process->closeWriteChannel();
	m_finishTimer->start(DefaultFinishTimeout);
}



void VideoEncoder::finishAndWait(int timeout)
{
	finish();

	if (m_process && m_process->state() != QProcess::NotRunning)
	{
		if (m_process->waitForFinished(timeout) == false)
		{
			m_process->kill();
			m_process->waitForFinished(3000);
		}
	}

	// handleProcessFinished() is called by waitForFinished() already, this is a fallback only
	reportFinished(false, QStringLiteral("FFmpeg did not finish in time"));
}



void VideoEncoder::handleProcessError(QProcess::ProcessError error)
{
	switch (error)
	{
	case QProcess::FailedToStart:
		// no finished() signal is emitted by QProcess in this case
		reportFinished(false, QStringLiteral("FFmpeg (%1) could not be started: %2")
								  .arg(m_settings.ffmpegPath, m_process->errorString()));
		break;
	case QProcess::WriteError:
		// FFmpeg has closed its input, i.e. it is exiting due to an error which is reported
		// when the process has finished - make sure this does not take forever
		if (m_finishing == false)
		{
			QTimer::singleShot(ExitTimeout, this, [this]() {
				abort(QStringLiteral("FFmpeg has closed its input unexpectedly"));
			});
		}
		break;
	default:
		break;
	}
}



void VideoEncoder::abort(const QString& reason)
{
	if (m_finishedReported)
	{
		return;
	}

	readProcessOutput();

	qWarning() << "VideoEncoder:" << reason << "- terminating it -" << m_settings.outputFile;

	if (m_process && m_process->state() != QProcess::NotRunning)
	{
		m_process->kill();
	}

	// don't rely on the process reporting its termination
	reportFinished(false, reason + (m_log.isEmpty() ? QString{} : QStringLiteral(":\n") + logTail()));
}



void VideoEncoder::handleProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
	readProcessOutput();

	if (m_finishTimer)
	{
		m_finishTimer->stop();
	}

	const auto fileWritten = QFileInfo(m_settings.outputFile).size() > 0;

	if (exitStatus == QProcess::NormalExit && exitCode == 0 && m_finishing && fileWritten)
	{
		reportFinished(true, logTail());
	}
	else if (exitStatus == QProcess::NormalExit && exitCode == 0 && m_finishing)
	{
		reportFinished(false, QStringLiteral("FFmpeg has finished, but the video file %1 has not been written")
								  .arg(QDir::toNativeSeparators(m_settings.outputFile)) +
								  (m_log.isEmpty() ? QString{} : QStringLiteral(":\n") + logTail()));
	}
	else if (exitStatus == QProcess::NormalExit)
	{
		reportFinished(false, QStringLiteral("FFmpeg exited with code %1%2").arg(exitCode).arg(m_finishing ? QString{} : QStringLiteral(" unexpectedly")) +
								  (m_log.isEmpty() ? QString{} : QStringLiteral(":\n") + logTail()));
	}
	else
	{
		reportFinished(false, QStringLiteral("FFmpeg has been terminated") +
								  (m_log.isEmpty() ? QString{} : QStringLiteral(":\n") + logTail()));
	}
}



void VideoEncoder::readProcessOutput()
{
	if (m_process == nullptr)
	{
		return;
	}

	m_log += m_process->readAllStandardError();
	if (m_log.size() > MaximumLogSize)
	{
		m_log = m_log.right(MaximumLogSize);
	}
}



void VideoEncoder::reportFinished(bool success, const QString& details)
{
	if (m_finishedReported)
	{
		return;
	}

	m_finishedReported = true;

	if (m_framesDropped > 0)
	{
		qWarning() << "VideoEncoder:" << m_framesDropped << "of" << (m_framesWritten + m_framesDropped)
				   << "frames have been dropped for" << m_settings.outputFile;
	}

	Q_EMIT finished(success, details);
}



QString VideoEncoder::logTail() const
{
	return QString::fromLocal8Bit(m_log).trimmed();
}
