// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFileDialog>
#include <QKeyEvent>
#include <QMessageBox>

#include "ComputerManager.h"
#include "ComputerSelectPanel.h"
#include "DirectoryObjectModel.h"
#include "LocationDialog.h"
#include "ObjectDirectory.h"
#include "ObjectDirectoryManager.h"
#include "RemoteObjectDirectory.h"
#include "VeyonConfiguration.h"

#include "ui_ComputerSelectPanel.h"


ComputerSelectPanel::ComputerSelectPanel(ComputerManager& computerManager, QWidget* parent) :
	QWidget(parent),
	ui(new Ui::ComputerSelectPanel),
	m_computerManager(computerManager),
	m_filterProxyModel(new QSortFilterProxyModel(this))
{
	m_filterProxyModel->setSourceModel(computerManager.computerTreeModel());
	m_filterProxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
	m_filterProxyModel->setFilterKeyColumn(-1); // filter all columns instead of first one only
	m_filterProxyModel->setRecursiveFilteringEnabled(true);

	ui->setupUi(this);

	// capture keyboard events for tree view
	ui->treeView->installEventFilter(this);

	// set computer tree model as data model
	ui->treeView->setModel(m_filterProxyModel);

	// set default sort order
	ui->treeView->sortByColumn(0, Qt::AscendingOrder);

	ui->addLocationButton->setVisible(VeyonCore::config().showCurrentLocationOnly() &&
									  VeyonCore::config().allowAddingHiddenLocations());

	ui->filterLineEdit->setHidden(VeyonCore::config().hideComputerFilter());

	// the directory is read through the directory service: offer to retry if it is not available
	ui->retryDirectoryButton->setVisible(false);
	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(VeyonCore::objectDirectoryManager().configuredDirectory());
	if (remoteDirectory)
	{
		const auto updateRetryButton = [this, remoteDirectory]() {
			ui->retryDirectoryButton->setVisible(remoteDirectory->status() == RemoteObjectDirectory::Status::Failed);
		};
		connect(remoteDirectory, &RemoteObjectDirectory::statusChanged, this, updateRetryButton);
		connect(ui->retryDirectoryButton, &QPushButton::clicked, remoteDirectory, &RemoteObjectDirectory::retry);
		updateRetryButton();
	}

	connect(ui->filterLineEdit, &QLineEdit::textChanged,
			this, &ComputerSelectPanel::updateFilter);

	if (VeyonCore::config().expandLocations())
	{
		connect(m_filterProxyModel, &QAbstractItemModel::modelReset,
				this, &ComputerSelectPanel::fetchAndExpandAll);
		fetchAndExpandAll();
	}
}



ComputerSelectPanel::~ComputerSelectPanel()
{
	delete ui;
}



bool ComputerSelectPanel::eventFilter(QObject* watched, QEvent* event)
{
	if (watched == ui->treeView &&
		event->type() == QEvent::KeyPress &&
		dynamic_cast<QKeyEvent*>(event) != nullptr &&
		dynamic_cast<QKeyEvent*>(event)->key() == Qt::Key_Delete)
	{
		removeLocation();
		return true;
	}

	return QWidget::eventFilter(watched, event);
}



void ComputerSelectPanel::addLocation()
{
	LocationDialog dialog(m_computerManager.directoryObjectModel(), this);
	if (dialog.exec() && dialog.selectedLocation().isEmpty() == false)
	{
		m_computerManager.addLocation(dialog.selectedLocation());
	}
}



void ComputerSelectPanel::removeLocation()
{
	auto model = m_computerManager.computerTreeModel();
	// the tree view shows the computer tree model through a filter model
	const auto index = m_filterProxyModel->mapToSource(ui->treeView->selectionModel()->currentIndex());

	if (index.isValid() &&
		model->data(index, DirectoryObjectModel::TypeRole).value<DirectoryObject::Type>() == DirectoryObject::Type::Location)
	{
		m_computerManager.removeLocation(model->data(index, DirectoryObjectModel::NameRole).toString());
	}
}



void ComputerSelectPanel::saveList()
{
	QString fileName = QFileDialog::getSaveFileName(this, tr("Select output filename"),
													QDir::homePath(), tr("CSV files (*.csv)"));
	if (fileName.isEmpty() == false)
	{
		if (m_computerManager.saveComputerAndUsersList(fileName) == false)
		{
			QMessageBox::critical(this, tr("File error"),
								  tr("Could not write the computer and users list to %1! "
									 "Please check the file access permissions.")
									  .arg(fileName));
		}
	}
}



void ComputerSelectPanel::updateFilter()
{
	const auto filter = ui->filterLineEdit->text();
	auto model = ui->treeView->model();

	if (filter.isEmpty())
	{
		m_filterProxyModel->setFilterWildcard(filter);

		for (int i = 0; i < model->rowCount(); ++i)
		{
			const auto index = model->index(i, 0);
			ui->treeView->setExpanded(index, m_expandedGroups.contains(index));
		}

		m_previousFilter.clear();
	}
	else
	{
		if (m_previousFilter.isEmpty())
		{
			m_expandedGroups.clear();

			for (int i = 0; i < model->rowCount(); ++i)
			{
				const auto index = model->index(i, 0);
				if (ui->treeView->isExpanded(index))
				{
					m_expandedGroups.append(index);
				}
			}
		}

		m_previousFilter = filter;

		m_filterProxyModel->setFilterWildcard(filter);
		ui->treeView->expandAll();
	}
}



void ComputerSelectPanel::fetchAndExpandAll()
{
	fetchAll(m_filterProxyModel->index(0, 0));
	QTimer::singleShot(0, this, [this] { ui->treeView->expandAll(); });
}



void ComputerSelectPanel::fetchAll(const QModelIndex& index)
{
	if (m_filterProxyModel->canFetchMore(index))
	{
		m_filterProxyModel->fetchMore(index);
	}

	const auto rowCount = m_filterProxyModel->rowCount(index);
	for (int i = 0; i < rowCount; ++i)
	{
		fetchAll(m_filterProxyModel->index(i, 0, index));
	}
}
