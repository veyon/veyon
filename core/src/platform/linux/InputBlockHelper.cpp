// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QProcess>

#include "InputBlockHelper.h"
#include "VeyonCore.h"

InputBlockHelper::InputBlockHelper(QObject* parent) :
	QObject(parent)
{
}

InputBlockHelper::~InputBlockHelper()
{
	stop();
}

void InputBlockHelper::setProgram(const QString& program)
{
	m_program = program;
}

qint64 InputBlockHelper::helperProcessId() const
{
	return m_process ? m_process->processId() : 0;
}

bool InputBlockHelper::start()
{
	if (m_process)
	{
		vDebug() << "InputBlockHelper already started";
		return true;
	}

	// The helper only serves the process which started it and takes commands from its stdin
	// only. It releases the devices and exits when its stdin is closed or this process is gone.
	m_process = new QProcess(this);
	m_process->setProcessChannelMode(QProcess::ForwardedErrorChannel);
	m_process->start(m_program.isEmpty() ?
						 QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("veyon-input-helper")) :
						 m_program,
					 QStringList{});

	if (m_process->waitForStarted(StartTimeout) == false)
	{
		vWarning() << "Failed to start veyon-input-helper:" << m_process->errorString();
		delete m_process;
		m_process = nullptr;
		return false;
	}

	vInfo() << "veyon-input-helper started, PID" << m_process->processId();
	return true;
}

void InputBlockHelper::stop()
{
	if (m_process == nullptr)
		return;

	m_process->closeWriteChannel();
	if (m_process->waitForFinished(StopTimeout) == false)
	{
		m_process->kill();
		m_process->waitForFinished(StopTimeout);
	}
	delete m_process;
	m_process = nullptr;
	m_blocked = false;
}

bool InputBlockHelper::block()
{
	// restart a helper which crashed or got killed - otherwise input blocking silently stops working
	if (m_process && m_process->state() == QProcess::NotRunning)
	{
		vWarning() << "veyon-input-helper is not running anymore - restarting it";
		delete m_process;
		m_process = nullptr;
		m_blocked = false;
	}

	if (m_process == nullptr && start() == false)
		return false;

	// "partial": not all devices could be grabbed (e.g. another process holds them), but the
	// helper keeps trying; "waiting": the helper grabs the devices as soon as this session is the
	// active one of a seat
	const auto answer = sendCommand(QByteArrayLiteral("block"));
	m_blocked = answer == "ok" || answer == "partial" || answer == "waiting";
	if (answer == "waiting")
	{
		if (m_waitingReported == false)
		{
			m_waitingReported = true;
			vWarning() << "The session of this user is not the active session of a seat: the input devices will be"
					   << "blocked as soon as it is. A session without seat (e.g. a remote one) can't block the input"
					   << "devices of the computer.";
		}
	}
	else if (answer != "ok")
	{
		vWarning() << "veyon-input-helper could not block all input devices:" << answer;
	}
	return answer == "ok";
}

bool InputBlockHelper::unblock()
{
	// a helper which is not running holds no devices
	if (m_process == nullptr || m_process->state() == QProcess::NotRunning)
	{
		m_blocked = false;
		return true;
	}

	const bool ok = sendCommand(QByteArrayLiteral("unblock")) == "ok";
	if (ok)
		m_blocked = false;
	return ok;
}

QByteArray InputBlockHelper::sendCommand(const QByteArray& command)
{
	// answers of commands which timed out
	m_process->readAllStandardOutput();

	m_process->write(command + '\n');

	while (m_process->canReadLine() == false)
	{
		if (m_process->waitForReadyRead(CommandTimeout) == false)
		{
			vWarning() << "InputBlockHelper: no response";
			return {};
		}
	}

	return m_process->readLine().trimmed();
}
