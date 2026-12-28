// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// FileCollect: grouping values used as file name prefix or subdirectory, handling of output files
// opened via openFileSafely(), files that could not be collected, file name patterns and the file list
// of the computer

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "FileCollectController.h"
#include "FileCollectWorker.h"
#include "FileCollection.h"
#include "FileTransferConfiguration.h"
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
		// Paths::safeJoin() treats a backslash as a separator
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
		// a destination reached through a link is compared canonically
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

	void fileNamePatterns_data()
	{
		QTest::addColumn<QString>("patterns");
		QTest::addColumn<QString>("fileName");
		QTest::addColumn<bool>("matches");

		const auto defaultExcludePatterns = FileTransferConfiguration(&VeyonCore::config()).filesToExcludeFromCollecting();
		QCOMPARE(defaultExcludePatterns, QStringLiteral("*.lnk;*.desktop"));

		// a pattern stands for the whole name
		QTest::newRow("default-desktop-in-name") << defaultExcludePatterns << QStringLiteral("Report Desktop Publishing.odt") << false;
		QTest::newRow("default-lnk-in-name") << defaultExcludePatterns << QStringLiteral("Wolkenlnks.txt") << false;
		QTest::newRow("default-suffix-in-name") << defaultExcludePatterns << QStringLiteral("notes.lnk.txt") << false;
		QTest::newRow("default-no-dot") << defaultExcludePatterns << QStringLiteral("my desktop") << false;
		QTest::newRow("default-lnk") << defaultExcludePatterns << QStringLiteral("Editor.lnk") << true;
		QTest::newRow("default-desktop") << defaultExcludePatterns << QStringLiteral("firefox.desktop") << true;
		QTest::newRow("default-upper-case") << defaultExcludePatterns << QStringLiteral("EDITOR.LNK") << true;
		QTest::newRow("default-suffix-only") << defaultExcludePatterns << QStringLiteral(".desktop") << true;

		QTest::newRow("suffix-longer") << QStringLiteral("*.doc") << QStringLiteral("essay.docx") << false;
		QTest::newRow("suffix") << QStringLiteral("*.doc") << QStringLiteral("essay.doc") << true;
		QTest::newRow("case") << QStringLiteral("*.DOC") << QStringLiteral("Essay.doc") << true;
		QTest::newRow("prefix") << QStringLiteral("essay*") << QStringLiteral("essay final.odt") << true;
		QTest::newRow("prefix-inside") << QStringLiteral("essay*") << QStringLiteral("my essay.odt") << false;
		QTest::newRow("inside") << QStringLiteral("*essay*") << QStringLiteral("my essay.odt") << true;
		QTest::newRow("no-wildcard") << QStringLiteral("thumbs.db") << QStringLiteral("Thumbs.db") << true;
		QTest::newRow("no-wildcard-part") << QStringLiteral("thumbs.db") << QStringLiteral("thumbs.db.bak") << false;
		QTest::newRow("one-character") << QStringLiteral("page?.txt") << QStringLiteral("page1.txt") << true;
		QTest::newRow("one-character-none") << QStringLiteral("page?.txt") << QStringLiteral("page.txt") << false;
		QTest::newRow("one-character-two") << QStringLiteral("page?.txt") << QStringLiteral("page10.txt") << false;

		// all files, whether their names contain a dot or not
		QTest::newRow("all-files-dot") << QStringLiteral("*.*") << QStringLiteral("essay.odt") << true;
		QTest::newRow("all-files-no-dot") << QStringLiteral("*.*") << QStringLiteral("README") << true;
		QTest::newRow("all-files-one-character") << QStringLiteral("*.*") << QStringLiteral("a") << true;
		QTest::newRow("all-files-hidden") << QStringLiteral("*.*") << QStringLiteral(".profile") << true;
		QTest::newRow("all-files-in-list") << QStringLiteral("*.pdf;*.*") << QStringLiteral("Makefile") << true;
		QTest::newRow("star") << QStringLiteral("*") << QStringLiteral("Makefile") << true;
		QTest::newRow("dot-required") << QStringLiteral("*.?*") << QStringLiteral("Makefile") << false;
		QTest::newRow("name-dot-star") << QStringLiteral("essay.*") << QStringLiteral("essay") << false;

		// characters outside the Basic Multilingual Plane (two code units)
		QTest::newRow("non-bmp-literal") << QString::fromUtf8("\xf0\x9f\x98\x80.txt") << QString::fromUtf8("\xf0\x9f\x98\x80.txt") << true;
		QTest::newRow("non-bmp-inside") << QString::fromUtf8("*\xf0\x9f\x98\x80*") << QString::fromUtf8("my \xf0\x9f\x98\x80 essay.odt") << true;
		QTest::newRow("non-bmp-other") << QString::fromUtf8("*\xf0\x9f\x98\x80*") << QString::fromUtf8("my \xf0\x9f\x98\x81 essay.odt") << false;
		QTest::newRow("non-bmp-one-character") << QStringLiteral("smile?.txt") << QString::fromUtf8("smile\xf0\x9f\x98\x80.txt") << true;
		QTest::newRow("non-bmp-cjk") << QString::fromUtf8("\xf0\xa0\x80\x80*") << QString::fromUtf8("\xf0\xa0\x80\x80 notes.txt") << true;

		// everything else is literal
		QTest::newRow("dot") << QStringLiteral("*.txt") << QStringLiteral("readme_txt") << false;
		QTest::newRow("parentheses") << QStringLiteral("essay(1).*") << QStringLiteral("essay(1).odt") << true;
		QTest::newRow("parentheses-other") << QStringLiteral("essay(1).*") << QStringLiteral("essay1.odt") << false;
		QTest::newRow("brackets") << QStringLiteral("*[1].odt") << QStringLiteral("essay[1].odt") << true;
		QTest::newRow("brackets-other") << QStringLiteral("*[1].odt") << QStringLiteral("essay1.odt") << false;
		QTest::newRow("plus") << QStringLiteral("c++*") << QStringLiteral("c++ notes.txt") << true;
		QTest::newRow("dollar") << QStringLiteral("~$*") << QStringLiteral("~$essay.docx") << true;
		QTest::newRow("dollar-other") << QStringLiteral("~$*") << QStringLiteral("essay~.docx") << false;
		QTest::newRow("backslash") << QStringLiteral("\\d*") << QStringLiteral("1.txt") << false;

		// lists
		QTest::newRow("list-semicolon") << QStringLiteral("*.odt;*.docx") << QStringLiteral("a.docx") << true;
		QTest::newRow("list-comma-space") << QStringLiteral("*.odt, *.docx") << QStringLiteral("a.docx") << true;
		QTest::newRow("list-none") << QStringLiteral("*.odt;*.docx") << QStringLiteral("a.pdf") << false;
		QTest::newRow("empty") << QString{} << QStringLiteral("a.pdf") << false;
		QTest::newRow("separators-only") << QStringLiteral(" ;, ") << QStringLiteral("a.pdf") << false;
	}

	void fileNamePatterns()
	{
		QFETCH(QString, patterns);
		QFETCH(QString, fileName);
		QFETCH(bool, matches);

		const auto regularExpressions = FileCollectWorker::fileNamePatterns(patterns);
		// every pattern of these lists is usable
		QCOMPARE(regularExpressions.size(), QString(patterns).replace(u';', u' ').replace(u',', u' ').split(u' ', Qt::SkipEmptyParts).size());
		for (const auto& regularExpression : regularExpressions)
		{
			QVERIFY2(regularExpression.isValid(), qPrintable(regularExpression.pattern()));
		}
		QCOMPARE(FileCollectWorker::matchesAnyPattern(fileName, regularExpressions), matches);
	}

	void filterFilesByPattern()
	{
		const QStringList files{QStringLiteral("/home/user/essay.odt"), QStringLiteral("/home/user/notes.txt"),
								QStringLiteral("/home/user/sub/README")};

		// no selection: all files
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, {}), files);
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, QStringLiteral(" ; ")), files);
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, QStringLiteral("*.*")), files);

		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, QStringLiteral("*.odt")), QStringList{files.at(0)});
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, QStringLiteral("*.pdf")), QStringList{});

		// a pattern that can't be used (half of a surrogate pair) selects nothing, also on its own
		const QString unusable = QStringLiteral("*") + QChar(0xd83d) + QStringLiteral("*");
		QVERIFY(FileCollectWorker::fileNamePatterns(unusable).isEmpty());
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, unusable), QStringList{});
		QCOMPARE(FileCollectWorker::filterFilesByPattern(files, unusable + QStringLiteral(";*.txt")), QStringList{files.at(1)});
	}

	void listFilesExcludesByWholeName()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QStringList names{QStringLiteral("Report Desktop Publishing.odt"), QStringLiteral("Editor.lnk"),
								QStringLiteral("firefox.desktop"), QStringLiteral("essay.odt")};
		for (const auto& name : names)
		{
			QFile file(dir.filePath(name));
			QVERIFY(file.open(QFile::WriteOnly));
		}
		QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("sub")));
		QFile nested(dir.filePath(QStringLiteral("sub/nested.odt")));
		QVERIFY(nested.open(QFile::WriteOnly));
		nested.close();

		const auto excludePatterns = FileCollectWorker::fileNamePatterns(QStringLiteral("*.lnk;*.desktop"));
		const auto native = [&dir](const QString& name) {
			return QDir::toNativeSeparators(QDir(dir.path()).absoluteFilePath(name));
		};

		auto files = FileCollectWorker::listFiles(dir.path(), excludePatterns, false);
		files.sort();
		QCOMPARE(files, QStringList({native(QStringLiteral("Report Desktop Publishing.odt")), native(QStringLiteral("essay.odt"))}));

		files = FileCollectWorker::listFiles(dir.path(), excludePatterns, true);
		files.sort();
		QCOMPARE(files, QStringList({native(QStringLiteral("Report Desktop Publishing.odt")), native(QStringLiteral("essay.odt")), native(QStringLiteral("sub/nested.odt"))}));
	}

	// links to directories listed before (e.g. to the source directory itself) are not followed again
	void listFilesFollowsNoLinkCycles()
	{
#ifdef Q_OS_WIN
		QSKIP("needs symbolic links to directories");
#else
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		QFile file(dir.filePath(QStringLiteral("essay.odt")));
		QVERIFY(file.open(QFile::WriteOnly));
		file.close();
		QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("sub")));
		QFile nested(dir.filePath(QStringLiteral("sub/nested.odt")));
		QVERIFY(nested.open(QFile::WriteOnly));
		nested.close();

		// without the check the list doubles with every link and level
		for (int i = 0; i < 4; ++i)
		{
			QVERIFY(QFile::link(dir.path(), dir.filePath(QStringLiteral("self%1").arg(i))));
			QVERIFY(QFile::link(dir.path(), dir.filePath(QStringLiteral("sub/up%1").arg(i))));
		}
		QVERIFY(QFile::link(dir.filePath(QStringLiteral("sub")), dir.filePath(QStringLiteral("zz-sub-again"))));

		const auto files = FileCollectWorker::listFiles(dir.path(), {}, true);
		QCOMPARE(files.size(), 2);
		QCOMPARE(QSet<QString>(files.cbegin(), files.cend()).size(), 2);
#endif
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
