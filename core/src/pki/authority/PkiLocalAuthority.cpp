// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiLocalAuthority.h"
#include "VeyonConfiguration.h"


std::optional<bool> PkiLocalAuthority::isCaHost()
{
	return PkiAuthority::isCaHost();
}



std::optional<Veyon::Crypto::Certificate> PkiLocalAuthority::caCertificate()
{
	return m_authority.caCertificate();
}



std::optional<QStringList> PkiLocalAuthority::revokedSerials(const QStringList& configured)
{
	return m_authority.effectiveRevokedSerials(configured);
}



std::optional<QByteArray> PkiLocalAuthority::issueLocalHostCertificate(const VeyonConfiguration& configuration,
																	   const Veyon::Crypto::PrivateKey* key)
{
	const auto validityDays = qBound(PkiAuthority::MinimumValidityDays, configuration.tlsEnrollmentCertValidityDays(),
									 PkiAuthority::MaximumValidityDays);
	const auto result = m_authority.issueLocalHostCertificate(validityDays, std::nullopt, key);
	if (result.has_value() == false)
	{
		return std::nullopt;
	}
	return result->chainPem;
}



QString PkiLocalAuthority::lastError() const
{
	return m_authority.lastError();
}
