// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHostAddress>
#include <QNetworkInterface>
#include <QNetworkProxy>

// Helpers for tests that check that connections to computers never use a proxy (05-tls.md §4). Qt
// never proxies loopback targets, so these tests connect to another address of this computer.
namespace TestNetworkProxy {

// an IPv4 address of this computer that is not loopback, null if there is none
inline QHostAddress nonLoopbackAddress()
{
	const auto addresses = QNetworkInterface::allAddresses();
	for (const auto& address : addresses)
	{
		if (address.protocol() == QAbstractSocket::IPv4Protocol && address.isLoopback() == false &&
			address.isLinkLocal() == false)
		{
			return address;
		}
	}

	return {};
}


// an HTTP application proxy nobody listens at for the lifetime of the object
class DeadApplicationProxy
{
public:
	DeadApplicationProxy() :
		m_previousProxy(QNetworkProxy::applicationProxy())
	{
		// port 9 (discard) is not open on test machines
		QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 9));
	}

	~DeadApplicationProxy()
	{
		QNetworkProxy::setApplicationProxy(m_previousProxy);
	}

	DeadApplicationProxy(const DeadApplicationProxy&) = delete;
	DeadApplicationProxy& operator=(const DeadApplicationProxy&) = delete;

private:
	const QNetworkProxy m_previousProxy;
};

} // namespace TestNetworkProxy
