// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHash>
#include <QSet>

#include "DirectoryBrokerMessage.h"
#include "ObjectDirectory.h"

#include <memory>

class DirectoryBrokerClient;

// Network object directory of components that must not run a directory requiring secrets
// (04-directory-broker.md §3): the model is filled from the directory broker (update() and
// fetchObjects() asynchronously, the query functions synchronously). While the broker is not
// available the root contains a label object describing the error, the query functions
// return empty results and the try…() variants std::nullopt (fail closed). Objects which have been
// loaded once are kept while the broker is not available (next to the label) and updated in place
// when it answers again, so that the users of the model do not lose them during an outage. The objects of a location
// which could not be fetched because the broker was busy or not reachable are requested again
// after a growing delay and, after several failed attempts, with every further update(). Every
// successful update() also requests the objects of the locations loaded before again, with low
// priority and in place, so that computers added or removed in the directory are noticed.
class VEYON_CORE_EXPORT RemoteObjectDirectory : public ObjectDirectory
{
	Q_OBJECT
public:
	RemoteObjectDirectory(const std::shared_ptr<DirectoryBrokerClient>& client, QObject* parent);

	QVariant queryObjectAttribute(DirectoryObject::Uid objectUid, DirectoryObject::Attribute attribute) override;
	DirectoryObjectList queryObjects(DirectoryObject::Type type,
									 DirectoryObject::Attribute attribute, const QVariant& value) override;
	DirectoryObjectList queryParents(const DirectoryObject& child) override;

	std::optional<DirectoryObjectList> tryQueryObjects(DirectoryObject::Type type,
													   DirectoryObject::Attribute attribute, const QVariant& value) override;
	std::optional<DirectoryObjectList> tryQueryParents(const DirectoryObject& child) override;

	void update() override;
	void fetchObjects(const DirectoryObject& object) override;

	// asynchronous variants of the query functions, answered before waiting requests for the objects of
	// locations; the handler is called with std::nullopt if the directory could not be queried
	using ObjectsHandler = std::function<void(const std::optional<DirectoryObjectList>& objects)>;
	void queryObjectsAsync(DirectoryObject::Type type, DirectoryObject::Attribute attribute, const QString& value,
						   const ObjectsHandler& handler);
	void queryParentsAsync(const DirectoryObject& child, const ObjectsHandler& handler);

	// requests the objects of a location before those of other locations, e.g. because the user is
	// waiting for them
	void prioritizeFetch(DirectoryObject::Uid objectUid);

	// whether objects of locations have been requested for the first time and neither arrived nor been
	// given up yet; refreshing the objects of locations loaded before does not count
	bool hasPendingFetches() const;

	// whether the objects of all locations have been received (they may be refreshed at the moment)
	bool isCompletelyLoaded() const;

	// whether the objects of a location could not be received, so that it is shown without objects
	// until a later update succeeds in requesting them
	bool hasFailedFetches() const
	{
		return m_failedFetches.isEmpty() == false;
	}

	// whether an object with this UID has been received
	bool containsObject(DirectoryObject::Uid objectUid) const;

	enum class Status {
		Idle,		// nothing requested yet
		Connecting, // first update or retry pending: the root contains a busy label
		Ready,
		Failed, // the root contains an error label, see errorString()
	};

	Status status() const
	{
		return m_status;
	}

	// whether the objects of the directory have been received at least once
	bool hasLoadedObjects() const
	{
		return m_objectsLoaded;
	}

	// asks the broker again after a failure, showing the busy label meanwhile
	void retry();

	// empty while the broker answers
	const QString& errorString() const
	{
		return m_errorString;
	}

	int generation() const
	{
		return m_generation;
	}

	// tests: delay before the objects of a location are requested again for the first time
	void setFetchRetryDelay(int delay)
	{
		m_fetchRetryDelay = delay;
	}

private:
	static constexpr int DefaultFetchRetryDelay = 2000;
	static constexpr int MaximumFetchAttempts = 6;

	struct FailedFetch
	{
		DirectoryObject object;
		int attempts = 0;
		bool retryScheduled = false;
	};

	using Priority = DirectoryBrokerClient::Priority;

	void startFetch(const DirectoryObject& object, Priority priority = Priority::Normal, bool refresh = false);
	bool areObjectsPopulated(const DirectoryObject& parent) const;
	void finishFetch(const DirectoryObject& object, const std::optional<DirectoryObjectList>& objects,
					 const DirectoryBrokerMessage::Reply& reply);
	void retryFetch(DirectoryObject::Uid objectUid);
	void retryFailedFetches();
	bool hasObject(const DirectoryObject& object) const;

	void setStatus(Status status);
	void showLabel(const QString& text);
	void fetchPopulatedObjects(const DirectoryObject& parent, Priority priority);
	void setError(const QString& errorString);
	void clearError();

	static std::optional<DirectoryObjectList> toObjects(const std::optional<QVariantList>& items);

	const std::shared_ptr<DirectoryBrokerClient> m_client;

	bool m_updatePending = false;
	bool m_objectsLoaded = false;
	QSet<DirectoryObject::Uid> m_pendingFetches;
	// those of the pending requests which refresh the objects of locations loaded before
	QSet<DirectoryObject::Uid> m_refreshFetches;
	QHash<DirectoryObject::Uid, FailedFetch> m_failedFetches;
	int m_fetchRetryDelay = DefaultFetchRetryDelay;
	QString m_errorString;
	int m_generation = -1;
	Status m_status = Status::Idle;

Q_SIGNALS:
	void statusChanged();
	// a request for the objects of a location has been answered or has failed
	void fetchFinished();
};
