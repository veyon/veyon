// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>

#include "CryptoCore.h"

#include <memory>

// clazy:excludeall=rule-of-three

class VEYON_CORE_EXPORT AuthenticationCredentials
{
public:
	using Token = Veyon::Crypto::SecureBuffer;
	using Password = Veyon::Crypto::SecureBuffer;

	enum class Type {
		None = 0x00,
		PrivateKey = 0x01,
		UserLogon = 0x02,
		Token = 0x04,
		AllTypes = PrivateKey | UserLogon | Token
	};

	Q_DECLARE_FLAGS(TypeFlags, Type)

	AuthenticationCredentials();
	AuthenticationCredentials(const AuthenticationCredentials& other);
	AuthenticationCredentials& operator=(const AuthenticationCredentials& other);

	bool hasCredentials(Type credentialType) const;

	// private key auth
	bool loadPrivateKey(const QString& privateKeyFile);
	bool setPrivateKey(Veyon::Crypto::LegacyRsaPrivateKey&& privateKey);
	// null key if there is none
	const Veyon::Crypto::LegacyRsaPrivateKey& privateKey() const;

	const QString& authenticationKeyName() const
	{
		return m_authenticationKeyName;
	}

	void setAuthenticationKeyName(const QString& authenticationKeyName)
	{
		const QMutexLocker locker(&m_mutex);
		m_authenticationKeyName = authenticationKeyName;
	}

	// user logon auth
	void setLogonUsername(const QString& username)
	{
		const QMutexLocker locker(&m_mutex);
		m_logonUsername = username;
	}

	void setLogonPassword(const Password& password)
	{
		const QMutexLocker locker(&m_mutex);
		m_logonPassword = password.clone();
	}

	const QString& logonUsername() const
	{
		return m_logonUsername;
	}

	const Password& logonPassword() const
	{
		return m_logonPassword;
	}

	void setToken(const Token& token)
	{
		const QMutexLocker locker(&m_mutex);
		m_token = token.clone();
	}

	const Token& token() const
	{
		return m_token;
	}

	void setInternalVncServerPassword(const Password& password)
	{
		const QMutexLocker locker(&m_mutex);
		m_internalVncServerPassword = password.clone();
	}

	const Password& internalVncServerPassword() const
	{
		return m_internalVncServerPassword;
	}

private:
	// serializes setters against copies, which connection threads make of the global credentials
	mutable QMutex m_mutex;

	// immutable and shared by copies of the credentials
	std::shared_ptr<const Veyon::Crypto::LegacyRsaPrivateKey> m_privateKey;
	QString m_authenticationKeyName;

	QString m_logonUsername;
	Password m_logonPassword;

	Token m_token;

	Password m_internalVncServerPassword;
};
