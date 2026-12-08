// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "LocalServerWatch.h"
#include "TransportStateInfo.h"


LocalServerWatch::LocalServerWatch(const StatusProvider& statusProvider, int gracePeriod, QObject* parent) :
	QObject(parent),
	m_statusProvider(statusProvider)
{
	m_graceTimer.setSingleShot(true);
	m_graceTimer.setInterval(gracePeriod);
	connect(&m_graceTimer, &QTimer::timeout, this, &LocalServerWatch::gracePeriodElapsed);
}



void LocalServerWatch::check()
{
	const auto status = m_statusProvider();
	if (status.state == VncConnection::State::Connected)
	{
		m_graceTimer.stop();
		if (m_warningShown)
		{
			Q_EMIT warningObsolete();
		}
		return;
	}

	const auto problem = TransportStateInfo::localServerProblem(status.state, status.error);
	if (problem.isEmpty() == false && m_warningShown == false && m_graceTimer.isActive() == false)
	{
		m_graceTimer.start();
	}
}



void LocalServerWatch::gracePeriodElapsed()
{
	// the connection is retried in between, so look at the latest result rather than the first one
	const auto status = m_statusProvider();
	const auto problem = TransportStateInfo::localServerProblem(status.state, status.error);
	if (problem.isEmpty())
	{
		if (status.state != VncConnection::State::Connected)
		{
			// still (re)connecting after a failure: check again later
			m_graceTimer.start();
		}
		return;
	}

	if (m_warningShown == false)
	{
		Q_EMIT warningRequested(problem);
	}
}
