// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "LinuxSessionEnvironment.h"


QProcessEnvironment LinuxSessionEnvironment::forServer(const QProcessEnvironment& sessionEnvironment, ServerUser serverUser,
													   uint sessionUid, const QString& rootHomeDirectory)
{
	// a server running as the session user reads the user's files anyway; it only must not load a
	// toolkit plugin chosen by the user (platform theme, style) into the process holding the host key
	static const QStringList FixedToolkitKeys{
		QStringLiteral("QT_QPA_PLATFORMTHEME"),
		QStringLiteral("QT_STYLE_OVERRIDE"),
		QStringLiteral("GTK_THEME"),
		QStringLiteral("GDK_BACKEND"),
		QStringLiteral("GDK_SCALE"),
		QStringLiteral("GDK_DPI_SCALE"),
	};

	QProcessEnvironment environment;
	QStringList stashedKeys;

	const auto keys = sessionEnvironment.keys();
	for (const auto& key : keys)
	{
		const auto value = sessionEnvironment.value(key);
		const auto kept = serverUser == ServerUser::Root ? isKeptForRoot(key, value, sessionUid) : FixedToolkitKeys.contains(key) == false;
		if (kept)
		{
			environment.insert(key, value);
		}
		else
		{
			environment.insert(stashPrefix() + key, value);
			stashedKeys.append(key);
		}
	}

	const auto setFixed = [&](const QString& key, const QString& value) {
		if (stashedKeys.contains(key) == false)
		{
			// not set in the session: removed again for programs of the session user
			stashedKeys.append(key);
		}
		environment.insert(key, value);
	};

	if (serverUser == ServerUser::Root)
	{
		setFixed(QStringLiteral("HOME"), rootHomeDirectory);
		setFixed(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("xcb"));
	}
	// the platform theme of Qt without plugin (never e.g. gtk3, which loads GTK modules)
	setFixed(QStringLiteral("QT_QPA_PLATFORMTHEME"), QStringLiteral("generic"));

	environment.insert(stashedKeysVariable(), stashedKeys.join(QLatin1Char(',')));

	return environment;
}



QProcessEnvironment LinuxSessionEnvironment::sessionEnvironment(const QProcessEnvironment& environment)
{
	if (environment.contains(stashedKeysVariable()) == false)
	{
		return environment;
	}

	auto result = environment;
	const auto stashedKeys = environment.value(stashedKeysVariable()).split(QLatin1Char(','), Qt::SkipEmptyParts);
	for (const auto& key : stashedKeys)
	{
		if (environment.contains(stashPrefix() + key))
		{
			result.insert(key, environment.value(stashPrefix() + key));
		}
		else
		{
			result.remove(key);
		}
	}

	const auto keys = result.keys();
	for (const auto& key : keys)
	{
		if (key.startsWith(stashPrefix()))
		{
			result.remove(key);
		}
	}
	result.remove(stashedKeysVariable());

	return result;
}



bool LinuxSessionEnvironment::isKeptForRoot(const QString& key, const QString& value, uint sessionUid)
{
	// identity of the session and of its user (from the password database, see LinuxServiceCore),
	// the display and the bus (both checked by LinuxServiceCore) and the locale (validated there)
	static const QStringList KeptKeys{
		QStringLiteral("PATH"),
		QStringLiteral("USER"),
		QStringLiteral("LOGNAME"),
		QStringLiteral("XDG_SESSION_ID"),
		QStringLiteral("XDG_SESSION_CLASS"),
		QStringLiteral("XDG_SESSION_TYPE"),
		QStringLiteral("XDG_SEAT"),
		QStringLiteral("XDG_SESSION_COOKIE"),
		QStringLiteral("DISPLAY"),
		QStringLiteral("XAUTHORITY"),
		QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
		QStringLiteral("PULSE_COOKIE"),
		QStringLiteral("LANG"),
		QStringLiteral("LANGUAGE"),
	};

	if (KeptKeys.contains(key) || key.startsWith(QLatin1String("LC_")))
	{
		return true;
	}

	// set by veyon-service, never taken from the session
	if (key.startsWith(QLatin1String("VEYON_")) && key.startsWith(stashPrefix()) == false && key != stashedKeysVariable())
	{
		return true;
	}

	if (key == QLatin1String("QT_SCALE_FACTOR") || key == QLatin1String("QT_AUTO_SCREEN_SCALE_FACTOR"))
	{
		return isNumber(value);
	}

	// only the user's runtime directory managed by logind
	if (key == QLatin1String("XDG_RUNTIME_DIR"))
	{
		return value == QStringLiteral("/run/user/%1").arg(sessionUid);
	}

	return false;
}



bool LinuxSessionEnvironment::isNumber(const QString& value)
{
	bool ok = false;
	value.toDouble(&ok);
	return ok && value.size() <= 16;
}
