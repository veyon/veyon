// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "LinuxSessionEnvironment.h"

// The environment of session servers started by veyon-service (02-ipc.md §1a.8, security review S1)
class LinuxSessionEnvironmentTest : public QObject
{
	Q_OBJECT
private:
	static constexpr auto SessionUid = 1000;

	// what a student can put into the environment of the own session
	static QProcessEnvironment hostileSessionEnvironment()
	{
		QProcessEnvironment environment;
		environment.insert(QStringLiteral("PATH"), QStringLiteral("/home/student/evil:/usr/bin:/bin"));
		environment.insert(QStringLiteral("HOME"), QStringLiteral("/home/student"));
		environment.insert(QStringLiteral("USER"), QStringLiteral("student"));
		environment.insert(QStringLiteral("LOGNAME"), QStringLiteral("student"));
		environment.insert(QStringLiteral("SHELL"), QStringLiteral("/bin/bash"));
		environment.insert(QStringLiteral("DISPLAY"), QStringLiteral(":0"));
		environment.insert(QStringLiteral("XAUTHORITY"), QStringLiteral("/home/student/.Xauthority"));
		environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QStringLiteral("unix:path=/run/user/1000/bus"));
		environment.insert(QStringLiteral("XDG_SESSION_ID"), QStringLiteral("3"));
		environment.insert(QStringLiteral("XDG_SESSION_TYPE"), QStringLiteral("x11"));
		environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/run/user/1000"));
		environment.insert(QStringLiteral("LANG"), QStringLiteral("de_DE.UTF-8"));
		environment.insert(QStringLiteral("LC_TIME"), QStringLiteral("de_DE.UTF-8"));
		environment.insert(QStringLiteral("QT_SCALE_FACTOR"), QStringLiteral("1.5"));
		environment.insert(QStringLiteral("VEYON_SESSION_PATH"), QStringLiteral("/org/freedesktop/login1/session/_33"));
		// toolkit, desktop and XDG configuration of the user
		environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
		environment.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), QStringLiteral("gtk3"));
		environment.insert(QStringLiteral("QT_STYLE_OVERRIDE"), QStringLiteral("evil"));
		environment.insert(QStringLiteral("GTK_THEME"), QStringLiteral("Adwaita"));
		environment.insert(QStringLiteral("GDK_BACKEND"), QStringLiteral("x11"));
		environment.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("GNOME"));
		environment.insert(QStringLiteral("DESKTOP_SESSION"), QStringLiteral("plasma"));
		environment.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("/home/student/evil"));
		environment.insert(QStringLiteral("XDG_DATA_HOME"), QStringLiteral("/home/student/evil"));
		environment.insert(QStringLiteral("XDG_DATA_DIRS"), QStringLiteral("/home/student/evil"));
		environment.insert(QStringLiteral("XDG_CONFIG_DIRS"), QStringLiteral("/home/student/evil"));
		environment.insert(QStringLiteral("PULSE_SERVER"), QStringLiteral("tcp:attacker"));
		environment.insert(QStringLiteral("SSH_AUTH_SOCK"), QStringLiteral("/tmp/agent"));
		environment.insert(QStringLiteral("_LXSESSION_PID"), QStringLiteral("1"));
		environment.insert(QStringLiteral("XDG_SESSION_CLASS"), QStringLiteral("greeter"));
		environment.insert(QStringLiteral("XDG_SEAT"), QStringLiteral("seat0"));
		environment.insert(QStringLiteral("GTK_MODULES"), QStringLiteral("evil"));
		environment.insert(QStringLiteral("KDE_FULL_SESSION"), QStringLiteral("true"));
		environment.insert(QStringLiteral("WAYLAND_DISPLAY"), QStringLiteral("wayland-0"));
		return environment;
	}

private Q_SLOTS:
	void rootServerGetsFixedEnvironment()
	{
		const auto session = hostileSessionEnvironment();
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
															   SessionUid, QStringLiteral("/root"));

		QCOMPARE(server.value(QStringLiteral("HOME")), QStringLiteral("/root"));
		QCOMPARE(server.value(QStringLiteral("PATH")), QStringLiteral("/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"));
		QCOMPARE(server.value(QStringLiteral("QT_QPA_PLATFORM")), QStringLiteral("xcb"));
		QCOMPARE(server.value(QStringLiteral("QT_QPA_PLATFORMTHEME")), QStringLiteral("generic"));

		for (const auto& key : {"QT_STYLE_OVERRIDE", "GTK_THEME", "GDK_BACKEND", "XDG_CURRENT_DESKTOP", "DESKTOP_SESSION",
								"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS", "PULSE_SERVER",
								"SSH_AUTH_SOCK", "SHELL", "_LXSESSION_PID", "XDG_SESSION_CLASS", "XDG_RUNTIME_DIR", "GTK_MODULES",
								"KDE_FULL_SESSION", "WAYLAND_DISPLAY"})
		{
			QVERIFY2(server.contains(QLatin1String(key)) == false, key);
		}

		for (const auto& key : {"USER", "LOGNAME", "DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS", "XDG_SESSION_ID",
								"XDG_SESSION_TYPE", "XDG_SEAT", "LANG", "LC_TIME", "QT_SCALE_FACTOR", "VEYON_SESSION_PATH"})
		{
			QCOMPARE(server.value(QLatin1String(key)), session.value(QLatin1String(key)));
		}

		// no value of the session ends up in a variable a toolkit reads
		const auto keys = server.keys();
		for (const auto& key : keys)
		{
			if (key.startsWith(LinuxSessionEnvironment::stashPrefix()) || key == LinuxSessionEnvironment::stashedKeysVariable())
			{
				continue;
			}
			QVERIFY2(server.value(key).contains(QLatin1String("evil")) == false, qPrintable(key));
		}
	}

	void rootServerChecksValues_data()
	{
		QTest::addColumn<QString>("key");
		QTest::addColumn<QString>("value");
		QTest::addColumn<QString>("expected"); // empty: not set

		const auto bus = QStringLiteral("unix:path=/run/user/1000/bus");
		QTest::newRow("bus") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << bus << bus;
		QTest::newRow("bus-guid") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << bus + QStringLiteral(",guid=0123456789abcdef0123456789abcdef") << bus;
		// libdbus starts the program of a unixexec: entry (Fable F1)
		QTest::newRow("bus-unixexec") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS")
									  << QStringLiteral("unixexec:path=/home/student/x,unix:path=/run/user/1000/bus") << QString{};
		QTest::newRow("bus-unixexec-after") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << bus + QStringLiteral(",unixexec:path=/x") << QString{};
		QTest::newRow("bus-list") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << bus + QStringLiteral(";unixexec:path=/x") << QString{};
		QTest::newRow("bus-tcp") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << QStringLiteral("tcp:host=attacker,port=1") << QString{};
		QTest::newRow("bus-abstract") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << QStringLiteral("unix:abstract=/tmp/x") << QString{};
		QTest::newRow("bus-dotdot") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << QStringLiteral("unix:path=/run/user/1000/../0/bus") << QString{};
		QTest::newRow("display") << QStringLiteral("DISPLAY") << QStringLiteral(":0") << QStringLiteral(":0");
		QTest::newRow("display-screen") << QStringLiteral("DISPLAY") << QStringLiteral(":10.1") << QStringLiteral(":10.1");
		QTest::newRow("display-remote") << QStringLiteral("DISPLAY") << QStringLiteral("attacker:0") << QString{};
		QTest::newRow("display-path") << QStringLiteral("DISPLAY") << QStringLiteral("/tmp/.X11-unix/X0") << QString{};
		QTest::newRow("lang") << QStringLiteral("LANG") << QStringLiteral("de_DE.UTF-8") << QStringLiteral("de_DE.UTF-8");
		QTest::newRow("lang-path") << QStringLiteral("LANG") << QStringLiteral("/home/student/locale") << QString{};
		QTest::newRow("lc-list") << QStringLiteral("LC_ALL") << QStringLiteral("de:en") << QString{};
		QTest::newRow("language-list") << QStringLiteral("LANGUAGE") << QStringLiteral("de:en") << QStringLiteral("de:en");
		QTest::newRow("scale") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("1.25") << QStringLiteral("1.25");
		QTest::newRow("scale-nan") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("nan") << QString{};
		QTest::newRow("scale-huge") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("9") << QString{};
		QTest::newRow("scale-negative") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("-1") << QString{};
		QTest::newRow("scale-garbage") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("1;evil") << QString{};
		QTest::newRow("auto-scale") << QStringLiteral("QT_AUTO_SCREEN_SCALE_FACTOR") << QStringLiteral("1") << QStringLiteral("1");
		QTest::newRow("auto-scale-garbage") << QStringLiteral("QT_AUTO_SCREEN_SCALE_FACTOR") << QStringLiteral("2") << QString{};
		QTest::newRow("session-type") << QStringLiteral("XDG_SESSION_TYPE") << QStringLiteral("x11") << QStringLiteral("x11");
		QTest::newRow("session-type-garbage") << QStringLiteral("XDG_SESSION_TYPE") << QStringLiteral("evil") << QString{};
		QTest::newRow("seat-garbage") << QStringLiteral("XDG_SEAT") << QStringLiteral("../evil") << QString{};
		QTest::newRow("bus-tmp-guid") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS")
									  << QStringLiteral("unix:path=/tmp/dbus-AbCdEf1234,guid=0123456789abcdef0123456789abcdef")
									  << QStringLiteral("unix:path=/tmp/dbus-AbCdEf1234");
		QTest::newRow("lang-c") << QStringLiteral("LANG") << QStringLiteral("C.UTF-8") << QStringLiteral("C.UTF-8");
		QTest::newRow("lang-modifier") << QStringLiteral("LC_MONETARY") << QStringLiteral("en_US.UTF-8@euro") << QStringLiteral("en_US.UTF-8@euro");
		QTest::newRow("lang-script") << QStringLiteral("LANG") << QStringLiteral("sr_RS@latin") << QStringLiteral("sr_RS@latin");
		// "$" would match before a trailing newline (Fable follow-up)
		QTest::newRow("display-newline") << QStringLiteral("DISPLAY") << QStringLiteral(":0\n") << QString{};
		QTest::newRow("lang-newline") << QStringLiteral("LANG") << QStringLiteral("C\n") << QString{};
		QTest::newRow("scale-newline") << QStringLiteral("QT_SCALE_FACTOR") << QStringLiteral("1\n") << QString{};
		QTest::newRow("seat-newline") << QStringLiteral("XDG_SEAT") << QStringLiteral("seat0\n") << QString{};
		QTest::newRow("bus-newline") << QStringLiteral("DBUS_SESSION_BUS_ADDRESS") << QStringLiteral("unix:path=/run/user/1000/bus\n") << QString{};
		QTest::newRow("runtime-dir") << QStringLiteral("XDG_RUNTIME_DIR") << QStringLiteral("/run/user/1000") << QString{};
	}

	void rootServerChecksValues()
	{
		QFETCH(QString, key);
		QFETCH(QString, value);
		QFETCH(QString, expected);

		auto session = hostileSessionEnvironment();
		session.insert(key, value);
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
															   SessionUid, QStringLiteral("/root"));
		QCOMPARE(server.value(key), expected);
		QCOMPARE(server.contains(key), expected.isEmpty() == false);
		// restored for programs of the session user
		QCOMPARE(LinuxSessionEnvironment::sessionEnvironment(server).value(key), value);
	}

	// debug wrappers run the server as root in a Wayland session
	void rootServerInWaylandSession()
	{
		const auto server = LinuxSessionEnvironment::forServer(hostileSessionEnvironment(),
															   LinuxSessionEnvironment::ServerUser::Root, SessionUid,
															   QStringLiteral("/root"), true);
		QCOMPARE(server.contains(QStringLiteral("QT_QPA_PLATFORM")), false);
		QCOMPARE(server.value(QStringLiteral("WAYLAND_DISPLAY")), QStringLiteral("wayland-0"));
		QCOMPARE(server.value(QStringLiteral("XDG_RUNTIME_DIR")), QStringLiteral("/run/user/1000"));
		QCOMPARE(server.value(QStringLiteral("HOME")), QStringLiteral("/root"));

		auto session = hostileSessionEnvironment();
		session.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/home/student/runtime"));
		session.insert(QStringLiteral("WAYLAND_DISPLAY"), QStringLiteral("/home/student/socket"));
		const auto checked = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
																SessionUid, QStringLiteral("/root"), true);
		QCOMPARE(checked.contains(QStringLiteral("XDG_RUNTIME_DIR")), false);
		QCOMPARE(checked.contains(QStringLiteral("WAYLAND_DISPLAY")), false);
	}

	void rootServerIgnoresInjectedStash()
	{
		// the stash variables can't be injected from the session
		auto injected = hostileSessionEnvironment();
		injected.insert(LinuxSessionEnvironment::stashedKeysVariable(), QStringLiteral("HOME"));
		injected.insert(LinuxSessionEnvironment::stashPrefix() + QStringLiteral("HOME"), QStringLiteral("/evil"));
		const auto injectedServer = LinuxSessionEnvironment::forServer(injected, LinuxSessionEnvironment::ServerUser::Root,
																	   SessionUid, QStringLiteral("/root"));
		QCOMPARE(LinuxSessionEnvironment::sessionEnvironment(injectedServer).value(QStringLiteral("HOME")),
				 QStringLiteral("/home/student"));
	}

	void sessionUserServerGetsNoToolkitPlugin()
	{
		const auto session = hostileSessionEnvironment();
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::SessionUser,
															   SessionUid, QStringLiteral("/root"));
		QCOMPARE(server.value(QStringLiteral("QT_QPA_PLATFORMTHEME")), QStringLiteral("generic"));
		// Qt 5.15/6.2 derive a platform theme from the desktop variables, too (Fable F2)
		for (const auto& key : {"QT_STYLE_OVERRIDE", "GTK_THEME", "GTK_MODULES", "GDK_BACKEND", "XDG_CURRENT_DESKTOP",
								"DESKTOP_SESSION", "KDE_FULL_SESSION"})
		{
			QVERIFY2(server.contains(QLatin1String(key)) == false, key);
		}
		// everything else stays (Wayland server, portal)
		QCOMPARE(server.value(QStringLiteral("HOME")), QStringLiteral("/home/student"));
		QCOMPARE(server.value(QStringLiteral("XDG_CONFIG_HOME")), QStringLiteral("/home/student/evil"));
		QCOMPARE(server.value(QStringLiteral("WAYLAND_DISPLAY")), QStringLiteral("wayland-0"));
		QCOMPARE(LinuxSessionEnvironment::sessionEnvironment(server).value(QStringLiteral("XDG_CURRENT_DESKTOP")),
				 QStringLiteral("GNOME"));
	}

	// programs started as the session user get the session environment again
	void sessionEnvironmentRestored_data()
	{
		QTest::addColumn<bool>("root");
		QTest::newRow("root server") << true;
		QTest::newRow("session user server") << false;
	}

	void sessionEnvironmentRestored()
	{
		QFETCH(bool, root);

		const auto session = hostileSessionEnvironment();
		auto server = LinuxSessionEnvironment::forServer(
			session, root ? LinuxSessionEnvironment::ServerUser::Root : LinuxSessionEnvironment::ServerUser::SessionUser,
			SessionUid, QStringLiteral("/root"));
		// set by the server or its workers later
		server.insert(QStringLiteral("VEYON_LOG_LEVEL"), QStringLiteral("debug"));

		const auto restored = LinuxSessionEnvironment::sessionEnvironment(server);
		auto expected = session;
		expected.insert(QStringLiteral("VEYON_LOG_LEVEL"), QStringLiteral("debug"));
		auto restoredKeys = restored.keys();
		auto expectedKeys = expected.keys();
		restoredKeys.sort();
		expectedKeys.sort();
		QCOMPARE(restoredKeys, expectedKeys);
		for (const auto& key : std::as_const(expectedKeys))
		{
			QCOMPARE(restored.value(key), expected.value(key));
		}

		// an environment without stash is returned as it is
		QCOMPARE(LinuxSessionEnvironment::sessionEnvironment(session).keys().size(), session.keys().size());
	}

	// a variable the session doesn't set is removed again
	void fixedVariableNotInSessionRemoved()
	{
		auto session = hostileSessionEnvironment();
		session.remove(QStringLiteral("QT_QPA_PLATFORMTHEME"));
		session.remove(QStringLiteral("QT_QPA_PLATFORM"));
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
															   SessionUid, QStringLiteral("/root"));
		const auto restored = LinuxSessionEnvironment::sessionEnvironment(server);
		QVERIFY(restored.contains(QStringLiteral("QT_QPA_PLATFORMTHEME")) == false);
		QVERIFY(restored.contains(QStringLiteral("QT_QPA_PLATFORM")) == false);
	}
};


QTEST_GUILESS_MAIN(LinuxSessionEnvironmentTest)
#include "LinuxSessionEnvironmentTest.moc"
