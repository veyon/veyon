// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSortFilterProxyModel;
class QStandardItemModel;
class QToolButton;
class QTreeView;
class QTreeWidget;
class QTreeWidgetItem;

class FileTransferPlugin;
class RemoteFileBrowserController;

class RemoteFileBrowserDialog : public QDialog
{
	Q_OBJECT
public:
	explicit RemoteFileBrowserDialog(FileTransferPlugin* plugin,
									 RemoteFileBrowserController* controller,
									 QWidget* parent = nullptr);
	~RemoteFileBrowserDialog() override = default;

protected:
	void closeEvent(QCloseEvent* event) override;

private:
	void populateComputerSelector();
	void updateRootsTree();
	void updateEntriesModel();
	void updateActionButtons();
	void navigateToEnteredPath();
	void onEntryActivated(const QModelIndex& index);
	void onRootItemClicked(QTreeWidgetItem* item, int column);
	void onCustomContextMenuRequested(const QPoint& pos);
	void previewSelectedFile();
	void downloadSelectedFiles();
	void downloadSingleFile(const QString& remotePath);
	void uploadFilesToCurrentDirectory();
	void deleteSelectedEntry();
	void copySelectedPath();
	QStringList selectedFileNames() const;
	QModelIndex currentSourceIndex() const;

	FileTransferPlugin* m_plugin;
	RemoteFileBrowserController* m_controller;

	QComboBox* m_computerComboBox = nullptr;
	QToolButton* m_backButton = nullptr;
	QToolButton* m_forwardButton = nullptr;
	QToolButton* m_upButton = nullptr;
	QToolButton* m_homeButton = nullptr;
	QToolButton* m_refreshButton = nullptr;
	QLineEdit* m_pathEdit = nullptr;
	QPushButton* m_goButton = nullptr;
	QLineEdit* m_filterEdit = nullptr;
	QCheckBox* m_showHiddenCheckBox = nullptr;
	QTreeWidget* m_rootsTree = nullptr;
	QTreeView* m_treeView = nullptr;
	QStandardItemModel* m_model = nullptr;
	QSortFilterProxyModel* m_proxyModel = nullptr;
	QLabel* m_statusLabel = nullptr;
	QProgressBar* m_progressBar = nullptr;
	QPushButton* m_cancelDownloadButton = nullptr;
	QPushButton* m_previewButton = nullptr;
	QPushButton* m_downloadButton = nullptr;
	QPushButton* m_uploadButton = nullptr;
	QPushButton* m_deleteButton = nullptr;
	QPushButton* m_closeButton = nullptr;
};
