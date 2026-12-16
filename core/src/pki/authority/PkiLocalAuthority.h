// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "PkiAuthority.h"
#include "pki/PkiEnrollmentClient.h"

// PkiAuthority of the CA host for the enrollment client (06-pki.md §10, §11.1): the CA host issues
// its own certificate locally (veyon-service, `veyon-cli tls enroll`, the trust setup wizard and
// "Enroll now" of the configurator)
class PkiLocalAuthority : public PkiEnrollmentClient::LocalAuthority
{
public:
	explicit PkiLocalAuthority(PkiAuthority::Clock clock = {}) :
		m_authority(std::move(clock))
	{
	}

	std::optional<bool> isCaHost() override;
	std::optional<Veyon::Crypto::Certificate> caCertificate() override;
	std::optional<QStringList> revokedSerials(const QStringList& configured) override;
	std::optional<QByteArray> issueLocalHostCertificate(const VeyonConfiguration& configuration,
														const Veyon::Crypto::PrivateKey* key) override;
	QString lastError() const override;

private:
	PkiAuthority m_authority;
};
