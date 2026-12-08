// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTimer>

#include <functional>

#include "VncConnection.h"
#include "pki/TlsError.h"

// Decides when the master warns that the Veyon Server of this computer can't be used: only if the
// connection still fails after a grace period, since the server may start a few seconds after the
// master (e.g. at logon), and never while connected (review B4). The caller shows and closes the
// warning.
class LocalServerWatch : public QObject
{
	Q_OBJECT
public:
	static constexpr int DefaultGracePeriod = 8000;

	struct Status
	{
		VncConnection::State state;
		TlsError error;
	};
	using StatusProvider = std::function<Status()>;

	LocalServerWatch(const StatusProvider& statusProvider, int gracePeriod = DefaultGracePeriod,
					 QObject* parent = nullptr);

	// to be called on every state change of the connection
	void check();

	// the caller shows the warning; while it is shown, no further warning is requested
	void setWarningShown(bool shown)
	{
		m_warningShown = shown;
	}

	bool isWaiting() const
	{
		return m_graceTimer.isActive();
	}

Q_SIGNALS:
	void warningRequested(const QString& problem);
	void warningObsolete();

private:
	void gracePeriodElapsed();

	const StatusProvider m_statusProvider;
	QTimer m_graceTimer;
	bool m_warningShown = false;
};
