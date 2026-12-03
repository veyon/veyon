// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "FeatureMessage.h"
#include "FeatureWorkerManager.h"
#include "FileCollectWorker.h"
#include "FileTransferPlugin.h"
#include "RemoteFileBrowser.h"
#include "RemoteFileBrowserController.h"
#include "RemoteFileViewerDialog.h"
#include "VeyonConfiguration.h"
#include "VeyonCore.h"
#include "VeyonServerInterface.h"

#include <memory>

namespace
{

bool roundtripFeatureMessage(const FeatureMessage& in, FeatureMessage& out)
{
	QBuffer buf;
	if (!buf.open(QIODevice::ReadWrite))
	{
		return false;
	}
	if (!in.sendPlain(&buf))
	{
		return false;
	}
	if (!buf.seek(0))
	{
		return false;
	}
	if (!out.isReadyForReceive(&buf))
	{
		return false;
	}
	return out.receive(&buf);
}

class MockServer : public VeyonServerInterface
{
	Q_OBJECT
public:
	explicit MockServer(QObject* parent = nullptr) :
		VeyonServerInterface(parent),
		m_workerManager(*this)
	{
	}

	FeatureWorkerManager& featureWorkerManager() override
	{
		return m_workerManager;
	}

	bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override
	{
		if (context.ioDevice() == nullptr)
		{
			return false;
		}
		sentReplies.append({context.ioDevice(), reply});
		return true;
	}

	int vncServerBasePort() const override
	{
		return 11100;
	}

	void setMinimumFramebufferUpdateInterval(const MessageContext&, int) override
	{
	}

	FeatureWorkerManager m_workerManager;
	QList<QPair<QIODevice*, FeatureMessage>> sentReplies;
};

} // namespace


class RemoteFileBrowserTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_home.isValid());
		qputenv("HOME", m_home.path().toUtf8());
		qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral(".config")).toUtf8());

		m_core = std::make_unique<VeyonCore>(QCoreApplication::instance(), VeyonCore::Component::Master,
											 QStringLiteral("RemoteFileBrowserTest"));

		QTcpServer probe;
		QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
		const int freePort = probe.serverPort();
		probe.close();
		VeyonCore::config().setFeatureWorkerManagerPort(freePort - VeyonCore::sessionId());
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

	void joinAndSplitRemotePath()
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

		QCOMPARE(RemoteFileBrowser::remoteFileName(QStringLiteral("/home/student/notes.txt")),
				 QStringLiteral("notes.txt"));
		QCOMPARE(RemoteFileBrowser::remoteParentDirectory(QStringLiteral("/home/student/notes.txt")),
				 QStringLiteral("/home/student"));
		QCOMPARE(RemoteFileBrowser::remoteFileName(QStringLiteral("C:\\Users\\student\\notes.txt")),
				 QStringLiteral("notes.txt"));
		QCOMPARE(RemoteFileBrowser::remoteParentDirectory(QStringLiteral("C:\\Users\\student\\notes.txt")),
				 QStringLiteral("C:/Users/student"));
		QCOMPARE(RemoteFileBrowser::remoteParentDirectory(QStringLiteral("C:\\notes.txt")),
				 QStringLiteral("C:/"));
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

	void rootsQueryAndRoundtrip()
	{
		QTemporaryDir fakeHome;
		QVERIFY(fakeHome.isValid());

		const auto roots = RemoteFileBrowser::queryRoots(fakeHome.path());
		QVERIFY(roots.isEmpty() == false);

		const auto serialized = RemoteFileBrowser::serializeRoots(roots);
		QList<RemoteRootEntry> decoded;
		QVERIFY(RemoteFileBrowser::deserializeRoots(serialized, decoded));
		QCOMPARE(decoded, roots);

		const QUuid sessionId = QUuid::createUuid();
		const Feature::Uid browseUid(QStringLiteral("6573024f-ed00-4b37-be89-9e760726be43"));
		FeatureMessage req(browseUid, FileTransferPlugin::FeatureCommand::QueryBrowseRoots);
		req.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);

		FeatureMessage rawReply;
		QVERIFY(FileTransferPlugin::processBrowseRequest(req, rawReply, fakeHome.path()));

		FeatureMessage decodedReply;
		QVERIFY(roundtripFeatureMessage(rawReply, decodedReply));
		QCOMPARE(decodedReply.argument(FileTransferPlugin::Argument::BrowserSessionId).toUuid(), sessionId);

		QList<RemoteRootEntry> protocolRoots;
		QVERIFY(RemoteFileBrowser::deserializeRoots(
			decodedReply.argument(FileTransferPlugin::Argument::BrowseRoots).toByteArray(), protocolRoots));
		QCOMPARE(protocolRoots, roots);
	}

	void paginatedDirectoryListingRoundtrip()
	{
		QTemporaryDir bigDir;
		QVERIFY(bigDir.isValid());

		constexpr int TotalFiles = 1105;
		for (int i = 0; i < TotalFiles; ++i)
		{
			QFile f(bigDir.filePath(QStringLiteral("file_%1.txt").arg(i, 4, 10, QLatin1Char('0'))));
			QVERIFY(f.open(QIODevice::WriteOnly));
		}

		const QUuid sessionId = QUuid::createUuid();
		const QUuid requestId = QUuid::createUuid();
		const Feature::Uid browseUid(QStringLiteral("6573024f-ed00-4b37-be89-9e760726be43"));

		QList<RemoteFileEntry> collected;
		int offset = 0;
		int pages = 0;
		bool isLastPage = false;

		do
		{
			FeatureMessage req(browseUid, FileTransferPlugin::FeatureCommand::BrowseDirectory);
			req.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
			req.addArgument(FileTransferPlugin::Argument::BrowserRequestId, requestId);
			req.addArgument(FileTransferPlugin::Argument::DirectoryPath, bigDir.path());
			req.addArgument(FileTransferPlugin::Argument::IncludeHidden, false);
			req.addArgument(FileTransferPlugin::Argument::BrowseOffset, offset);

			FeatureMessage rawReply;
			QVERIFY(FileTransferPlugin::processBrowseRequest(req, rawReply));

			FeatureMessage decodedReply;
			QVERIFY(roundtripFeatureMessage(rawReply, decodedReply));
			QVERIFY(decodedReply.argument(FileTransferPlugin::Argument::Success).toBool());
			QCOMPARE(decodedReply.argument(FileTransferPlugin::Argument::BrowserRequestId).toUuid(), requestId);
			QCOMPARE(decodedReply.argument(FileTransferPlugin::Argument::BrowseTotalCount).toInt(), TotalFiles);

			QList<RemoteFileEntry> pageEntries;
			QVERIFY(RemoteFileBrowser::deserializeEntries(
				decodedReply.argument(FileTransferPlugin::Argument::DirectoryEntries).toByteArray(), pageEntries));
			QVERIFY(pageEntries.isEmpty() == false);
			QVERIFY(pageEntries.size() <= RemoteFileBrowser::DefaultEntriesPerPage);

			collected.append(pageEntries);
			offset = collected.size();
			isLastPage = decodedReply.argument(FileTransferPlugin::Argument::BrowseIsLastPage).toBool();
			++pages;
		} while (isLastPage == false);

		QVERIFY(pages >= 3);
		QCOMPARE(collected.size(), TotalFiles);
		QCOMPARE(collected.first().name, QStringLiteral("file_0000.txt"));
		QCOMPARE(collected.last().name, QStringLiteral("file_1104.txt"));
	}

	void readFilePreviewAndTruncation()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		const QString samplePath = tempDir.filePath(QStringLiteral("sample.txt"));
		const QByteArray content("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ");
		{
			QFile f(samplePath);
			QVERIFY(f.open(QIODevice::WriteOnly));
			QCOMPARE(f.write(content), static_cast<qint64>(content.size()));
		}

		const Feature::Uid browseUid(QStringLiteral("6573024f-ed00-4b37-be89-9e760726be43"));
		const QUuid sessionId = QUuid::createUuid();

		// Full preview
		{
			FeatureMessage req(browseUid, FileTransferPlugin::FeatureCommand::BrowseFileContent);
			req.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
			req.addArgument(FileTransferPlugin::Argument::DirectoryPath, samplePath);
			req.addArgument(FileTransferPlugin::Argument::BrowseMaxBytes, qint64(1024));

			FeatureMessage rawReply;
			QVERIFY(FileTransferPlugin::processBrowseRequest(req, rawReply));
			FeatureMessage reply;
			QVERIFY(roundtripFeatureMessage(rawReply, reply));
			QVERIFY(reply.argument(FileTransferPlugin::Argument::Success).toBool());
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseFileData).toByteArray(), content);
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseFileSize).toLongLong(),
					 static_cast<qint64>(content.size()));
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseIsTruncated).toBool(), false);
		}

		// Truncated preview
		{
			FeatureMessage req(browseUid, FileTransferPlugin::FeatureCommand::BrowseFileContent);
			req.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
			req.addArgument(FileTransferPlugin::Argument::DirectoryPath, samplePath);
			req.addArgument(FileTransferPlugin::Argument::BrowseMaxBytes, qint64(10));

			FeatureMessage rawReply;
			QVERIFY(FileTransferPlugin::processBrowseRequest(req, rawReply));
			FeatureMessage reply;
			QVERIFY(roundtripFeatureMessage(rawReply, reply));
			QVERIFY(reply.argument(FileTransferPlugin::Argument::Success).toBool());
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseFileData).toByteArray(), content.left(10));
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseFileSize).toLongLong(),
					 static_cast<qint64>(content.size()));
			QCOMPARE(reply.argument(FileTransferPlugin::Argument::BrowseIsTruncated).toBool(), true);
		}

		// Directory / missing file rejection
		{
			QString resolvedPath;
			QByteArray data;
			qint64 totalSize = 0;
			bool truncated = false;
			QString errorMessage;
			QVERIFY(RemoteFileBrowser::readFilePreview(tempDir.path(), 1024, resolvedPath, data, totalSize, truncated, errorMessage) == false);
			QVERIFY(errorMessage.isEmpty() == false);

			QVERIFY(RemoteFileBrowser::readFilePreview(tempDir.filePath(QStringLiteral("missing.txt")), 1024,
													   resolvedPath, data, totalSize, truncated, errorMessage) == false);
			QVERIFY(errorMessage.isEmpty() == false);
		}
	}

	void deletePathSafetyAndBehavior()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		QString errorMessage;
		QVERIFY(RemoteFileBrowser::deletePath(QString(), errorMessage) == false);
		QVERIFY(RemoteFileBrowser::deletePath(QStringLiteral("."), errorMessage) == false);
		QVERIFY(RemoteFileBrowser::deletePath(QStringLiteral(".."), errorMessage) == false);
		QVERIFY(RemoteFileBrowser::deletePath(QStringLiteral("/"), errorMessage) == false);
		QVERIFY(RemoteFileBrowser::deletePath(RemoteFileBrowser::drivesRootToken(), errorMessage) == false);

		// Delete regular file
		const QString filePath = tempDir.filePath(QStringLiteral("deleteme.txt"));
		{
			QFile f(filePath);
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write("bye");
		}
		QVERIFY(RemoteFileBrowser::deletePath(filePath, errorMessage));
		QVERIFY(QFileInfo::exists(filePath) == false);

		// Delete directory recursively
		const QString dirPath = tempDir.filePath(QStringLiteral("subdir"));
		QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("subdir/nested")));
		{
			QFile f(dirPath + QStringLiteral("/nested/inner.txt"));
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write("inner");
		}
		QVERIFY(RemoteFileBrowser::deletePath(dirPath, errorMessage));
		QVERIFY(QFileInfo::exists(dirPath) == false);

		// Symlink removal must remove only the symlink, not its target
		const QString targetDir = tempDir.filePath(QStringLiteral("real_target"));
		QVERIFY(QDir(tempDir.path()).mkdir(QStringLiteral("real_target")));
		const QString targetFile = targetDir + QStringLiteral("/keep.txt");
		{
			QFile f(targetFile);
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write("keep");
		}
		const QString linkPath = tempDir.filePath(QStringLiteral("link_to_target"));
		QVERIFY(QFile::link(targetDir, linkPath));
		QVERIFY(RemoteFileBrowser::deletePath(linkPath, errorMessage));
		QVERIFY(QFileInfo(linkPath).isSymLink() == false);
		QVERIFY(QFileInfo::exists(targetFile));
	}

	void viewerDialogHelpers()
	{
		QVERIFY(RemoteFileViewerDialog::isTextData(QByteArrayLiteral("Hello\nWorld\tUTF-8")));
		QVERIFY(RemoteFileViewerDialog::isTextData(QByteArray("abc\0def", 7)) == false);

		const QString hex = RemoteFileViewerDialog::generateHexDump(QByteArray("ABC\x01", 4));
		QVERIFY(hex.contains(QStringLiteral("41 42 43 01")));
		QVERIFY(hex.contains(QStringLiteral("|ABC.|")));

		RemoteFileViewerDialog textViewer(QStringLiteral("notes.txt"),
										  QStringLiteral("/tmp/notes.txt"),
										  QByteArrayLiteral("Sample text"),
										  11, false);
		QVERIFY(textViewer.isImage() == false);

		QImage img(16, 16, QImage::Format_RGB32);
		img.fill(Qt::blue);
		QByteArray pngData;
		QBuffer pngBuf(&pngData);
		QVERIFY(pngBuf.open(QIODevice::WriteOnly));
		QVERIFY(img.save(&pngBuf, "PNG"));

		RemoteFileViewerDialog imgViewer(QStringLiteral("pic.png"),
										 QStringLiteral("/tmp/pic.png"),
										 pngData, pngData.size(), false);
		QVERIFY(imgViewer.isImage());
		QCOMPARE(imgViewer.scaleFactor(), 1.0);
	}

	void serverBrowserContextCleanup()
	{
		FileTransferPlugin plugin;
		MockServer server;

		const Feature::Uid browseUid(QStringLiteral("6573024f-ed00-4b37-be89-9e760726be43"));
		const QUuid sessionId = QUuid::createUuid();
		auto* device = new QBuffer(&server);

		// Invalid null sessionId must be rejected
		FeatureMessage badReq(browseUid, FileTransferPlugin::FeatureCommand::QueryBrowseRoots);
		badReq.addArgument(FileTransferPlugin::Argument::BrowserSessionId, QUuid());
		QVERIFY(plugin.handleFeatureMessage(server, MessageContext{device}, badReq) == false);

		// Valid session registration
		FeatureMessage req(browseUid, FileTransferPlugin::FeatureCommand::QueryBrowseRoots);
		req.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
		QVERIFY(plugin.handleFeatureMessage(server, MessageContext{device}, req));

		// Reply for registered session routes back to device
		FeatureMessage reply(browseUid, FileTransferPlugin::FeatureCommand::QueryBrowseRoots);
		reply.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
		QVERIFY(plugin.handleFeatureMessageFromWorker(server, reply));
		QCOMPARE(server.sentReplies.size(), 1);
		QCOMPARE(server.sentReplies.first().first, device);

		// Reply for unknown session returns false
		FeatureMessage unknownReply(browseUid, FileTransferPlugin::FeatureCommand::QueryBrowseRoots);
		unknownReply.addArgument(FileTransferPlugin::Argument::BrowserSessionId, QUuid::createUuid());
		QVERIFY(plugin.handleFeatureMessageFromWorker(server, unknownReply) == false);

		// Destroying client ioDevice cleans up tracked browser session
		delete device;
		QVERIFY(plugin.handleFeatureMessageFromWorker(server, reply) == false);

		// Explicit CloseFileBrowser on empty contexts stops safely
		FeatureMessage closeReq(browseUid, FileTransferPlugin::FeatureCommand::CloseFileBrowser);
		closeReq.addArgument(FileTransferPlugin::Argument::BrowserSessionId, sessionId);
		QVERIFY(plugin.handleFeatureMessage(server, MessageContext{nullptr}, closeReq));
	}

	void controllerPaginationAndReplies()
	{
		FileTransferPlugin plugin;
		RemoteFileBrowserController controller(&plugin);

		QSignalSpy rootsSpy(&controller, &RemoteFileBrowserController::rootsLoaded);
		QSignalSpy progressSpy(&controller, &RemoteFileBrowserController::browsingProgress);
		QSignalSpy loadedSpy(&controller, &RemoteFileBrowserController::directoryLoaded);
		QSignalSpy previewSpy(&controller, &RemoteFileBrowserController::filePreviewLoaded);
		QSignalSpy errorSpy(&controller, &RemoteFileBrowserController::errorOccurred);

		const QList<RemoteRootEntry> roots = {
			{QStringLiteral("Home"), QStringLiteral("/home/student"), QStringLiteral("special")},
		};
		controller.handleRootsReply({}, controller.sessionId(), RemoteFileBrowser::serializeRoots(roots));
		QCOMPARE(rootsSpy.count(), 1);
		QCOMPARE(controller.roots(), roots);

		// Multi-page reply accumulation
		const QList<RemoteFileEntry> page1 = {{QStringLiteral("dir1"), 0, true, {}}};
		const QList<RemoteFileEntry> page2 = {{QStringLiteral("file1.txt"), 42, false, {}}};
		controller.handleBrowseDirectoryReply({}, controller.sessionId(), {}, true,
												QStringLiteral("/home/student"), QStringLiteral("/home"),
												RemoteFileBrowser::serializeEntries(page1), 0, 2, false, {});
		QCOMPARE(progressSpy.count(), 1);
		QCOMPARE(loadedSpy.count(), 0);

		controller.handleBrowseDirectoryReply({}, controller.sessionId(), {}, true,
												QStringLiteral("/home/student"), QStringLiteral("/home"),
												RemoteFileBrowser::serializeEntries(page2), 1, 2, true, {});
		QCOMPARE(loadedSpy.count(), 1);
		QCOMPARE(controller.currentPath(), QStringLiteral("/home/student"));
		QCOMPARE(controller.parentPath(), QStringLiteral("/home"));
		QCOMPARE(controller.entries().size(), 2);

		// Preview reply signal
		controller.handleFilePreviewReply({}, controller.sessionId(), true,
										  QStringLiteral("/home/student/file1.txt"),
										  QByteArrayLiteral("abc"), 10, true, {});
		QCOMPARE(previewSpy.count(), 1);
		QCOMPARE(errorSpy.count(), 0);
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

QTEST_MAIN(RemoteFileBrowserTest)

#include "RemoteFileBrowserTest.moc"
