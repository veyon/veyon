// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonObject>
#include <QMessageBox>

#include "BuiltinDirectoryConfiguration.h"
#include "BuiltinDirectoryConfigurationPage.h"
#include "Configuration/UiMapping.h"
#include "DirectoryObjectModel.h"
#include "ObjectManager.h"
#include "pki/TlsPeerVerifier.h"

#include "ui_BuiltinDirectoryConfigurationPage.h"

BuiltinDirectoryConfigurationPage::BuiltinDirectoryConfigurationPage(BuiltinDirectoryConfiguration& configuration, QWidget* parent) :
	ConfigurationPage(parent),
	ui(new Ui::BuiltinDirectoryConfigurationPage),
	m_configuration(configuration)
{
	ui->setupUi(this);

	populateLocations();

	connect(ui->locationTableWidget, &QTableWidget::currentItemChanged,
			this, &BuiltinDirectoryConfigurationPage::populateComputers);
}



BuiltinDirectoryConfigurationPage::~BuiltinDirectoryConfigurationPage()
{
	delete ui;
}



void BuiltinDirectoryConfigurationPage::resetWidgets()
{
	populateLocations();

	ui->locationTableWidget->setCurrentCell(0, 0);
}



void BuiltinDirectoryConfigurationPage::connectWidgetsToProperties()
{
}



void BuiltinDirectoryConfigurationPage::applyConfiguration()
{
}



void BuiltinDirectoryConfigurationPage::addLocation()
{
	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.add(DirectoryObject(DirectoryObject::Type::Location,
									  objectManager.generateUniqueName(tr("New location")),
									  {}, {}, {}, QUuid::createUuid()));
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateLocations();

	ui->locationTableWidget->setCurrentCell(ui->locationTableWidget->rowCount() - 1, 0);
}



void BuiltinDirectoryConfigurationPage::updateLocation()
{
	auto currentLocationIndex = ui->locationTableWidget->currentIndex();
	if (currentLocationIndex.isValid() == false)
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.update(currentLocationObject());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateLocations();

	ui->locationTableWidget->setCurrentIndex(currentLocationIndex);
}



void BuiltinDirectoryConfigurationPage::removeLocation()
{
	auto currentRow = ui->locationTableWidget->currentRow();

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.remove(currentLocationObject().uid(), true);
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateLocations();

	if (currentRow > 0)
	{
		ui->locationTableWidget->setCurrentCell(currentRow - 1, 0);
	}
	else if (ui->locationTableWidget->rowCount() > 0)
	{
		ui->locationTableWidget->setCurrentCell(currentRow, 0);
	}
}



void BuiltinDirectoryConfigurationPage::moveLocationUp()
{
	const int row = ui->locationTableWidget->currentRow();

	if (row <= 0)
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.moveUp(currentLocationObject().uid());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateLocations();
	ui->locationTableWidget->setCurrentCell(row - 1, 0);
}



void BuiltinDirectoryConfigurationPage::moveLocationDown()
{
	const int row = ui->locationTableWidget->currentRow();

	if (row < 0 || row >= ui->locationTableWidget->rowCount() - 1)
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.moveDown(currentLocationObject().uid());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateLocations();
	ui->locationTableWidget->setCurrentCell(row + 1, 0);
}



void BuiltinDirectoryConfigurationPage::addComputer()
{
	auto currentLocationUid = currentLocationObject().uid();
	if (currentLocationUid.isNull())
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.add(DirectoryObject(DirectoryObject::Type::Host,
									  objectManager.generateUniqueName(tr("New computer")),
									  {}, {}, {},
									  QUuid::createUuid(),
									  currentLocationUid));
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateComputers();

	ui->computerTableWidget->setCurrentCell(ui->computerTableWidget->rowCount() - 1, 0);
}



void BuiltinDirectoryConfigurationPage::updateComputer()
{
	auto currentComputerIndex = ui->computerTableWidget->currentIndex();
	if (currentComputerIndex.isValid() == false)
	{
		return;
	}

	auto computer = currentComputerObject();
	if (computer.dnsHostName().isEmpty() == false &&
		TlsPeerVerifier::normalizedDirectoryHostName(computer.dnsHostName()).isEmpty())
	{
		QMessageBox::warning(this, tr("Invalid DNS name"),
							 tr("\"%1\" is not a DNS name (IP addresses and wildcards are not allowed).").arg(computer.dnsHostName()));
		computer.setDnsHostName({});
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.update(computer);
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateComputers();

	ui->computerTableWidget->setCurrentIndex(currentComputerIndex);
}



void BuiltinDirectoryConfigurationPage::removeComputer()
{
	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.remove(currentComputerObject().uid());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateComputers();
}



void BuiltinDirectoryConfigurationPage::moveComputerUp()
{
	const int row = ui->computerTableWidget->currentRow();

	if (row <= 0)
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.moveUp(currentComputerObject().uid());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateComputers();
	ui->computerTableWidget->setCurrentCell(row - 1, 0);
}



void BuiltinDirectoryConfigurationPage::moveComputerDown()
{
	const int row = ui->computerTableWidget->currentRow();

	if (row < 0 || row >= ui->computerTableWidget->rowCount() - 1)
	{
		return;
	}

	ObjectManager<DirectoryObject> objectManager(m_configuration.directoryObjects());
	objectManager.moveDown(currentComputerObject().uid());
	m_configuration.setDirectoryObjects(objectManager.objects());

	populateComputers();
	ui->computerTableWidget->setCurrentCell(row + 1, 0);
}



void BuiltinDirectoryConfigurationPage::populateLocations()
{
	ui->locationTableWidget->setUpdatesEnabled(false);
	ui->locationTableWidget->clear();
	ui->locationTableWidget->setRowCount(0);

	ui->addComputerButton->setEnabled(false);

	int rowCount = 0;

	const auto directoryObjects = m_configuration.directoryObjects();
	for (const auto& directoryObjectValue : directoryObjects)
	{
		const DirectoryObject directoryObject(directoryObjectValue.toObject());
		if (directoryObject.type() == DirectoryObject::Type::Location)
		{
			auto item = new QTableWidgetItem(directoryObject.name());
			item->setData(DirectoryObjectModel::UidRole, directoryObject.uid());
			ui->locationTableWidget->setRowCount(++rowCount);
			ui->locationTableWidget->setItem(rowCount - 1, 0, item);
		}
	}

	ui->locationTableWidget->setUpdatesEnabled(true);

	if (rowCount > 0)
		ui->addComputerButton->setEnabled(true);
}



void BuiltinDirectoryConfigurationPage::populateComputers()
{
	auto parentUid = currentLocationObject().uid();

	ui->computerTableWidget->setUpdatesEnabled(false);
	ui->computerTableWidget->setRowCount(0);

	int rowCount = 0;

	const auto directoryObjects = m_configuration.directoryObjects();
	for (const auto& directoryObjectValue : directoryObjects)
	{
		const DirectoryObject directoryObject(directoryObjectValue.toObject());

		if (directoryObject.type() == DirectoryObject::Type::Host &&
			directoryObject.parentUid() == parentUid)
		{
			auto nameItem = new QTableWidgetItem(directoryObject.name());
			nameItem->setData(DirectoryObjectModel::UidRole, directoryObject.uid());
			nameItem->setData(DirectoryObjectModel::ParentUidRole, directoryObject.parentUid());

			ui->computerTableWidget->setRowCount(rowCount + 1);
			ui->computerTableWidget->setItem(rowCount, 0, nameItem);
			ui->computerTableWidget->setItem(rowCount, 1, new QTableWidgetItem(directoryObject.hostAddress()));
			ui->computerTableWidget->setItem(rowCount, 2, new QTableWidgetItem(directoryObject.macAddress()));
			ui->computerTableWidget->setItem(rowCount, 3, new QTableWidgetItem(directoryObject.dnsHostName()));
			++rowCount;
		}
	}

	ui->computerTableWidget->setUpdatesEnabled(true);

	ui->addComputerButton->setEnabled(currentLocationObject().uid().isNull() == false);
}



DirectoryObject BuiltinDirectoryConfigurationPage::currentLocationObject() const
{
	const auto selectedLocation = ui->locationTableWidget->currentItem();
	if (selectedLocation)
	{
		return DirectoryObject(DirectoryObject::Type::Location,
							   selectedLocation->text(),
							   {},
							   {},
							   {},
							   selectedLocation->data(DirectoryObjectModel::UidRole).toUuid(),
							   selectedLocation->data(DirectoryObjectModel::ParentUidRole).toUuid());
	}

	return DirectoryObject();
}



DirectoryObject BuiltinDirectoryConfigurationPage::currentComputerObject() const
{
	const int row = ui->computerTableWidget->currentRow();
	if (row >= 0)
	{
		auto nameItem = ui->computerTableWidget->item(row, 0);
		auto hostAddressItem = ui->computerTableWidget->item(row, 1);
		auto macAddressItem = ui->computerTableWidget->item(row, 2);
		auto dnsNameItem = ui->computerTableWidget->item(row, 3);

		DirectoryObject computer(DirectoryObject::Type::Host,
								 nameItem->text(),
								 hostAddressItem->text().trimmed(),
								 macAddressItem->text().trimmed(),
								 {},
								 nameItem->data(DirectoryObjectModel::UidRole).toUuid(),
								 nameItem->data(DirectoryObjectModel::ParentUidRole).toUuid());
		computer.setDnsHostName(dnsNameItem ? dnsNameItem->text().trimmed() : QString{});
		return computer;
	}

	return DirectoryObject();
}
