// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPointer>
#include <QTimer>

#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerLimits.h"
#include "RemoteObjectDirectory.h"


using namespace DirectoryBrokerProtocol;


RemoteObjectDirectory::RemoteObjectDirectory(const std::shared_ptr<DirectoryBrokerClient>& client, QObject* parent) :
	ObjectDirectory(parent),
	m_client(client)
{
}



QVariant RemoteObjectDirectory::queryObjectAttribute(DirectoryObject::Uid objectUid, DirectoryObject::Attribute attribute)
{
	const auto reply = m_client->request(Command::DirectoryQueryObjectAttribute,
										 {{Key::ObjectUid, objectUid.toString()},
										  {Key::Attribute, DirectoryBrokerMessage::attributeName(attribute)}});
	const auto value = reply.arguments.value(Key::Value);
	if (reply.isError() || value.userType() != QMetaType::QString ||
		value.toString().size() > DirectoryBrokerLimits::MaximumReplyStringSize)
	{
		vWarning() << "attribute" << attribute << "of object" << objectUid << "not available";
		return {};
	}

	return value.toString();
}



DirectoryObjectList RemoteObjectDirectory::queryObjects(DirectoryObject::Type type,
														DirectoryObject::Attribute attribute, const QVariant& value)
{
	return tryQueryObjects(type, attribute, value).value_or(DirectoryObjectList{});
}



DirectoryObjectList RemoteObjectDirectory::queryParents(const DirectoryObject& child)
{
	return tryQueryParents(child).value_or(DirectoryObjectList{});
}



std::optional<DirectoryObjectList> RemoteObjectDirectory::tryQueryObjects(DirectoryObject::Type type,
																		  DirectoryObject::Attribute attribute,
																		  const QVariant& value)
{
	const auto valueString = value.toString();
	if (DirectoryBrokerMessage::isValidString(valueString) == false)
	{
		vWarning() << "invalid query value";
		return {};
	}

	QVariantMap arguments{{Key::Type, DirectoryBrokerMessage::typeName(type)},
						  {Key::Attribute, DirectoryBrokerMessage::attributeName(attribute)}};
	if (valueString.isEmpty() == false)
	{
		arguments[Key::Value] = valueString;
	}

	return toObjects(m_client->requestList(Command::DirectoryQueryObjects, arguments));
}



std::optional<DirectoryObjectList> RemoteObjectDirectory::tryQueryParents(const DirectoryObject& child)
{
	return toObjects(m_client->requestList(Command::DirectoryQueryParents, {{Key::ObjectUid, child.uid().toString()}}));
}



void RemoteObjectDirectory::retry()
{
	if (m_status == Status::Failed)
	{
		// the busy label replaces the error label until the broker answers, also if an update (timer,
		// F5) is already pending: its answer is the one awaited, update() sends no second request
		clearError();
		setStatus(Status::Connecting);
		showLabel(tr("Connecting to directory service…"));
		update();
	}
}



void RemoteObjectDirectory::update()
{
	if (m_updatePending)
	{
		return;
	}

	m_updatePending = true;

	if (m_status == Status::Idle)
	{
		// busy item until the first answer; a later failure replaces it by the error label
		setStatus(Status::Connecting);
		showLabel(tr("Connecting to directory service…"));
	}

	const QPointer<RemoteObjectDirectory> directory(this);
	// before all waiting requests for the objects of locations: the state of the directory is shown to the user
	m_client->requestListAsync(Command::DirectoryUpdate, {},
							   [directory](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		if (directory.isNull())
		{
			return;
		}

		directory->m_updatePending = false;

		const auto objects = toObjects(items);
		if (objects.has_value() == false)
		{
			directory->setError(reply.isError() ? reply.errorMessage() : tr("invalid reply"));
			return;
		}

		// after an outage or a restart of the service (its generation starts again) the objects of the
		// locations may have changed and the service no longer knows the ones it had returned
		const auto generation = reply.arguments.value(Key::Generation).toInt();
		const auto refreshLocations = directory->m_objectsLoaded &&
			(directory->m_status != Status::Ready || generation < directory->m_generation);

		directory->clearError();
		directory->m_generation = generation;
		directory->m_objectsLoaded = true;
		// in place: objects which have not changed keep their state and their child objects, the label
		// is removed
		directory->replaceObjects(*objects, directory->rootObject());
		directory->setObjectPopulated(directory->rootObject());
		directory->setStatus(Status::Ready);
		directory->retryFailedFetches();
		// computers may have been added to or removed from the locations loaded before: behind all
		// other requests unless the objects are known to be outdated
		directory->fetchPopulatedObjects(directory->rootObject(), refreshLocations ? Priority::Normal : Priority::Low);
	}, Priority::High);
}



void RemoteObjectDirectory::queryObjectsAsync(DirectoryObject::Type type, DirectoryObject::Attribute attribute,
											  const QString& value, const ObjectsHandler& handler)
{
	if (DirectoryBrokerMessage::isValidString(value) == false)
	{
		QTimer::singleShot(0, this, [handler]() { handler(std::nullopt); });
		return;
	}

	QVariantMap arguments{{Key::Type, DirectoryBrokerMessage::typeName(type)},
						  {Key::Attribute, DirectoryBrokerMessage::attributeName(attribute)}};
	if (value.isEmpty() == false)
	{
		arguments[Key::Value] = value;
	}

	const QPointer<RemoteObjectDirectory> directory(this);
	m_client->requestListAsync(Command::DirectoryQueryObjects, arguments,
							   [directory, handler](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		Q_UNUSED(reply)
		if (directory)
		{
			handler(toObjects(items));
		}
	}, Priority::High);
}



void RemoteObjectDirectory::queryParentsAsync(const DirectoryObject& child, const ObjectsHandler& handler)
{
	const QPointer<RemoteObjectDirectory> directory(this);
	m_client->requestListAsync(Command::DirectoryQueryParents, {{Key::ObjectUid, child.uid().toString()}},
							   [directory, handler](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		Q_UNUSED(reply)
		if (directory)
		{
			handler(toObjects(items));
		}
	}, Priority::High);
}



void RemoteObjectDirectory::prioritizeFetch(DirectoryObject::Uid objectUid)
{
	const auto objectId = DirectoryObject(DirectoryObject::Type::None, {}, {}, {}, {}, objectUid).modelId();
	const auto object = this->object(parentId(objectId), objectId);
	if (object.isContainer() == false || object.uid() != objectUid || m_failedFetches.value(objectUid).retryScheduled)
	{
		return;
	}

	if (m_pendingFetches.contains(objectUid))
	{
		m_client->raisePriority(Command::DirectoryFetchObjects, {{Key::ObjectUid, objectUid.toString()}}, Priority::High);
	}
	else if (object.isPopulated() == false)
	{
		startFetch(object, Priority::High);
	}
}



bool RemoteObjectDirectory::hasPendingFetches() const
{
	// all refreshes are pending requests
	if (m_pendingFetches.size() > m_refreshFetches.size())
	{
		return true;
	}

	for (const auto& failedFetch : m_failedFetches)
	{
		if (failedFetch.retryScheduled)
		{
			return true;
		}
	}

	return false;
}



bool RemoteObjectDirectory::isCompletelyLoaded() const
{
	return m_status == Status::Ready && hasPendingFetches() == false && m_failedFetches.isEmpty() &&
		areObjectsPopulated(rootObject());
}



bool RemoteObjectDirectory::containsObject(DirectoryObject::Uid objectUid) const
{
	return hasObject(DirectoryObject(DirectoryObject::Type::None, {}, {}, {}, {}, objectUid));
}



bool RemoteObjectDirectory::areObjectsPopulated(const DirectoryObject& parent) const
{
	const auto& children = objects(parent);
	for (const auto& child : children)
	{
		if (child.isContainer() && (child.isPopulated() == false || areObjectsPopulated(child) == false))
		{
			return false;
		}
	}

	return true;
}



void RemoteObjectDirectory::fetchObjects(const DirectoryObject& object)
{
	if (object.type() == DirectoryObject::Type::Root)
	{
		// the objects of the root are requested once and from then on with update() only
		if (m_status == Status::Idle)
		{
			update();
		}
		return;
	}

	if (object.isContainer() == false)
	{
		setObjectPopulated(object);
		return;
	}

	// a failed request is repeated by retryFetch(), not by the views asking again
	if (m_pendingFetches.contains(object.uid()) || m_failedFetches.value(object.uid()).retryScheduled)
	{
		return;
	}

	startFetch(object);
}



void RemoteObjectDirectory::startFetch(const DirectoryObject& object, Priority priority, bool refresh)
{
	m_pendingFetches.insert(object.uid());
	if (refresh)
	{
		m_refreshFetches.insert(object.uid());
	}

	const QPointer<RemoteObjectDirectory> directory(this);
	m_client->requestListAsync(Command::DirectoryFetchObjects, {{Key::ObjectUid, object.uid().toString()}},
							   [directory, object](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		if (directory)
		{
			directory->finishFetch(object, toObjects(items), reply);
			Q_EMIT directory->fetchFinished();
		}
	}, priority);
}



void RemoteObjectDirectory::finishFetch(const DirectoryObject& object, const std::optional<DirectoryObjectList>& objects,
										const DirectoryBrokerMessage::Reply& reply)
{
	m_pendingFetches.remove(object.uid());
	m_refreshFetches.remove(object.uid());

	// removed meanwhile, e.g. replaced by the error label
	if (hasObject(object) == false)
	{
		m_failedFetches.remove(object.uid());
		return;
	}

	if (objects.has_value())
	{
		m_failedFetches.remove(object.uid());
		replaceObjects(*objects, object);
		setObjectPopulated(object);
		return;
	}

	vWarning() << "failed to fetch objects of" << object.name() << reply.errorCode() << reply.errorMessage();

	// the objects loaded before are kept, the next update() asks for them again
	if (this->object(parentId(object.modelId()), object.modelId()).isPopulated() && m_failedFetches.contains(object.uid()) == false)
	{
		return;
	}

	auto& failedFetch = m_failedFetches[object.uid()];
	failedFetch.object = object;
	++failedFetch.attempts;

	// the broker being busy or not reachable must not leave the location empty
	const auto isTransientError = reply.errorCode() == Error::RateLimited || reply.errorCode() == Error::Timeout ||
		reply.errorCode() == Error::Unavailable;
	if (isTransientError && failedFetch.attempts < MaximumFetchAttempts)
	{
		failedFetch.retryScheduled = true;
		const auto objectUid = object.uid();
		QTimer::singleShot(m_fetchRetryDelay << (failedFetch.attempts - 1), this, [this, objectUid]() { retryFetch(objectUid); });
		return;
	}

	// otherwise views would request the objects over and over again; the next update() tries again
	failedFetch.retryScheduled = false;
	setObjectPopulated(object);
}



void RemoteObjectDirectory::retryFetch(DirectoryObject::Uid objectUid)
{
	const auto it = m_failedFetches.find(objectUid);
	if (it == m_failedFetches.end() || it->retryScheduled == false)
	{
		return;
	}

	it->retryScheduled = false;

	const auto object = it->object;
	if (hasObject(object) == false)
	{
		// nothing is pending for this object any longer
		m_failedFetches.erase(it);
		Q_EMIT fetchFinished();
		return;
	}

	if (m_pendingFetches.contains(objectUid) == false)
	{
		startFetch(object);
	}
}



void RemoteObjectDirectory::retryFailedFetches()
{
	const auto failedFetches = m_failedFetches;
	auto objectsRemoved = false;
	for (auto it = failedFetches.constBegin(), end = failedFetches.constEnd(); it != end; ++it)
	{
		if (hasObject(it->object) == false)
		{
			m_failedFetches.remove(it.key());
			objectsRemoved = true;
		}
		else if (it->retryScheduled == false && m_pendingFetches.contains(it.key()) == false)
		{
			m_failedFetches[it.key()].attempts = 0;
			startFetch(it->object);
		}
	}

	if (objectsRemoved)
	{
		Q_EMIT fetchFinished();
	}
}



bool RemoteObjectDirectory::hasObject(const DirectoryObject& object) const
{
	// the id of the root is also returned for objects which do not exist
	return index(parentId(object.modelId()), object.modelId()) >= 0;
}



void RemoteObjectDirectory::setError(const QString& errorString)
{
	const auto message = errorString.isEmpty() ? tr("unknown error") : errorString;

	if (m_errorString != message)
	{
		vWarning() << "directory not available:" << message;
	}

	m_errorString = message;
	setStatus(Status::Failed);

	// persistent, visible error state
	showLabel(tr("Directory not available: %1").arg(message));
}



void RemoteObjectDirectory::showLabel(const QString& text)
{
	const DirectoryObject label(DirectoryObject::Type::Label, text);

	if (m_objectsLoaded)
	{
		// next to the objects loaded before: they may be outdated, but computers must not disappear
		// from the model (and lose their connections and running features) during an outage
		removeObjects(rootObject(), [&label](const DirectoryObject& object) {
			return object.type() == DirectoryObject::Type::Label && (object == label) == false;
		});
		addOrUpdateObject(label, rootObject());
	}
	else
	{
		replaceObjects({label}, rootObject());
	}

	setObjectPopulated(rootObject());
}



void RemoteObjectDirectory::fetchPopulatedObjects(const DirectoryObject& parent, Priority priority)
{
	// a refresh which takes longer than the time between two updates is not started over and over again
	if (priority == Priority::Low && parent.type() == DirectoryObject::Type::Root && m_refreshFetches.isEmpty() == false)
	{
		return;
	}

	const auto children = objects(parent);
	for (const auto& child : children)
	{
		if (child.isContainer() == false)
		{
			continue;
		}

		fetchPopulatedObjects(child, priority);

		// all others are fetched when they are asked for
		if (child.isPopulated() && m_pendingFetches.contains(child.uid()) == false &&
			m_failedFetches.value(child.uid()).retryScheduled == false)
		{
			startFetch(child, priority, true);
		}
	}
}



void RemoteObjectDirectory::setStatus(Status status)
{
	if (m_status != status)
	{
		m_status = status;
		Q_EMIT statusChanged();
	}
}



void RemoteObjectDirectory::clearError()
{
	m_errorString.clear();
}



std::optional<DirectoryObjectList> RemoteObjectDirectory::toObjects(const std::optional<QVariantList>& items)
{
	if (items.has_value() == false)
	{
		return {};
	}

	DirectoryObjectList objects;
	objects.reserve(items->size());

	for (const auto& item : *items)
	{
		const auto object = DirectoryBrokerMessage::objectFromVariant(item);
		if (object.has_value() == false)
		{
			vWarning() << "malformed object in directory broker reply";
			return {};
		}
		objects.append(*object);
	}

	return objects;
}
