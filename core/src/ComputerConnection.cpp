// SPDX-FileCopyrightText: 2008-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "AuthenticationCredentials.h"
#include "AuthenticationProxy.h"
#include "ComputerConnection.h"
#include "CryptoCore.h"
#include "CryptoError.h"
#include "SocketDevice.h"
#include "VariantArrayMessage.h"
#include "VeyonConfiguration.h"
#include "VncFeatureMessageEvent.h"
#include "platform/Platform.h"
#include "platform/UserFunctions.h"
#include "rfb/rfbclient.h"


static rfbClientProtocolExtension* __veyonProtocolExt = nullptr;
static const uint32_t __veyonSecurityTypes[2] = {rfbSecTypeVeyon, 0};


rfbBool handleVeyonMessage(rfbClient* client, rfbServerToClientMsg* msg)
{
	auto connection = reinterpret_cast<ComputerConnection*>(VncConnection::clientData(client, ComputerConnection::ComputerConnectionTag));
	if (connection)
	{
		return connection->handleServerMessage(client, msg->type) ? TRUE : FALSE;
	}

	return FALSE;
}



ComputerConnection::ComputerConnection() :
	m_veyonAuthType(RfbVeyonAuth::Logon)
{
	if (__veyonProtocolExt == nullptr)
	{
		__veyonProtocolExt = new rfbClientProtocolExtension;
		__veyonProtocolExt->encodings = nullptr;
		__veyonProtocolExt->handleEncoding = nullptr;
		__veyonProtocolExt->handleMessage = handleVeyonMessage;
		__veyonProtocolExt->securityTypes = __veyonSecurityTypes;
		__veyonProtocolExt->handleAuthentication = handleSecTypeVeyon;

		rfbClientRegisterExtension(__veyonProtocolExt);
	}

	// the only authentication type this connection uses (05-tls.md §6): the configured method, or the
	// demo access token in the demo client, which is the only place where a token is set
	if (VeyonCore::hasInitializationFlag(VeyonCore::InitializationFlag::AuthenticationCredentials) &&
		VeyonCore::authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::Token))
	{
		m_veyonAuthType = RfbVeyonAuth::Token;
	}
	else if (VeyonCore::config().authenticationMethod() == VeyonCore::AuthenticationMethod::KeyFileAuthentication)
	{
		m_veyonAuthType = RfbVeyonAuth::KeyFile;
	}

	connect(m_vncConnection, &VncConnection::connectionPrepared, this, &ComputerConnection::registerConnection, Qt::DirectConnection);
	// in the connection's thread, like the authentication that would otherwise report to the proxy: a
	// transport failure that retrying doesn't change (unlike a failed handshake, e.g. a network problem,
	// unless there is no TLS backend at all) ends a wait for the authentication methods at once (e.g. a
	// computer without encrypted connections)
	// (the emitter outlives its signal, m_vncConnection is reset in the main thread)
	const auto notifyTransportFailure = [this, vncConnection = m_vncConnection]() {
		if (m_authenticationProxy &&
			vncConnection->state() == VncConnection::State::TransportSecurityFailed &&
			vncConnection->transportError() != TlsError::None &&
			(vncConnection->transportError() != TlsError::HandshakeFailed || VeyonCore::isTlsAvailable() == false))
		{
			m_authenticationProxy->notifyTransportFailure(vncConnection->transportError());
		}
	};
	// the state stays TransportSecurityFailed over retries, a lasting error after handshake-failed only
	// changes the transport state
	connect(m_vncConnection, &VncConnection::stateChanged, this, notifyTransportFailure, Qt::DirectConnection);
	connect(m_vncConnection, &VncConnection::transportStateChanged, this, notifyTransportFailure, Qt::DirectConnection);
	// VncConnection is deleted in the thread both objects have been created in (see
	// VncConnection::deleteLaterInOwnerThread()) so do not rely on the main thread running an event loop
	connect(m_vncConnection, &VncConnection::destroyed, this, &ComputerConnection::deleteLater);
}



ComputerConnection::~ComputerConnection()
{
	delete m_authenticationProxy;
}



void ComputerConnection::stopAndDeleteLater()
{
	unregisterConnection();

	if (m_vncConnection)
	{
		m_vncConnection->stopAndDeleteLater();
		m_vncConnection = nullptr;
	}
}



void ComputerConnection::sendFeatureMessage(const FeatureMessage& featureMessage)
{
	if (m_vncConnection)
	{
		m_vncConnection->enqueueEvent(new VncFeatureMessageEvent(featureMessage));
	}
}



bool ComputerConnection::handleServerMessage(rfbClient* client, uint8_t msg)
{
	if (msg == FeatureMessage::RfbMessageType)
	{
		SocketDevice socketDev(VncConnection::libvncClientDispatcher, client);
		FeatureMessage featureMessage;
		if (featureMessage.receive(&socketDev) == false)
		{
			vDebug() << "could not receive feature message";

			return false;
		}

		vDebug() << qUtf8Printable(QStringLiteral("%1:%2").arg(QString::fromUtf8(client->serverHost)).arg(client->serverPort))
				 << featureMessage;

		Q_EMIT featureMessageReceived(featureMessage);

		return true;
	}
	else
	{
		vCritical() << "unknown message type" << static_cast<int>(msg)
					<< "from server. Closing connection. Will re-open it later.";
	}

	return false;
}



void ComputerConnection::registerConnection()
{
	if (m_vncConnection)
	{
		m_vncConnection->setClientData(ComputerConnectionTag, this);
	}
}



void ComputerConnection::unregisterConnection()
{
	if (m_vncConnection)
	{
		m_vncConnection->setClientData(ComputerConnectionTag, nullptr);
	}
}



rfbBool ComputerConnection::handleSecTypeVeyon(rfbClient* client, uint32_t authScheme)
{
	if (authScheme != rfbSecTypeVeyon)
	{
		return FALSE;
	}

	hookPrepareAuthentication(client);

	auto connection = static_cast<ComputerConnection*>(VncConnection::clientData(client, ComputerConnectionTag));
	// from the client data of this thread: ComputerConnection::m_vncConnection is reset by
	// stopAndDeleteLater() in the main thread, while the VncConnection lives until this thread ended
	auto vncConnection = static_cast<VncConnection*>(VncConnection::clientData(client, VncConnection::VncConnectionTag));
	if (connection == nullptr || vncConnection == nullptr)
	{
		return FALSE;
	}

	SocketDevice socketDevice(VncConnection::libvncClientDispatcher, client);

	return authenticate(connection, vncConnection, socketDevice) ? TRUE : FALSE;
}



bool ComputerConnection::authenticate(ComputerConnection* connection, VncConnection* vncConnection, QIODevice& socketDevice)
{
	const auto proxy = connection->m_authenticationProxy;

	// The server is not authenticated yet (and on plain connections not even identified), so all of
	// its messages are parsed and checked before anything is sent that depends on them: each message
	// is capped at MaxAuthenticationMessageSize, and the server cannot choose the authentication type
	// (05-tls.md §6).
	static constexpr auto MaxMessageSize = VariantArrayMessage::MaxAuthenticationMessageSize;

	VariantArrayMessage message(&socketDevice, MaxMessageSize);
	if (message.receive() == false)
	{
		vDebug() << QThread::currentThreadId() << "invalid authentication message received";
		if (proxy)
		{
			proxy->notifyProtocolError();
		}
		return false;
	}

	bool authTypeCountValid = false;
	const auto authTypeCount = message.read().toInt(&authTypeCountValid);

	if (authTypeCountValid == false || authTypeCount <= 0 || authTypeCount > MaxAuthTypeCount)
	{
		vDebug() << QThread::currentThreadId() << "no or too many auth types received";
		if (proxy)
		{
			proxy->notifyProtocolError();
		}
		return false;
	}

	QList<RfbVeyonAuth::Type> authTypes;
	authTypes.reserve(authTypeCount);

	for (int i = 0; i < authTypeCount; ++i)
	{
		// types unknown here (e.g. from a newer server) are kept in the list, but never chosen
		bool authTypeValid = false;
		const auto authType = RfbVeyonAuth::Type(message.read().toInt(&authTypeValid));
		if (authTypeValid == false || authType == RfbVeyonAuth::Type::Invalid)
		{
			vDebug() << QThread::currentThreadId() << "invalid auth type received";
			if (proxy)
			{
				proxy->notifyProtocolError();
			}
			return false;
		}
		authTypes.append(authType);
	}

	if (proxy)
	{
		proxy->setAuthenticationTypes(authTypes);
	}

	vDebug() << QThread::currentThreadId() << "received authentication types:" << authTypes;

	// only the type of the configured method (or the one requested through the authentication proxy),
	// never a type the server prefers
	const auto configuredAuthType = proxy ? proxy->initCredentials() : connection->veyonAuthType();
	if (configuredAuthType == RfbVeyonAuth::Invalid)
	{
		return false;
	}

	const auto transportState = vncConnection->transportState();

	auto chosenAuthType = configuredAuthType;

	// key file authentication on TLS connections is bound to the server's certificate (05-tls.md §6b);
	// a TLS server offering the unbound variant instead could relay the challenge of another server
	if (configuredAuthType == RfbVeyonAuth::KeyFile && VncClientTransport::isEncrypted(transportState))
	{
		chosenAuthType = RfbVeyonAuth::KeyFileBound;
		if (authTypes.contains(RfbVeyonAuth::KeyFileBound) == false && authTypes.contains(RfbVeyonAuth::KeyFile))
		{
			vWarning() << QThread::currentThreadId() << "server" << vncConnection->host()
					   << "does not offer key file authentication bound to its certificate on a TLS connection"
					   << "- not authenticating";
			vncConnection->setTransportError(TlsError::DowngradeSuspected);
			return false;
		}
	}

	vDebug() << QThread::currentThreadId() << "chose authentication type:" << chosenAuthType;

	// downgrade guard (05-tls.md §6b): a pinned host speaking plain RFB may be an attacker in the
	// middle, so no credentials go to it
	if ((chosenAuthType == RfbVeyonAuth::KeyFile || chosenAuthType == RfbVeyonAuth::Logon) &&
		vncConnection->isDowngradeSuspected())
	{
		const auto error = vncConnection->downgradeError();
		vWarning() << QThread::currentThreadId() << "host" << vncConnection->host()
				   << "is expected to speak TLS but connected without - not authenticating:"
				   << qUtf8Printable(tlsErrorMessage(error));
		vncConnection->setTransportError(error);
		return false;
	}

	// credential rule (05-tls.md §6): the logon password only goes to a server with verified identity,
	// unless TLS/AllowCredentialsOverUnverifiedChannel allows otherwise
	if (chosenAuthType == RfbVeyonAuth::Logon)
	{
		if (vncConnection->allowsLogonCredentials() == false)
		{
			vWarning() << QThread::currentThreadId() << "refusing to send logon password to" << vncConnection->host()
					   << "over a channel without verified server identity (" << transportState << ")";
			vncConnection->setTransportError(TlsError::CredentialsRefused);
			return false;
		}

		if (transportState != TransportState::TlsVerified)
		{
			vWarning() << QThread::currentThreadId() << "sending logon password to" << vncConnection->host()
					   << "over a channel without verified server identity (" << transportState
					   << "; no trust anchor configured or legacy override)";
		}
	}

	if (authTypes.contains(chosenAuthType) == false)
	{
		vWarning() << QThread::currentThreadId() << "server does not offer authentication type" << chosenAuthType
				   << "- offered:" << authTypes;
		return false;
	}

	VariantArrayMessage authReplyMessage(&socketDevice, MaxMessageSize);

	authReplyMessage.write(chosenAuthType);

	// send username which is used when displaying an access confirm dialog
	if (connection->authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::UserLogon))
	{
		authReplyMessage.write(connection->authenticationCredentials().logonUsername());
	}
	else
	{
		authReplyMessage.write(VeyonCore::platform().userFunctions().queryCurrentUserProperty(Veyon::Platform::UserFunctions::UserProperty::LoginName));
	}

	if (authReplyMessage.send() == false)
	{
		vWarning() << QThread::currentThreadId() << "failed to send authentication type";
		return false;
	}

	VariantArrayMessage authAckMessage(&socketDevice, MaxMessageSize);
	if (authAckMessage.receive() == false)
	{
		vWarning() << QThread::currentThreadId() << "failed to receive authentication acknowledge";
		return false;
	}

	switch (chosenAuthType)
	{
	case RfbVeyonAuth::KeyFile:
	case RfbVeyonAuth::KeyFileBound:
		if (connection->authenticationCredentials().hasCredentials(AuthenticationCredentials::Type::PrivateKey))
		{
			VariantArrayMessage challengeReceiveMessage(&socketDevice, MaxMessageSize);
			if (challengeReceiveMessage.receive() == false)
			{
				vWarning() << QThread::currentThreadId() << "failed to receive challenge";
				return false;
			}

			const auto challengeData = challengeReceiveMessage.read();
			if (challengeData.userType() != QMetaType::QByteArray)
			{
				vCritical() << QThread::currentThreadId() << "invalid challenge!";
				return false;
			}

			const auto challenge = challengeData.toByteArray();

			if (challenge.size() != CryptoCore::ChallengeSize)
			{
				vCritical() << QThread::currentThreadId() << "challenge size mismatch!";
				return false;
			}

			const auto credentials = connection->authenticationCredentials();
			const auto& key = credentials.privateKey();
			if (key.isNull())
			{
				vCritical() << QThread::currentThreadId() << "invalid private key!";
				return false;
			}

			auto signedMessage = challenge;
			if (chosenAuthType == RfbVeyonAuth::KeyFileBound)
			{
				// the server certificate as seen by this connection: a relayed challenge of another
				// server fails the verification there
				const auto serverSpkiSha256 = vncConnection->peerSpkiSha256();
				if (serverSpkiSha256.isEmpty())
				{
					vCritical() << QThread::currentThreadId() << "no server certificate for bound key file authentication";
					return false;
				}
				signedMessage = CryptoCore::boundKeyAuthenticationMessage(challenge, serverSpkiSha256);
			}

			const auto signature = key.signPkcs1Sha512(signedMessage);
			if (signature.has_value() == false)
			{
				vCritical() << QThread::currentThreadId() << "failed to sign challenge:" << Veyon::Crypto::lastError();
				return false;
			}

			VariantArrayMessage challengeResponseMessage(&socketDevice, MaxMessageSize);
			challengeResponseMessage.write(connection->authenticationCredentials().authenticationKeyName());
			challengeResponseMessage.write(*signature);
			if (challengeResponseMessage.send() == false)
			{
				vWarning() << QThread::currentThreadId() << "failed to send challenge response";
				return false;
			}
		}
		else
		{
			vCritical() << QThread::currentThreadId() << "no private key available for key file authentication";
			return false;
		}
		break;

	case RfbVeyonAuth::Logon:
	{
		VariantArrayMessage publicKeyMessage(&socketDevice, MaxMessageSize);
		if (publicKeyMessage.receive() == false)
		{
			vWarning() << QThread::currentThreadId() << "failed to receive public key";
			return false;
		}

		const auto publicKey = Veyon::Crypto::LegacyRsaPublicKey::fromPem(publicKeyMessage.read().toString().toLatin1());

		if (publicKey.has_value() == false)
		{
			vCritical() << QThread::currentThreadId() << "can't encrypt with given public key:" << Veyon::Crypto::lastError();
			return false;
		}

		const auto encryptedPassword = publicKey->encryptOaepSha1(connection->authenticationCredentials().logonPassword());
		if (encryptedPassword.has_value() == false)
		{
			vCritical() << QThread::currentThreadId() << "password encryption failed:" << Veyon::Crypto::lastError();
			return false;
		}

		VariantArrayMessage passwordResponse(&socketDevice, MaxMessageSize);
		passwordResponse.write(*encryptedPassword);
		if (passwordResponse.send() == false)
		{
			vWarning() << QThread::currentThreadId() << "failed to send password";
			return false;
		}
		break;
	}

	case RfbVeyonAuth::Token:
	{
		VariantArrayMessage tokenAuthMessage(&socketDevice, MaxMessageSize);
		tokenAuthMessage.write(connection->authenticationCredentials().token().toUnprotectedByteArray());
		if (tokenAuthMessage.send() == false)
		{
			vWarning() << QThread::currentThreadId() << "failed to send token";
			return false;
		}
		break;
	}

	default:
		// not reached: only the configured type is chosen, and it is one of the above
		vCritical() << QThread::currentThreadId() << "unsupported authentication type" << chosenAuthType;
		return false;
	}

	return true;
}



void ComputerConnection::hookPrepareAuthentication(rfbClient* client)
{
	auto connection = static_cast<VncConnection*>(VncConnection::clientData(client, VncConnection::VncConnectionTag));
	if (connection)
	{
		// set our internal flag which indicates that we basically have communication with the client
		// which means that the host is reachable
		connection->setServerReachable();
	}
}



AuthenticationCredentials ComputerConnection::authenticationCredentials() const
{
	if (m_authenticationProxy)
	{
		return m_authenticationProxy->credentials();
	}

	return VeyonCore::authenticationCredentials();
}
