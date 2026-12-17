// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "TransportStateInfo.h"
#include "pki/TlsError.h"


TransportStateInfo::Icon TransportStateInfo::icon(TransportState state, TlsError error, bool ownServerLoopback)
{
	switch (state)
	{
	case TransportState::Unknown:
		return Icon::None;
	case TransportState::TlsVerified:
		return Icon::Verified;
	case TransportState::TlsUnverified:
		return Icon::Unverified;
	case TransportState::TlsEphemeral:
		return ownServerLoopback ? Icon::None : Icon::Unverified;
	case TransportState::Plain:
		return ownServerLoopback ? Icon::None : Icon::Plain;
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
	case TransportState::TlsEphemeral: text = tr("encrypted with a temporary key, identity not verifiable"); break;
	case TransportState::Plain: text = tr("unencrypted"); break;
	case TransportState::Failed: text = tr("failed"); break;
	}

	if (error != TlsError::None)
	{
		// the code for the administrator, no details about the peer
		text += QStringLiteral(" – %1 (%2)").arg(tlsErrorMessage(error), tlsErrorCode(error));
	}

	if (state == TransportState::Failed && error == TlsError::TlsRequiredPeerPlain)
	{
		// until the computer is updated (review F5)
		return tr("Connection: %1").arg(text) + QLatin1Char('\n') +
			tr("Workaround until the update: TLS/ClientMode \"Disabled\" in the configuration of Veyon Master "
			   "(unencrypted connections to all computers)");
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
		return tr("No encrypted connection – update Veyon on this computer to 4.12");
	default:
		break;
	}

	// teachers make no trust decisions (05-tls.md §5.6), the error code is in the tooltip
	return tr("Security problem – please contact your administrator");
}



QString TransportStateInfo::localServerProblem(VncConnection::State state, TlsError error)
{
	switch (state)
	{
	case VncConnection::State::HostOffline:
	case VncConnection::State::HostNameResolutionFailed:
	case VncConnection::State::ServerNotRunning:
	case VncConnection::State::ConnectionFailed:
		return tr("The Veyon Server on this computer is not running or not reachable. Please start Veyon Service. "
				  "Until then the directory service and the demo are not available.");
	case VncConnection::State::AuthenticationFailed:
		return tr("The Veyon Server on this computer did not accept the authentication. "
				  "Until this is fixed the directory service and the demo are not available.");
	case VncConnection::State::AccessControlFailed:
		return tr("Access to the Veyon Server on this computer was denied by the access control rules. "
				  "Until this is fixed the directory service and the demo are not available.");
	case VncConnection::State::TransportSecurityFailed:
		if (error == TlsError::None)
		{
			// a retry after a failure has just succeeded, the state follows with the authentication
			return {};
		}
		return tr("%1 (%2). Until this is fixed the directory service and the demo are not available.")
			.arg(failureText(error), tlsErrorCode(error));
	case VncConnection::State::None:
	case VncConnection::State::Disconnected:
	case VncConnection::State::Connecting:
	case VncConnection::State::Connected:
		break;
	}

	return {};
}



TransportState TransportStateInfo::shownState(TransportState state, VncConnection::State connectionState)
{
	if (connectionState == VncConnection::State::Connected || state == TransportState::Failed)
	{
		return state;
	}
	return TransportState::Unknown;
}



bool TransportStateInfo::lacksVerifiedIdentity(TransportState state, bool ownServerLoopback)
{
	return state != TransportState::Unknown && state != TransportState::TlsVerified && ownServerLoopback == false;
}



TransportStateInfo::Summary TransportStateInfo::summarize(const QList<Entry>& entries, const TlsClientPolicy& policy,
														  bool logonAuthentication)
{
	Summary summary;

	for (const auto& entry : entries)
	{
		if (lacksVerifiedIdentity(entry.state, entry.ownServerLoopback) == false)
		{
			continue;
		}

		++summary.withoutVerifiedIdentity;

		if (entry.state == TransportState::Failed && entry.error == TlsError::TlsRequiredPeerPlain)
		{
			++summary.withoutEncryptionSupport;
		}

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

	auto text = tr("%n computer(s) without verified identity", nullptr, summary.withoutVerifiedIdentity);
	// several counts can't be pluralised in one string: phrases, joined by a pattern translators may reorder
	const auto append = [&text](const QString& phrase) {
		text = tr("%1, %2", "status bar: joins the counts of computers (without verified identity, refusing logon passwords, "
							"without encryption support)")
				   .arg(text, phrase);
	};
	if (summary.refusingPasswords > 0)
	{
		append(tr("%n refuse logon passwords", nullptr, summary.refusingPasswords));
	}
	if (summary.withoutEncryptionSupport > 0)
	{
		// Veyon 4.11 or encryption disabled on the computer: no "update" here, that is not always the remedy
		append(tr("%n without encryption support", nullptr, summary.withoutEncryptionSupport));
	}

	return text;
}



QString TransportStateInfo::tlsBackendProblem()
{
	return tr("The TLS (OpenSSL) libraries are not available, so Veyon Master can't connect to any computer. "
			  "Please check the installation of Veyon or set TLS/ClientMode to \"Disabled\" (not recommended).");
}
