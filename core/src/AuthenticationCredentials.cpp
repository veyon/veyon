// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "AuthenticationCredentials.h"
#include "CryptoError.h"


AuthenticationCredentials::AuthenticationCredentials() :
	m_privateKey(),
	m_logonUsername(),
	m_logonPassword(),
	m_token(),
	m_internalVncServerPassword()
{
}



AuthenticationCredentials::AuthenticationCredentials(const AuthenticationCredentials& other) :
	AuthenticationCredentials()
{
	*this = other;
}



AuthenticationCredentials& AuthenticationCredentials::operator=(const AuthenticationCredentials& other)
{
	if (this != &other)
	{
		// never hold both locks at once
		QMutexLocker otherLocker(&other.m_mutex);
		const auto privateKey = other.m_privateKey;
		const auto authenticationKeyName = other.m_authenticationKeyName;
		const auto logonUsername = other.m_logonUsername;
		auto logonPassword = other.m_logonPassword.clone();
		auto token = other.m_token.clone();
		auto internalVncServerPassword = other.m_internalVncServerPassword.clone();
		otherLocker.unlock();

		const QMutexLocker locker(&m_mutex);
		m_privateKey = privateKey;
		m_authenticationKeyName = authenticationKeyName;
		m_logonUsername = logonUsername;
		m_logonPassword = std::move(logonPassword);
		m_token = std::move(token);
		m_internalVncServerPassword = std::move(internalVncServerPassword);
	}

	return *this;
}



bool AuthenticationCredentials::hasCredentials(Type type) const
{
	switch (type)
	{
	case Type::PrivateKey:
		return privateKey().isNull() == false;

	case Type::UserLogon:
		return m_logonUsername.isEmpty() == false && m_logonPassword.isEmpty() == false;

	case Type::Token:
		return m_token.isEmpty() == false && m_token.size() == CryptoCore::ChallengeSize;

	default:
		break;
	}

	vCritical() << "no valid credential type given:" << TypeFlags(type);

	return false;
}



bool AuthenticationCredentials::loadPrivateKey(const QString& privateKeyFile)
{
	vDebug() << privateKeyFile;

	if (privateKeyFile.isEmpty())
	{
		return false;
	}

	auto privateKey = Veyon::Crypto::LegacyRsaPrivateKey::fromPemFile(privateKeyFile);
	if (privateKey.has_value() == false)
	{
		vWarning() << "failed to load private key:" << Veyon::Crypto::lastError();
		return false;
	}

	return setPrivateKey(std::move(*privateKey));
}



bool AuthenticationCredentials::setPrivateKey(Veyon::Crypto::LegacyRsaPrivateKey&& privateKey)
{
	if (privateKey.isNull() == false)
	{
		auto sharedKey = std::make_shared<const Veyon::Crypto::LegacyRsaPrivateKey>(std::move(privateKey));

		const QMutexLocker locker(&m_mutex);
		m_privateKey = std::move(sharedKey);

		return true;
	}

	return false;
}



const Veyon::Crypto::LegacyRsaPrivateKey& AuthenticationCredentials::privateKey() const
{
	static const Veyon::Crypto::LegacyRsaPrivateKey nullKey;

	return m_privateKey ? *m_privateKey : nullKey;
}
