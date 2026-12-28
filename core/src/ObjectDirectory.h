// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHash>
#include <QObject>

#include "DirectoryObject.h"

#include <functional>
#include <optional>

class QTimer;

class VEYON_CORE_EXPORT ObjectDirectory : public QObject
{
	Q_OBJECT
public:
	enum {
		MinimumUpdateInterval = 10,
		DefaultUpdateInterval = 60,
		MaximumUpdateInterval = 3600
	};

	explicit ObjectDirectory(QObject* parent);

	void setUpdateInterval(int interval);

	const DirectoryObjectList& objects(const DirectoryObject& parent) const;

	const DirectoryObject& object(DirectoryObject::ModelId parent, DirectoryObject::ModelId object) const;
	int index(DirectoryObject::ModelId parent, DirectoryObject::ModelId child) const;
	int childCount(DirectoryObject::ModelId parent) const;
	DirectoryObject::ModelId childId(DirectoryObject::ModelId parent, int index) const;
	DirectoryObject::ModelId parentId(DirectoryObject::ModelId child) const;

	DirectoryObject::ModelId rootId() const;

	const DirectoryObject& rootObject() const
	{
		return m_rootObject;
	}

	virtual QVariant queryObjectAttribute(DirectoryObject::Uid objectUid, DirectoryObject::Attribute attribute);
	virtual DirectoryObjectList queryObjects(DirectoryObject::Type type,
											 DirectoryObject::Attribute attribute, const QVariant& value);
	virtual DirectoryObjectList queryParents(const DirectoryObject& child);

	// like queryObjects()/queryParents(), but return std::nullopt if the directory could not be
	// queried (e.g. directory or broker not available) so that access control can fail closed
	virtual std::optional<DirectoryObjectList> tryQueryObjects(DirectoryObject::Type type,
															   DirectoryObject::Attribute attribute, const QVariant& value);
	virtual std::optional<DirectoryObjectList> tryQueryParents(const DirectoryObject& child);

	// false for directories that find hosts (e.g. by scanning networks) instead of knowing them: their
	// addresses do not identify a computer, TLS peers are identified by their certificates
	// (05-tls.md §5.7); such directories never provide DnsHostName either
	virtual bool addressesAreAuthoritative() const
	{
		return true;
	}

	// veyon-service never resolves host names sent by clients (the session server sends the FQDN),
	// so that a client cannot block the directory worker with name lookups: host addresses are
	// then compared as they are (a fully qualified name also without its domain)
	void setHostNameResolutionEnabled(bool enabled)
	{
		m_hostNameResolutionEnabled = enabled;
	}

	bool isHostNameResolutionEnabled() const
	{
		return m_hostNameResolutionEnabled;
	}

	virtual void update() = 0;
	virtual void fetchObjects(const DirectoryObject& object);

	// whether the last update() or fetchObjects() could not query the directory completely, i.e.
	// the objects are incomplete and must not be presented as the current state
	bool hasUpdateFailed() const
	{
		return m_updateFailed;
	}

protected:
	void setUpdateFailed(bool failed)
	{
		m_updateFailed = failed;
	}

	using DirectoryObjectFilter = std::function<bool(const DirectoryObject&)>;

	bool hasObjects() const;
	void addOrUpdateObject(const DirectoryObject& directoryObject, const DirectoryObject& parent);
	void removeObjects(const DirectoryObject& parent, const DirectoryObjectFilter& removeObjectFilter);
	void replaceObjects(const DirectoryObjectList& objects, const DirectoryObject& parent);
	void setObjectPopulated(const DirectoryObject& directoryObject);
	void propagateChildObjectChange(DirectoryObject::ModelId objectId, int depth = 0);
	void removeChildObjects(DirectoryObject::ModelId parentId);
	void propagateChildObjectChanges();

private:
	static constexpr auto ObjectChangePropagationTimeout = 100;

	QTimer* m_updateTimer;
	QTimer* m_propagateChangedObjectsTimer;
	QHash<DirectoryObject::ModelId, DirectoryObjectList> m_objects;
	// parent of every object, so that views do not have to search all objects for it
	QHash<DirectoryObject::ModelId, DirectoryObject::ModelId> m_parentIds;
	DirectoryObject m_invalidObject;
	DirectoryObject m_rootObject;
	DirectoryObjectList m_defaultObjectList;
	QList<DirectoryObject::ModelId> m_changedObjectIds;
	bool m_updateFailed = false;
	bool m_hostNameResolutionEnabled = true;

Q_SIGNALS:
	void objectsAboutToBeInserted(DirectoryObject::ModelId parentId, int index, int count);
	void objectsInserted();
	void objectsAboutToBeRemoved(DirectoryObject::ModelId parentId, int index, int count);
	void objectsRemoved();
	void objectChanged(DirectoryObject::ModelId parentId, int index);
};
