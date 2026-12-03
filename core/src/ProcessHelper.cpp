// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ProcessHelper.h"


ProcessHelper::ProcessHelper(const QString& program, const QStringList& arguments) :
	m_process()
{
	m_process.start(program, arguments);
}



int ProcessHelper::run()
{
	if (m_process.waitForStarted())
	{
		m_process.waitForFinished();
		return m_process.exitCode();
	}

	return -1;
}



QByteArray ProcessHelper::runAndReadAll()
{
	if (m_process.waitForStarted())
	{
		m_process.waitForFinished();
		return m_process.readAll();
	}

	return QByteArray();
}



ProcessHelper::Result ProcessHelper::runWithTimeouts(int startTimeout, int finishTimeout)
{
	Result result;

	if (m_process.waitForStarted(startTimeout) == false)
	{
		result.outcome = Outcome::FailedToStart;
		return result;
	}

	if (m_process.waitForFinished(finishTimeout) == false)
	{
		result.outcome = Outcome::TimedOut;
		m_process.kill();
		m_process.waitForFinished();
		return result;
	}

	result.outcome = Outcome::Finished;
	result.exitStatus = m_process.exitStatus();
	result.exitCode = m_process.exitCode();
	result.standardOutput = m_process.readAllStandardOutput();
	result.standardError = m_process.readAllStandardError();

	return result;
}
