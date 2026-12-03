// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcess>

#include "VeyonCore.h"

class VEYON_CORE_EXPORT ProcessHelper
{
public:
	enum class Outcome {
		Finished,
		FailedToStart,
		TimedOut
	};

	struct Result
	{
		bool isSuccess() const
		{
			return outcome == Outcome::Finished && exitStatus == QProcess::NormalExit && exitCode == 0;
		}

		Outcome outcome = Outcome::FailedToStart;
		QProcess::ExitStatus exitStatus = QProcess::NormalExit;
		int exitCode = -1;
		// only set if the process finished (also with a non-zero exit code)
		QByteArray standardOutput;
		QByteArray standardError;
	};

	ProcessHelper(const QString& program, const QStringList& arguments);

	int run();
	QByteArray runAndReadAll();

	// waits for the process to start and finish within the given timeouts (in milliseconds) and
	// kills it when waiting for it to finish timed out
	Result runWithTimeouts(int startTimeout, int finishTimeout);

private:
	QProcess m_process;
};
