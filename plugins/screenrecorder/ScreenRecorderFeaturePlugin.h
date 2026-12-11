// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon
//
// Adds a "Screen recording" button to Veyon Master which records the screens of computers to
// video files on the master computer.

#pragma once

#include <QHash>
#include <QThread>
#include <QTimer>

#include "ConfigurationPagePluginInterface.h"
#include "Feature.h"
#include "FeatureProviderInterface.h"
#include "ScreenRecorderConfiguration.h"
#include "ScreenRecordingSession.h"


class ScreenRecorderFeaturePlugin : public QObject,
									FeatureProviderInterface,
									PluginInterface,
									ConfigurationPagePluginInterface
{
	Q_OBJECT
	Q_PLUGIN_METADATA(IID "io.veyon.Veyon.Plugins.ScreenRecorder")
	Q_INTERFACES(PluginInterface FeatureProviderInterface ConfigurationPagePluginInterface)
public:
	explicit ScreenRecorderFeaturePlugin(QObject* parent = nullptr);
	~ScreenRecorderFeaturePlugin() override;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("da0d6217-d5fc-429c-b0d7-f624339a2409")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 0, 2);
	}

	QString name() const override
	{
		return QStringLiteral("ScreenRecorder");
	}

	QString description() const override
	{
		return tr("Record the screens of computers to video files.");
	}

	QString vendor() const override
	{
		return QStringLiteral("Veyon Community");
	}

	QString copyright() const override
	{
		return QStringLiteral("Screen recorder plugin contributors");
	}

	const FeatureList& featureList() const override
	{
		return m_features;
	}

	bool controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
						const ComputerControlInterfaceList& computerControlInterfaces) override;

	bool startFeature(VeyonMasterInterface& master, const Feature& feature,
					  const ComputerControlInterfaceList& computerControlInterfaces) override;

	// Veyon Master stops all features whenever a mode (e.g. screen lock or demo) is changed -
	// recordings must not be affected by this
	bool stopFeature(VeyonMasterInterface& master, const Feature& feature,
					 const ComputerControlInterfaceList& computerControlInterfaces) override;

	ConfigurationPage* createConfigurationPage() override;

Q_SIGNALS:
	void awaitedSessionsFinished();

private:
	using SessionList = QList<ScreenRecordingSession*>;

	struct StartResult
	{
		int started{0};
		int alreadyRecording{0};
		int notConnected{0};
		QString error{};
		QString directory{};
		QString note{};
	};

	// where the videos are saved and what the user should know about that location
	struct OutputLocation
	{
		QString directory{};
		QString note{};
	};

	// what has become of a recording after it has been stopped
	struct SessionResult
	{
		QString computerName{};
		QList<ScreenRecordingSession::RecordedFile> files{};
		QString statusMessage{};
		QString errorMessage{};
		qint64 framesCaptured{0};
	};

	StartResult startRecording(const ComputerControlInterfaceList& computerControlInterfaces);
	SessionList stopRecording(const ComputerControlInterfaceList& computerControlInterfaces);
	void stopAllRecordings();
	bool isRecording(const ComputerControlInterfaceList& computerControlInterfaces) const;

	void handleSessionFailed(ScreenRecordingSession* session);
	void handleSessionFinished(ScreenRecordingSession* session);
	void reportErrors();
	void updateToolButton();
	void showRecordingsDirectory();
	void finishAndReport(const SessionList& stoppedSessions);
	void showStopResult(int stopped, int unfinished, const QList<SessionResult>& results);
	SessionList stopAllSessions();

	OutputLocation resolveOutputLocation() const;
	QString outputDirectoryProblem(const QString& directory) const;
	QString checkOutputDirectory(const QString& directory) const;
	static QString accessHint();
	QString findFfmpeg() const;
	QWidget* mainWindow() const;

	static QString sessionKey(const Computer& computer);

	static constexpr int ErrorReportDelay = 750;
	// FFmpeg is given 20 s for finishing a video file before it is terminated
	static constexpr int FinishWaitTimeout = 30000;
	static constexpr int ProgressDialogDelay = 700;
	static constexpr int MaximumListedFiles = 8;
	static constexpr int MaximumListedComputers = 5;
	static constexpr auto ErrorReportedProperty = "errorReported";

	ScreenRecorderConfiguration m_configuration;

	const Feature m_screenRecorderFeature;
	const Feature m_startRecordingFeature;
	const Feature m_stopRecordingFeature;
	const Feature m_showRecordingsFeature;
	const FeatureList m_features;

	VeyonMasterInterface* m_master{nullptr};

	QThread m_encoderThread{};
	QHash<QString, ScreenRecordingSession*> m_sessions{};
	SessionList m_finishingSessions{};

	// sessions whose results are reported as soon as their video files have been finished
	SessionList m_awaitedSessions{};
	QList<SessionResult> m_awaitedResults{};
	bool m_shuttingDown{false};

	// location used by the recordings started most recently
	OutputLocation m_recordingLocation{};

	QStringList m_pendingErrors{};
	QTimer m_errorReportTimer{this};
};
