// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "TlsServerPolicy.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsEphemeralCredentials.h"


TlsServerPolicy TlsServerPolicy::fromConfiguration(const VeyonConfiguration& configuration)
{
	TlsServerPolicy policy;
	policy.mode = TlsConfiguration::serverMode(configuration);
	policy.sniffTimeoutMs = clampedSniffTimeout(configuration.tlsSniffTimeoutMs());

	return policy;
}



bool TlsServerPolicy::useEphemeralHostKeyIfMissing()
{
	if (mode != VeyonCore::TlsServerMode::Optional || hasCredentials() || VeyonCore::isTlsAvailable() == false)
	{
		return false;
	}

	const auto reason = missingCredentialsReason.isEmpty() ? QStringLiteral("no usable host certificate and key") :
															 missingCredentialsReason;
	const auto ephemeral = TlsEphemeralCredentials::generateHostKey();
	if (ephemeral.has_value() == false)
	{
		vWarning() << "tls:" << qUtf8Printable(reason) << "and no temporary key could be generated";
		return false;
	}

	certificateChain = ephemeral->credentials.certificateChain();
	privateKey = ephemeral->credentials.privateKey();
	vWarning() << "tls:" << qUtf8Printable(reason) << "- using a temporary key, masters cannot verify this computer";

	return true;
}



int TlsServerPolicy::clampedSniffTimeout(int sniffTimeout)
{
	return qBound(MinimumSniffTimeout, sniffTimeout, MaximumSniffTimeout);
}
