// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QThread>

#include "DirectoryBrokerService.h"
#include "ObjectDirectory.h"
#include "ObjectDirectoryPluginInterface.h"
#include "UserGroupsBackendInterface.h"

#include <atomic>

// Directory and user-groups backend for broker tests without LDAP (04-directory-broker.md §7):
// requires secrets like the LDAP plugin, generates locations × hosts and groups, and counts
// instantiations and queries so that tests can assert it is never used where it must not be.

// sleeps like a slow LDAP query, aborted cooperatively like LdapClient does
inline bool dummyBackendDelay(int delay)
{
	// measured: a sleep may take considerably longer than requested (e.g. timer coalescing on macOS), so
	// adding up the nominal sleep durations would make the delay much longer than intended
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < delay)
	{
		if (DirectoryBrokerService::isCurrentRequestCancelled())
		{
			return false;
		}
		QThread::msleep(ulong(qBound(qint64(1), qint64(delay) - timer.elapsed(), qint64(10))));
	}

	return true;
}



class DummyObjectDirectory : public ObjectDirectory
{
public:
	DummyObjectDirectory(int locationCount, int hostsPerLocation, QObject* parent) :
		ObjectDirectory(parent),
		m_locationCount(locationCount),
		m_hostsPerLocation(hostsPerLocation)
	{
	}

	static DirectoryObject location(int index)
	{
		return DirectoryObject(DirectoryObject::Type::Location, QStringLiteral("Room %1").arg(index), {}, {},
							   QStringLiteral("ou=room%1,dc=example,dc=org").arg(index));
	}

	static DirectoryObject host(int locationIndex, int hostIndex)
	{
		const auto name = QStringLiteral("pc%1-%2").arg(locationIndex).arg(hostIndex);
		return DirectoryObject(DirectoryObject::Type::Host, name, name + QStringLiteral(".example.org"),
							   QStringLiteral("00:11:22:33:%1:%2").arg(locationIndex % 100, 2, 10, QLatin1Char('0')).arg(hostIndex % 100, 2, 10, QLatin1Char('0')),
							   QStringLiteral("cn=%1,ou=room%2,dc=example,dc=org").arg(name).arg(locationIndex),
							   {}, location(locationIndex).uid());
	}

	void update() override
	{
		++updateCount;
		usedThreads.append(QThread::currentThread());
		const auto completed = dummyBackendDelay(updateDelay);

		// a failing directory delivers an incomplete tree
		DirectoryObjectList locations;
		for (int locationIndex = 0; locationIndex < (updateFails ? m_locationCount / 2 : m_locationCount); ++locationIndex)
		{
			locations.append(location(locationIndex));
		}
		replaceObjects(locations, rootObject());
		setUpdateFailed(updateFails || completed == false);
	}

	void fetchObjects(const DirectoryObject& object) override
	{
		usedThreads.append(QThread::currentThread());

		for (int locationIndex = 0; locationIndex < m_locationCount; ++locationIndex)
		{
			if (object.uid() == location(locationIndex).uid())
			{
				DirectoryObjectList hosts;
				for (int hostIndex = 0; hostIndex < m_hostsPerLocation; ++hostIndex)
				{
					hosts.append(host(locationIndex, hostIndex));
				}
				replaceObjects(hosts, object);
			}
		}

		setObjectPopulated(object);
	}

	DirectoryObjectList queryObjects(DirectoryObject::Type type, DirectoryObject::Attribute attribute, const QVariant& value) override
	{
		usedThreads.append(QThread::currentThread());
		lastQueryValue = value.toString();

		if (dummyBackendDelay(delay) == false)
		{
			++abortedQueries;
			return {};
		}

		DirectoryObjectList objects;
		for (int locationIndex = 0; locationIndex < m_locationCount; ++locationIndex)
		{
			if (type == DirectoryObject::Type::Location || type == DirectoryObject::Type::None)
			{
				objects.append(location(locationIndex));
			}
			if (type == DirectoryObject::Type::Host || type == DirectoryObject::Type::None)
			{
				for (int hostIndex = 0; hostIndex < m_hostsPerLocation; ++hostIndex)
				{
					const auto hostObject = host(locationIndex, hostIndex);
					if (attribute == DirectoryObject::Attribute::None ||
						hostObject.isAttributeValueEqual(attribute, value, Qt::CaseInsensitive))
					{
						objects.append(hostObject);
					}
				}
			}
		}

		return objects;
	}

	std::optional<DirectoryObjectList> tryQueryObjects(DirectoryObject::Type type, DirectoryObject::Attribute attribute,
													   const QVariant& value) override
	{
		if (available == false)
		{
			return {};
		}
		const auto objects = queryObjects(type, attribute, value);
		// an aborted query failed (like an abandoned LDAP search)
		if (DirectoryBrokerService::isCurrentRequestCancelled())
		{
			return {};
		}
		return objects;
	}

	DirectoryObjectList queryParents(const DirectoryObject& child) override
	{
		usedThreads.append(QThread::currentThread());

		for (int locationIndex = 0; locationIndex < m_locationCount; ++locationIndex)
		{
			if (child.parentUid() == location(locationIndex).uid())
			{
				return {location(locationIndex)};
			}
		}

		return {};
	}

	std::optional<DirectoryObjectList> tryQueryParents(const DirectoryObject& child) override
	{
		if (available == false)
		{
			return {};
		}
		return queryParents(child);
	}

	std::atomic<int> updateCount{0};
	std::atomic<int> updateDelay{0};
	std::atomic<bool> updateFails{false};
	std::atomic<int> abortedQueries{0};
	std::atomic<int> delay{0};
	std::atomic<bool> available{true};
	QList<QThread*> usedThreads;
	QString lastQueryValue;

private:
	const int m_locationCount;
	const int m_hostsPerLocation;
};



class DummyDirectoryPlugin : public ObjectDirectoryPluginInterface, public UserGroupsBackendInterface
{
public:
	DummyDirectoryPlugin(int locationCount = 2, int hostsPerLocation = 3, int groupCount = 3) :
		m_locationCount(locationCount),
		m_hostsPerLocation(hostsPerLocation),
		m_groupCount(groupCount)
	{
	}

	QString directoryName() const override
	{
		return QStringLiteral("Dummy directory");
	}

	ObjectDirectory* createObjectDirectory(QObject* parent) override
	{
		++directoryInstantiations;
		return new DummyObjectDirectory(m_locationCount, m_hostsPerLocation, parent);
	}

	bool requiresSecrets() const override
	{
		return true;
	}

	QString userGroupsBackendName() const override
	{
		return QStringLiteral("Dummy user groups");
	}

	void reloadConfiguration() override
	{
	}

	QStringList userGroups(bool queryDomainGroups) override
	{
		Q_UNUSED(queryDomainGroups)
		++userGroupsQueries;

		QStringList groups;
		for (int index = 0; index < m_groupCount; ++index)
		{
			groups.append(QStringLiteral("group%1").arg(index));
		}
		return groups;
	}

	QStringList groupsOfUser(const QString& username, bool queryDomainGroups) override
	{
		Q_UNUSED(queryDomainGroups)
		++userGroupsQueries;
		lastUsername = username;

		dummyBackendDelay(delay);

		return userGroups(false).mid(0, 2);
	}

	std::optional<QStringList> tryQueryGroupsOfUser(const QString& username, bool queryDomainGroups) override
	{
		if (available == false)
		{
			return {};
		}
		return groupsOfUser(username, queryDomainGroups);
	}

	QString userGroupSecurityIdentifier(const QString& groupName) override
	{
		++userGroupsQueries;
		return QStringLiteral("S-1-5-21-%1").arg(groupName.size());
	}

	std::atomic<int> directoryInstantiations{0};
	std::atomic<int> userGroupsQueries{0};
	std::atomic<int> delay{0};
	std::atomic<bool> available{true};
	QString lastUsername;

private:
	const int m_locationCount;
	const int m_hostsPerLocation;
	const int m_groupCount;
};
