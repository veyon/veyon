// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "WebApiAuthenticationProxy.h"
#include "WebApiConfiguration.h"


WebApiAuthenticationProxy::WebApiAuthenticationProxy(const WebApiConfiguration& configuration) :
	m_waitConditionWaitTime(configuration.connectionAuthenticationTimeout() * 1000)
{
}



#if VEYON_VERSION_MAJOR < 5
#include "RfbVeyonAuth.h"

QVector<QUuid> WebApiAuthenticationProxy::authenticationMethods()
{
	const auto types = authenticationTypes();
	QVector<QUuid> uuids;
	for (auto authType : types)
	{
		switch (authType)
		{
		case RfbVeyonAuth::Logon: uuids.append(m_authLogonUuid); break;
		// TLS connections offer the variant bound to the server certificate instead (05-tls.md §6b),
		// which ComputerConnection uses for the key file method there
		case RfbVeyonAuth::KeyFile:
		case RfbVeyonAuth::KeyFileBound:
			if (uuids.contains(m_authKeysUuid) == false)
			{
				uuids.append(m_authKeysUuid);
			}
			break;
		default: break;
		}
	}

	return uuids;
}
#endif



WebApiAuthenticationProxy::AuthenticationMethod WebApiAuthenticationProxy::initCredentials()
{
	// the selection is checked and the wait begun under the mutex populateCredentials() changes it with,
	// so its notification is never missed
	QDeadlineTimer deadline(m_waitConditionWaitTime);
	QMutexLocker l(mutex());

	while (m_selectedAuthenticationMethod.isNull())
	{
		if (m_credentialsPopulated.wait(mutex(), deadline) == false)
		{
			vWarning() << "waiting for credentials timed out";
#if VEYON_VERSION_MAJOR >= 5
			return {};
#else
			return RfbVeyonAuth::Invalid;
#endif
		}
	}

#if VEYON_VERSION_MAJOR >= 5
	return m_selectedAuthenticationMethod;
#else
	if (m_selectedAuthenticationMethod == m_authKeysUuid)
	{
		return RfbVeyonAuth::KeyFile;
	}

	if (m_selectedAuthenticationMethod == m_authLogonUuid)
	{
		return RfbVeyonAuth::Logon;
	}

	if (m_selectedAuthenticationMethod == m_authDummyUuid)
	{
		return RfbVeyonAuth::Invalid;
	}

	vCritical() << "invalid authentication method selected";
	return RfbVeyonAuth::Invalid;
#endif
}



bool WebApiAuthenticationProxy::populateCredentials(QUuid authMethod, const QVariantMap& data)
{
	AuthenticationCredentials credentials;

	if (authMethod == m_authKeysUuid)
	{
		const auto keyName = data[QStringLiteral("keyname")].toString();
		auto privateKey = Veyon::Crypto::LegacyRsaPrivateKey::fromPem(data[QStringLiteral("keydata")].toString().toUtf8());

		if (keyName.isEmpty() || privateKey.has_value() == false || credentials.setPrivateKey(std::move(*privateKey)) == false)
		{
			return false;
		}

		credentials.setAuthenticationKeyName(keyName);
	}
	else if (authMethod == m_authLogonUuid)
	{
		const auto username = data[QStringLiteral("username")].toString();
		const auto password = data[QStringLiteral("password")].toString();

		if (username.isEmpty() || password.isEmpty())
		{
			return false;
		}

		credentials.setLogonUsername(username);
		credentials.setLogonPassword(Veyon::Crypto::SecureBuffer::fromByteArray(password.toUtf8()));
	}

	setCredentials(credentials);

	lock();
	m_selectedAuthenticationMethod = authMethod;
	unlock();

	m_credentialsPopulated.wakeAll();

	return true;
}
