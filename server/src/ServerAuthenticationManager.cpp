// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostAddress>
#include <QSslSocket>

#include "AuthenticationCredentials.h"
#include "ConstantTime.h"
#include "CryptoCore.h"
#include "CryptoError.h"
#include "Paths.h"
#include "ServerAuthenticationManager.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"
#include "VncClientTransport.h"
#include "pki/TlsPeerVerifier.h"
#include "platform/Platform.h"
#include "platform/UserFunctions.h"

#include <atomic>


ServerAuthenticationManager::ServerAuthenticationManager(QObject* parent) :
	QObject(parent)
{
	m_logonKeyGenerationThreadPool.setMaxThreadCount(1);
}



ServerAuthenticationManager::~ServerAuthenticationManager()
{
	// a key generation that is running posts its result to this object, so wait for it here
	m_logonKeyGenerationThreadPool.clear();
	m_logonKeyGenerationThreadPool.waitForDone();
}



QVector<RfbVeyonAuth::Type> ServerAuthenticationManager::supportedAuthTypes(bool secureTransport, bool loopbackPeer) const
{
	QVector<RfbVeyonAuth::Type> authTypes;

	if (VeyonCore::config().authenticationMethod() == VeyonCore::AuthenticationMethod::KeyFileAuthentication)
	{
		// only the variant bound to this server's certificate on TLS connections (05-tls.md §6b; only
		// 4.12 masters speak TLS), the unbound one for 4.11 masters on plain connections
		authTypes.append(secureTransport ? RfbVeyonAuth::KeyFileBound : RfbVeyonAuth::KeyFile);
	}

	if (VeyonCore::config().authenticationMethod() == VeyonCore::AuthenticationMethod::LogonAuthentication)
	{
		// without TLS only if the credential rule would allow the master to send the password
		// (05-tls.md §7); the actual protection is the master's rule (§6). Plain connections from
		// this computer are not exposed to the network, and LocalCredentialsVerifier (master and
		// configurator) verifies logon credentials through them
		if (secureTransport || loopbackPeer ||
			VncClientTransport::allowsLogonCredentials(TransportState::Plain, TlsClientPolicy::fromConfiguration()))
		{
			authTypes.append(RfbVeyonAuth::Logon);
		}
		else
		{
			vDebug() << "not offering logon authentication without TLS";
		}
	}

	if (VeyonCore::authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::Token))
	{
		authTypes.append(RfbVeyonAuth::Token);
	}

	return authTypes;
}



QVector<RfbVeyonAuth::Type> ServerAuthenticationManager::supportedAuthTypes(const QTcpSocket* socket) const
{
	return supportedAuthTypes(VeyonCore::isSecureTransport(socket), socket->peerAddress().isLoopback());
}



void ServerAuthenticationManager::processAuthenticationMessage(VncServerClient* client,
															   VariantArrayMessage& message)
{
	vDebug() << "state" << client->authState()
			 << "type" << client->authType()
			 << "host" << client->hostAddress()
			 << "user" << client->username();

	switch (client->authType())
	{
		// authentication via DSA-challenge/-response
	case RfbVeyonAuth::KeyFile:
		client->setAuthState(performKeyAuthentication(client, message, false));
		break;

	case RfbVeyonAuth::KeyFileBound:
		client->setAuthState(performKeyAuthentication(client, message, true));
		break;

	case RfbVeyonAuth::Logon:
		client->setAuthState(performLogonAuthentication(client, message));
		break;

	case RfbVeyonAuth::Token:
		client->setAuthState(performTokenAuthentication(client, message));
		break;

	default:
		// unknown or unsupported auth type
		client->setAuthState(VncServerClient::AuthState::Failed);
		break;
	}

	switch (client->authState())
	{
	case VncServerClient::AuthState::Failed:
	case VncServerClient::AuthState::Successful:
		Q_EMIT finished(client);
		break;
	default:
		break;
	}
}



QByteArray ServerAuthenticationManager::serverSpkiSha256(const QIODevice* device)
{
	const auto socket = qobject_cast<const QSslSocket*>(device);
	if (socket == nullptr || socket->isEncrypted() == false)
	{
		return {};
	}

	return TlsPeerVerifier::spkiSha256(socket->localCertificate());
}



VncServerClient::AuthState ServerAuthenticationManager::performKeyAuthentication(VncServerClient* client,
																				 VariantArrayMessage& message,
																				 bool boundToServerCertificate)
{
	switch (client->authState())
	{
	case VncServerClient::AuthState::Init:
		client->setChallenge(CryptoCore::generateChallenge());
		if (VariantArrayMessage(message.ioDevice(), VariantArrayMessage::MaxAuthenticationMessageSize).write(client->challenge()).send() == false)
		{
			vWarning() << "failed to send challenge";
			return VncServerClient::AuthState::Failed;
		}
		return VncServerClient::AuthState::Challenge;

	case VncServerClient::AuthState::Challenge:
	{
		// get authentication key name
		const auto authKeyName = message.read().toString(); // Flawfinder: ignore

		if (VeyonCore::isAuthenticationKeyNameValid(authKeyName) == false)
		{
			vDebug() << "invalid auth key name!";
			return VncServerClient::AuthState::Failed;
		}

		// now try to verify received signed data using public key of the user
		// under which the client claims to run
		const auto signature = message.read().toByteArray();

		// Validate signature size to prevent DoS attacks
		// RSA-4096 signatures are exactly 512 bytes (4096 bits / 8)
		// 8KB limit provides headroom for encoding overhead, metadata, or future algorithms
		constexpr int MaxSignatureSize = 8192;
		if (signature.size() > MaxSignatureSize)
		{
			vWarning() << "signature size exceeds maximum of" << MaxSignatureSize << "bytes";
			return VncServerClient::AuthState::Failed;
		}

		const auto publicKeyPath = VeyonCore::paths().publicKeyPath(authKeyName);

		const auto publicKey = Veyon::Crypto::LegacyRsaPublicKey::fromPemFile(publicKeyPath);
		if (publicKey.has_value() == false)
		{
			vWarning() << "failed to load public key from" << publicKeyPath << Veyon::Crypto::lastError();
			return VncServerClient::AuthState::Failed;
		}

		vDebug() << "loaded public key from" << publicKeyPath;

		auto signedMessage = client->challenge();
		if (boundToServerCertificate)
		{
			// the master signed the certificate it saw: a challenge relayed through another server
			// fails here (05-tls.md §6b)
			const auto spkiSha256 = serverSpkiSha256(message.ioDevice());
			if (spkiSha256.isEmpty())
			{
				vWarning() << "no server certificate for bound key file authentication";
				return VncServerClient::AuthState::Failed;
			}
			signedMessage = CryptoCore::boundKeyAuthenticationMessage(client->challenge(), spkiSha256);
		}

		if (publicKey->verifyPkcs1Sha512(signedMessage, signature) == false)
		{
			vWarning() << "FAIL";
			return VncServerClient::AuthState::Failed;
		}

		vDebug() << "SUCCESS";
		return VncServerClient::AuthState::Successful;
	}

	default:
		break;
	}

	return VncServerClient::AuthState::Failed;
}



VncServerClient::AuthState ServerAuthenticationManager::performLogonAuthentication(VncServerClient* client,
																				   VariantArrayMessage& message)
{
	switch (client->authState())
	{
	case VncServerClient::AuthState::Init:
		// every connection gets its own key pair (the password encrypted with it can't be replayed
		// on another connection); the public key is sent once the key pair exists
		startLogonKeyGeneration(client, message.ioDevice());
		return VncServerClient::AuthState::Preparing;

	case VncServerClient::AuthState::Preparing:
		vWarning() << "message received before the public key was sent";
		return VncServerClient::AuthState::Failed;

	case VncServerClient::AuthState::Password:
	{
		const auto encryptedPassword = message.read().toByteArray(); // Flawfinder: ignore
		constexpr auto MaxEncryptedPasswordSize = 8192;
		if (encryptedPassword.isEmpty() || encryptedPassword.size() > MaxEncryptedPasswordSize)
		{
			vWarning() << "invalid encrypted password size" << encryptedPassword.size();
			return VncServerClient::AuthState::Failed;
		}

		const auto decryptedPassword = client->privateKey().decryptOaepSha1(encryptedPassword);
		if (decryptedPassword.has_value() == false)
		{
			vWarning() << "failed to decrypt password";
			return VncServerClient::AuthState::Failed;
		}

		vInfo() << "authenticating user" << client->username();

		if (VeyonCore::platform().userFunctions().authenticate(client->username(), *decryptedPassword))
		{
			vDebug() << "SUCCESS";
			return VncServerClient::AuthState::Successful;
		}

		vDebug() << "FAIL";
		return VncServerClient::AuthState::Failed;
	}

	default:
		break;
	}

	return VncServerClient::AuthState::Failed;
}



// Generating the key pair (RSA 4096) takes up to some seconds and is requested by every peer that
// chooses this method, before any authentication: in the event loop it would stall all connections
// of this server.
void ServerAuthenticationManager::startLogonKeyGeneration(VncServerClient* client, QIODevice* device)
{
	const QPointer<VncServerClient> clientPointer(client);
	const QPointer<QIODevice> devicePointer(device);

	// no key for a connection that is gone when its turn comes
	const auto cancelled = std::make_shared<std::atomic_bool>(false);
	connect(client, &QObject::destroyed, this, [cancelled]() { cancelled->store(true); });

	m_logonKeyGenerationThreadPool.start([this, clientPointer, devicePointer, cancelled]() {
		const auto key = std::make_shared<std::optional<Veyon::Crypto::LegacyRsaPrivateKey>>();
		QString error;
		if (cancelled->load() == false)
		{
			*key = Veyon::Crypto::LegacyRsaPrivateKey::generate();
			if (key->has_value() == false)
			{
				error = Veyon::Crypto::lastError();
			}
		}

		QMetaObject::invokeMethod(this, [this, clientPointer, devicePointer, key, error]() {
			finishLogonKeyGeneration(clientPointer, devicePointer, key, error);
		}, Qt::QueuedConnection);
	});
}



void ServerAuthenticationManager::finishLogonKeyGeneration(const QPointer<VncServerClient>& client,
														   const QPointer<QIODevice>& device,
														   const GeneratedKey& key, const QString& error)
{
	if (client.isNull() || device.isNull() || device->isOpen() == false ||
		client->authState() != VncServerClient::AuthState::Preparing)
	{
		return;
	}

	auto authState = VncServerClient::AuthState::Failed;

	if (key->has_value() == false)
	{
		// an error of this server, not a failed authentication of the peer: the connection ends
		// without notification and without counting against the address of the peer
		vCritical() << "failed to create key pair:" << error;
		client->setProtocolState(VncServerProtocol::State::Close);
		device->close();
		return;
	}

	client->setPrivateKey(std::move(**key));

	// a string as sent by Veyon 4.x, which reads it as such
	if (VariantArrayMessage(device, VariantArrayMessage::MaxAuthenticationMessageSize)
			.write(QString::fromLatin1(client->privateKey().publicKey().toPem()))
			.send())
	{
		authState = VncServerClient::AuthState::Password;
	}
	else
	{
		vDebug() << "failed to send public key";
	}

	client->setAuthState(authState);

	if (authState == VncServerClient::AuthState::Failed)
	{
		Q_EMIT finished(client);
		device->close();
	}
}



VncServerClient::AuthState ServerAuthenticationManager::performTokenAuthentication(VncServerClient* client,
																				   VariantArrayMessage& message)
{
	switch (client->authState())
	{
	case VncServerClient::AuthState::Init:
		return VncServerClient::AuthState::Token;

	case VncServerClient::AuthState::Token:
	{
		const auto tokenData = message.read().toByteArray();

		// Validate token size to prevent DoS attacks
		constexpr int MaxTokenSize = 4096; // Reasonable maximum for authentication tokens
		if (tokenData.size() > MaxTokenSize)
		{
			vWarning() << "token size exceeds maximum of" << MaxTokenSize << "bytes";
			return VncServerClient::AuthState::Failed;
		}

		if (VeyonCore::authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::Token) &&
			Veyon::Crypto::constantTimeEquals(tokenData, VeyonCore::authenticationCredentials().token()))
		{
			vDebug() << "SUCCESS";
			return VncServerClient::AuthState::Successful;
		}

		vDebug() << "FAIL";
		return VncServerClient::AuthState::Failed;
	}

	default:
		break;
	}

	return VncServerClient::AuthState::Failed;
}
