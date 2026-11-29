// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QStandardItemModel>
#include <QStyle>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

#include "FileTransferConfiguration.h"
#include "FileTransferPlugin.h"
#include "FileTransferUserConfiguration.h"
#include "Filesystem.h"
#include "RemoteFileBrowser.h"
#include "RemoteFileBrowserController.h"
#include "RemoteFileBrowserDialog.h"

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

	m_upButton = new QToolButton(this);
	m_upButton->setIcon(QIcon(QStringLiteral(":/core/go-up%1.png").arg(darkSuffix)));
	m_upButton->setToolTip(tr("Parent directory"));
	navLayout->addWidget(m_upButton);

	m_homeButton = new QToolButton(this);
	m_homeButton->setText(tr("Home"));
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

	m_showHiddenCheckBox = new QCheckBox(tr("Show hidden"), this);
	navLayout->addWidget(m_showHiddenCheckBox);

	mainLayout->addLayout(navLayout);

	// Directory listing view
	m_model = new QStandardItemModel(0, ColumnCount, this);
	m_model->setHorizontalHeaderLabels({tr("Name"), tr("Size"), tr("Type"), tr("Modified")});

	m_treeView = new QTreeView(this);
	m_treeView->setModel(m_model);
	m_treeView->setRootIsDecorated(false);
	m_treeView->setAlternatingRowColors(true);
	m_treeView->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_treeView->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_treeView->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_treeView->setSortingEnabled(true);
	m_treeView->header()->setSectionResizeMode(ColumnName, QHeaderView::Stretch);
	m_treeView->header()->setSectionResizeMode(ColumnSize, QHeaderView::ResizeToContents);
	m_treeView->header()->setSectionResizeMode(ColumnType, QHeaderView::ResizeToContents);
	m_treeView->header()->setSectionResizeMode(ColumnModified, QHeaderView::ResizeToContents);
	mainLayout->addWidget(m_treeView, 1);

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
	m_downloadButton = new QPushButton(tr("Download selected..."), this);
	m_downloadButton->setIcon(QIcon(QStringLiteral(":/core/document-save%1.png").arg(darkSuffix)));
	actionsLayout->addWidget(m_downloadButton);

	m_uploadButton = new QPushButton(tr("Upload files here..."), this);
	m_uploadButton->setIcon(QIcon(QStringLiteral(":/filetransfer/distribute-files%1.png").arg(darkSuffix)));
	actionsLayout->addWidget(m_uploadButton);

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
	connect(m_upButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::navigateUp);
	connect(m_homeButton, &QAbstractButton::clicked, this, [this]() { m_controller->browseDirectory({}); });
	connect(m_refreshButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::refresh);
	connect(m_goButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::navigateToEnteredPath);
	connect(m_pathEdit, &QLineEdit::returnPressed, this, &RemoteFileBrowserDialog::navigateToEnteredPath);
	connect(m_showHiddenCheckBox, &QCheckBox::toggled, m_controller, &RemoteFileBrowserController::setIncludeHidden);
	connect(m_treeView, &QAbstractItemView::activated, this, &RemoteFileBrowserDialog::onEntryActivated);
	connect(m_treeView->selectionModel(), &QItemSelectionModel::selectionChanged,
			this, &RemoteFileBrowserDialog::updateActionButtons);
	connect(m_downloadButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::downloadSelectedFiles);
	connect(m_uploadButton, &QAbstractButton::clicked, this, &RemoteFileBrowserDialog::uploadFilesToCurrentDirectory);
	connect(m_cancelDownloadButton, &QAbstractButton::clicked, m_controller, &RemoteFileBrowserController::cancelDownload);
	connect(m_closeButton, &QAbstractButton::clicked, this, &QDialog::accept);

	connect(m_controller, &RemoteFileBrowserController::browsingStarted, this, [this]() {
		m_statusLabel->setText(tr("Loading directory..."));
	});

	connect(m_controller, &RemoteFileBrowserController::directoryLoaded, this, [this]() {
		updateEntriesModel();
		updateActionButtons();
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



void RemoteFileBrowserDialog::updateEntriesModel()
{
	m_model->removeRows(0, m_model->rowCount());

	const auto currentPath = m_controller->currentPath();
	m_pathEdit->setText(currentPath == RemoteFileBrowser::drivesRootToken()
							? tr("Drives")
							: currentPath);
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
		sizeItem->setData(entry.isDir ? -1 : entry.size, EntrySortSizeRole);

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

	m_computerComboBox->setEnabled(busy == false && m_controller->interfaces().size() > 1);
	m_downloadButton->setEnabled(busy == false && atDrivesRoot == false && hasFiles);
	m_uploadButton->setEnabled(busy == false && m_controller->activeInterface().isNull() == false &&
							   atDrivesRoot == false && m_controller->currentPath().isEmpty() == false);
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



void RemoteFileBrowserDialog::onEntryActivated(const QModelIndex& index)
{
	if (index.isValid() == false)
	{
		return;
	}

	const auto nameIndex = m_model->index(index.row(), ColumnName);
	const bool isDir = nameIndex.data(EntryIsDirRole).toBool();
	const auto entryName = nameIndex.data(EntryNameRole).toString();

	if (isDir == false || entryName.isEmpty())
	{
		return;
	}

	if (m_controller->currentPath() == RemoteFileBrowser::drivesRootToken())
	{
		m_controller->browseDirectory(entryName);
	}
	else
	{
		m_controller->browseDirectory(RemoteFileBrowser::joinRemotePath(m_controller->currentPath(), entryName));
	}
}



QStringList RemoteFileBrowserDialog::selectedFileNames() const
{
	QStringList result;
	const auto rows = m_treeView->selectionModel()->selectedRows(ColumnName);
	for (const auto& idx : rows)
	{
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
