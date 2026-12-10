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


ServerAuthenticationManager::ServerAuthenticationManager(QObject* parent) :
	QObject(parent)
{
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
	{
		auto privateKey = Veyon::Crypto::LegacyRsaPrivateKey::generate();
		if (privateKey.has_value() == false)
		{
			vCritical() << "failed to create key pair:" << Veyon::Crypto::lastError();
			return VncServerClient::AuthState::Failed;
		}
		client->setPrivateKey(std::move(*privateKey));

		// a string as sent by Veyon 4.x, which reads it as such
		if (VariantArrayMessage(message.ioDevice(), VariantArrayMessage::MaxAuthenticationMessageSize)
				.write(QString::fromLatin1(client->privateKey().publicKey().toPem()))
				.send())
		{
			return VncServerClient::AuthState::Password;
		}

		vDebug() << "failed to send public key";
		return VncServerClient::AuthState::Failed;
	}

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
