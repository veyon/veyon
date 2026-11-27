// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "Filesystem.h"
#include "OsXFilesystemFunctions.h"
#include "VeyonCore.h"

#include <array>
#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

QString runTool(const QString& program, const QStringList& arguments)
{
	QProcess process;
	process.start(program, arguments);
	process.waitForFinished(10000);
	return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
}

QString statFormat(const QString& format, const QString& path)
{
	return runTool(QStringLiteral("/usr/bin/stat"), {QStringLiteral("-f"), format, path});
}

QString octalMode(const QString& path)
{
	return statFormat(QStringLiteral("%Lp"), path);
}

}

class OsXFilesystemFunctionsTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		// QTemporaryDir below the canonical temporary directory
		QVERIFY(m_dir.isValid());
		m_path = QFileInfo(m_dir.path()).canonicalFilePath();
	}

	void paths()
	{
		OsXFilesystemFunctions fs;
		QCOMPARE(fs.globalAppDataPath(), QStringLiteral("/Library/Application Support/Veyon"));
		// root's temp/log location must not be world-writable (hard link attacks), see ensureRootOnlyDirectory()
		QCOMPARE(fs.globalTempPath(), QStringLiteral("/Library/Logs/Veyon"));
		QCOMPARE(statFormat(QStringLiteral("%Su %Lp"), QStringLiteral("/Library/Logs")), QStringLiteral("root 755"));

		const auto personal = fs.personalAppDataPath();
		QVERIFY(personal.startsWith(QDir::homePath()));
		QVERIFY(personal.endsWith(QStringLiteral("/Library/Application Support/Veyon")));

		// every component of the paths used for files must be free of symlinks
		for (const auto& path : {fs.personalAppDataPath(), fs.globalAppDataPath(), fs.globalTempPath()})
		{
			QCOMPARE(OsXFilesystemFunctions::canonicalPath(path), path);
		}

		// the raw Qt temp path is below the /var symlink, which was the cause for the missing log files
		qInfo() << "QDir::tempPath() =" << QDir::tempPath();
		qInfo() << "%TEMP% expands to" << VeyonCore::filesystem().expandPath(QStringLiteral("%TEMP%"));
		const auto expanded = VeyonCore::filesystem().expandPath(QStringLiteral("%TEMP%"));
		QCOMPARE(QFileInfo(expanded).canonicalFilePath(), expanded);
		QCOMPARE(VeyonCore::filesystem().expandPath(QStringLiteral("$GLOBALAPPDATA/keys")), QStringLiteral("/Library/Application Support/Veyon/keys"));
	}

	void canonicalPathKeepsMissingParts()
	{
		QCOMPARE(OsXFilesystemFunctions::canonicalPath(QStringLiteral("/tmp/does/not/exist")), QStringLiteral("/private/tmp/does/not/exist"));
		QCOMPARE(OsXFilesystemFunctions::canonicalPath(QStringLiteral("/var/does-not-exist")), QStringLiteral("/private/var/does-not-exist"));
	}

	void rootOnlyDirectory()
	{
		// the root branch of globalTempPath() cannot be run without root - the same code path is run with our uid
		const auto dir = m_path + QStringLiteral("/logs-ä");
		QVERIFY(OsXFilesystemFunctions::ensureRootOnlyDirectory(dir, getuid()));
		QCOMPARE(statFormat(QStringLiteral("%HT %u %Lp"), dir), QStringLiteral("Directory %1 755").arg(getuid()));

		// existing directory with unsafe permissions is fixed
		QVERIFY(QFile::setPermissions(dir, QFile::Permissions(0x7777)));
		QCOMPARE(octalMode(dir), QStringLiteral("777"));
		QVERIFY(OsXFilesystemFunctions::ensureRootOnlyDirectory(dir, getuid()));
		QCOMPARE(octalMode(dir), QStringLiteral("755"));

		// a symlink in place of the directory is refused and its target left alone
		const auto target = m_path + QStringLiteral("/logs-target");
		QVERIFY(QDir().mkdir(target));
		QVERIFY(QFile::setPermissions(target, QFile::Permissions(0x7777)));
		const auto link = m_path + QStringLiteral("/logs-link");
		QVERIFY(QFile::link(target, link));
		QVERIFY(OsXFilesystemFunctions::ensureRootOnlyDirectory(link, getuid()) == false);
		QCOMPARE(octalMode(target), QStringLiteral("777"));

		// a regular file is refused
		const auto file = m_path + QStringLiteral("/logs-file");
		QVERIFY(QFile(file).open(QFile::WriteOnly));
		QVERIFY(OsXFilesystemFunctions::ensureRootOnlyDirectory(file, getuid()) == false);

		// directory owned by somebody else cannot be taken over without root
		QVERIFY(OsXFilesystemFunctions::ensureRootOnlyDirectory(QStringLiteral("/Library/Logs"), getuid()) == false);
		QCOMPARE(statFormat(QStringLiteral("%Su %Lp"), QStringLiteral("/Library/Logs")), QStringLiteral("root 755"));
	}

	void ownerGroup()
	{
		OsXFilesystemFunctions fs;
		// non-ASCII file name
		const auto fileName = m_path + QStringLiteral("/Schlüssel-äöü-€.txt");
		QFile file(fileName);
		QVERIFY(file.open(QFile::WriteOnly));
		file.close();

		const auto primaryGroup = runTool(QStringLiteral("/usr/bin/id"), {QStringLiteral("-gn")});
		QCOMPARE(fs.fileOwnerGroup(fileName), primaryGroup);

		// any secondary group of the current process
		std::array<gid_t, NGROUPS_MAX> gids{};
		const auto count = getgroups(int(gids.size()), gids.data());
		QVERIFY(count > 0);
		QString otherGroup;
		for (int i = 0; i < count && otherGroup.isEmpty(); ++i)
		{
			const auto entry = getgrgid(gids[i]);
			if (gids[i] != getgid() && entry != nullptr)
			{
				otherGroup = QString::fromUtf8(entry->gr_name);
			}
		}
		if (otherGroup.isEmpty())
		{
			QSKIP("user is not member of a second group");
		}
		qInfo() << "secondary group:" << otherGroup;

		QVERIFY(fs.setFileOwnerGroup(fileName, otherGroup));
		QCOMPARE(fs.fileOwnerGroup(fileName), otherGroup);
		QCOMPARE(statFormat(QStringLiteral("%Sg"), fileName), otherGroup);
		// owner is unchanged
		QCOMPARE(statFormat(QStringLiteral("%u"), fileName), QString::number(getuid()));

		QVERIFY(fs.setFileOwnerGroup(fileName, primaryGroup));
		QCOMPARE(statFormat(QStringLiteral("%Sg"), fileName), primaryGroup);

		// a group we are not member of is refused by the kernel
		QVERIFY(runTool(QStringLiteral("/usr/bin/id"), {QStringLiteral("-Gn")}).split(QLatin1Char(' ')).contains(QStringLiteral("daemon")) == false);
		QVERIFY(fs.setFileOwnerGroup(fileName, QStringLiteral("daemon")) == false);
		QCOMPARE(statFormat(QStringLiteral("%Sg"), fileName), primaryGroup);

		QVERIFY(fs.setFileOwnerGroup(fileName, QStringLiteral("no-such-group-xyz")) == false);
		QVERIFY(fs.setFileOwnerGroup(m_path + QStringLiteral("/missing"), otherGroup) == false);

		// symlinks are not followed: neither the link nor its target change
		const auto link = m_path + QStringLiteral("/group-link");
		QVERIFY(QFile::link(fileName, link));
		QVERIFY(fs.setFileOwnerGroup(link, otherGroup) == false);
		QCOMPARE(statFormat(QStringLiteral("%Sg"), fileName), primaryGroup);
		QVERIFY(fs.setFileOwnerGroupPermissions(link, QFile::ReadGroup | QFile::WriteGroup) == false);

		// directories are refused (callers only pass key files)
		const auto dir = m_path + QStringLiteral("/group-dir");
		QVERIFY(QDir().mkdir(dir));
		QVERIFY(fs.setFileOwnerGroup(dir, otherGroup) == false);
		QCOMPARE(statFormat(QStringLiteral("%Sg"), dir), statFormat(QStringLiteral("%Sg"), m_path));
	}

	void ownerGroupPermissions()
	{
		OsXFilesystemFunctions fs;
		const auto setMode = [](const QString& fileName, mode_t mode) {
			return chmod(QFile::encodeName(fileName).constData(), mode) == 0;
		};

		// AuthKeysManager::setAccessGroup(): public key files are created 0444, private key files 0440,
		// afterwards ReadOwner|ReadGroup is requested - Linux ends at 0440 for both
		const auto publicKey = m_path + QStringLiteral("/public-äöü.pem");
		const auto privateKey = m_path + QStringLiteral("/private-äöü.pem");
		QVERIFY(QFile(publicKey).open(QFile::WriteOnly));
		QVERIFY(QFile(privateKey).open(QFile::WriteOnly));
		QVERIFY(setMode(publicKey, 0444));
		QVERIFY(setMode(privateKey, 0440));

		QVERIFY(fs.setFileOwnerGroupPermissions(publicKey, QFile::ReadOwner | QFile::ReadGroup));
		QCOMPARE(octalMode(publicKey), QStringLiteral("440"));
		QVERIFY(fs.setFileOwnerGroupPermissions(privateKey, QFile::ReadOwner | QFile::ReadGroup));
		QCOMPARE(octalMode(privateKey), QStringLiteral("440"));

		// group bits exactly as requested, owner bits kept, others cleared
		QVERIFY(fs.setFileOwnerGroupPermissions(privateKey, QFile::ReadGroup | QFile::WriteGroup));
		QCOMPARE(octalMode(privateKey), QStringLiteral("460"));
		QVERIFY(setMode(privateKey, 0647));
		QVERIFY(fs.setFileOwnerGroupPermissions(privateKey, QFile::ReadGroup));
		QCOMPARE(octalMode(privateKey), QStringLiteral("640"));
		QVERIFY(fs.setFileOwnerGroupPermissions(privateKey, {}));
		QCOMPARE(octalMode(privateKey), QStringLiteral("600"));

		QVERIFY(fs.setFileOwnerGroupPermissions(m_path + QStringLiteral("/missing"), QFile::ReadGroup) == false);
	}

	void openRegularFile()
	{
		OsXFilesystemFunctions fs;
		const auto fileName = m_path + QStringLiteral("/regular-ü.txt");
		{
			QFile file(fileName);
			QVERIFY(file.open(QFile::WriteOnly));
			file.write("hello");
		}

		QFile file(fileName);
		QVERIFY(fs.openFileSafely(&file, QFile::ReadOnly, {}));
		QCOMPARE(file.readAll(), QByteArray("hello"));
		file.close();

		// read-only open must not create files
		QFile missing(m_path + QStringLiteral("/missing.txt"));
		QVERIFY(fs.openFileSafely(&missing, QFile::ReadOnly, {}) == false);
		QVERIFY(QFileInfo::exists(missing.fileName()) == false);

		QVERIFY(fs.openFileSafely(nullptr, QFile::ReadOnly, {}) == false);
	}

	void symlinkIsRefused()
	{
		OsXFilesystemFunctions fs;
		const auto target = m_path + QStringLiteral("/link-target.txt");
		{
			QFile file(target);
			QVERIFY(file.open(QFile::WriteOnly));
			file.write("secret");
		}
		const auto link = m_path + QStringLiteral("/link.txt");
		QVERIFY(QFile::link(target, link));

		QFile linkFile(link);
		QVERIFY(fs.openFileSafely(&linkFile, QFile::ReadOnly, {}) == false);
		QVERIFY(fs.openFileSafely(&linkFile, QFile::WriteOnly | QFile::Truncate, QFile::ReadOwner | QFile::WriteOwner) == false);
		QCOMPARE(QFileInfo(target).size(), qint64(6));

		// dangling symlink must not be followed to create the target
		const auto danglingLink = m_path + QStringLiteral("/dangling.txt");
		QVERIFY(QFile::link(m_path + QStringLiteral("/never-created"), danglingLink));
		QFile danglingFile(danglingLink);
		QVERIFY(fs.openFileSafely(&danglingFile, QFile::WriteOnly, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(QFileInfo::exists(m_path + QStringLiteral("/never-created")) == false);
	}

	void hardLinkIsRefused()
	{
		// root-vs-user variant (user links a root-owned file into a directory root writes to) cannot be run
		// without root - the nlink check is the same for a hard link of one of our own files
		OsXFilesystemFunctions fs;
		const auto original = m_path + QStringLiteral("/hardlink-original.txt");
		{
			QFile file(original);
			QVERIFY(file.open(QFile::WriteOnly));
			file.write("secret");
		}
		QVERIFY(chmod(QFile::encodeName(original).constData(), 0644) == 0);
		const auto hardLink = m_path + QStringLiteral("/hardlink.log");
		QVERIFY(link(QFile::encodeName(original).constData(), QFile::encodeName(hardLink).constData()) == 0);
		QCOMPARE(statFormat(QStringLiteral("%l %u"), hardLink), QStringLiteral("2 %1").arg(getuid()));

		QFile file(hardLink);
		QVERIFY(fs.openFileSafely(&file, QFile::ReadOnly, {}) == false);
		QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly | QFile::Append, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly | QFile::Truncate, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(file.isOpen() == false);

		// neither truncated nor chmod'ed
		QCOMPARE(QFileInfo(original).size(), qint64(6));
		QCOMPARE(octalMode(original), QStringLiteral("644"));

		// once the second link is gone the file is accepted again
		QVERIFY(QFile::remove(original));
		QVERIFY(fs.openFileSafely(&file, QFile::ReadOnly, {}));
		QCOMPARE(file.readAll(), QByteArray("secret"));
	}

	void nonRegularFileIsRefused()
	{
		OsXFilesystemFunctions fs;
		const auto dir = m_path + QStringLiteral("/a-directory");
		QVERIFY(QDir().mkdir(dir));
		QFile dirFile(dir);
		QVERIFY(fs.openFileSafely(&dirFile, QFile::WriteOnly | QFile::Truncate, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(fs.openFileSafely(&dirFile, QFile::WriteOnly | QFile::Append, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(fs.openFileSafely(&dirFile, QFile::ReadOnly, {}) == false);
		QCOMPARE(statFormat(QStringLiteral("%HT %Lp"), dir), QStringLiteral("Directory 755"));

		// a FIFO without reader/writer is refused without blocking
		const auto fifo = m_path + QStringLiteral("/a-fifo");
		QVERIFY(mkfifo(QFile::encodeName(fifo).constData(), 0600) == 0);
		QFile fifoFile(fifo);
		QElapsedTimer timer;
		timer.start();
		QVERIFY(fs.openFileSafely(&fifoFile, QFile::ReadOnly, {}) == false);
		QVERIFY(fs.openFileSafely(&fifoFile, QFile::WriteOnly | QFile::Append, QFile::ReadOwner | QFile::WriteOwner) == false);
		QVERIFY(timer.elapsed() < 1000);

		QFile devNull(QStringLiteral("/dev/null"));
		QVERIFY(fs.openFileSafely(&devNull, QFile::WriteOnly | QFile::Append, QFile::ReadOwner | QFile::WriteOwner) == false);
	}

	void foreignFileIsRefused()
	{
		OsXFilesystemFunctions fs;
		QFile hosts(QStringLiteral("/etc/hosts"));
		QCOMPARE(statFormat(QStringLiteral("%u"), QStringLiteral("/private/etc/hosts")), QStringLiteral("0"));
		QVERIFY(fs.openFileSafely(&hosts, QFile::ReadOnly, {}) == false);
		QVERIFY(hosts.isOpen() == false);
	}

	void createWithExactPermissions()
	{
		OsXFilesystemFunctions fs;
		struct Case
		{
			QFile::Permissions permissions;
			const char* mode;
		};
		const std::array<Case, 4> cases{{{QFile::ReadOwner | QFile::WriteOwner, "600"},
										 {QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther, "664"},
										 {QFile::ReadOwner, "400"},
										 {QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther, "755"}}};

		int i = 0;
		for (const auto& c : cases)
		{
			const auto fileName = m_path + QStringLiteral("/mode%1-ä.txt").arg(i++);
			QFile file(fileName);
			// umask is 022 for most users, the result must still be exactly the requested mode
			QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly, c.permissions));
			file.close();
			QCOMPARE(octalMode(fileName), QString::fromLatin1(c.mode));
		}
	}

	void truncateAppendReadWrite()
	{
		OsXFilesystemFunctions fs;
		const auto fileName = m_path + QStringLiteral("/modes.txt");
		const auto permissions = QFile::ReadOwner | QFile::WriteOwner;

		{
			QFile file(fileName);
			QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly | QFile::Truncate, permissions));
			file.write("one");
		}
		{
			QFile file(fileName);
			QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly | QFile::Append, permissions));
			file.write("two");
		}
		QCOMPARE(QFile(fileName).size(), qint64(6));
		{
			QFile file(fileName);
			QVERIFY(fs.openFileSafely(&file, QFile::ReadWrite, permissions));
			QCOMPARE(file.readAll(), QByteArray("onetwo"));
			QVERIFY(file.seek(0));
			QCOMPARE(file.write("ONE"), qint64(3));
		}
		{
			QFile file(fileName);
			QVERIFY(fs.openFileSafely(&file, QFile::ReadOnly, {}));
			QCOMPARE(file.readAll(), QByteArray("ONEtwo"));
		}
		{
			QFile file(fileName);
			QVERIFY(fs.openFileSafely(&file, QFile::WriteOnly | QFile::Truncate, permissions));
		}
		QCOMPARE(QFile(fileName).size(), qint64(0));
	}

	void lockingProcess()
	{
		OsXFilesystemFunctions fs;
		const auto fileName = m_path + QStringLiteral("/locked-ü.txt");
		{
			QFile file(fileName);
			QVERIFY(file.open(QFile::WriteOnly));
		}

		// nobody has the file open
		QCOMPARE(fs.findFileLockingProcess(fileName), PlatformCoreFunctions::InvalidProcessId);
		QCOMPARE(fs.findFileLockingProcess(m_path + QStringLiteral("/missing")), PlatformCoreFunctions::InvalidProcessId);

		// a child process keeps the file open (through the symlinked path /tmp/... as well)
		QProcess child;
		child.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("exec 3< \"$0\"; exec /bin/sleep 30"), fileName});
		QVERIFY(child.waitForStarted());

		QElapsedTimer timer;
		timer.start();
		PlatformCoreFunctions::ProcessId found = PlatformCoreFunctions::InvalidProcessId;
		while (found == PlatformCoreFunctions::InvalidProcessId && timer.elapsed() < 5000)
		{
			found = fs.findFileLockingProcess(fileName);
			QTest::qWait(50);
		}
		QCOMPARE(found, PlatformCoreFunctions::ProcessId(child.processId()));

		// independent source: lsof lists the same process
		const auto lsofPids = runTool(QStringLiteral("/usr/sbin/lsof"), {QStringLiteral("-t"), fileName}).split(QLatin1Char('\n'));
		qInfo() << "lsof -t:" << lsofPids << "findFileLockingProcess:" << found;
		QVERIFY(lsofPids.contains(QString::number(found)));

		// our own open file is ignored
		QFile own(fileName);
		QVERIFY(own.open(QFile::ReadOnly));
		child.kill();
		child.waitForFinished();
		QCOMPARE(fs.findFileLockingProcess(fileName), PlatformCoreFunctions::InvalidProcessId);
	}

	// Only runs as root: VEYON_TEST_ROOT=1, VEYON_TEST_HARDLINK=<hard link to /private/etc/hosts created
	// by an unprivileged user>, VEYON_TEST_USERFILE=<regular file owned by an unprivileged user>
	void rootBranches()
	{
		if (geteuid() != 0 || qEnvironmentVariable("VEYON_TEST_ROOT") != QLatin1String("1"))
		{
			QSKIP("needs root and VEYON_TEST_ROOT=1");
		}

		OsXFilesystemFunctions fs;

		// the directory for root's temporary/log files is created root-only
		const auto tempPath = fs.globalTempPath();
		QCOMPARE(tempPath, QStringLiteral("/Library/Logs/Veyon"));
		QCOMPARE(statFormat(QStringLiteral("%u:%g %Lp %HT"), tempPath), QStringLiteral("0:0 755 Directory"));
		QCOMPARE(VeyonCore::filesystem().expandPath(QStringLiteral("%TEMP%")), tempPath);

		// a root-owned file which an unprivileged user hard-linked into their own directory is refused
		const auto hardLink = qEnvironmentVariable("VEYON_TEST_HARDLINK");
		const auto hostsPath = QStringLiteral("/private/etc/hosts");
		QCOMPARE(statFormat(QStringLiteral("%i"), hardLink), statFormat(QStringLiteral("%i"), hostsPath));
		QCOMPARE(statFormat(QStringLiteral("%u"), hardLink), QStringLiteral("0"));
		const auto before = statFormat(QStringLiteral("%z %m %Lp"), hostsPath);
		for (auto mode : {QFile::OpenMode(QFile::ReadOnly), QFile::OpenMode(QFile::WriteOnly | QFile::Append),
						  QFile::OpenMode(QFile::WriteOnly | QFile::Truncate)})
		{
			QFile file(hardLink);
			QVERIFY(fs.openFileSafely(&file, mode, QFile::ReadOwner | QFile::WriteOwner) == false);
			QVERIFY(file.isOpen() == false);
		}
		QCOMPARE(statFormat(QStringLiteral("%z %m %Lp"), hostsPath), before);

		// a file owned by another user is refused for root as well
		const auto userFilePath = qEnvironmentVariable("VEYON_TEST_USERFILE");
		QVERIFY(statFormat(QStringLiteral("%u"), userFilePath) != QStringLiteral("0"));
		QFile userFile(userFilePath);
		QVERIFY(fs.openFileSafely(&userFile, QFile::WriteOnly | QFile::Append, {}) == false);
		QCOMPARE(statFormat(QStringLiteral("%z"), userFilePath), QStringLiteral("5"));
	}

private:
	QTemporaryDir m_dir;
	QString m_path;
};

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("OsXFilesystemFunctionsTest"));
	OsXFilesystemFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXFilesystemFunctionsTest.moc"
