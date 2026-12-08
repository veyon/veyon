// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCoreApplication>
#include <QList>
#include <QString>

#include "VncClientTransport.h"
#include "VncConnection.h"
#include "pki/TlsClientPolicy.h"

// Presentation of the connection security of a computer in the master (05-tls.md §4.7, §5.4, §11;
// 09-ui.md §7): icon, tooltip, tile state text and the summary of the status bar. No widgets, so
// that it can be tested on its own.
class TransportStateInfo
{
	Q_DECLARE_TR_FUNCTIONS(TransportStateInfo)
public:
	enum class Icon {
		None,
		Verified,	// closed lock
		Unverified, // lock with question mark
		Plain,		// open lock, orange
		Failed,		// red lock with cross: connection refused, no password sent
		Problem,	// red lock with exclamation mark: security problem
	};

	// ownServerLoopback: connection to this computer's own server without identity where that is
	// legitimate (plain, or its ephemeral key; no badge)
	// the transport state to show for a computer: the transport of a closed connection says nothing
	// about the next one, so only a failure is shown while the computer is not connected
	static TransportState shownState(TransportState state, VncConnection::State connectionState);

	static Icon icon(TransportState state, TlsError error, bool ownServerLoopback = false);

	// resource path of the icon, e.g. ":/master/transport-verified-dark.png"; empty for Icon::None
	static QString iconResource(Icon icon, bool dark = false);

	// "Connection: <state>[ – <error> (<code>)]" without markup; empty for unknown states
	static QString toolTip(TransportState state, TlsError error);

	// text of a computer's state if its connection failed because of the transport (replaces the
	// generic "Disconnected"); identity failures only say that an administrator is needed, the code
	// is in the tooltip
	static QString failureText(TlsError error);

	// the connection state of the computer is TransportSecurityFailed
	static bool isSecurityFailure(TlsError error);

	// why the master can't use the Veyon Server of this computer (needed for the directory service and
	// the demo), named once per start; empty while connecting or connected
	static QString localServerProblem(VncConnection::State state, TlsError error);

	// computers with a transport known to the master that is not a verified identity
	struct Entry
	{
		TransportState state = TransportState::Unknown;
		bool ownServerLoopback = false;
		TlsError error = TlsError::None;
	};

	struct Summary
	{
		int withoutVerifiedIdentity = 0;
		int refusingPasswords = 0;
		// failed with tls-required-peer-plain: Veyon 4.11, or encryption disabled on the computer
		int withoutEncryptionSupport = 0;
	};

	// the transport is known and does not prove the computer's identity (status bar, filter); a
	// connection to this computer's own server without identity is legitimate and does not count
	static bool lacksVerifiedIdentity(TransportState state, bool ownServerLoopback);

	// Unknown (offline, connecting) and plain loopback do not count; "refusing" are the counted
	// connected computers the logon rule (05-tls.md §6) sends no password to, only counted with logon
	// authentication (with key files nothing is refused)
	static Summary summarize(const QList<Entry>& entries, const TlsClientPolicy& policy, bool logonAuthentication = true);

	// "N computers without verified identity[, M refuse logon passwords][, K without encryption support]";
	// empty without computers
	static QString summaryText(const Summary& summary);

	// the master can't connect to any computer without a TLS backend (ClientMode Prefer or Required), named
	// once at the start
	static QString tlsBackendProblem();
};
