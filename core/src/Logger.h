// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>
#include <QTextStream>
#include <QVariant>

#include "VeyonCore.h"

class QFile;

// clazy:excludeall=rule-of-three

class VEYON_CORE_EXPORT Logger
{
	Q_GADGET
public:
	enum class LogLevel {
		Nothing,
		Critical,
		Error,
		Warning,
		Info,
		Debug,
		NumLogLevels,
		Min = Nothing + 1,
		Max = NumLogLevels - 1,
		Default = Warning
	};
	Q_ENUM(LogLevel)

	static constexpr int DefaultFileSizeLimit = 100;
	static constexpr int DefaultFileRotationCount = 10;
	static constexpr int MaximumMessageSize = 16384;
	static constexpr const char* DefaultLogFileDirectory = "%TEMP%";

	explicit Logger(const QString& appName);
	~Logger();

	static const char* logLevelEnvironmentVariable()
	{
		return "VEYON_LOG_LEVEL";
	}

	LogLevel logLevel() const
	{
		return m_logLevel;
	}

	static LogLevel logLevelFromString(const QString& logLevelString);

	// formats arguments (e.g. of a feature message) for log output as "{key=value, ...}" with
	// "<redacted>" instead of the value of every key in sensitiveKeys (compared case-insensitively,
	// 05-tls.md §7a); pass arguments.keys() to print the keys only
	static QString redacted(const QVariantMap& arguments, const QStringList& sensitiveKeys);

	// the command line as logged at startup: all of it, except for veyon-cli, whose arguments can be
	// secrets (e.g. "config set LDAP/BindPassword <password>", arguments of features): only the
	// program, the module and the command, and the number of further arguments
	static QStringList loggableArguments(const QStringList& arguments, bool commandLineInterface);

	// writes a line to stderr and the system log (Unix: syslog/journal, Windows: debugger output)
	// without any Qt logging, for failures before any Logger instance or QCoreApplication exists
	static void logEarlyCritical(const char* message);

private:
	void initLogFile();
	void openLogFile();
	void closeLogFile();
	void clearLogFile();
	void rotateLogFile();
	void reportLogFileError(const QString& error, bool retrying);

	void log(LogLevel logLevel, const QString& message);
	void outputMessage(const QString& message);

	static QString formatMessage(LogLevel ll, const QString& msg);
	static void qtMsgHandler(QtMsgType msgType, const QMessageLogContext&, const QString& msg);

	static QAtomicPointer<Logger> s_instance;
	static QMutex s_instanceMutex;

	LogLevel m_logLevel;
	QMutex m_logMutex;

	LogLevel m_lastMessageLevel{LogLevel::Nothing};
	QString m_lastMessage{};
	int m_lastMessageCount{0};
	bool m_logToStdErr{false};
	bool m_logToSystem{false};
	bool m_logFileErrorReported{false};
	bool m_logFileOpened{false};

	QString m_appName;

	QFile* m_logFile;
	// QFile::fileName() is not reliable after opening a file from a descriptor (openFileSafely())
	QString m_logFilePath;
	int m_logFileSizeLimit;
	int m_logFileRotationCount;
};
