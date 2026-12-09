// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QRegularExpression>

#include "LinuxSessionEnvironment.h"


QProcessEnvironment LinuxSessionEnvironment::forServer(const QProcessEnvironment& sessionEnvironment, ServerUser serverUser,
													   uint sessionUid, const QString& rootHomeDirectory, bool waylandSession)
{
	QProcessEnvironment environment;
	QStringList stashedKeys;

	const auto stash = [&](const QString& key) {
		if (stashedKeys.contains(key) == false)
		{
			// a variable the session doesn't set is removed again for programs of the session user
			if (sessionEnvironment.contains(key))
			{
				environment.insert(stashPrefix() + key, sessionEnvironment.value(key));
			}
			stashedKeys.append(key);
		}
	};

	const auto keys = sessionEnvironment.keys();
	for (const auto& key : keys)
	{
		const auto value = sessionEnvironment.value(key);
		const auto kept = serverUser == ServerUser::Root ? isKeptForRoot(key, value, sessionUid, waylandSession) : isKeptForSessionUser(key);
		if (kept)
		{
			environment.insert(key, value);
		}
		else if (isStashVariable(key) == false)
		{
			stash(key);
		}
	}

	const auto setFixed = [&](const QString& key, const QString& value) {
		stash(key);
		environment.insert(key, value);
	};

	if (serverUser == ServerUser::Root)
	{
		setFixed(QStringLiteral("HOME"), rootHomeDirectory);
		setFixed(QStringLiteral("PATH"), QStringLiteral("/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"));

		// only a single, checked socket path: libdbus starts the program of a unixexec: entry, also
		// in a list after a valid unix:path= entry (security review S1, Fable F1)
		const auto busAddress = canonicalDBusSessionBusAddress(sessionEnvironment.value(QStringLiteral("DBUS_SESSION_BUS_ADDRESS")));
		if (busAddress.isEmpty())
		{
			stash(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"));
			environment.remove(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"));
		}
		else
		{
			setFixed(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), busAddress);
		}

		if (waylandSession == false)
		{
			setFixed(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("xcb"));
		}
	}

	// the platform theme of Qt without plugin (never e.g. gtk3, which loads GTK modules)
	setFixed(QStringLiteral("QT_QPA_PLATFORMTHEME"), QStringLiteral("generic"));

	environment.insert(stashedKeysVariable(), stashedKeys.join(QLatin1Char(',')));

	return environment;
}



QString LinuxSessionEnvironment::canonicalDBusSessionBusAddress(const QString& address)
{
	// exactly one unix:path= entry with an absolute path and an optional GUID, nothing else
	static const QRegularExpression pattern(QRegularExpression::anchoredPattern(QStringLiteral("unix:path=(/[A-Za-z0-9_./-]{1,200})(,guid=[0-9a-fA-F]{32})?")));
	const auto match = pattern.match(address);
	if (match.hasMatch() == false || match.captured(1).contains(QLatin1String("/../")) || match.captured(1).endsWith(QLatin1String("/..")))
	{
		return {};
	}

	return QStringLiteral("unix:path=") + match.captured(1);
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



bool LinuxSessionEnvironment::isKeptForRoot(const QString& key, const QString& value, uint sessionUid, bool waylandSession)
{
	// all values come from the session user: only those a root process can use without harm, each
	// checked here (XAUTHORITY and PULSE_COOKIE are files of the user, checked for ownership by
	// LinuxServiceCore; DBUS_SESSION_BUS_ADDRESS, HOME and PATH are set by forServer())
	static const QStringList KeptKeys{
		QStringLiteral("USER"),
		QStringLiteral("LOGNAME"),
		QStringLiteral("XDG_SESSION_ID"),
		QStringLiteral("XAUTHORITY"),
		QStringLiteral("PULSE_COOKIE"),
	};

	if (KeptKeys.contains(key))
	{
		// XDG_SESSION_ID is set by LinuxServiceCore from logind; USER and LOGNAME from the password database
		return true;
	}

	// set by veyon-service, never taken from the session
	if (key.startsWith(QLatin1String("VEYON_")) && isStashVariable(key) == false)
	{
		return true;
	}

	if (key == QLatin1String("XDG_SESSION_TYPE"))
	{
		static const QStringList sessionTypes{QStringLiteral("x11"), QStringLiteral("wayland"), QStringLiteral("tty"),
											  QStringLiteral("mir"), QStringLiteral("unspecified")};
		return sessionTypes.contains(value);
	}

	if (key == QLatin1String("XDG_SEAT"))
	{
		static const QRegularExpression seatPattern(QRegularExpression::anchoredPattern(QStringLiteral("seat[A-Za-z0-9_-]{1,32}")));
		return seatPattern.match(value).hasMatch();
	}

	if (key == QLatin1String("DISPLAY"))
	{
		// a local X server only
		static const QRegularExpression displayPattern(QRegularExpression::anchoredPattern(QStringLiteral(":[0-9]{1,4}(\\.[0-9]{1,2})?")));
		return displayPattern.match(value).hasMatch();
	}

	if (key == QLatin1String("LANG") || key == QLatin1String("LANGUAGE") || key.startsWith(QLatin1String("LC_")))
	{
		// a locale name, never a path (glibc loads locale data from a path given here)
		static const QRegularExpression localePattern(QRegularExpression::anchoredPattern(QStringLiteral("[A-Za-z0-9_.@-]{1,64}(:[A-Za-z0-9_.@-]{1,64}){0,15}")));
		return localePattern.match(value).hasMatch() && (key == QLatin1String("LANGUAGE") || value.contains(QLatin1Char(':')) == false);
	}

	if (key == QLatin1String("QT_SCALE_FACTOR"))
	{
		static const QRegularExpression scalePattern(QRegularExpression::anchoredPattern(QStringLiteral("[0-9](\\.[0-9]{1,3})?")));
		const auto scale = value.toDouble();
		return scalePattern.match(value).hasMatch() && scale >= 0.5 && scale <= 4;
	}

	if (key == QLatin1String("QT_AUTO_SCREEN_SCALE_FACTOR"))
	{
		return value == QLatin1String("0") || value == QLatin1String("1");
	}

	// a root server in a Wayland session (debug wrappers only) connects to the compositor
	if (waylandSession)
	{
		if (key == QLatin1String("WAYLAND_DISPLAY"))
		{
			static const QRegularExpression waylandDisplayPattern(QRegularExpression::anchoredPattern(QStringLiteral("wayland-[0-9]{1,4}")));
			return waylandDisplayPattern.match(value).hasMatch();
		}
		if (key == QLatin1String("XDG_RUNTIME_DIR"))
		{
			return value == QStringLiteral("/run/user/%1").arg(sessionUid);
		}
	}

	return false;
}



bool LinuxSessionEnvironment::isKeptForSessionUser(const QString& key)
{
	// a server running as the session user reads the user's files anyway; it only must not load a
	// toolkit plugin chosen by the user into the process holding the host key: neither a platform
	// theme or style named directly nor one Qt < 6.x derives from the desktop (e.g. gtk3 on GNOME
	// with Qt 5.15/6.2, which loads the GTK modules of the user)
	static const QStringList StashedKeys{
		QStringLiteral("QT_QPA_PLATFORMTHEME"),
		QStringLiteral("QT_STYLE_OVERRIDE"),
		QStringLiteral("XDG_CURRENT_DESKTOP"),
		QStringLiteral("XDG_SESSION_DESKTOP"),
		QStringLiteral("DESKTOP_SESSION"),
		QStringLiteral("KDE_FULL_SESSION"),
		QStringLiteral("GNOME_DESKTOP_SESSION_ID"),
	};

	return StashedKeys.contains(key) == false && key.startsWith(QLatin1String("GTK_")) == false &&
		key.startsWith(QLatin1String("GTK2_")) == false && key.startsWith(QLatin1String("GTK3_")) == false &&
		key.startsWith(QLatin1String("GDK_")) == false && isStashVariable(key) == false;
}



bool LinuxSessionEnvironment::isStashVariable(const QString& key)
{
	return key.startsWith(stashPrefix()) || key == stashedKeysVariable();
}
