// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// LinuxUserAccounts::setUserEnvironment(): HOME, USER, LOGNAME and SHELL of the server environment
// are taken from the password database instead of the merged session environment

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include "LinuxUserAccounts.h"

#include <grp.h>
#include <pwd.h>
#include <unistd.h>

class LinuxUserAccountsTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void userAndGroupEntries()
	{
		const auto pwEntry = getpwuid(getuid());
		QVERIFY(pwEntry != nullptr);
		const QByteArray userName(pwEntry->pw_name);
		const QByteArray homeDirectory(pwEntry->pw_dir);
		const auto groupId = pwEntry->pw_gid;

		const auto byId = LinuxUserAccounts::userEntry(getuid());
		QVERIFY(byId.has_value());
		QCOMPARE(byId->name, userName);
		QCOMPARE(byId->userId, getuid());
		QCOMPARE(byId->groupId, groupId);
		QCOMPARE(byId->homeDirectory, homeDirectory);

		const auto byName = LinuxUserAccounts::userEntry(userName);
		QVERIFY(byName.has_value());
		QCOMPARE(byName->userId, getuid());
		QCOMPARE(LinuxUserAccounts::userIdFromName(QString::fromUtf8(userName)), getuid());
		QCOMPARE(LinuxUserAccounts::userGroupIdFromName(QString::fromUtf8(userName)), groupId);

		QVERIFY(LinuxUserAccounts::userEntry(QByteArrayLiteral("no-such-user-veyon-test")).has_value() == false);
		QCOMPARE(LinuxUserAccounts::userIdFromName(QStringLiteral("no-such-user-veyon-test")), LinuxUserAccounts::InvalidUserId);
		QVERIFY(LinuxUserAccounts::groupEntry(QByteArrayLiteral("no-such-group-veyon-test")).has_value() == false);

		// not every environment has a group database entry for the primary group
		if (const auto grEntry = getgrgid(groupId))
		{
			const QByteArray groupName(grEntry->gr_name);
			const auto groupById = LinuxUserAccounts::groupEntry(groupId);
			QVERIFY(groupById.has_value());
			QCOMPARE(groupById->name, groupName);
			const auto groupByName = LinuxUserAccounts::groupEntry(groupName);
			QVERIFY(groupByName.has_value());
			QCOMPARE(groupByName->groupId, groupId);
		}
	}

	// entries that do not fit into the first buffer (a group with many members) are read with a
	// larger one
	void lookupBufferGrows()
	{
		const auto pwEntry = getpwuid(getuid());
		QVERIFY(pwEntry != nullptr);
		const QByteArray userName(pwEntry->pw_name);
		const auto groupId = pwEntry->pw_gid;
		const auto hasGroup = getgrgid(groupId) != nullptr;

		LinuxUserAccounts::setInitialLookupBufferSize(1);
		const auto resetBufferSize = qScopeGuard([]() { LinuxUserAccounts::setInitialLookupBufferSize(0); });

		const auto byId = LinuxUserAccounts::userEntry(getuid());
		QVERIFY(byId.has_value());
		QCOMPARE(byId->name, userName);
		QVERIFY(LinuxUserAccounts::userEntry(userName).has_value());

		auto lookupFailed = true;
		QCOMPARE(LinuxUserAccounts::groupEntry(groupId, &lookupFailed).has_value(), hasGroup);
		QCOMPARE(lookupFailed, false);

		// no such group is not a failed lookup
		lookupFailed = true;
		QVERIFY(LinuxUserAccounts::groupEntry(QByteArrayLiteral("no-such-group-veyon-test"), &lookupFailed).has_value() == false);
		QCOMPARE(lookupFailed, false);
	}

	void setUserEnvironment()
	{
		const auto pwEntry = getpwuid(getuid());
		QVERIFY(pwEntry != nullptr);

		const auto home = QDir::cleanPath(QString::fromUtf8(pwEntry->pw_dir));
		const auto userName = QString::fromUtf8(pwEntry->pw_name);

		QProcessEnvironment environment;
		environment.insert(QStringLiteral("HOME"), QStringLiteral("/"));
		environment.insert(QStringLiteral("USER"), QStringLiteral("root-helper"));
		environment.insert(QStringLiteral("LOGNAME"), QStringLiteral("root-helper"));
		environment.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("//.config"));
		environment.insert(QStringLiteral("XDG_CACHE_HOME"), home + QStringLiteral("/../other/.cache"));
		environment.insert(QStringLiteral("XDG_DATA_HOME"), home + QStringLiteral("/.local/share"));
		environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/run/user/1000"));

		QVERIFY(LinuxUserAccounts::setUserEnvironment(environment, getuid()));

		QCOMPARE(environment.value(QStringLiteral("HOME")), home);
		QCOMPARE(environment.value(QStringLiteral("USER")), userName);
		QCOMPARE(environment.value(QStringLiteral("LOGNAME")), userName);
		QCOMPARE(environment.contains(QStringLiteral("XDG_DATA_HOME")), home != QLatin1String("/"));

		if (home != QLatin1String("/"))
		{
			QVERIFY(environment.contains(QStringLiteral("XDG_CONFIG_HOME")) == false);
			QVERIFY(environment.contains(QStringLiteral("XDG_CACHE_HOME")) == false);
			QCOMPARE(environment.value(QStringLiteral("XDG_DATA_HOME")), home + QStringLiteral("/.local/share"));
		}

		// directories outside the home directory are kept if owned by the user
		QTemporaryDir userDirectory;
		QVERIFY(userDirectory.isValid());
		QVERIFY(QFileInfo(userDirectory.path()).ownerId() == getuid());

		// the home directory may also be reached through a symlink
		QTemporaryDir linkDirectory;
		QVERIFY(linkDirectory.isValid());
		const auto homeLink = linkDirectory.filePath(QStringLiteral("home"));
		QVERIFY(QFile::link(home, homeLink));

		environment.insert(QStringLiteral("XDG_CACHE_HOME"), userDirectory.path());
		environment.insert(QStringLiteral("XDG_STATE_HOME"), homeLink);
		environment.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral(".config"));

		QVERIFY(LinuxUserAccounts::setUserEnvironment(environment, getuid()));

		QCOMPARE(environment.value(QStringLiteral("XDG_CACHE_HOME")), userDirectory.path());
		QCOMPARE(environment.value(QStringLiteral("XDG_STATE_HOME")), homeLink);
		QVERIFY(environment.contains(QStringLiteral("XDG_CONFIG_HOME")) == false);

		// other variables are left untouched
		QCOMPARE(environment.value(QStringLiteral("XDG_RUNTIME_DIR")), QStringLiteral("/run/user/1000"));
	}

	void setUserEnvironmentInvalidUser()
	{
		QProcessEnvironment environment;
		environment.insert(QStringLiteral("HOME"), QStringLiteral("/"));

		QVERIFY(LinuxUserAccounts::setUserEnvironment(environment, LinuxUserAccounts::InvalidUserId - 1) == false);
		QCOMPARE(environment.value(QStringLiteral("HOME")), QStringLiteral("/"));
	}
};

QTEST_GUILESS_MAIN(LinuxUserAccountsTest)
#include "LinuxUserAccountsTest.moc"
