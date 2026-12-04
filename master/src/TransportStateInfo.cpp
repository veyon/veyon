// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "pki/TlsError.h"
#include "TransportStateInfo.h"


TransportStateInfo::Icon TransportStateInfo::icon(TransportState state, TlsError error, bool plainLoopback)
{
	switch (state)
	{
	case TransportState::Unknown:
		return Icon::None;
	case TransportState::TlsVerified:
		return Icon::Verified;
	case TransportState::TlsUnverified:
		return Icon::Unverified;
	case TransportState::Plain:
	case TransportState::PlainFallback:
		return plainLoopback ? Icon::None : Icon::Plain;
	case TransportState::Failed:
		break;
	}

	return error == TlsError::None || isSecurityFailure(error) == false ? Icon::Failed : Icon::Problem;
}



QString TransportStateInfo::iconResource(Icon icon, bool dark)
{
	QString name;
	switch (icon)
	{
	case Icon::None: return {};
	case Icon::Verified: name = QStringLiteral("verified"); break;
	case Icon::Unverified: name = QStringLiteral("unverified"); break;
	case Icon::Plain: name = QStringLiteral("plain"); break;
	case Icon::Failed: name = QStringLiteral("failed"); break;
	case Icon::Problem: name = QStringLiteral("problem"); break;
	}

	return QStringLiteral(":/master/transport-%1%2.png").arg(name, dark ? QStringLiteral("-dark") : QString());
}



QString TransportStateInfo::toolTip(TransportState state, TlsError error)
{
	QString text;
	switch (state)
	{
	case TransportState::Unknown: return {};
	case TransportState::TlsVerified: text = tr("encrypted, identity verified"); break;
	case TransportState::TlsUnverified: text = tr("encrypted, identity not verified"); break;
	case TransportState::Plain: text = tr("unencrypted"); break;
	case TransportState::PlainFallback: text = tr("unencrypted (server does not support TLS)"); break;
	case TransportState::Failed: text = tr("failed"); break;
	}

	if (error != TlsError::None)
	{
		// the code for the administrator, no details about the peer
		text += QStringLiteral(" – %1 (%2)").arg(tlsErrorMessage(error), tlsErrorCode(error));
	}

	return tr("Connection: %1").arg(text);
}



bool TransportStateInfo::isSecurityFailure(TlsError error)
{
	switch (error)
	{
	case TlsError::None:
	case TlsError::TlsRequiredPeerPlain:
	case TlsError::CredentialsRefused:
		return false;
	default:
		break;
	}

	return true;
}



QString TransportStateInfo::failureText(TlsError error)
{
	switch (error)
	{
	case TlsError::CredentialsRefused:
		return tr("Password not sent: identity of this computer not verified");
	case TlsError::TlsRequiredPeerPlain:
		return tr("Connection refused: verified TLS required");
	default:
		break;
	}

	// teachers make no trust decisions (05-tls.md §5.6), the error code is in the tooltip
	return tr("Security problem – please contact your administrator");
}



bool TransportStateInfo::lacksVerifiedIdentity(TransportState state, bool plainLoopback)
{
	return state != TransportState::Unknown && state != TransportState::TlsVerified && plainLoopback == false;
}



TransportStateInfo::Summary TransportStateInfo::summarize(const QList<Entry>& entries, const TlsClientPolicy& policy,
														  bool logonAuthentication)
{
	Summary summary;

	for (const auto& entry : entries)
	{
		if (lacksVerifiedIdentity(entry.state, entry.plainLoopback) == false)
		{
			continue;
		}

		++summary.withoutVerifiedIdentity;

		// a failed computer is not connected, so nothing is sent to it anyway
		if (logonAuthentication && entry.state != TransportState::Failed &&
			VncClientTransport::allowsLogonCredentials(entry.state, policy) == false)
		{
			++summary.refusingPasswords;
		}
	}

	return summary;
}



QString TransportStateInfo::summaryText(const Summary& summary)
{
	if (summary.withoutVerifiedIdentity <= 0)
	{
		return {};
	}

	const auto withoutVerifiedIdentity =
		tr("%n computer(s) without verified identity", nullptr, summary.withoutVerifiedIdentity);
	if (summary.refusingPasswords <= 0)
	{
		return withoutVerifiedIdentity;
	}

	// two counts can't be pluralised in one string: two phrases, joined by a pattern translators may reorder
	return tr("%1, %2", "status bar: computers without verified identity, of them refusing logon passwords")
		.arg(withoutVerifiedIdentity,
			 tr("%n refuse logon passwords", nullptr, summary.refusingPasswords));
}
