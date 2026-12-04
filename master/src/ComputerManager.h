// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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
	ComputerManager(UserConfiguration& config, QObject* parent);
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

Q_SIGNALS:
	void computerSelectionReset();
	void computerSelectionChanged();

private:
	void checkChangedData(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QVector<int>& roles);

	void initLocations();
	void initDirectoryObjectLayer();
	void initComputerTreeModel();
	void updateLocationFilterList();

	QString findLocationOfComputer(const QStringList& hostNames, const QList<QHostAddress>& hostAddresses,
								   const QModelIndex& parent) const;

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

	QStringList m_currentLocations;
	QStringList m_locationFilterList;

	QStringList m_localHostNames;
	QList<QHostAddress> m_localHostAddresses;

	const Veyon::Platform::UserFunctions::UserProperty m_guestUserProperty;
	const QString m_guestUserValue;
};
