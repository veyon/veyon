// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QTcpSocket>

#include "CryptoCore.h"
#include "DemoServerProtocol.h"
#include "VncServerClient.h"

#include <cstring>

// Pre-authentication input of the demo server (05-tls.md §10, threat model T-DEMO-05): everything a
// demo client sends before its demo access token was accepted, i.e. the RFB protocol version, the
// security type, the authentication type and the token message, parsed by DemoServerProtocol.

namespace {

constexpr int MaximumProtocolSteps = 64;

// a QTcpSocket that is never connected: reads come from the fuzzer input, writes are discarded
class FuzzedSocket : public QTcpSocket
{
public:
	FuzzedSocket(const char* data, qint64 size) :
		m_data(data),
		m_size(size)
	{
		setOpenMode(QIODevice::ReadWrite | QIODevice::Unbuffered);
	}

	qint64 bytesAvailable() const override
	{
		return QIODevice::bytesAvailable() + m_size - m_position;
	}

protected:
	qint64 readData(char* data, qint64 maxSize) override
	{
		const auto size = std::min(maxSize, m_size - m_position);
		if (size > 0)
		{
			std::memcpy(data, m_data + m_position, size_t(size));
			m_position += size;
		}
		return size;
	}

	qint64 writeData(const char* data, qint64 size) override
	{
		Q_UNUSED(data)
		return size;
	}

private:
	const char* m_data;
	const qint64 m_size;
	qint64 m_position = 0;
};

} // namespace


extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const DemoServerProtocol::Token token(Veyon::Crypto::SecureBuffer::fromByteArray(CryptoCore::generateChallenge()));

	FuzzedSocket socket(data, qint64(size));

	VncServerClient client;
	DemoServerProtocol protocol(token, &socket, &client);
	protocol.setServerInitMessage(QByteArray(24, 0));

	// from the banner on, as for a real connection; every step consumes input, the bound only guards
	// against a protocol bug turning into a hanging fuzzer
	protocol.start();
	for (int step = 0; step < MaximumProtocolSteps && protocol.read(); ++step)
	{
	}

	return 0;
}
