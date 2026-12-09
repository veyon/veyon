// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DemoTls.h"
#include "pki/TlsEphemeralCredentials.h"


std::optional<DemoTls::ServerCredentials> DemoTls::generateServerCredentials(const QDateTime& currentTime)
{
	auto generated = TlsEphemeralCredentials::generate(QStringLiteral("Veyon Demo Server"), CertificateValidityDays, currentTime);
	if (generated.has_value() == false)
	{
		vCritical() << "failed to generate the demo server key";
		return std::nullopt;
	}

	return ServerCredentials{std::move(generated->credentials), generated->pin};
}



std::optional<TlsServerPolicy> DemoTls::serverPolicy(const TlsServerPolicy& configuredPolicy, const ServerCredentials* credentials,
													 bool pinnedClientsOnly)
{
	auto policy = configuredPolicy;
	const auto tlsRequired = configuredPolicy.mode == VeyonCore::TlsServerMode::Required;

	if (credentials)
	{
		policy.mode = tlsRequired || pinnedClientsOnly ? VeyonCore::TlsServerMode::Required : VeyonCore::TlsServerMode::Optional;
		policy.certificateChain = credentials->credentials.certificateChain();
		policy.privateKey = credentials->credentials.privateKey();
		return policy;
	}

	if (tlsRequired)
	{
		return std::nullopt;
	}

	policy.mode = VeyonCore::TlsServerMode::Disabled;
	policy.certificateChain.clear();
	policy.privateKey = {};

	return policy;
}



DemoTls::StartAction DemoTls::startAction(TransportState demoServerTransportState, VeyonCore::TlsClientMode clientMode)
{
	switch (demoServerTransportState)
	{
	case TransportState::TlsVerified:
	case TransportState::TlsUnverified:
	case TransportState::TlsEphemeral:
		return StartAction::RequestPin;

	case TransportState::Plain:
		return clientMode == VeyonCore::TlsClientMode::Required ? StartAction::Refuse : StartAction::StartPlain;

	case TransportState::Unknown:
	case TransportState::Failed:
		break;
	}

	return StartAction::WaitForTransport;
}



std::optional<TlsClientPolicy> DemoTls::clientPolicy(const QString& pin, VeyonCore::TlsClientMode clientMode)
{
	TlsClientPolicy policy;

	if (pin.isEmpty())
	{
		if (clientMode == VeyonCore::TlsClientMode::Required)
		{
			return std::nullopt;
		}

		policy.mode = VeyonCore::TlsClientMode::Disabled;
		return policy;
	}

	const auto spkiSha256 = TlsClientPolicy::parseFingerprint(pin);
	if (spkiSha256.has_value() == false)
	{
		vWarning() << "ignoring malformed demo server certificate pin";
		return std::nullopt;
	}

	// a bare pin and no CA: the key is the identity, there is no name to check (05-tls.md §5.1)
	policy.mode = VeyonCore::TlsClientMode::Required;
	policy.pins = {TlsPin{{}, *spkiSha256}};
	policy.credentialPolicy = VeyonCore::TlsCredentialPolicy::Never;

	return policy;
}
