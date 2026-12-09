// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcessEnvironment>
#include <QStringList>

#include "VeyonCore.h"

// The environment of a session server started by veyon-service (02-ipc.md §1a.8). The session
// environment is taken from processes of the session user, so the user controls its values. A server
// running as root (X11) therefore gets a fixed environment without the toolkit, desktop and XDG
// configuration of the user, which would otherwise let the user load code into it (e.g. a GTK module
// named in ~/.config/gtk-3.0/settings.ini, security review S1). The values left out are kept under a
// prefix and restored for programs started as the session user, which need them (e.g. xdg-open).
class VEYON_CORE_EXPORT LinuxSessionEnvironment
{
public:
	enum class ServerUser {
		Root,
		SessionUser,
	};

	static QProcessEnvironment forServer(const QProcessEnvironment& sessionEnvironment, ServerUser serverUser,
										 uint sessionUid, const QString& rootHomeDirectory, bool waylandSession = false);

	// "unix:path=<path>" for a session bus address with exactly one unix:path= entry (and an optional
	// GUID), empty for anything else
	static QString canonicalDBusSessionBusAddress(const QString& address);

	// the session environment (as given to forServer()) from the environment of a server or of its workers
	static QProcessEnvironment sessionEnvironment(const QProcessEnvironment& environment = QProcessEnvironment::systemEnvironment());

	static QString stashPrefix()
	{
		return QStringLiteral("VEYON_SESSION_ENV_");
	}

	static QString stashedKeysVariable()
	{
		return QStringLiteral("VEYON_SESSION_ENV");
	}

private:
	static bool isKeptForRoot(const QString& key, const QString& value, uint sessionUid, bool waylandSession);
	static bool isKeptForSessionUser(const QString& key);
	static bool isStashVariable(const QString& key);
};
