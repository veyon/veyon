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
	m_privateKey(other.m_privateKey),
	m_authenticationKeyName(other.authenticationKeyName()),
	m_logonUsername(other.logonUsername()),
	m_logonPassword(other.logonPassword().clone()),
	m_token(other.token().clone()),
	m_internalVncServerPassword(other.internalVncServerPassword().clone())
{
}



AuthenticationCredentials& AuthenticationCredentials::operator=(const AuthenticationCredentials& other)
{
	if (this != &other)
	{
		m_privateKey = other.m_privateKey;
		m_authenticationKeyName = other.m_authenticationKeyName;
		m_logonUsername = other.m_logonUsername;
		m_logonPassword = other.m_logonPassword.clone();
		m_token = other.m_token.clone();
		m_internalVncServerPassword = other.m_internalVncServerPassword.clone();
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
		m_privateKey = std::make_shared<const Veyon::Crypto::LegacyRsaPrivateKey>(std::move(privateKey));

		return true;
	}

	return false;
}



const Veyon::Crypto::LegacyRsaPrivateKey& AuthenticationCredentials::privateKey() const
{
	static const Veyon::Crypto::LegacyRsaPrivateKey nullKey;

	return m_privateKey ? *m_privateKey : nullKey;
}
