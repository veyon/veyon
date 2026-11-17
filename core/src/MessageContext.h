// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QIODevice>
#include <QPointer>

#include "VeyonCore.h"

class VEYON_CORE_EXPORT MessageContext
{
public:
	using IODevice = QPointer<QIODevice>;
	using Connection = QPointer<QObject>;

	explicit MessageContext(QIODevice* ioDevice = nullptr, QObject* connection = nullptr) :
		m_ioDevice(ioDevice),
		m_connection(connection)
	{
	}

	~MessageContext() = default;

	QIODevice* ioDevice() const
	{
		return m_ioDevice;
	}

	QObject* connection() const
	{
		return m_connection;
	}

	// the message arrived through TLS (see VeyonCore::isSecureTransport())
	bool isSecureTransport() const
	{
		return VeyonCore::isSecureTransport(m_ioDevice);
	}

private:
	IODevice m_ioDevice;
	Connection m_connection;
};
