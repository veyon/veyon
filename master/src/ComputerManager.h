// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QPersistentModelIndex>
#include <QTimer>

#include "CheckableItemProxyModel.h"
#include "ComputerController.h"
#include "ObjectDirectory.h"
#include "platform/UserFunctions.h"

class QHostAddress;
class ObjectDirectory;
class DirectoryFilterProxyModel;
class DirectoryOverlayDataModel;
class UserConfiguration;

class ComputerManager : public QObject
{
	Q_OBJECT
public:
	// objectDirectory: the configured directory unless given (tests)
	ComputerManager(UserConfiguration& config, QObject* parent, ObjectDirectory* objectDirectory = nullptr);
	~ComputerManager() override;

	QAbstractItemModel* directoryObjectModel() const
	{
		return m_directoryObjectModel;
	}

	QAbstractItemModel* computerTreeModel() const
	{
		return m_computerTreeModel;
	}

	ComputerList selectedComputers(const QModelIndex& parent) const;

	void addLocation(const QString& location);
	void removeLocation(const QString& location);

	bool saveComputerAndUsersList(const QString& fileName);

	void updateUser(const ComputerController::Pointer& controlInterface) const;
	void updateSessionInfo(const ComputerController::Pointer& controlInterface) const;
	void clearOverlayModelData(const ComputerController::Pointer& controlInterface) const;

	// tests: how often the whole directory object model has been searched for this computer
	int directorySearches() const
	{
		return m_directorySearches;
	}

Q_SIGNALS:
	void computerSelectionReset();
	void computerSelectionChanged();

private:
	void checkChangedData(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QVector<int>& roles);

	// the location of this computer is looked up in the directory: at once if the directory has its
	// objects already, otherwise as soon as they arrive (directories read through the directory
	// service fill their locations asynchronously). If the computer is listed in several locations,
	// the first one in the order of the directory object model is its location; a location found
	// earlier is replaced when the computer turns up in a location before it.
	enum class LocationDetection {
		Pending,
		Succeeded,
		Failed,
	};

	void initLocations();
	void initDirectoryObjectLayer();
	void initComputerTreeModel();
	void updateLocationFilterList();
	void updateCurrentLocation();
	void scheduleCurrentLocationUpdate();
	void checkInsertedObjects(const QModelIndex& parent, int first, int last);
	void queryCurrentLocation();
	bool isLocalComputer(const QModelIndex& index) const;
	QJsonArray checkedDirectoryObjects() const;
	void setCurrentLocation(const QModelIndex& locationIndex);
	static bool isBefore(const QModelIndex& index, const QModelIndex& other);
	void selectComputersAtCurrentLocation();

	// index of the location in the directory object model; directoryComplete is set to false if
	// objects of the directory are still missing
	QModelIndex findLocationOfComputer(const QStringList& hostNames, const QList<QHostAddress>& hostAddresses,
									   const QModelIndex& parent, bool* directoryComplete) const;

	ComputerList getComputersAtLocation(const QString& locationName, const QModelIndex& parent = {}, bool parentMatches = false) const;
	Computer computerFromModel(const QModelIndex& index, const QString& name, const QString& location) const;
	bool hasSubLocations(const QModelIndex& index) const;

	QModelIndex findDirectoryObject(DirectoryObject::Uid directoryObjectUid, const QModelIndex& parent = {}) const;

	QModelIndex mapToUserNameModelIndex(const QModelIndex& directoryObjectIndex) const;
	QModelIndex mapToSessionUptimeModelIndex(const QModelIndex& directoryObjectIndex) const;

	static constexpr int OverlayDataUsernameColumn = 1;
	static constexpr int OverlayDataSessionUptimeColumn = 2;

	UserConfiguration& m_config;

	ObjectDirectory* m_objectDirectory;
	QAbstractItemModel* m_directoryObjectModel;
	DirectoryOverlayDataModel* m_directoryOverlayDataModel;
	CheckableItemProxyModel* m_computerTreeModel;
	DirectoryFilterProxyModel* m_directoryFilterProxyModel;

	// host names and addresses the directory service is asked for to load the own location first
	static constexpr int MaximumCurrentLocationQueries = 4;

	QStringList m_currentLocations;
	QStringList m_locationFilterList;
	LocationDetection m_locationDetection = LocationDetection::Pending;
	bool m_locationDetectionFailureReported = false;
	bool m_selectingComputersAtCurrentLocation = false;
	bool m_computerSelectionModified = false;
	// the location in which the computer has been found among newly inserted objects
	QPersistentModelIndex m_detectedLocationIndex;
	QPersistentModelIndex m_currentLocationIndex;
	// the directory object model has to be searched completely (only once unless it is reset)
	bool m_directorySearchRequired = true;
	bool m_currentLocationQueried = false;
	int m_directorySearches = 0;
	QTimer m_locationUpdateTimer;

	QStringList m_localHostNames;
	QList<QHostAddress> m_localHostAddresses;

	const Veyon::Platform::UserFunctions::UserProperty m_guestUserProperty;
	const QString m_guestUserValue;
};
