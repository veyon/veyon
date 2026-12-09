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
		environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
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
		return environment;
	}

private Q_SLOTS:
	void rootServerGetsFixedEnvironment()
	{
		const auto session = hostileSessionEnvironment();
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
															   SessionUid, QStringLiteral("/root"));

		QCOMPARE(server.value(QStringLiteral("HOME")), QStringLiteral("/root"));
		QCOMPARE(server.value(QStringLiteral("QT_QPA_PLATFORM")), QStringLiteral("xcb"));
		QCOMPARE(server.value(QStringLiteral("QT_QPA_PLATFORMTHEME")), QStringLiteral("generic"));

		for (const auto& key : {"QT_STYLE_OVERRIDE", "GTK_THEME", "GDK_BACKEND", "XDG_CURRENT_DESKTOP", "DESKTOP_SESSION",
								"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS", "PULSE_SERVER",
								"SSH_AUTH_SOCK", "SHELL", "_LXSESSION_PID"})
		{
			QVERIFY2(server.contains(QLatin1String(key)) == false, key);
		}

		for (const auto& key : {"PATH", "USER", "LOGNAME", "DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS", "XDG_SESSION_ID",
								"XDG_SESSION_TYPE", "XDG_RUNTIME_DIR", "LANG", "LC_TIME", "QT_SCALE_FACTOR", "VEYON_SESSION_PATH"})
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

	void rootServerChecksValues()
	{
		auto session = hostileSessionEnvironment();
		session.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/home/student/runtime"));
		session.insert(QStringLiteral("QT_SCALE_FACTOR"), QStringLiteral("1;evil"));
		const auto server = LinuxSessionEnvironment::forServer(session, LinuxSessionEnvironment::ServerUser::Root,
															   SessionUid, QStringLiteral("/root"));
		QVERIFY(server.contains(QStringLiteral("XDG_RUNTIME_DIR")) == false);
		QVERIFY(server.contains(QStringLiteral("QT_SCALE_FACTOR")) == false);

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
		QVERIFY(server.contains(QStringLiteral("QT_STYLE_OVERRIDE")) == false);
		QVERIFY(server.contains(QStringLiteral("GTK_THEME")) == false);
		// everything else stays (Wayland server, portal)
		QCOMPARE(server.value(QStringLiteral("HOME")), QStringLiteral("/home/student"));
		QCOMPARE(server.value(QStringLiteral("XDG_CURRENT_DESKTOP")), QStringLiteral("GNOME"));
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
