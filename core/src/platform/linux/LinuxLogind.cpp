// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDBusReply>
#include <QDateTime>
#include <QHostInfo>
#include <QProcessEnvironment>
#include <QSettings>
#ifdef HAVE_LIBPROCPS
#include <proc/readproc.h>
#endif
#include "LinuxCoreFunctions.h"
#include "LinuxLogind.h"
#include "PlatformSessionManager.h"


QStringList LinuxLogind::listSessions()
{
	QStringList sessions;

	const QDBusReply<QDBusArgument> reply = LinuxCoreFunctions::systemdLoginManager()->call(QStringLiteral("ListSessions"));

	if (reply.isValid())
	{
		const auto data = reply.value();

		data.beginArray();
		while (data.atEnd() == false)
		{
			LoginDBusSession session;

			data.beginStructure();
			data >> session.id >> session.uid >> session.name >> session.seatId >> session.path;
			data.endStructure();

			sessions.append(session.path.path());
		}
		return sessions;
	}

	vCritical() << "Could not query sessions:" << reply.error().message();

	return sessions;
}



QVariant LinuxLogind::getSessionProperty(const QString& session, const QString& property, bool logErrors)
{
	QDBusInterface loginManager(QStringLiteral("org.freedesktop.login1"),
								session,
								QStringLiteral("org.freedesktop.DBus.Properties"),
								QDBusConnection::systemBus());

	if (loginManager.connection().isConnected() == false)
	{
		vDebug() << "system bus not connected";
		return {};
	}

	const QDBusReply<QDBusVariant> reply = loginManager.call(QStringLiteral("Get"),
															 QStringLiteral("org.freedesktop.login1.Session"),
															 property);

	if (reply.isValid() == false)
	{
		if (logErrors)
		{
			vCritical() << "Could not query property" << property
						<< "of session" << session
						<< "error:" << reply.error().message();
		}
		return {};
	}

	return reply.value().variant();
}



int LinuxLogind::getSessionLeaderPid(const QString& session)
{
	const auto leader = getSessionProperty(session, QStringLiteral("Leader"));

	if (leader.isNull())
	{
		return -1;
	}

	return leader.toInt();
}



LinuxLogind::SessionUptime LinuxLogind::getSessionUptimeSeconds(const QString& session)
{
	const auto sessionUptimeUsec = getSessionProperty(session, QStringLiteral("Timestamp"));

	if (sessionUptimeUsec.isNull())
	{
		return -1;
	}

	const auto currentTimestamp = QDateTime::currentSecsSinceEpoch();

	return SessionUptime(currentTimestamp - sessionUptimeUsec.toLongLong() / (1000 * 1000));
}



LinuxLogind::Class LinuxLogind::getSessionClass(const QString& session)
{
	auto sessionClass = getSessionProperty(session, QStringLiteral("Class")).toString();
	if (sessionClass.isEmpty() && session == currentSessionPath())
	{
		sessionClass = QProcessEnvironment::systemEnvironment().value(LinuxLogind::xdgSessionClassEnvVarName());
	}

	if (sessionClass == QLatin1String("user"))
	{
		return Class::User;
	}
	else if (sessionClass == QLatin1String("greeter"))
	{
		return Class::Greeter;
	}
	else if (sessionClass == QLatin1String("lock-screen"))
	{
		return Class::LockScreen;
	}

	return Class::Unknown;
}



LinuxLogind::Type LinuxLogind::getSessionType(const QString& session)
{
	const auto type = getSessionProperty(session, QStringLiteral("Type")).toString();
	if (type == QLatin1String("tty"))
	{
		return Type::TTY;
	}
	else if (type == QLatin1String("x11"))
	{
		return Type::X11;
	}
	else if (type == QLatin1String("mir"))
	{
		return Type::Mir;
	}
	else if (type == QLatin1String("wayland"))
	{
		return Type::Wayland;
	}
	else if (type == QLatin1String("unspecified"))
	{
		return Type::Unspecified;
	}

	if (type.isEmpty() == false)
	{
		vWarning() << "unknown session type" << type;
	}

	return Type::Unspecified;
}



LinuxLogind::DesktopEnvironment LinuxLogind::getSessionDesktopEnvironment(const QString& session)
{
	const auto currentDesktop = getSessionProperty(session, QStringLiteral("Desktop")).toString();

	if (currentDesktop == QLatin1String("KDE"))
	{
		return DesktopEnvironment::KDE;
	}

	if (currentDesktop.contains(QLatin1String("GNOME")))
	{
		return DesktopEnvironment::GNOME;
	}

	if (currentDesktop == QLatin1String("Xfce"))
	{
		return DesktopEnvironment::Xfce;
	}

	if (currentDesktop == QLatin1String("LXDE"))
	{
		return DesktopEnvironment::LXDE;
	}

	if (currentDesktop == QLatin1String("LXQt"))
	{
		return DesktopEnvironment::LXQt;
	}

	if (currentDesktop == QLatin1String("MATE"))
	{
		return DesktopEnvironment::MATE;
	}

	return DesktopEnvironment::Generic;
}



QString LinuxLogind::getSessionId(const QString& session, bool logErrors)
{
	return getSessionProperty(session, QStringLiteral("Id"), logErrors).toString();
}



QString LinuxLogind::getSessionUser(const QString& session)
{
	quint32 uid{0};
	QString userObjectPath;

	const auto reply = getSessionProperty(session, QStringLiteral("User"));
	if (reply.isValid())
	{
		const auto replyData = reply.value<QDBusArgument>();
		replyData.beginStructure();
		replyData >> uid >> userObjectPath;
		replyData.endStructure();

		return userObjectPath;
	}

	return {};
}



LinuxLogind::State LinuxLogind::getSessionState(const QString& session)
{
	static const QMap<QString, State> stateMap{
		{QStringLiteral("offline"), State::Offline},
		{QStringLiteral("lingering"), State::Lingering},
		{QStringLiteral("online"), State::Online},
		{QStringLiteral("active"), State::Active},
		{QStringLiteral("opening"), State::Opening},
		{QStringLiteral("closing"), State::Closing}};

	const auto stateString = getSessionProperty(session, QStringLiteral("State")).toString();
	const auto state = stateMap.value(stateString, State::Unknown);
	if (state == State::Unknown && stateString.isEmpty() == false)
	{
		vDebug() << stateString;
	}

	return state;
}



LinuxLogind::LoginDBusSessionSeat LinuxLogind::getSessionSeat(const QString& session)
{
	const auto seatArgument = getSessionProperty(session, QStringLiteral("Seat")).value<QDBusArgument>();

	LoginDBusSessionSeat seat;
	seatArgument.beginStructure();
	seatArgument >> seat.id;
	seatArgument >> seat.path;
	seatArgument.endStructure();

	return seat;
}



QProcessEnvironment LinuxLogind::getSessionEnvironment(int sessionLeaderPid)
{
	QProcessEnvironment sessionEnv;

#ifdef HAVE_LIBPROCPS
	LinuxCoreFunctions::forEachChildProcess(
		[&sessionEnv](proc_t* procInfo) {
		if (procInfo->environ != nullptr)
		{
			for (int i = 0; procInfo->environ[i]; ++i)
			{
				const auto env = QString::fromUtf8(procInfo->environ[i]);
				const auto separatorPos = env.indexOf(QLatin1Char('='));
				if (separatorPos > 0)
				{
					sessionEnv.insert(env.left(separatorPos), env.mid(separatorPos + 1));
				}
			}
		}

		return true;
	},
		sessionLeaderPid, PROC_FILLENV, true);
#elif defined(HAVE_LIBPROC2)
	LinuxCoreFunctions::forEachChildProcess([&sessionEnv](const pids_stack* stack) {
		static constexpr auto EnvironItemIndex = 2;
		const auto environ = PIDS_VAL(EnvironItemIndex, strv, stack);

		if (environ != nullptr)
		{
			for (int i = 0; environ[i]; ++i)
			{
				const auto env = QString::fromUtf8(environ[i]);
				const auto separatorPos = env.indexOf(QLatin1Char('='));
				if (separatorPos > 0)
				{
					sessionEnv.insert(env.left(separatorPos), env.mid(separatorPos + 1));
				}
			}
		}

		return true;
	}, sessionLeaderPid, {PIDS_ENVIRON_V}, true);
#else
#error Neither libproc2 nor libprocps available
#endif

	return sessionEnv;
}



QString LinuxLogind::currentSessionPath(bool ignoreErrors)
{
	const auto xdgSessionPath = QProcessEnvironment::systemEnvironment().value(sessionPathEnvVarName());
	if (xdgSessionPath.isEmpty() == false)
	{
		return xdgSessionPath;
	}

	const auto sessionAuto = QStringLiteral("/org/freedesktop/login1/session/auto");
	const auto sessionSelf = QStringLiteral("/org/freedesktop/login1/session/self"); // systemd < 243
	static QString sessionPathFromXdgSessionId;

	static bool hasSessionAuto = false;
	static bool hasSessionSelf = false;

	if (hasSessionAuto)
	{
		return sessionAuto;
	}

	if (hasSessionSelf)
	{
		return sessionSelf;
	}

	if (sessionPathFromXdgSessionId.isEmpty() == false)
	{
		return sessionPathFromXdgSessionId;
	}

	if (getSessionId(sessionAuto, false).isNull() == false)
	{
		hasSessionAuto = true;
		return sessionAuto;
	}

	if (getSessionId(sessionSelf, false).isNull() == false)
	{
		hasSessionSelf = true;
		return sessionSelf;
	}

	const auto xdgSessionId = QProcessEnvironment::systemEnvironment().value(xdgSessionIdEnvVarName());
	if (xdgSessionId.isEmpty() == false)
	{
		const QDBusReply<QDBusObjectPath> reply = LinuxCoreFunctions::systemdLoginManager()->call(
			QDBus::Block, QStringLiteral("GetSession"), xdgSessionId);

		if (reply.isValid())
		{
			sessionPathFromXdgSessionId = reply.value().path();
			return sessionPathFromXdgSessionId;
		}
	}

	if (ignoreErrors == false)
	{
		vWarning() << "could not determine dbus object path of current session – please make sure systemd is "
					  "up to date and/or the environment variable"
				   << xdgSessionIdEnvVarName() << "is set";
	}

	return {};
}



bool LinuxLogind::isOpen(const QString& session)
{
	const auto state = getSessionState(session);

	return state == State::Active ||
		state == State::Online ||
		state == State::Opening;
}


bool LinuxLogind::isGraphical(const QString& session)
{
	const auto type = getSessionType(session);

	return type == Type::X11 ||
		type == Type::Wayland ||
		type == Type::Mir;
}



QVariant LinuxLogind::getUserProperty(const QString& userPath, const QString& property, bool logErrors)
{
	QDBusInterface loginManager(QStringLiteral("org.freedesktop.login1"),
								userPath,
								QStringLiteral("org.freedesktop.DBus.Properties"),
								QDBusConnection::systemBus());

	if (loginManager.connection().isConnected() == false)
	{
		vDebug() << "system bus not connected";
		return {};
	}

	const QDBusReply<QDBusVariant> reply = loginManager.call(QStringLiteral("Get"),
															 QStringLiteral("org.freedesktop.login1.User"),
															 property);

	if (reply.isValid() == false)
	{
		if (logErrors)
		{
			vCritical() << "Could not query property" << property
						<< "of user" << userPath
						<< "error:" << reply.error().message();
		}
		return {};
	}

	return reply.value().variant();
}
