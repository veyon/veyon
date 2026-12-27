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
		if (refreshLocations)
		{
			directory->fetchPopulatedObjects(directory->rootObject());
		}
	});
}



void RemoteObjectDirectory::fetchObjects(const DirectoryObject& object)
{
	if (object.type() == DirectoryObject::Type::Root)
	{
		update();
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



void RemoteObjectDirectory::startFetch(const DirectoryObject& object)
{
	m_pendingFetches.insert(object.uid());

	const QPointer<RemoteObjectDirectory> directory(this);
	m_client->requestListAsync(Command::DirectoryFetchObjects, {{Key::ObjectUid, object.uid().toString()}},
							   [directory, object](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		if (directory)
		{
			directory->finishFetch(object, toObjects(items), reply);
		}
	});
}



void RemoteObjectDirectory::finishFetch(const DirectoryObject& object, const std::optional<DirectoryObjectList>& objects,
										const DirectoryBrokerMessage::Reply& reply)
{
	m_pendingFetches.remove(object.uid());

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
		m_failedFetches.erase(it);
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
	for (auto it = failedFetches.constBegin(), end = failedFetches.constEnd(); it != end; ++it)
	{
		if (hasObject(it->object) == false)
		{
			m_failedFetches.remove(it.key());
		}
		else if (it->retryScheduled == false && m_pendingFetches.contains(it.key()) == false)
		{
			m_failedFetches[it.key()].attempts = 0;
			startFetch(it->object);
		}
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



void RemoteObjectDirectory::fetchPopulatedObjects(const DirectoryObject& parent)
{
	const auto children = objects(parent);
	for (const auto& child : children)
	{
		if (child.isContainer() == false)
		{
			continue;
		}

		fetchPopulatedObjects(child);

		// all others are fetched when they are asked for
		if (child.isPopulated() && m_pendingFetches.contains(child.uid()) == false &&
			m_failedFetches.value(child.uid()).retryScheduled == false)
		{
			startFetch(child);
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
