// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QObject>

#include "VeyonCore.h"

class QProcess;

// Blocks the input devices of the system through veyon-input-helper (a process of its own for
// every instance) for sessions whose display server offers no such function.
class VEYON_CORE_EXPORT InputBlockHelper : public QObject
{
	Q_OBJECT
public:
	explicit InputBlockHelper(QObject* parent = nullptr);
	~InputBlockHelper() override;

	// another helper program than the one installed next to the application
	void setProgram(const QString& program);

	bool start();
	void stop();
	bool block();
	bool unblock();

	bool isBlocked() const { return m_blocked; }

	qint64 helperProcessId() const;

private:
	static constexpr auto StartTimeout = 5000;
	static constexpr auto StopTimeout = 3000;
	static constexpr auto CommandTimeout = 3000;

	// the answer of the helper, empty if there is none
	QByteArray sendCommand(const QByteArray& command);

	QString m_program;
	QProcess* m_process{nullptr};
	// requested from a running helper, which may still be waiting for devices or for the session
	// to become active
	bool m_blocked{false};
	bool m_waitingReported{false};
};
