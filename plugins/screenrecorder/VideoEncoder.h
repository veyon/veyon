// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - video encoder
//
// Encodes a sequence of screen images to a video file by piping the raw frames to an FFmpeg
// process. This class only depends on Qt (not on Veyon), lives in a worker thread and is driven
// via queued method invocations.

#pragma once

#include <QAtomicInt>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QSharedPointer>
#include <QSize>
#include <QStringList>
#include <QTimer>

class VideoEncoder : public QObject
{
	Q_OBJECT
public:
	struct Settings
	{
		QString ffmpegPath;
		QString outputFile;
		QSize frameSize;
		int frameRate{5};
		int maximumVideoWidth{1920};
		QStringList encoderArguments;
	};

	// number of frames which have been handed over to the encoder thread but not been processed yet
	using PendingFrameCounter = QSharedPointer<QAtomicInt>;

	static constexpr int DefaultFinishTimeout = 20000;

	explicit VideoEncoder(const Settings& settings, const PendingFrameCounter& pendingFrames,
						  QObject* parent = nullptr);
	~VideoEncoder() override;

	static QStringList ffmpegArguments(const Settings& settings);

	// constant, so this may be called from any thread
	const QString& outputFile() const
	{
		return m_settings.outputFile;
	}

	// starts the FFmpeg process
	void start();

	// feeds a frame, timestamped with the time of this call; the frame is dropped if FFmpeg
	// can't keep up
	void writeFrame(const QImage& frame);

	// finalizes the video file asynchronously, finished() is emitted when done
	void finish();

	// finalizes the video file and blocks until FFmpeg has exited (or the timeout has elapsed)
	void finishAndWait(int timeout = DefaultFinishTimeout);

Q_SIGNALS:
	// emitted exactly once after start() has been called
	void finished(bool success, const QString& details);

private:
	void handleProcessError(QProcess::ProcessError error);
	void handleProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
	void readProcessOutput();
	void writeImage(const QImage& image);
	void abort(const QString& reason);
	void reportFinished(bool success, const QString& details);
	QString logTail() const;

	static constexpr int MaximumBufferedFrames = 2;
	static constexpr int StallTimeout = 20000;
	static constexpr int ExitTimeout = 3000;
	static constexpr int MaximumLogSize = 8192;

	const Settings m_settings;
	const PendingFrameCounter m_pendingFrames;

	QProcess* m_process{nullptr};
	QTimer* m_finishTimer{nullptr};
	QElapsedTimer m_stallTimer;
	QByteArray m_log;
	QImage m_firstFrame;
	qint64 m_framesWritten{0};
	qint64 m_framesDropped{0};
	bool m_finishing{false};
	bool m_finishedReported{false};
};
