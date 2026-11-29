// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "FileCollectWorker.h"
#include "FileTransferPlugin.h"
#include "RemoteFileBrowser.h"
#include "VeyonCore.h"

#include <memory>


class RemoteFileBrowserTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_home.isValid());
		qputenv("HOME", m_home.path().toUtf8());
		qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral(".config")).toUtf8());

		m_core = std::make_unique<VeyonCore>(QCoreApplication::instance(), VeyonCore::Component::CLI,
											 QStringLiteral("RemoteFileBrowserTest"));
	}

	void cleanupTestCase()
	{
		m_core.reset();
	}

	void resolveBrowsePath()
	{
		const auto fakeHome = m_home.filePath(QStringLiteral("student"));

		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QString(), fakeHome), QDir::cleanPath(fakeHome));
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QStringLiteral("~"), fakeHome), QDir::cleanPath(fakeHome));
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QStringLiteral("~/Documents/sub"), fakeHome),
				 QDir::cleanPath(fakeHome + QStringLiteral("/Documents/sub")));
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QStringLiteral("Downloads"), fakeHome),
				 QDir::cleanPath(fakeHome + QStringLiteral("/Downloads")));
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(RemoteFileBrowser::drivesRootToken(), fakeHome),
				 RemoteFileBrowser::drivesRootToken());
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QStringLiteral("bad\npath"), fakeHome), QString());
		QCOMPARE(RemoteFileBrowser::resolveBrowsePath(QStringLiteral("bad\x01path"), fakeHome), QString());
	}

	void joinRemotePath()
	{
		QCOMPARE(RemoteFileBrowser::joinRemotePath(QStringLiteral("/home/student"), QStringLiteral("notes.txt")),
				 QStringLiteral("/home/student/notes.txt"));
		QCOMPARE(RemoteFileBrowser::joinRemotePath(QStringLiteral("/home/student/"), QStringLiteral("sub")),
				 QStringLiteral("/home/student/sub"));
		QCOMPARE(RemoteFileBrowser::joinRemotePath(QStringLiteral("/"), QStringLiteral("etc")),
				 QStringLiteral("/etc"));
		QCOMPARE(RemoteFileBrowser::joinRemotePath(RemoteFileBrowser::drivesRootToken(), QStringLiteral("C:")),
				 QString());
		QCOMPARE(RemoteFileBrowser::joinRemotePath(QString(), QStringLiteral("notes.txt")), QString());
	}

	void listDirectoryAndHiddenToggle()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		const QString rootPath = tempDir.path();
		QDir rootDir(rootPath);
		QVERIFY(rootDir.mkdir(QStringLiteral("zeta_dir")));
		QVERIFY(rootDir.mkdir(QStringLiteral("alpha_dir")));

		{
			QFile f(rootDir.filePath(QStringLiteral("beta.txt")));
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write("hello");
		}
		{
			QFile hidden(rootDir.filePath(QStringLiteral(".secret")));
			QVERIFY(hidden.open(QIODevice::WriteOnly));
			hidden.write("hidden");
		}

		QString resolvedPath;
		QString parentPath;
		QList<RemoteFileEntry> entries;
		QString errorMessage;

		QVERIFY(RemoteFileBrowser::listDirectory(rootPath, false, resolvedPath, parentPath, entries, errorMessage));
		QVERIFY(errorMessage.isEmpty());
		QCOMPARE(resolvedPath, QDir::toNativeSeparators(QDir::cleanPath(rootPath)));
		QCOMPARE(parentPath, QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(rootPath).path())));

		// Directories should be sorted first alphabetically, then files, excluding hidden items.
		QCOMPARE(entries.size(), 3);
		QCOMPARE(entries.at(0).name, QStringLiteral("alpha_dir"));
		QCOMPARE(entries.at(0).isDir, true);
		QCOMPARE(entries.at(1).name, QStringLiteral("zeta_dir"));
		QCOMPARE(entries.at(1).isDir, true);
		QCOMPARE(entries.at(2).name, QStringLiteral("beta.txt"));
		QCOMPARE(entries.at(2).isDir, false);
		QCOMPARE(entries.at(2).size, qint64(5));

		QVERIFY(RemoteFileBrowser::listDirectory(rootPath, true, resolvedPath, parentPath, entries, errorMessage));
		bool foundHidden = false;
		for (const auto& entry : entries)
		{
			if (entry.name == QStringLiteral(".secret"))
			{
				foundHidden = true;
				break;
			}
		}
		QVERIFY(foundHidden);

		QVERIFY(RemoteFileBrowser::listDirectory(rootDir.filePath(QStringLiteral("missing_dir")), false,
												 resolvedPath, parentPath, entries, errorMessage) == false);
		QVERIFY(errorMessage.isEmpty() == false);
	}

	void serializeAndDeserializeManyEntries()
	{
		QList<RemoteFileEntry> original;
		original.reserve(1505);

		const auto timestamp = QDateTime::fromString(QStringLiteral("2026-05-01T12:34:56Z"), Qt::ISODate);
		for (int i = 0; i < 1505; ++i)
		{
			RemoteFileEntry entry;
			entry.name = QStringLiteral("entry_%1").arg(i, 4, 10, QLatin1Char('0'));
			entry.isDir = (i % 5 == 0);
			entry.size = entry.isDir ? 0 : static_cast<qint64>(i * 17);
			entry.modified = timestamp;
			original.append(entry);
		}

		const QByteArray payload = RemoteFileBrowser::serializeEntries(original);
		QVERIFY(payload.isEmpty() == false);

		QList<RemoteFileEntry> decoded;
		QVERIFY(RemoteFileBrowser::deserializeEntries(payload, decoded));
		QCOMPARE(decoded.size(), original.size());
		QCOMPARE(decoded.first(), original.first());
		QCOMPARE(decoded.last(), original.last());
	}

	void explicitFilesSelectionInWorker()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		QDir dir(tempDir.path());
		QVERIFY(dir.mkdir(QStringLiteral("subdir")));
		for (const auto& name : QStringList{QStringLiteral("report.pdf"), QStringLiteral("notes.txt"), QStringLiteral("unused.log")})
		{
			QFile file(dir.filePath(name));
			QVERIFY(file.open(QIODevice::WriteOnly));
			file.write("data");
		}

		QTemporaryDir outsideDir;
		QVERIFY(outsideDir.isValid());
		const QString outsideName = QStringLiteral("outside.txt");
		{
			QFile outsideFile(QDir(outsideDir.path()).filePath(outsideName));
			QVERIFY(outsideFile.open(QIODevice::WriteOnly));
			outsideFile.write("outside");
		}

		FileTransferPlugin plugin;
		const QStringList requested = {
			QStringLiteral("notes.txt"),
			QStringLiteral("../") + QFileInfo(outsideDir.path()).fileName() + QLatin1Char('/') + outsideName,
			QStringLiteral("subdir"),
			QStringLiteral("does_not_exist.txt"),
			QStringLiteral("report.pdf"),
		};

		FileCollectWorker worker(&plugin, tempDir.path(), QStringLiteral("*"), false, requested);
		const QStringList expected = {QStringLiteral("notes.txt"), QStringLiteral("report.pdf")};
		QCOMPARE(worker.files(), expected);
	}

	void pluginRegistersBrowseFilesFeature()
	{
		FileTransferPlugin plugin;
		const Feature::Uid browseUid(QStringLiteral("6573024f-ed00-4b37-be89-9e760726be43"));
		QCOMPARE(plugin.featureList().size(), 3);

		bool found = false;
		for (const auto& feature : plugin.featureList())
		{
			if (feature.uid() == browseUid)
			{
				found = true;
				QCOMPARE(feature.name(), QStringLiteral("BrowseFiles"));
				break;
			}
		}
		QVERIFY(found);
	}

private:
	QTemporaryDir m_home;
	std::unique_ptr<VeyonCore> m_core;
};

QTEST_GUILESS_MAIN(RemoteFileBrowserTest)

#include "RemoteFileBrowserTest.moc"
