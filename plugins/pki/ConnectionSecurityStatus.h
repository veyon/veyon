// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>

#include "TlsHostCredentials.h"
#include "pki/PkiEnrollmentClientState.h"
#include "pki/TlsPinCollector.h"

#include <functional>

class VeyonConfiguration;

// The rows of the "Status" tab of the configurator page "Connection security" (09-ui.md §2.1,
// 05-tls.md §11): this computer's host certificate, the TLS modes, trust anchors and pins. Texts
// only, the page decides about the presentation.
class ConnectionSecurityStatus
{
	Q_DECLARE_TR_FUNCTIONS(ConnectionSecurityStatus)
public:
	// number of hex digits of the trust anchor fingerprints shown
	static constexpr int FingerprintPrefixLength = 16;

	enum class Level {
		Normal,
		Warning,
		Error,
	};

	struct Row
	{
		QString text;
		Level level = Level::Normal;
	};

	struct HostCertificate
	{
		// "Host certificate": not configured, valid until, expires in N days, expired, …
		Row state;
		// further lines: the configured file, the key fingerprint, privilege notes
		QStringList details;
		// "This computer's certificate": self-signed or issued by a CA
		Row kind;
		// what the state means or how to fix it (05-tls.md §2a, §11)
		QString hint;
	};

	[[nodiscard]] static HostCertificate hostCertificate(const VeyonConfiguration& configuration,
														 const TlsHostCredentials::CredentialStatus& status,
														 const QDateTime& now = QDateTime::currentDateTimeUtc());

	[[nodiscard]] static Row serverMode(const VeyonConfiguration& configuration);
	[[nodiscard]] static Row clientMode(const VeyonConfiguration& configuration);
	[[nodiscard]] static Row trustAnchors(const VeyonConfiguration& configuration,
										  const QDateTime& now = QDateTime::currentDateTimeUtc());
	[[nodiscard]] static Row pins(const VeyonConfiguration& configuration);

	struct Enrollment
	{
		bool visible = false; // an enrollment URL is configured or the client is active
		Row state;
		// the enrollment client is working (or about to): the page shows a busy indicator and
		// refreshes more often, so that nobody waits for a minute without feedback
		bool busy = false;
	};

	// "Enrollment": the state of the enrollment client of veyon-service (enrollment.json, 06-pki.md
	// §10); state is std::nullopt if the file can't be read, a default state if it doesn't exist
	[[nodiscard]] static Enrollment enrollment(const VeyonConfiguration& configuration,
											   const std::optional<PkiEnrollmentClientState>& state,
											   const QDateTime& now = QDateTime::currentDateTimeUtc());

	// like TlsClientPolicy::hasTrustAnchor() (a CA or pins, also invalid ones), without parsing and
	// logging on every configuration change
	[[nodiscard]] static bool hasTrustAnchor(const VeyonConfiguration& configuration);

	// the certificate chain in the file is issued by one of the configured CA certificates (for
	// display only, the verifying peer decides)
	[[nodiscard]] static bool isIssuedByConfiguredCa(const VeyonConfiguration& configuration, const QString& certificateFilePath);

	// probes the Veyon Server of this computer on the given port (localhost, TLS)
	using LocalServerProbe = std::function<TlsPinCollector::Entry(int port)>;

	// the results of the *Check* button and of `veyon-cli tls check` (09-ui.md §2.1, §8): host
	// certificate, modes, trust anchors, pins, credential warning and, unless TLS is disabled for
	// incoming connections, whether the own Veyon Server presents this computer's certificate
	// (05-tls.md §4.6a)
	[[nodiscard]] static QList<Row> check(const VeyonConfiguration& configuration,
										  const TlsHostCredentials::CredentialStatus& status,
										  const LocalServerProbe& probeLocalServer);

	// "sha256:0123456789abcdef…"
	[[nodiscard]] static QString fingerprintPrefix(const QString& fingerprint);
};
