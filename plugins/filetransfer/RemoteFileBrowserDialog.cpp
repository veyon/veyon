// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStyle>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "FileTransferConfiguration.h"
#include "FileTransferPlugin.h"
#include "Filesystem.h"
#include "RemoteFileBrowser.h"
#include "RemoteFileBrowserController.h"
#include "RemoteFileBrowserDialog.h"
#include "RemoteFileViewerDialog.h"

namespace {

enum BrowserRole
{
	EntryNameRole = Qt::UserRole + 1,
	EntryIsDirRole,
	EntrySortSizeRole,
	EntrySortTimeRole,
};

enum BrowserColumn
{
	ColumnName = 0,
	ColumnSize = 1,
	ColumnType = 2,
	ColumnModified = 3,
	ColumnCount = 4,
};

class FileBrowserSortFilterProxyModel : public QSortFilterProxyModel
{
public:
	using QSortFilterProxyModel::QSortFilterProxyModel;

protected:
	bool lessThan(const QModelIndex& sourceLeft, const QModelIndex& sourceRight) const override
	{
		switch (sourceLeft.column())
		{
		case ColumnSize:
			return sourceLeft.data(EntrySortSizeRole).toLongLong() <
				sourceRight.data(EntrySortSizeRole).toLongLong();
		case ColumnModified:
			return sourceLeft.data(EntrySortTimeRole).toDateTime() <
				sourceRight.data(EntrySortTimeRole).toDateTime();
		default:
			return QSortFilterProxyModel::lessThan(sourceLeft, sourceRight);
		}
	}
};

}

RemoteFileBrowserDialog::RemoteFileBrowserDialog(FileTransferPlugin* plugin,
												 RemoteFileBrowserController* controller,
												 QWidget* parent) :
	QDialog(parent),
	m_plugin(plugin),
	m_controller(controller)
{
	setWindowTitle(tr("Browse client files"));
	setWindowIcon(QIcon(QStringLiteral(":/core/document-open.png")));

	auto mainLayout = new QVBoxLayout(this);

	// Computer selector row
	auto computerLayout = new QHBoxLayout();
	computerLayout->addWidget(new QLabel(tr("Computer:"), this));
	m_computerComboBox = new QComboBox(this);
	m_computerComboBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	computerLayout->addWidget(m_computerComboBox);
	mainLayout->addLayout(computerLayout);

	// Navigation toolbar
	auto navLayout = new QHBoxLayout();
	const auto darkSuffix = VeyonCore::useDarkMode() ? QStringLiteral("-dark") : QString();

	m_backButton = new QToolButton(this);
	m_backButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_ArrowBack));
	m_backButton->setToolTip(tr("Back"));
	navLayout->addWidget(m_backButton);

	m_forwardButton = new QToolButton(this);
	m_forwardButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_ArrowForward));
	m_forwardButton->setToolTip(tr("Forward"));
	navLayout->addWidget(m_forwardButton);

	m_upButton = new QToolButton(this);
	m_upButton->setIcon(QIcon(QStringLiteral(":/core/go-up%1.png").arg(darkSuffix)));
	m_upButton->setToolTip(tr("Parent directory"));
	navLayout->addWidget(m_upButton);

	m_homeButton = new QToolButton(this);
	m_homeButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirHomeIcon));
	m_homeButton->setToolTip(tr("User home directory"));
	navLayout->addWidget(m_homeButton);

	m_refreshButton = new QToolButton(this);
	m_refreshButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_BrowserReload));
	m_refreshButton->setToolTip(tr("Refresh"));
	navLayout->addWidget(m_refreshButton);

	m_pathEdit = new QLineEdit(this);
	m_pathEdit->setPlaceholderText(tr("Remote directory path (e.g. ~/Documents or C:\\Users)"));
	navLayout->addWidget(m_pathEdit, 1);

	m_goButton = new QPushButton(tr("Go"), this);
	navLayout->addWidget(m_goButton);

	m_filterEdit = new QLineEdit(this);
	m_filterEdit->setMaximumWidth(200);
	m_filterEdit->setPlaceholderText(tr("Filter..."));
	m_filterEdit->setClearButtonEnabled(true);
	navLayout->addWidget(m_filterEdit);

	m_showHiddenCheckBox = new QCheckBox(tr("Show hidden"), this);
	navLayout->addWidget(m_showHiddenCheckBox);

	mainLayout->addLayout(navLayout);

	// Central splitter: Quick access / drives sidebar + directory listing view
	auto splitter = new QSplitter(Qt::Horizontal, this);

	m_rootsTree = new QTreeWidget(splitter);
	m_rootsTree->setHeaderLabel(tr("Places & Drives"));
	m_rootsTree->setMinimumWidth(180);
	m_rootsTree->setMaximumWidth(280);
	splitter->addWidget(m_rootsTree);

	m_model = new QStandardItemModel(0, ColumnCount, this);
	m_model->setHorizontalHeaderLabels({tr("Name"), tr("Size"), tr("Type"), tr("Modified")});

	m_proxyModel = new FileBrowserSortFilterProxyModel(this);
	m_proxyModel->setSourceModel(m_model);
	m_proxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
	m_proxyModel->setFilterKeyColumn(ColumnName);

	m_treeView = new QTreeView(splitter);
	m_treeView->setModel(m_proxyModel);
	m_treeView->setRootIsDecorated(false);
	m_treeView->setAlternatingRowColors(true);
	m_treeView->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_treeView->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_treeView->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_treeView->setSortingEnabled(true);
	m_treeView->setContextMenuPolicy(Qt::CustomContextMenu);
	m_treeView->header()->setSectionResizeMode(ColumnName, QHeaderView::Stretch);
	m_treeView->header()->setSectionResizeMode(ColumnSize, QHeaderView::ResizeToContents);
	m_treeView->header()->setSectionResizeMode(ColumnType, QHeaderView::ResizeToContents);
	m_treeView->header()->setSectionResizeMode(ColumnModified, QHeaderView::ResizeToContents);
	splitter->addWidget(m_treeView);
	splitter->setStretchFactor(0, 0);
	splitter->setStretchFactor(1, 1);

	mainLayout->addWidget(splitter, 1);

	// Status & download progress row
	auto statusLayout = new QHBoxLayout();
	m_statusLabel = new QLabel(tr("Ready"), this);
	statusLayout->addWidget(m_statusLabel, 1);

	m_progressBar = new QProgressBar(this);
	m_progressBar->setMaximumWidth(240);
	m_progressBar->setVisible(false);
	statusLayout->addWidget(m_progressBar);

	m_cancelDownloadButton = new QPushButton(tr("Cancel download"), this);
	m_cancelDownloadButton->setVisible(false);
	statusLayout->addWidget(m_cancelDownloadButton);
	mainLayout->addLayout(statusLayout);

	// Action buttons row
	auto actionsLayout = new QHBoxLayout();

	m_previewButton = new QPushButton(tr("Preview"), this);
	m_previewButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_FileDialogContentsView));
	actionsLayout->addWidget(m_previewButton);

	m_downloadButton = new QPushButton(tr("Download selected..."), this);
	m_downloadButton->setIcon(QIcon(QStringLiteral(":/core/document-save%1.png").arg(darkSuffix)));
	actionsLayout->addWidget(m_downloadButton);

	m_uploadButton = new QPushButton(tr("Upload files here..."), this);
	m_uploadButton->setIcon(QIcon(QStringLiteral(":/filetransfer/distribute-files%1.png").arg(darkSuffix)));
	actionsLayout->addWidget(m_uploadButton);

	m_deleteButton = new QPushButton(tr("Delete..."), this);
	m_deleteButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_TrashIcon));
	actionsLayout->addWidget(m_deleteButton);

	actionsLayout->addStretch(1);

	m_closeButton = new QPushButton(tr("Close"), this);
	actionsLayout->addWidget(m_closeButton);
	mainLayout->addLayout(actionsLayout);

	populateComputerSelector();

	// Connections
	connect(m_computerComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
		if (idx >= 0 && idx < m_controller->interfaces().size())
		{
			m_controller->setActiveInterface(m_controller->interfaces().at(idx));
		}
	});
	connect(m_backButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::goBack);
	connect(m_forwardButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::goForward);
	connect(m_upButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::navigateUp);
	connect(m_homeButton, &QAbstractButton::clicked, this, [this]() { m_controller->browseDirectory({}); });
	connect(m_refreshButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::refresh);
	connect(m_goButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::navigateToEnteredPath);
	connect(m_pathEdit, &QLineEdit::returnPressed, this, &RemoteFileBrowserDialog::navigateToEnteredPath);
	connect(m_filterEdit, &QLineEdit::textChanged, m_proxyModel, &QSortFilterProxyModel::setFilterFixedString);
	connect(m_showHiddenCheckBox, &QCheckBox::toggled, m_controller, &RemoteFileBrowserController::setIncludeHidden);
	connect(m_rootsTree, &QTreeWidget::itemClicked, this, &RemoteFileBrowserDialog::onRootItemClicked);
	connect(m_treeView, &QAbstractItemView::activated, this, &RemoteFileBrowserDialog::onEntryActivated);
	connect(m_treeView, &QWidget::customContextMenuRequested, this, &RemoteFileBrowserDialog::onCustomContextMenuRequested);
	connect(m_treeView->selectionModel(), &QItemSelectionModel::selectionChanged,
			this, &RemoteFileBrowserDialog::updateActionButtons);
	connect(m_previewButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::previewSelectedFile);
	connect(m_downloadButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::downloadSelectedFiles);
	connect(m_uploadButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::uploadFilesToCurrentDirectory);
	connect(m_deleteButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::deleteSelectedEntry);
	connect(m_cancelDownloadButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::cancelDownload);
	connect(m_closeButton, &QAbstractButton::clicked, this, &QDialog::accept);

	connect(m_controller, &RemoteFileBrowserController::rootsLoaded, this, &RemoteFileBrowserDialog::updateRootsTree);

	connect(m_controller, &RemoteFileBrowserController::browsingStarted, this, [this]() {
		m_statusLabel->setText(tr("Loading directory..."));
	});

	connect(m_controller, &RemoteFileBrowserController::browsingProgress, this, [this](int loaded, int total) {
		m_statusLabel->setText(tr("Loading directory (%1 / %2 items)...").arg(loaded).arg(total));
	});

	connect(m_controller, &RemoteFileBrowserController::directoryLoaded, this, [this]() {
		updateEntriesModel();
		updateActionButtons();
	});

	connect(m_controller, &RemoteFileBrowserController::previewStarted, this, [this](const QString& filePath) {
		m_statusLabel->setText(tr("Loading preview for %1...").arg(RemoteFileBrowser::remoteFileName(filePath)));
	});

	connect(m_controller, &RemoteFileBrowserController::filePreviewLoaded, this,
			[this](const QString& filePath, const QByteArray& data, qint64 totalSize, bool isTruncated) {
		m_statusLabel->setText(tr("Preview loaded."));
		auto* viewer = new RemoteFileViewerDialog(RemoteFileBrowser::remoteFileName(filePath), filePath,
												  data, totalSize, isTruncated, this);
		viewer->setAttribute(Qt::WA_DeleteOnClose, true);
		viewer->setModal(true);
		connect(viewer, &RemoteFileViewerDialog::requestFullDownload, this, &RemoteFileBrowserDialog::downloadSingleFile);
		viewer->open();
	});

	connect(m_controller, &RemoteFileBrowserController::deleteFinished, this, [this](const QString& remotePath) {
		m_statusLabel->setText(tr("Deleted \"%1\".").arg(RemoteFileBrowser::remoteFileName(remotePath)));
	});

	connect(m_controller, &RemoteFileBrowserController::errorOccurred, this, [this](const QString& message) {
		m_statusLabel->setText(message);
		QMessageBox::warning(this, tr("Remote file browser"), message);
	});

	connect(m_controller, &RemoteFileBrowserController::downloadStarted, this, [this]() {
		m_progressBar->setValue(0);
		m_progressBar->setVisible(true);
		m_cancelDownloadButton->setVisible(true);
		m_statusLabel->setText(tr("Downloading selected files..."));
		updateActionButtons();
	});

	connect(m_controller, &RemoteFileBrowserController::downloadProgressChanged, this, [this](int progress) {
		m_progressBar->setValue(progress);
	});

	connect(m_controller, &RemoteFileBrowserController::downloadFinished, this, [this](int failedCount, bool cancelled) {
		m_progressBar->setVisible(false);
		m_cancelDownloadButton->setVisible(false);
		updateActionButtons();
		if (cancelled)
		{
			m_statusLabel->setText(tr("Download cancelled."));
		}
		else if (failedCount > 0)
		{
			m_statusLabel->setText(tr("Download finished with %1 failed file(s).").arg(failedCount));
		}
		else
		{
			m_statusLabel->setText(tr("Download completed."));
		}
	});

	const auto availableSize = screen()->availableSize();
	resize(availableSize * 3 / 4);
	move(availableSize.width() / 8, availableSize.height() / 8);

	updateActionButtons();
	m_controller->queryRoots();
	m_controller->browseDirectory({});
}



void RemoteFileBrowserDialog::closeEvent(QCloseEvent* event)
{
	if (m_controller->isDownloading())
	{
		m_controller->cancelDownload();
	}
	m_controller->closeSession();
	QDialog::closeEvent(event);
}



void RemoteFileBrowserDialog::populateComputerSelector()
{
	m_computerComboBox->clear();
	for (const auto& controlInterface : m_controller->interfaces())
	{
		const auto user = controlInterface->userFullName().isEmpty()
			? controlInterface->userLoginName()
			: controlInterface->userFullName();
		const auto label = user.isEmpty()
			? controlInterface->computerName()
			: QStringLiteral("%1 (%2)").arg(controlInterface->computerName(), user);
		m_computerComboBox->addItem(label);
	}
	m_computerComboBox->setEnabled(m_controller->interfaces().size() > 1);
}



void RemoteFileBrowserDialog::updateRootsTree()
{
	m_rootsTree->clear();

	auto quickAccessItem = new QTreeWidgetItem(m_rootsTree);
	quickAccessItem->setText(0, tr("Quick access"));
	quickAccessItem->setIcon(0, QApplication::style()->standardIcon(QStyle::SP_DirHomeIcon));

	auto drivesItem = new QTreeWidgetItem(m_rootsTree);
	drivesItem->setText(0, tr("Drives"));
	drivesItem->setIcon(0, QApplication::style()->standardIcon(QStyle::SP_DriveHDIcon));

	for (const auto& root : m_controller->roots())
	{
		if (root.type == QStringLiteral("special"))
		{
			auto item = new QTreeWidgetItem(quickAccessItem);
			item->setText(0, root.name);
			item->setData(0, Qt::UserRole, root.path);
			item->setIcon(0, QApplication::style()->standardIcon(QStyle::SP_DirIcon));
		}
		else
		{
			auto item = new QTreeWidgetItem(drivesItem);
			item->setText(0, root.name);
			item->setData(0, Qt::UserRole, root.path);
			item->setIcon(0, QApplication::style()->standardIcon(QStyle::SP_DriveHDIcon));
		}
	}

	quickAccessItem->setExpanded(true);
	drivesItem->setExpanded(true);
}



void RemoteFileBrowserDialog::updateEntriesModel()
{
	m_model->removeRows(0, m_model->rowCount());

	const auto currentPath = m_controller->currentPath();
	m_pathEdit->setText(currentPath == RemoteFileBrowser::drivesRootToken()
							? tr("Drives")
							: currentPath);
	m_backButton->setEnabled(m_controller->canGoBack());
	m_forwardButton->setEnabled(m_controller->canGoForward());
	m_upButton->setEnabled(m_controller->parentPath().isEmpty() == false);

	const auto dirIcon = QApplication::style()->standardIcon(QStyle::SP_DirIcon);
	const auto fileIcon = QApplication::style()->standardIcon(QStyle::SP_FileIcon);
	const QLocale locale;

	for (const auto& entry : m_controller->entries())
	{
		auto nameItem = new QStandardItem(entry.isDir ? dirIcon : fileIcon, entry.name);
		nameItem->setData(entry.name, EntryNameRole);
		nameItem->setData(entry.isDir, EntryIsDirRole);

		auto sizeItem = new QStandardItem(entry.isDir ? QString{} : locale.formattedDataSize(entry.size));
		sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		sizeItem->setData(entry.isDir ? qint64(-1) : entry.size, EntrySortSizeRole);

		auto typeItem = new QStandardItem(entry.isDir ? tr("Folder") : tr("File"));

		const auto localModified = entry.modified.isValid() ? entry.modified.toLocalTime() : QDateTime{};
		auto modifiedItem = new QStandardItem(localModified.isValid()
												  ? localModified.toString(QStringLiteral("yyyy-MM-dd HH:mm"))
												  : QString{});
		modifiedItem->setData(localModified, EntrySortTimeRole);

		m_model->appendRow({nameItem, sizeItem, typeItem, modifiedItem});
	}

	m_statusLabel->setText(tr("%1 item(s)").arg(m_controller->entries().size()));
}



void RemoteFileBrowserDialog::updateActionButtons()
{
	const bool busy = m_controller->isDownloading();
	const bool atDrivesRoot = m_controller->currentPath() == RemoteFileBrowser::drivesRootToken();
	const bool hasFiles = selectedFileNames().isEmpty() == false;
	const auto currentIdx = currentSourceIndex();
	const bool hasSelection = currentIdx.isValid();
	const bool currentIsFile = hasSelection && currentIdx.data(EntryIsDirRole).toBool() == false;

	m_computerComboBox->setEnabled(busy == false && m_controller->interfaces().size() > 1);
	m_backButton->setEnabled(m_controller->canGoBack());
	m_forwardButton->setEnabled(m_controller->canGoForward());
	m_previewButton->setEnabled(busy == false && atDrivesRoot == false && currentIsFile);
	m_downloadButton->setEnabled(busy == false && atDrivesRoot == false && hasFiles);
	m_uploadButton->setEnabled(busy == false && m_controller->activeInterface().isNull() == false &&
							   atDrivesRoot == false && m_controller->currentPath().isEmpty() == false);
	m_deleteButton->setEnabled(busy == false && atDrivesRoot == false && hasSelection);
}



void RemoteFileBrowserDialog::navigateToEnteredPath()
{
	const auto path = m_pathEdit->text().trimmed();
	if (path == tr("Drives"))
	{
		m_controller->browseDirectory(RemoteFileBrowser::drivesRootToken());
		return;
	}
	m_controller->browseDirectory(path);
}



void RemoteFileBrowserDialog::onRootItemClicked(QTreeWidgetItem* item, int)
{
	if (item == nullptr)
	{
		return;
	}

	const auto path = item->data(0, Qt::UserRole).toString();
	if (path.isEmpty() == false)
	{
		m_controller->browseDirectory(path);
	}
}



void RemoteFileBrowserDialog::onEntryActivated(const QModelIndex& proxyIndex)
{
	if (proxyIndex.isValid() == false)
	{
		return;
	}

	const auto sourceIndex = m_proxyModel->mapToSource(proxyIndex);
	const auto nameIndex = m_model->index(sourceIndex.row(), ColumnName);
	const bool isDir = nameIndex.data(EntryIsDirRole).toBool();
	const auto entryName = nameIndex.data(EntryNameRole).toString();

	if (entryName.isEmpty())
	{
		return;
	}

	if (isDir)
	{
		if (m_controller->currentPath() == RemoteFileBrowser::drivesRootToken())
		{
			m_controller->browseDirectory(entryName);
		}
		else
		{
			m_controller->browseDirectory(RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName));
		}
	}
	else if (m_controller->currentPath() != RemoteFileBrowser::drivesRootToken())
	{
		const auto fullPath = RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName);
		if (fullPath.isEmpty() == false)
		{
			m_controller->readFilePreview(fullPath);
		}
	}
}



void RemoteFileBrowserDialog::onCustomContextMenuRequested(const QPoint& pos)
{
	const auto proxyIndex = m_treeView->indexAt(pos);
	if (proxyIndex.isValid() == false)
	{
		return;
	}

	const auto sourceIndex = m_proxyModel->mapToSource(proxyIndex);
	const auto nameIndex = m_model->index(sourceIndex.row(), ColumnName);
	const bool isDir = nameIndex.data(EntryIsDirRole).toBool();
	const auto entryName = nameIndex.data(EntryNameRole).toString();
	if (entryName.isEmpty())
	{
		return;
	}

	const bool atDrivesRoot = m_controller->currentPath() == RemoteFileBrowser::drivesRootToken();
	QMenu menu(this);

	if (isDir)
	{
		menu.addAction(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon),
					   tr("Open folder"), this, [this, proxyIndex]() { onEntryActivated(proxyIndex); });
	}
	else if (atDrivesRoot == false)
	{
		menu.addAction(QApplication::style()->standardIcon(QStyle::SP_FileDialogContentsView),
					   tr("Preview"), this, &RemoteFileBrowserDialog::previewSelectedFile);
		menu.addAction(QApplication::style()->standardIcon(QStyle::SP_ArrowDown),
					   tr("Download selected..."), this, &RemoteFileBrowserDialog::downloadSelectedFiles);
	}

	if (atDrivesRoot == false)
	{
		menu.addSeparator();
		menu.addAction(tr("Copy path"), this, &RemoteFileBrowserDialog::copySelectedPath);
		menu.addSeparator();
		menu.addAction(QApplication::style()->standardIcon(QStyle::SP_TrashIcon),
					   tr("Delete..."), this, &RemoteFileBrowserDialog::deleteSelectedEntry);
	}

	menu.exec(m_treeView->viewport()->mapToGlobal(pos));
}



QModelIndex RemoteFileBrowserDialog::currentSourceIndex() const
{
	const auto rows = m_treeView->selectionModel()->selectedRows(ColumnName);
	if (rows.isEmpty())
	{
		return {};
	}
	return m_proxyModel->mapToSource(rows.first());
}



QStringList RemoteFileBrowserDialog::selectedFileNames() const
{
	QStringList result;
	const auto rows = m_treeView->selectionModel()->selectedRows(ColumnName);
	for (const auto& proxyIdx : rows)
	{
		const auto idx = m_proxyModel->mapToSource(proxyIdx);
		if (idx.data(EntryIsDirRole).toBool() == false)
		{
			const auto name = idx.data(EntryNameRole).toString();
			if (name.isEmpty() == false)
			{
				result.append(name);
			}
		}
	}
	return result;
}



void RemoteFileBrowserDialog::previewSelectedFile()
{
	const auto idx = currentSourceIndex();
	if (idx.isValid() == false || idx.data(EntryIsDirRole).toBool())
	{
		return;
	}

	const auto entryName = idx.data(EntryNameRole).toString();
	const auto fullPath = RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName);
	if (fullPath.isEmpty() == false)
	{
		m_controller->readFilePreview(fullPath);
	}
}



void RemoteFileBrowserDialog::downloadSelectedFiles()
{
	const auto files = selectedFileNames();
	if (files.isEmpty())
	{
		return;
	}

	const auto defaultDir = VeyonCore::filesystem().expandPath(
		m_plugin->configuration().collectedFilesDestinationDirectory());
	const auto localDir = QFileDialog::getExistingDirectory(this, tr("Select local download directory"), defaultDir);
	if (localDir.isEmpty())
	{
		return;
	}

	m_controller->downloadFiles(files, localDir);
}



void RemoteFileBrowserDialog::downloadSingleFile(const QString& remotePath)
{
	const auto fileName = RemoteFileBrowser::remoteFileName(remotePath);
	const auto sourceDir = RemoteFileBrowser::remoteParentDirectory(remotePath);
	if (fileName.isEmpty() || sourceDir.isEmpty())
	{
		return;
	}

	const auto defaultDir = VeyonCore::filesystem().expandPath(
		m_plugin->configuration().collectedFilesDestinationDirectory());
	const auto localDir = QFileDialog::getExistingDirectory(this, tr("Select local download directory"), defaultDir);
	if (localDir.isEmpty())
	{
		return;
	}

	m_controller->downloadFilesFromDirectory(sourceDir, {fileName}, localDir);
}



void RemoteFileBrowserDialog::uploadFilesToCurrentDirectory()
{
	if (m_controller->activeInterface().isNull() || m_controller->currentPath().isEmpty())
	{
		return;
	}

	const auto defaultSourceDir = VeyonCore::filesystem().expandPath(
		m_plugin->configuration().fileTransferDefaultSourceDirectory());
	const auto files = QFileDialog::getOpenFileNames(this, tr("Select files to upload to remote folder"), defaultSourceDir);
	if (files.isEmpty())
	{
		return;
	}

	m_plugin->startUploadToDirectory(this, m_controller->activeInterface(), files, m_controller->currentPath(),
									 [this]() { m_controller->refresh(); });
}



void RemoteFileBrowserDialog::deleteSelectedEntry()
{
	const auto idx = currentSourceIndex();
	if (idx.isValid() == false || m_controller->currentPath() == RemoteFileBrowser::drivesRootToken())
	{
		return;
	}

	const auto entryName = idx.data(EntryNameRole).toString();
	const bool isDir = idx.data(EntryIsDirRole).toBool();
	const auto fullPath = RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName);
	if (fullPath.isEmpty())
	{
		return;
	}

	const auto answer = QMessageBox::question(
		this,
		tr("Confirm delete"),
		tr("Are you sure you want to permanently delete %1 \"%2\" on the remote computer?\n\nPath: %3")
			.arg(isDir ? tr("folder") : tr("file"), entryName, fullPath),
		QMessageBox::Yes | QMessageBox::No,
		QMessageBox::No);

	if (answer == QMessageBox::Yes)
	{
		m_statusLabel->setText(tr("Deleting \"%1\"...").arg(entryName));
		m_controller->deleteRemotePath(fullPath);
	}
}



void RemoteFileBrowserDialog::copySelectedPath()
{
	const auto idx = currentSourceIndex();
	if (idx.isValid() == false)
	{
		return;
	}

	const auto entryName = idx.data(EntryNameRole).toString();
	const auto fullPath = RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName);
	if (fullPath.isEmpty() == false)
	{
		QApplication::clipboard()->setText(fullPath);
		m_statusLabel->setText(tr("Copied path to clipboard."));
	}
}
