// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// FileCollect: grouping values used as file name prefix or subdirectory, handling of output files
// opened via openFileSafely(), files that could not be collected

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "FileCollectController.h"
#include "FileCollection.h"
#include "VeyonCore.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif


class FileCollectTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_home.isValid());
		qputenv("HOME", m_home.path().toUtf8());
		qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral(".config")).toUtf8());

		m_core = std::make_unique<VeyonCore>(QCoreApplication::instance(), VeyonCore::Component::CLI,
											 QStringLiteral("FileCollectTest"), VeyonCore::minimalInitialization());
	}

	void cleanupTestCase()
	{
		m_core.reset();
	}

	void safeGroupingValue_data()
	{
		QTest::addColumn<QString>("value");
		QTest::addColumn<QString>("expected");

		QTest::newRow("plain") << QStringLiteral("Jane Doe") << QStringLiteral("Jane Doe");
		QTest::newRow("backslash") << QStringLiteral("a\\b") << QStringLiteral("a_b");
		QTest::newRow("domain-backslash") << QStringLiteral("SCHOOL\\jdoe") << QStringLiteral("SCHOOL_jdoe");
		QTest::newRow("slash") << QStringLiteral("a/b") << QStringLiteral("a_b");
		QTest::newRow("reserved-characters") << QStringLiteral("a<b>c:d\"e|f?g*h") << QStringLiteral("a_b_c_d_e_f_g_h");
		QTest::newRow("control-character") << QStringLiteral("a\tb") << QStringLiteral("a_b");
		QTest::newRow("trailing-dot-space") << QStringLiteral("name. ") << QStringLiteral("name");
		QTest::newRow("parent") << QStringLiteral("..") << QStringLiteral("_");
		QTest::newRow("empty") << QString{} << QStringLiteral("_");
		// reported by the computer: never a hidden directory (security review S2)
		QTest::newRow("hidden-ssh") << QStringLiteral(".ssh") << QStringLiteral("_.ssh");
		QTest::newRow("hidden-config") << QStringLiteral(".config") << QStringLiteral("_.config");
		QTest::newRow("domain-hidden") << QStringLiteral("SCHOOL\\.ssh") << QStringLiteral("SCHOOL_.ssh");
	}

	void safeGroupingValue()
	{
		QFETCH(QString, value);
		QFETCH(QString, expected);

		QCOMPARE(FileCollectController::safeGroupingValue(value), expected);
	}

	void failedFilesAreRecordedByIndex()
	{
		FileCollection collection;
		collection.files = QStringList{QStringLiteral("a.txt"), QStringLiteral("Task 1: draft.odt"), QStringLiteral("c.txt")};

		collection.processedFilesCount = 1;
		collection.markCurrentFileFailed(QStringLiteral("not supported"));
		collection.processedFilesCount = 3;

		QVERIFY(collection.isFailedFile(0) == false);
		QVERIFY(collection.isFailedFile(1));
		QVERIFY(collection.isFailedFile(2) == false);
		QCOMPARE(collection.failedFiles.size(), 1);
		QCOMPARE(collection.failedFiles.value(1), QStringLiteral("not supported"));
		// a failed file is processed, so the collection still completes
		QCOMPARE(collection.progress(), 100);
	}

	void failedFilesAreBoundedByFileCount()
	{
		FileCollection collection;
		collection.files = QStringList{QStringLiteral("a.txt"), QStringLiteral("b.txt")};

		// a misbehaving computer keeps answering with invalid transfers after the last file
		for (int i = 0; i < 10; ++i)
		{
			collection.markCurrentFileFailed(QStringLiteral("invalid"));
			collection.processedFilesCount += 1;
		}

		QCOMPARE(collection.failedFiles.size(), 2);
		QVERIFY(collection.isFailedFile(0));
		QVERIFY(collection.isFailedFile(1));
		QVERIFY(collection.isFailedFile(2) == false);
	}

	void cancelDiscardsAndMarksFileInTransfer()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto filePath = dir.filePath(QStringLiteral("partial.txt"));

		FileCollection collection;
		collection.files = QStringList{QStringLiteral("a.txt"), QStringLiteral("partial.txt"), QStringLiteral("c.txt")};
		collection.processedFilesCount = 1;
		collection.state = FileCollection::State::FileTransferRunning;
		QVERIFY(openOutputFile(collection, filePath));
		QCOMPARE(collection.currentOutputFile->write("partial"), 7);

		collection.cancel(QStringLiteral("cancelled"));

		QCOMPARE(collection.state, FileCollection::State::Cancelled);
		QVERIFY(collection.isEnded());
		QVERIFY(collection.currentOutputFile == nullptr);
		QVERIFY(collection.currentOutputFilePath.isEmpty());
		// a late chunk of the old transfer no longer matches the transfer ID
		QVERIFY(collection.currentTransferId.isNull());
		QVERIFY(QFile::exists(filePath) == false);
		QCOMPARE(collection.failedFiles.size(), 1);
		QCOMPARE(collection.failedFiles.value(1), QStringLiteral("cancelled"));
		QCOMPARE(collection.processedFilesCount, 1);
		// the file after the one in transfer was not collected either, without an own entry
		QVERIFY(collection.isNotCollectedFile(0) == false);
		QVERIFY(collection.isNotCollectedFile(1));
		QVERIFY(collection.isNotCollectedFile(2));
		QVERIFY(collection.isFailedFile(2) == false);
		QCOMPARE(collection.notCollectedReason(2), QStringLiteral("cancelled"));
		QCOMPARE(collection.notCollectedFilesCount(), 2);
		QCOMPARE(collection.progress(), 33);
	}

	void cancelWithoutFileInTransferMarksNothing()
	{
		FileCollection collection;
		collection.files = QStringList{QStringLiteral("a.txt"), QStringLiteral("b.txt")};
		collection.processedFilesCount = 1;
		collection.state = FileCollection::State::ReadyForNextFileTransfer;

		collection.cancel(QStringLiteral("cancelled"));

		QCOMPARE(collection.state, FileCollection::State::Cancelled);
		QVERIFY(collection.failedFiles.isEmpty());
		QVERIFY(collection.isNotCollectedFile(0) == false);
		QVERIFY(collection.isNotCollectedFile(1));
		QCOMPARE(collection.notCollectedFilesCount(), 1);
		QCOMPARE(collection.progress(), 50);
	}

	void cancelBeforeFileListIsNotCompleted()
	{
		// a computer that never answered the init request
		FileCollection collection;
		collection.state = FileCollection::State::Initializing;

		collection.cancel(QStringLiteral("cancelled"));

		QCOMPARE(collection.state, FileCollection::State::Cancelled);
		QVERIFY(collection.isCancelled());
		QCOMPARE(collection.cancelReason, QStringLiteral("cancelled"));
		QCOMPARE(collection.progress(), 0);
		QCOMPARE(collection.notCollectedFilesCount(), 0);

		// unlike a finished collection without files
		FileCollection emptyCollection;
		emptyCollection.state = FileCollection::State::Finished;
		QVERIFY(emptyCollection.isEnded());
		QVERIFY(emptyCollection.isCancelled() == false);
		QCOMPARE(emptyCollection.progress(), 100);
	}

	void cancelAfterLastFileCountsOnlyFailedFiles()
	{
		FileCollection collection;
		collection.files = QStringList{QStringLiteral("a.txt"), QStringLiteral("b.txt")};
		collection.processedFilesCount = 1;
		collection.markCurrentFileFailed(QStringLiteral("not supported"));
		collection.processedFilesCount = 2;
		collection.state = FileCollection::State::ReadyForNextFileTransfer;

		collection.cancel(QStringLiteral("cancelled"));

		QCOMPARE(collection.notCollectedFilesCount(), 1);
		QVERIFY(collection.isNotCollectedFile(0) == false);
		QCOMPARE(collection.notCollectedReason(1), QStringLiteral("not supported"));
		QVERIFY(collection.isNotCollectedFile(2) == false);
		QCOMPARE(collection.progress(), 100);
	}

	void discardRemovesFileOpenedSafely()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto filePath = dir.filePath(QStringLiteral("partial.txt"));

		FileCollection collection;
		QVERIFY(openOutputFile(collection, filePath));
		QCOMPARE(collection.currentOutputFile->write("partial"), 7);
		QVERIFY(QFile::exists(filePath));

		collection.discardCurrentOutputFile();

		QVERIFY(collection.currentOutputFile == nullptr);
		QVERIFY(collection.currentOutputFilePath.isEmpty());
		QCOMPARE(collection.currentFileSize, 0);
		QVERIFY(collection.currentTransferId.isNull());
		QVERIFY(QFile::exists(filePath) == false);
	}

	void closeKeepsFile()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto filePath = dir.filePath(QStringLiteral("complete.txt"));

		FileCollection collection;
		QVERIFY(openOutputFile(collection, filePath));
		QCOMPARE(collection.currentOutputFile->write("complete"), 8);

		collection.closeCurrentOutputFile();

		QVERIFY(collection.currentOutputFile == nullptr);
		QVERIFY(collection.currentOutputFilePath.isEmpty());
		QFile file(filePath);
		QVERIFY(file.open(QFile::ReadOnly));
		QCOMPARE(file.readAll(), QByteArray("complete"));
	}

	void discardWithoutOpenedFileRemovesNothing()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto filePath = dir.filePath(QStringLiteral("existing.txt"));
		QFile existingFile(filePath);
		QVERIFY(existingFile.open(QFile::WriteOnly));
		existingFile.close();

		// e.g. openFileSafely() refused the file: the path is not recorded, so the file is not removed
		FileCollection collection;
		collection.currentOutputFile = new QFile(filePath);
		collection.discardCurrentOutputFile();

		QVERIFY(collection.currentOutputFile == nullptr);
		QVERIFY(QFile::exists(filePath));
	}

	// security review S2: names chosen by the computer never reach hidden files or directories
	void withoutHiddenComponents_data()
	{
		QTest::addColumn<QString>("path");
		QTest::addColumn<QString>("expected");

		QTest::newRow("plain") << QStringLiteral("dir/file.txt") << QStringLiteral("dir/file.txt");
		QTest::newRow("hidden-file") << QStringLiteral(".bashrc") << QStringLiteral("_.bashrc");
		QTest::newRow("hidden-directory") << QStringLiteral(".config/autostart/x.desktop")
										  << QStringLiteral("_.config/autostart/x.desktop");
		QTest::newRow("nested") << QStringLiteral("a/.ssh/authorized_keys") << QStringLiteral("a/_.ssh/authorized_keys");
		QTest::newRow("inner-dot") << QStringLiteral("a.b/c.d") << QStringLiteral("a.b/c.d");
		// Paths::safeJoin() treats a backslash as a separator (Fable F3)
		QTest::newRow("backslash") << QStringLiteral("proj\\.envrc") << QStringLiteral("proj/_.envrc");
		QTest::newRow("backslash-nested") << QStringLiteral("sub\\.git\\hooks\\x") << QStringLiteral("sub/_.git/hooks/x");
	}

	void withoutHiddenComponents()
	{
		QFETCH(QString, path);
		QFETCH(QString, expected);

		QCOMPARE(FileCollectController::withoutHiddenComponents(path), expected);
	}

	void hiddenDirectoryRefused()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto base = dir.path();
		QVERIFY(QDir(base).mkpath(QStringLiteral("visible/sub")));
		QVERIFY(QDir(base).mkpath(QStringLiteral(".hidden/sub")));
#ifdef Q_OS_WIN
		// hidden by attribute on Windows (e.g. AppData)
		QVERIFY(SetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(base + QStringLiteral("/.hidden")).utf16()),
								   FILE_ATTRIBUTE_HIDDEN));
		QVERIFY(QDir(base).mkpath(QStringLiteral("AppData/Roaming")));
		QVERIFY(SetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(base + QStringLiteral("/AppData")).utf16()),
								   FILE_ATTRIBUTE_HIDDEN));
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/AppData/Roaming/Microsoft")), true);
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/appdata/roaming")), true);
#endif

		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base), false);
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/visible/sub")), false);
		// created by the collection
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/visible/new/dir")), false);
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/.hidden")), true);
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/.hidden/sub/new")), true);

		// an existing file is no directory to write into
		QFile file(base + QStringLiteral("/file"));
		QVERIFY(file.open(QFile::WriteOnly));
		file.close();
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/file/sub")), true);

#ifndef Q_OS_WIN
		// a destination reached through a link is compared canonically (Fable F6)
		const auto linkedBase = dir.filePath(QStringLiteral("linked-base"));
		QVERIFY(QFile::link(base + QStringLiteral("/visible"), linkedBase));
		QCOMPARE(FileCollectController::hasHiddenDirectory(QDir(linkedBase).canonicalPath(),
														   QDir(linkedBase).canonicalPath() + QStringLiteral("/sub/new")),
				 false);

		QVERIFY(QFile::link(base + QStringLiteral("/.hidden"), base + QStringLiteral("/link")));
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/link/sub")), true);
		QVERIFY(QFile::link(base + QStringLiteral("/missing"), base + QStringLiteral("/dangling")));
		QCOMPARE(FileCollectController::hasHiddenDirectory(base, base + QStringLiteral("/dangling")), true);
#endif
	}

	void existingFileNotReplaced()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto filePath = dir.filePath(QStringLiteral("report.tar.gz"));
		QCOMPARE(FileCollectController::unusedFilePath(filePath), filePath);

		QFile existingFile(filePath);
		QVERIFY(existingFile.open(QFile::WriteOnly));
		existingFile.write("teacher");
		existingFile.close();

		const auto second = FileCollectController::unusedFilePath(filePath);
		QCOMPARE(second, dir.filePath(QStringLiteral("report (2).tar.gz")));
		QFile secondFile(second);
		QVERIFY(secondFile.open(QFile::WriteOnly));
		secondFile.close();
		QCOMPARE(FileCollectController::unusedFilePath(filePath), dir.filePath(QStringLiteral("report (3).tar.gz")));

		const auto noSuffix = dir.filePath(QStringLiteral(".profile"));
		QFile noSuffixFile(noSuffix);
		QVERIFY(noSuffixFile.open(QFile::WriteOnly));
		noSuffixFile.close();
		QCOMPARE(FileCollectController::unusedFilePath(noSuffix), dir.filePath(QStringLiteral(".profile (2)")));

		// exclusive creation: an existing file is neither opened nor truncated
		QFile again(filePath);
		QCOMPARE(VeyonCore::platform().filesystemFunctions().openFileSafely(&again, QFile::WriteOnly | QFile::NewOnly,
																			QFile::ReadOwner | QFile::WriteOwner),
				 false);
		QFile check(filePath);
		QVERIFY(check.open(QFile::ReadOnly));
		QCOMPARE(check.readAll(), QByteArray("teacher"));

		QFile fresh(dir.filePath(QStringLiteral("fresh.txt")));
		QVERIFY(VeyonCore::platform().filesystemFunctions().openFileSafely(&fresh, QFile::WriteOnly | QFile::NewOnly,
																		   QFile::ReadOwner | QFile::WriteOwner));
		fresh.close();
	}

private:
	static bool openOutputFile(FileCollection& collection, const QString& filePath)
	{
		collection.currentOutputFile = new QFile(filePath);
		if (VeyonCore::platform().filesystemFunctions().openFileSafely(
				collection.currentOutputFile, QFile::WriteOnly | QFile::Truncate,
				QFile::ReadOwner | QFile::WriteOwner) == false)
		{
			return false;
		}
		collection.currentOutputFilePath = filePath;
		collection.currentTransferId = QUuid::createUuid();
		collection.currentFileSize = 100;
		return true;
	}

	QTemporaryDir m_home;
	std::unique_ptr<VeyonCore> m_core;
};



int main(int argc, char** argv)
{
	VeyonCore::setupApplicationParameters();
	QCoreApplication application(argc, argv);
	FileCollectTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "FileCollectTest.moc"
