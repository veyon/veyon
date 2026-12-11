// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - recording session
//
// Records the screen of one computer: opens a dedicated connection to the computer (so the
// recording is independent of the thumbnails in the main window), grabs the framebuffer whenever
// it has changed and hands the frames over to a VideoEncoder living in the encoder thread.

#pragma once

#include <QElapsedTimer>
#include <QTimer>

#include "ComputerControlInterface.h"
#include "VideoEncoder.h"

class QThread;

class ScreenRecordingSession : public QObject
{
	Q_OBJECT
public:
	struct RecordedFile
	{
		QString filePath;
		qint64 size{0};
	};

	struct Settings
	{
		QString ffmpegPath;
		QString outputDirectory;
		int frameRate{5};
		int maximumVideoWidth{1920};
		QStringList encoderArguments;
	};

	ScreenRecordingSession(const ComputerControlInterface::Pointer& computerControlInterface,
						   const Settings& settings, QThread* encoderThread, QObject* parent = nullptr);
	~ScreenRecordingSession() override;

	void start();

	// stops recording and finalizes the video file(s) asynchronously - finished() is emitted
	// as soon as everything has been written
	void stop();

	// same as stop() but blocks until the video file(s) have been finalized
	void stopAndWait();

	const Computer& computer() const
	{
		return m_computer;
	}

	const QString& computerName() const
	{
		return m_computerName;
	}

	// the video files which actually exist after recording has finished
	const QList<RecordedFile>& recordedFiles() const
	{
		return m_recordedFiles;
	}

	// describes why nothing has been recorded (if so and no error has occurred)
	const QString& statusMessage() const
	{
		return m_statusMessage;
	}

	qint64 framesCaptured() const
	{
		return m_framesCaptured;
	}

	const QString& errorMessage() const
	{
		return m_errorMessage;
	}

	bool isStopping() const
	{
		return m_stopping;
	}

	bool isFinished() const
	{
		return m_finished;
	}

	static QString sanitizeFileName(const QString& name);

Q_SIGNALS:
	// recording had to be aborted, see errorMessage() - finished() is emitted as well
	void failed();
	void finished();

private:
	void captureFrame();
	bool startEncoder(QSize frameSize);
	void finishEncoder();
	void handleEncoderFinished(VideoEncoder* encoder, bool success, const QString& details);
	void handleStateChanged();
	void applyUpdateInterval();
	void fail(const QString& errorMessage);
	void checkFinished();
	void collectRecordedFiles();
	void reserveOutputFile();
	QString nextOutputFile();
	bool frameGapExceeded() const;
	QString connectionStateDescription() const;

	// time to wait for the first frame before giving up
	static constexpr int ConnectTimeout = 30000;
	// interval for repeating an unchanged frame so the video keeps pace with real time
	static constexpr int KeepAliveInterval = 1000;
	static constexpr int MaximumPendingFrames = 2;
	// FFmpeg fills the time between two frames with copies of the first one - after a longer
	// interruption (computer unreachable, this computer suspended, system time changed) the
	// recording is continued in a new file instead
	static constexpr int MaximumFrameGap = 10000;
	static constexpr int MaximumClockStepBack = 1000;
	static constexpr int MaximumFileNameIndex = 999;
	static constexpr int UpdateIntervalRefreshInterval = 1000;
	static constexpr int UpdateIntervalRefreshCount = 8;
	static constexpr int MinimumFrameSize = 16;

	const Computer m_computer;
	const QString m_computerName;
	const QString m_userLoginName;
	const Settings m_settings;
	QThread* const m_encoderThread;
	QString m_fileNameBase{};
	QString m_reservedFile{};

	ComputerControlInterface::Pointer m_controlInterface{};
	VideoEncoder::PendingFrameCounter m_pendingFrames;
	VideoEncoder* m_encoder{nullptr};
	QList<VideoEncoder*> m_activeEncoders{};
	QSize m_frameSize{};

	QTimer m_captureTimer{this};
	QTimer m_updateIntervalTimer{this};
	int m_updateIntervalRefreshes{0};
	QElapsedTimer m_startTime{};
	QElapsedTimer m_lastFrameTime{};
	qint64 m_lastFrameSystemTime{0};
	bool m_frameChanged{false};
	qint64 m_framesCaptured{0};

	QStringList m_outputFiles{};
	QList<RecordedFile> m_recordedFiles{};
	QString m_statusMessage{};
	QString m_errorMessage{};
	bool m_started{false};
	bool m_stopping{false};
	bool m_finished{false};
};
