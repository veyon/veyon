// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMutex>
#include <QPointer>
#include <QStringList>
#include <QThreadPool>

#include "RfbVeyonAuth.h"
#include "VncServerClient.h"

#include <memory>
#include <optional>

class QTcpSocket;

class QIODevice;
class VariantArrayMessage;

class ServerAuthenticationManager : public QObject
{
	Q_OBJECT
public:
	enum class AuthResult {
		Successful,
		Failed
	};
	Q_ENUM(AuthResult)

	explicit ServerAuthenticationManager(QObject* parent);
	~ServerAuthenticationManager() override;

	// secureTransport: the connection is TLS (VeyonCore::isSecureTransport()); loopbackPeer: the
	// connection comes from this computer (e.g. LocalCredentialsVerifier)
	QVector<RfbVeyonAuth::Type> supportedAuthTypes(bool secureTransport, bool loopbackPeer = false) const;
	// for a client connection: TLS from the socket, loopback from its peer address (127.0.0.0/8, ::1,
	// also IPv4-mapped)
	QVector<RfbVeyonAuth::Type> supportedAuthTypes(const QTcpSocket* socket) const;

	void processAuthenticationMessage(VncServerClient* client,
									  VariantArrayMessage& message);

	// SHA-256 of the SPKI of the certificate this server presented on the TLS connection device;
	// empty without TLS
	[[nodiscard]] static QByteArray serverSpkiSha256(const QIODevice* device);


Q_SIGNALS:
	void finished(VncServerClient* client);

private:
	VncServerClient::AuthState performKeyAuthentication(VncServerClient* client, VariantArrayMessage& message,
														bool boundToServerCertificate);
	VncServerClient::AuthState performLogonAuthentication(VncServerClient* client, VariantArrayMessage& message);
	VncServerClient::AuthState performTokenAuthentication(VncServerClient* client, VariantArrayMessage& message);

	using GeneratedKey = std::shared_ptr<std::optional<Veyon::Crypto::LegacyRsaPrivateKey>>;
	void startLogonKeyGeneration(VncServerClient* client, QIODevice* device);
	void finishLogonKeyGeneration(const QPointer<VncServerClient>& client, const QPointer<QIODevice>& device,
								  const GeneratedKey& key, const QString& error);

	// one key at a time, so that peers asking for many keys keep one processor busy at most
	QThreadPool m_logonKeyGenerationThreadPool;
};
