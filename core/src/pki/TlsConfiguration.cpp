// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SecretStore.h"
#include "TlsConfiguration.h"
#include "TrustBundle.h"
#include "VeyonConfiguration.h"
#include "veyonconfig.h"

#include <algorithm>


template<typename T>
static T failClosedTlsEnumValue(const Configuration::TypedProperty<T>& property, T failClosedValue)
{
	const auto value = TlsConfiguration::enumValue<T>(property.variantValue());
	if (value.has_value())
	{
		return *value;
	}

	vCritical() << "invalid value of" << property.absoluteKey() << "- using"
				<< QMetaEnum::fromType<T>().valueToKey(int(failClosedValue));
	return failClosedValue;
}



VeyonCore::TlsServerMode TlsConfiguration::serverMode(const VeyonConfiguration& configuration)
{
	return failClosedTlsEnumValue(configuration.tlsServerModeProperty(), VeyonCore::TlsServerMode::Required);
}



VeyonCore::TlsClientMode TlsConfiguration::clientMode(const VeyonConfiguration& configuration)
{
	return failClosedTlsEnumValue(configuration.tlsClientModeProperty(), VeyonCore::TlsClientMode::Required);
}



VeyonCore::TlsIpTargetPolicy TlsConfiguration::ipTargetPolicy(const VeyonConfiguration& configuration)
{
	return failClosedTlsEnumValue(configuration.tlsIpTargetPolicyProperty(), VeyonCore::TlsIpTargetPolicy::RequireIpSan);
}



VeyonCore::TlsCredentialPolicy TlsConfiguration::credentialPolicy(const VeyonConfiguration& configuration)
{
	return failClosedTlsEnumValue(configuration.tlsAllowCredentialsOverUnverifiedChannelProperty(),
								  VeyonCore::TlsCredentialPolicy::Never);
}



VeyonCore::TlsEnrollmentServerNameCheck TlsConfiguration::enrollmentServerNameCheck(const VeyonConfiguration& configuration)
{
	return failClosedTlsEnumValue(configuration.tlsEnrollmentServerNameCheckProperty(),
								  VeyonCore::TlsEnrollmentServerNameCheck::Strict);
}



int TlsConfiguration::enrollmentRenewBeforeDays(const VeyonConfiguration& configuration)
{
	return qBound(TrustBundle::MinimumRenewBeforeDays, configuration.tlsEnrollmentRenewBeforeDays(), TrustBundle::MaximumRenewBeforeDays);
}



bool TlsConfiguration::hasTrustAnchor(const VeyonConfiguration& configuration)
{
	if (configuration.tlsCaCertificate().trimmed().isEmpty() == false)
	{
		return true;
	}

	const auto pinEntries = configuration.tlsPinnedFingerprints();
	return std::any_of(pinEntries.cbegin(), pinEntries.cend(),
					   [](const QString& entry) { return entry.trimmed().isEmpty() == false; });
}



std::optional<bool> TlsConfiguration::isCaHost()
{
	// PkiAuthority::CaKeySecret (veyon-pki-authority, not linked here)
	return SecretStore::exists(QStringLiteral("pki/caKey"));
}



bool TlsConfiguration::hasEnrollmentServer()
{
	// every build contains the enrollment server since its minimal transport (WP11h)
	return true;
}
