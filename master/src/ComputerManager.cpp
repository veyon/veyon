// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QMessageBox>
#ifdef Q_OS_MACOS
#include <QNetworkInterface>
#endif
#include <QTime>

#include "BuiltinFeatures.h"
#include "ComputerManager.h"
#include "DirectoryFilterProxyModel.h"
#include "DirectoryObject.h"
#include "DirectoryOverlayDataModel.h"
#include "DirectoryTreeModel.h"
#include "MonitoringMode.h"
#include "ObjectDirectory.h"
#include "ObjectDirectoryManager.h"
#include "RemoteObjectDirectory.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"

#include <algorithm>


ComputerManager::ComputerManager(UserConfiguration& config, QObject* parent, ObjectDirectory* objectDirectory) :
	QObject(parent),
	m_config(config),
	m_objectDirectory(objectDirectory ? objectDirectory : VeyonCore::objectDirectoryManager().configuredDirectory()),
	m_directoryObjectModel(new DirectoryTreeModel(m_objectDirectory, this)),
	m_directoryOverlayDataModel(new DirectoryOverlayDataModel({tr("User"), tr("Logged in since")}, this)),
	m_computerTreeModel(new CheckableItemProxyModel(DirectoryObjectModel::UidRole, this)),
	m_directoryFilterProxyModel(new DirectoryFilterProxyModel(this)),
	m_localHostNames(QHostInfo::localHostName().toLower()),
#ifdef Q_OS_MACOS
	// Resolving the own host name is a multicast DNS query on macOS which blocks the start for more than half
	// a minute as long as access to the local network has not been granted, so ask the network interfaces
	m_localHostAddresses(QNetworkInterface::allAddresses()),
#else
	m_localHostAddresses(QHostInfo::fromName(QHostInfo::localHostName()).addresses()),
#endif
	m_guestUserProperty(VeyonCore::config().guestUserProperty()),
	m_guestUserValue(VeyonCore::config().guestUserValue())
{
	if (m_objectDirectory == nullptr)
	{
		QMessageBox::critical(nullptr,
							  tr("Missing network object directory plugin"),
							  tr("No default network object directory plugin was found. "
								 "Please check your installation or configure a different "
								 "network object directory backend via Veyon Configurator."));
		qFatal("ComputerManager: missing network object directory plugin!");
	}

	if (QHostInfo::localDomainName().isEmpty() == false)
	{
		m_localHostNames.append(QHostInfo::localHostName().toLower() +
								QStringLiteral(".") +
								QHostInfo::localDomainName().toLower());
	}

	initDirectoryObjectLayer();
	initComputerTreeModel();
	initLocations();
}



ComputerManager::~ComputerManager()
{
	// only objects which are in the model are saved: keep the saved selection if a directory read
	// through the directory service has never been available in this session
	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(m_objectDirectory);
	if (remoteDirectory == nullptr || remoteDirectory->hasLoadedObjects())
	{
		m_config.setCheckedDirectoryObjects(checkedDirectoryObjects());
	}
}



QJsonArray ComputerManager::checkedDirectoryObjects() const
{
	auto checkedObjects = m_computerTreeModel->saveStates();

	// as long as locations of a directory read through the directory service have not been loaded,
	// the computers saved before which are not in the model may be in one of these locations
	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(m_objectDirectory);
	if (remoteDirectory && remoteDirectory->isCompletelyLoaded() == false)
	{
		const auto previousObjects = m_config.checkedDirectoryObjects();
		for (const auto& previousObject : previousObjects)
		{
			if (checkedObjects.contains(previousObject) == false &&
				remoteDirectory->containsObject(QUuid(previousObject.toString())) == false)
			{
				checkedObjects.append(previousObject);
			}
		}
	}

	return checkedObjects;
}



void ComputerManager::addLocation(const QString& location)
{
	m_locationFilterList.append(location);

	updateLocationFilterList();
}



void ComputerManager::removeLocation(const QString& location)
{
	if (m_currentLocations.contains(location) == false)
	{
		m_locationFilterList.removeAll(location);

		updateLocationFilterList();
	}
}



bool ComputerManager::saveComputerAndUsersList(const QString& fileName)
{
	QStringList lines(tr("Computer name;Hostname;User"));

	const auto computers = selectedComputers(QModelIndex());

	for (const auto& computer : computers)
	{
		const auto directoryObjectIndex = findDirectoryObject(computer.directoryObjectUid());
		if (directoryObjectIndex.isValid())
		{
			// fetch user
			const auto user = m_directoryOverlayDataModel->data(mapToUserNameModelIndex(directoryObjectIndex)).toString();
			// create new line with computer and user
			lines += computer.displayName() + QLatin1Char(';') + computer.hostName() + QLatin1Char(';') + user; // clazy:exclude=reserve-candidates
		}
	}

	// append empty string to generate final newline at end of file
	lines += QString();

	QFile outputFile(fileName);
	if (VeyonCore::platform().filesystemFunctions().openFileSafely(
			&outputFile,
			QFile::WriteOnly | QFile::Truncate,
			QFile::ReadOwner | QFile::WriteOwner) == false)
	{
		return false;
	}

	outputFile.write(lines.join(QStringLiteral("\r\n")).toUtf8());

	return true;
}



void ComputerManager::updateUser(const ComputerController::Pointer& controlInterface) const
{
	const auto directoryObjectIndex = findDirectoryObject(controlInterface->computer().directoryObjectUid());

	if (directoryObjectIndex.isValid())
	{
		auto user = controlInterface->userFullName();
		if (user.isEmpty())
		{
			user = VeyonCore::stripDomain(controlInterface->userLoginName());
		}
		m_directoryOverlayDataModel->setData(mapToUserNameModelIndex(directoryObjectIndex), user);

		if (controlInterface->computerNameSource() == Computer::NameSource::UserFullName ||
			controlInterface->computerNameSource() == Computer::NameSource::UserLoginName)
		{
			const auto computerName = controlInterface->computerName();
			if (computerName.isEmpty() == false)
			{
				m_directoryOverlayDataModel->setData(m_directoryOverlayDataModel->mapFromSource(directoryObjectIndex),
													 computerName);
			}
		}

		if ((m_guestUserProperty == Veyon::Platform::UserFunctions::UserProperty::LoginName &&
			 controlInterface->userLoginName() == m_guestUserValue) ||
			(m_guestUserProperty == Veyon::Platform::UserFunctions::UserProperty::FullName &&
			 controlInterface->userFullName() == m_guestUserValue))
		{
			VeyonCore::builtinFeatures().monitoringMode().identifyUser({controlInterface});
		}
	}
}



void ComputerManager::updateSessionInfo(const ComputerController::Pointer& controlInterface) const
{
	const auto directoryObjectIndex = findDirectoryObject(controlInterface->computer().directoryObjectUid());

	if (directoryObjectIndex.isValid())
	{
		const auto uptime24h = controlInterface->sessionInfo().uptime % (60 * 60 * 24);
		const auto uptimeDays = controlInterface->sessionInfo().uptime / (60 * 60 * 24);
		const QString uptimeString = (uptimeDays > 0 ?
										  ((uptimeDays > 1 ? tr("%1 days").arg(uptimeDays) : tr("1 day")) + QStringLiteral(", ")) :
										  QString()) +
			QTime::fromMSecsSinceStartOfDay(uptime24h * 1000).toString(QStringLiteral("hh:mm:ss"));
		m_directoryOverlayDataModel->setData(mapToSessionUptimeModelIndex(directoryObjectIndex),
											 uptimeString,
											 Qt::DisplayRole);

		switch (controlInterface->computerNameSource())
		{
		case Computer::NameSource::HostAddress:
		case Computer::NameSource::SessionClientName:
		case Computer::NameSource::SessionClientAddress:
		case Computer::NameSource::SessionHostName:
		case Computer::NameSource::SessionMetaData:
		{
			const auto computerName = controlInterface->computerName();
			if (computerName.isEmpty() == false)
			{
				m_directoryOverlayDataModel->setData(m_directoryOverlayDataModel->mapFromSource(directoryObjectIndex),
													 computerName);
			}
			break;
		}
		default:
			break;
		}
	}
}



void ComputerManager::clearOverlayModelData(const ComputerController::Pointer& controlInterface) const
{
	const auto directoryObjectIndex = findDirectoryObject(controlInterface->computer().directoryObjectUid());

	if (directoryObjectIndex.isValid())
	{
		m_directoryOverlayDataModel->setData(mapToUserNameModelIndex(directoryObjectIndex), {});
		m_directoryOverlayDataModel->setData(mapToSessionUptimeModelIndex(directoryObjectIndex), {});
		m_directoryOverlayDataModel->setData(m_directoryOverlayDataModel->mapFromSource(directoryObjectIndex), {});
	}
}



void ComputerManager::checkChangedData(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QVector<int>& roles)
{
	Q_UNUSED(topLeft);
	Q_UNUSED(bottomRight);

	if (roles.contains(Qt::CheckStateRole))
	{
		if (m_selectingComputersAtCurrentLocation == false)
		{
			m_computerSelectionModified = true;
		}

		Q_EMIT computerSelectionChanged();
	}
}



void ComputerManager::initLocations()
{
	for (const auto& hostName : std::as_const(m_localHostNames))
	{
		vDebug() << "initializing locations for hostname" << hostName;
	}

	for (const auto& address : std::as_const(m_localHostAddresses))
	{
		vDebug() << "initializing locations for host address" << address.toString();
	}

	if (VeyonCore::config().showCurrentLocationOnly())
	{
		// nothing but the labels of the directory until the location is known
		m_currentLocations = QStringList{tr("Unknown location")};
		m_locationFilterList = m_currentLocations;
		updateLocationFilterList();
	}

	m_locationUpdateTimer.setSingleShot(true);
	m_locationUpdateTimer.setInterval(0);
	connect(&m_locationUpdateTimer, &QTimer::timeout, this, &ComputerManager::updateCurrentLocation);

	// the computer may appear in the directory later: only the new objects are looked at
	connect(directoryObjectModel(), &QAbstractItemModel::rowsInserted, this, &ComputerManager::checkInsertedObjects);
	connect(directoryObjectModel(), &QAbstractItemModel::modelReset, this, [this]() {
		m_directorySearchRequired = true;
		scheduleCurrentLocationUpdate();
	});

	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(m_objectDirectory);
	if (remoteDirectory)
	{
		// whether the computer is unknown can be told when the directory is ready and all its locations
		// have been loaded
		connect(remoteDirectory, &RemoteObjectDirectory::statusChanged, this, &ComputerManager::scheduleCurrentLocationUpdate);
		connect(remoteDirectory, &RemoteObjectDirectory::fetchFinished, this, &ComputerManager::scheduleCurrentLocationUpdate);

		// locations the user opens or selects are not loaded behind all others
		connect(m_directoryFilterProxyModel, &DirectoryFilterProxyModel::fetchRequested,
				remoteDirectory, &RemoteObjectDirectory::prioritizeFetch);
	}

	updateCurrentLocation();
}



void ComputerManager::scheduleCurrentLocationUpdate()
{
	if (m_locationDetection != LocationDetection::Succeeded && m_locationUpdateTimer.isActive() == false)
	{
		m_locationUpdateTimer.start();
	}
}



void ComputerManager::checkInsertedObjects(const QModelIndex& parent, int first, int last)
{
	if (parent.isValid() == false)
	{
		return;
	}

	// only a location before the one known so far is of interest
	const auto& knownLocationIndex = m_detectedLocationIndex.isValid() ? m_detectedLocationIndex : m_currentLocationIndex;
	if (knownLocationIndex.isValid() ? isBefore(parent, knownLocationIndex) == false :
									   m_locationDetection == LocationDetection::Succeeded)
	{
		return;
	}

	const auto model = directoryObjectModel();
	for (auto row = first; row <= last; ++row)
	{
		if (isLocalComputer(model->index(row, 0, parent)))
		{
			// applied when all objects of the location have been inserted
			m_detectedLocationIndex = parent;
			if (m_locationUpdateTimer.isActive() == false)
			{
				m_locationUpdateTimer.start();
			}
			return;
		}
	}
}



bool ComputerManager::isBefore(const QModelIndex& index, const QModelIndex& other)
{
	const auto rows = [](QModelIndex current) {
		QList<int> path;
		for (; current.isValid(); current = current.parent())
		{
			path.prepend(current.row());
		}
		return path;
	};

	const auto indexRows = rows(index);
	const auto otherRows = rows(other);

	return std::lexicographical_compare(indexRows.constBegin(), indexRows.constEnd(), otherRows.constBegin(), otherRows.constEnd());
}



void ComputerManager::queryCurrentLocation()
{
	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(m_objectDirectory);
	if (remoteDirectory == nullptr || m_currentLocationQueried ||
		(VeyonCore::config().showCurrentLocationOnly() == false && VeyonCore::config().autoSelectCurrentLocation() == false))
	{
		return;
	}

	m_currentLocationQueried = true;

	// where the directory can tell the location of this computer, the computers of this location are
	// requested before those of all other locations; the location itself is still taken from the model
	auto hosts = m_localHostNames;
	for (const auto& address : std::as_const(m_localHostAddresses))
	{
		hosts.append(address.toString()); // clazy:exclude=reserve-candidates
	}

	const QPointer<RemoteObjectDirectory> directory(remoteDirectory);
	for (const auto& host : hosts.mid(0, MaximumCurrentLocationQueries))
	{
		remoteDirectory->queryObjectsAsync(DirectoryObject::Type::Host, DirectoryObject::Attribute::HostAddress, host,
										   [directory](const std::optional<DirectoryObjectList>& computers) {
			if (directory.isNull() || computers.has_value() == false || computers->size() != 1)
			{
				return;
			}

			directory->queryParentsAsync(computers->constFirst(), [directory](const std::optional<DirectoryObjectList>& locations) {
				if (directory && locations.has_value())
				{
					for (const auto& location : *locations)
					{
						directory->prioritizeFetch(location.uid());
					}
				}
			});
		});
	}
}



void ComputerManager::updateCurrentLocation()
{
	if (m_detectedLocationIndex.isValid())
	{
		const QModelIndex locationIndex = m_detectedLocationIndex;
		m_detectedLocationIndex = QPersistentModelIndex();
		setCurrentLocation(locationIndex);
		return;
	}

	if (m_locationDetection == LocationDetection::Succeeded)
	{
		return;
	}

	const auto remoteDirectory = qobject_cast<RemoteObjectDirectory*>(m_objectDirectory);
	if (remoteDirectory)
	{
		// neither the busy label nor the error label of a directory which is not available means that
		// the computer is unknown; a change of the status gets here again
		if (remoteDirectory->status() != RemoteObjectDirectory::Status::Ready)
		{
			return;
		}

		queryCurrentLocation();

		// and so does every answer to a request for the objects of a location
		if (remoteDirectory->hasPendingFetches())
		{
			return;
		}
	}

	if (m_locationDetection == LocationDetection::Failed && m_directorySearchRequired == false)
	{
		return;
	}

	m_directorySearchRequired = false;
	++m_directorySearches;

	auto directoryComplete = true;
	const auto locationIndex = findLocationOfComputer(m_localHostNames, m_localHostAddresses, {}, &directoryComplete);
	if (locationIndex.isValid())
	{
		setCurrentLocation(locationIndex);
		return;
	}

	// all other directories provide their objects when asked for them
	if (remoteDirectory && (directoryComplete == false || remoteDirectory->hasFailedFetches()))
	{
		// the objects requested by the search are still to come, or the objects of a location could not
		// be received at all: whether the computer is in the directory is not known before a later
		// update has succeeded in requesting them
		m_locationDetection = LocationDetection::Pending;
		m_directorySearchRequired = true;
		return;
	}

	if (m_locationDetection == LocationDetection::Failed)
	{
		return;
	}

	m_locationDetection = LocationDetection::Failed;

	vWarning() << "location detection failed";

	if (VeyonCore::config().showCurrentLocationOnly() && m_locationDetectionFailureReported == false)
	{
		m_locationDetectionFailureReported = true;
		QMessageBox::warning(nullptr,
							 tr("Location detection failed"),
							 tr("The location of this computer could not be determined. "
								"This indicates a problem with the system configuration. "
								"No locations and computers will be displayed in the \"Locations & computers\" panel."));
	}
}



void ComputerManager::setCurrentLocation(const QModelIndex& locationIndex)
{
	const auto location = directoryObjectModel()->data(locationIndex, DirectoryObjectModel::NameRole).toString();
	const auto previousLocations = m_currentLocations;

	m_currentLocationIndex = locationIndex;

	m_locationDetection = LocationDetection::Succeeded;
	m_locationUpdateTimer.stop();
	m_currentLocations = QStringList{location};

	vDebug() << "found locations" << m_currentLocations;

	if (VeyonCore::config().showCurrentLocationOnly())
	{
		// keep the locations added meanwhile
		for (const auto& previousLocation : previousLocations)
		{
			m_locationFilterList.removeAll(previousLocation);
		}
		if (m_locationFilterList.contains(location) == false)
		{
			m_locationFilterList.prepend(location);
		}
		updateLocationFilterList();
	}

	// not if computers have been selected or deselected meanwhile
	if (VeyonCore::config().autoSelectCurrentLocation() && m_computerSelectionModified == false)
	{
		selectComputersAtCurrentLocation();
	}
}



void ComputerManager::selectComputersAtCurrentLocation()
{
	QJsonArray checkedDirectoryObjects;
	for (const auto& location : std::as_const(m_currentLocations))
	{
		const auto computersAtLocation = getComputersAtLocation(location);
		for (const auto& computer : computersAtLocation)
		{
			checkedDirectoryObjects += computer.directoryObjectUid().toString();
		}
	}

	m_selectingComputersAtCurrentLocation = true;
	m_computerTreeModel->loadStates(checkedDirectoryObjects);
	m_selectingComputersAtCurrentLocation = false;
}



void ComputerManager::initDirectoryObjectLayer()
{
	m_objectDirectory->update();
	m_objectDirectory->setUpdateInterval(VeyonCore::config().objectDirectoryUpdateInterval());
	m_directoryOverlayDataModel->setSourceModel(m_directoryObjectModel);
	m_directoryFilterProxyModel->setSourceModel(m_directoryOverlayDataModel);
	m_computerTreeModel->setException(DirectoryObjectModel::TypeRole, QVariant::fromValue(DirectoryObject::Type::Label));
	m_computerTreeModel->setSourceModel(m_directoryFilterProxyModel);

	const auto hideLocalComputer = VeyonCore::config().hideLocalComputer();
	const auto hideOwnSession = VeyonCore::config().hideOwnSession();

	if (hideLocalComputer || hideOwnSession)
	{
		QStringList localHostNames({QStringLiteral("localhost"),
									QHostAddress(QHostAddress::LocalHost).toString(),
									QHostAddress(QHostAddress::LocalHostIPv6).toString()});

		localHostNames.append(m_localHostNames);

		for (const auto& address : std::as_const(m_localHostAddresses))
		{
			localHostNames.append(address.toString()); // clazy:exclude=reserve-candidates
		}

		QStringList ownSessionNames;
		ownSessionNames.reserve(localHostNames.size());

		if (hideOwnSession)
		{
			const auto sessionServerPort = QString::number(VeyonCore::config().veyonServerPort() +
														   VeyonCore::sessionId());

			for (const auto& localHostName : std::as_const(localHostNames))
			{
				ownSessionNames.append(QStringLiteral("%1:%2").arg(localHostName, sessionServerPort));
			}

			vDebug() << "excluding own session via" << ownSessionNames;
		}

		if (hideLocalComputer)
		{
			vDebug() << "excluding local computer via" << localHostNames;
		}
		else
		{
			localHostNames.clear();
		}

		m_directoryFilterProxyModel->setComputerExcludeFilter(localHostNames + ownSessionNames);
	}

	m_directoryFilterProxyModel->setEmptyGroupsExcluded(VeyonCore::config().hideEmptyLocations());
}



void ComputerManager::initComputerTreeModel()
{
	// the computers at the current location are selected as soon as the location is known
	if (VeyonCore::config().autoSelectCurrentLocation() == false)
	{
		m_computerTreeModel->loadStates(m_config.checkedDirectoryObjects());
	}

	connect(computerTreeModel(), &QAbstractItemModel::modelReset,
			this, &ComputerManager::computerSelectionReset);
	connect(computerTreeModel(), &QAbstractItemModel::layoutChanged,
			this, &ComputerManager::computerSelectionReset);

	connect(computerTreeModel(), &QAbstractItemModel::dataChanged,
			this, &ComputerManager::checkChangedData);
	connect(computerTreeModel(), &QAbstractItemModel::rowsInserted,
			this, &ComputerManager::computerSelectionChanged);
	connect(computerTreeModel(), &QAbstractItemModel::rowsRemoved,
			this, &ComputerManager::computerSelectionChanged);
}



void ComputerManager::updateLocationFilterList()
{
	if (VeyonCore::config().showCurrentLocationOnly())
	{
		m_directoryFilterProxyModel->setGroupFilter(m_locationFilterList);
	}
}



QModelIndex ComputerManager::findLocationOfComputer(const QStringList& hostNames, const QList<QHostAddress>& hostAddresses,
													const QModelIndex& parent, bool* directoryComplete) const
{
	QAbstractItemModel* model = directoryObjectModel();

	int rows = model->rowCount(parent);

	for (int i = 0; i < rows; ++i)
	{
		const auto entryIndex = model->index(i, 0, parent);
		const auto objectType = DirectoryObject::Type(model->data(entryIndex, DirectoryObjectModel::TypeRole).toInt());

		if (DirectoryObject::isContainer(objectType))
		{
			if (model->canFetchMore(entryIndex))
			{
				model->fetchMore(entryIndex);
				// the objects arrive later
				if (model->canFetchMore(entryIndex))
				{
					*directoryComplete = false;
				}
			}

			const auto locationIndex = findLocationOfComputer(hostNames, hostAddresses, entryIndex, directoryComplete);
			if (locationIndex.isValid())
			{
				return locationIndex;
			}
		}
		else if (objectType == DirectoryObject::Type::Host && parent.isValid() && isLocalComputer(entryIndex))
		{
			return parent;
		}
	}

	return {};
}



bool ComputerManager::isLocalComputer(const QModelIndex& index) const
{
	const auto model = index.model();
	if (DirectoryObject::Type(model->data(index, DirectoryObjectModel::TypeRole).toInt()) != DirectoryObject::Type::Host)
	{
		return false;
	}

	const auto host = model->data(index, DirectoryObjectModel::HostAddressRole).toString().toLower();
	QHostAddress hostAddress;

	return m_localHostNames.contains(host) ||
		(hostAddress.setAddress(host) && m_localHostAddresses.contains(hostAddress));
}



ComputerList ComputerManager::getComputersAtLocation(const QString& locationName, const QModelIndex& parent, bool parentMatches) const
{
	QAbstractItemModel* model = computerTreeModel();

	int rows = model->rowCount(parent);

	ComputerList computers;
	computers.reserve(rows);

	for (int i = 0; i < rows; ++i)
	{
		const auto entryIndex = model->index(i, 0, parent);
		const auto objectType = DirectoryObject::Type(model->data(entryIndex, DirectoryObjectModel::TypeRole).toInt());
		const auto objectName = model->data(entryIndex, DirectoryObjectModel::NameRole).toString();
		if (DirectoryObject::isContainer(objectType))
		{
			const auto currentLocationMatches = objectName == locationName;
			if (parentMatches || currentLocationMatches || hasSubLocations(entryIndex))
			{
				computers += getComputersAtLocation(locationName, entryIndex, parentMatches || currentLocationMatches);
			}
		}
		else if (objectType == DirectoryObject::Type::Host)
		{
			if (parentMatches)
			{
				computers += computerFromModel(entryIndex, objectName, {});
			}
		}
	}

	return computers;
}



Computer ComputerManager::computerFromModel(const QModelIndex& index, const QString& name, const QString& location) const
{
	const auto model = index.model();
	Computer computer(model->data(index, DirectoryObjectModel::UidRole).toUuid(), name,
					  model->data(index, DirectoryObjectModel::HostAddressRole).toString(),
					  model->data(index, DirectoryObjectModel::MacAddressRole).toString(), location);
	// models without these roles: authoritative address, no DNS name (strict TLS name check)
	const auto addressIsAuthoritative = model->data(index, DirectoryObjectModel::AddressIsAuthoritativeRole);
	computer.setAddressAuthoritative(addressIsAuthoritative.isValid() == false || addressIsAuthoritative.toBool());
	if (computer.isAddressAuthoritative())
	{
		computer.setDnsHostName(model->data(index, DirectoryObjectModel::DnsHostNameRole).toString());
	}
	return computer;
}



bool ComputerManager::hasSubLocations(const QModelIndex& index) const
{
	const auto model = computerTreeModel();
	const auto rows = model->rowCount(index);

	for (int i = 0; i < rows; ++i)
	{
		const auto objectType = DirectoryObject::Type(model->data(model->index(i, 0, index),
																  DirectoryObjectModel::TypeRole)
														  .toInt());

		if (objectType == DirectoryObject::Type::Location || objectType == DirectoryObject::Type::DesktopGroup)
		{
			return true;
		}
	}

	return false;
}



ComputerList ComputerManager::selectedComputers(const QModelIndex& parent) const
{
	QAbstractItemModel* model = computerTreeModel();

	int rows = model->rowCount(parent);

	ComputerList computers;

	for (int i = 0; i < rows; ++i)
	{
		QModelIndex entryIndex = model->index(i, 0, parent);

		if (model->data(entryIndex, DirectoryObjectModel::CheckStateRole).value<Qt::CheckState>() == Qt::Unchecked)
		{
			continue;
		}

		const auto objectType = DirectoryObject::Type(model->data(entryIndex, DirectoryObjectModel::TypeRole).toInt());

		if (DirectoryObject::isContainer(objectType))
		{
			computers += selectedComputers(entryIndex);
		}
		else if (objectType == DirectoryObject::Type::Host)
		{
			computers += computerFromModel(entryIndex, model->data(entryIndex, DirectoryObjectModel::NameRole).toString(),
										   model->data(parent, DirectoryObjectModel::NameRole).toString());
		}
	}

	return computers;
}



QModelIndex ComputerManager::findDirectoryObject(DirectoryObject::Uid directoryObjectUid, const QModelIndex& parent) const
{
	QAbstractItemModel* model = directoryObjectModel();

	int rows = model->rowCount(parent);

	for (int i = 0; i < rows; ++i)
	{
		QModelIndex entryIndex = model->index(i, 0, parent);

		const auto objectType = DirectoryObject::Type(model->data(entryIndex, DirectoryObjectModel::TypeRole).toInt());

		if (DirectoryObject::isContainer(objectType))
		{
			QModelIndex index = findDirectoryObject(directoryObjectUid, entryIndex);
			if (index.isValid())
			{
				return index;
			}
		}
		else if (objectType == DirectoryObject::Type::Host)
		{
			if (model->data(entryIndex, DirectoryObjectModel::UidRole).toUuid() == directoryObjectUid)
			{
				return entryIndex;
			}
		}
	}

	return {};
}



QModelIndex ComputerManager::mapToUserNameModelIndex(const QModelIndex& directoryObjectIndex) const
{
	// map arbitrary index from m_directoryObjectModel to username column in m_directoryOverlayDataModel
	const auto parent = m_directoryOverlayDataModel->mapFromSource(directoryObjectIndex.parent());

	return m_directoryOverlayDataModel->index(directoryObjectIndex.row(), OverlayDataUsernameColumn, parent);
}



QModelIndex ComputerManager::mapToSessionUptimeModelIndex(const QModelIndex& directoryObjectIndex) const
{
	// map arbitrary index from m_directoryObjectModel to username column in m_directoryOverlayDataModel
	const auto parent = m_directoryOverlayDataModel->mapFromSource(directoryObjectIndex.parent());

	return m_directoryOverlayDataModel->index(directoryObjectIndex.row(), OverlayDataSessionUptimeColumn, parent);
}
