// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QtTest>

#include "SecretStore.h"
#include "SecureBuffer.h"

#include <map>
#include <mutex>

// in-memory SecretStore backend (the platform backends are tested separately)
class MemorySecretStorage : public SecretStore::Backend
{
public:
	std::optional<Veyon::Crypto::SecureBuffer> readSecret(const QString& key) override
	{
		const std::lock_guard<std::mutex> guard(m_mutex);
		const auto it = m_secrets.find(key);
		if (it == m_secrets.end() || m_unreadable.contains(key))
		{
			return {};
		}
		return it->second.clone();
	}

	bool writeSecret(const QString& key, const Veyon::Crypto::SecureBuffer& value) override
	{
		const std::lock_guard<std::mutex> guard(m_mutex);
		if (m_failWritesOnce.removeOne(key) || m_failWrites || m_failWritesOf.contains(key))
		{
			return false;
		}
		m_secrets[key] = value.clone();
		return true;
	}

	bool removeSecret(const QString& key) override
	{
		const std::lock_guard<std::mutex> guard(m_mutex);
		m_secrets.erase(key);
		return true;
	}

	QStringList secretKeys() override
	{
		const std::lock_guard<std::mutex> guard(m_mutex);
		QStringList keys;
		for (const auto& entry : m_secrets)
		{
			keys.append(entry.first);
		}
		return keys;
	}

	std::optional<bool> secretExists(const QString& key) override
	{
		const std::lock_guard<std::mutex> guard(m_mutex);
		return m_secrets.find(key) != m_secrets.end();
	}

	bool isAvailable() override
	{
		return true;
	}

	bool prepareStorage() override
	{
		return true;
	}

	QByteArray value(const QString& key)
	{
		const auto secret = readSecret(key);
		return secret.has_value() ? secret->toUnprotectedByteArray() : QByteArray{};
	}

	void setValue(const QString& key, const QByteArray& value)
	{
		QVERIFY(writeSecret(key, Veyon::Crypto::SecureBuffer::fromByteArray(value)));
	}

	std::mutex m_mutex;
	std::map<QString, Veyon::Crypto::SecureBuffer> m_secrets;
	QStringList m_unreadable;
	bool m_failWrites = false;
	QStringList m_failWritesOf;
	QStringList m_failWritesOnce; // the next write of these keys fails
};
