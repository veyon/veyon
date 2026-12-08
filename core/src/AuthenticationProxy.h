// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDeadlineTimer>
#include <QMutexLocker>
#include <QWaitCondition>

#include "AuthenticationCredentials.h"
#include "RfbVeyonAuth.h"
#include "pki/TlsError.h"

#include <atomic>

class AuthenticationProxy
{
public:
	using AuthenticationMethod = RfbVeyonAuth::Type;
	using AuthenticationMethods = QList<AuthenticationMethod>;

	virtual ~AuthenticationProxy() = default;

	void notifyProtocolError()
	{
		lock();
		m_protocolErrorOccurred = true;
		unlock();

		m_authenticationMethodsAvailable.wakeAll();
	}

	bool protocolErrorOccurred() const
	{
		return m_protocolErrorOccurred;
	}

	// the connection failed in the transport with an error that retrying doesn't change (e.g. a
	// computer without encrypted connections): no authentication methods will come
	void notifyTransportFailure(TlsError error)
	{
		lock();
		m_transportFailure = error;
		unlock();

		m_authenticationMethodsAvailable.wakeAll();
	}

	TlsError transportFailure() const
	{
		return m_transportFailure;
	}

	void setAuthenticationTypes(const AuthenticationMethods& authenticationTypes)
	{
		lock();
		m_authenticationTypes = authenticationTypes;
		unlock();

		m_authenticationMethodsAvailable.wakeAll();
	}

	AuthenticationMethods authenticationTypes()
	{
		QMutexLocker l(&m_mutex);
		return m_authenticationTypes;
	}

	// false after the timeout, a protocol error or a transport failure; the state is checked and the wait
	// begun under the mutex the notifications change it with, so no notification is missed
	bool waitForAuthenticationMethods(int timeout)
	{
		QDeadlineTimer deadline(timeout);
		QMutexLocker l(&m_mutex);
		while (m_authenticationTypes.isEmpty())
		{
			if (m_protocolErrorOccurred || m_transportFailure != TlsError::None ||
				m_authenticationMethodsAvailable.wait(&m_mutex, deadline) == false)
			{
				return false;
			}
		}
		return true;
	}

	AuthenticationCredentials credentials()
	{
		QMutexLocker l(&m_mutex);
		return m_credentials;
	}

	void setCredentials(const AuthenticationCredentials& credentials)
	{
		QMutexLocker l(&m_mutex);
		m_credentials = credentials;
	}

	virtual RfbVeyonAuth::Type initCredentials() = 0;

protected:
	void lock()
	{
		m_mutex.lock();
	}

	void unlock()
	{
		m_mutex.unlock();
	}

	QMutex* mutex()
	{
		return &m_mutex;
	}

private:
	QMutex m_mutex;
	QAtomicInteger<bool> m_protocolErrorOccurred{false};
	std::atomic<TlsError> m_transportFailure{TlsError::None};
	AuthenticationCredentials m_credentials;
	AuthenticationMethods m_authenticationTypes;
	QWaitCondition m_authenticationMethodsAvailable;
};
