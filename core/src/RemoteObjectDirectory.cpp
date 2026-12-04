// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPointer>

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
		replaceObjects({DirectoryObject(DirectoryObject::Type::Label, tr("Connecting to directory service…"))}, rootObject());
		setObjectPopulated(rootObject());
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
		replaceObjects({DirectoryObject(DirectoryObject::Type::Label, tr("Connecting to directory service…"))}, rootObject());
		setObjectPopulated(rootObject());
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

		directory->clearError();
		directory->setStatus(Status::Ready);
		directory->m_generation = reply.arguments.value(Key::Generation).toInt();
		directory->replaceObjects(*objects, directory->rootObject());
		directory->setObjectPopulated(directory->rootObject());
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

	if (m_pendingFetches.contains(object.uid()))
	{
		return;
	}

	m_pendingFetches.insert(object.uid());

	const QPointer<RemoteObjectDirectory> directory(this);
	m_client->requestListAsync(Command::DirectoryFetchObjects, {{Key::ObjectUid, object.uid().toString()}},
							   [directory, object](const std::optional<QVariantList>& items, const DirectoryBrokerClient::Reply& reply) {
		if (directory.isNull())
		{
			return;
		}

		directory->m_pendingFetches.remove(object.uid());

		const auto objects = toObjects(items);
		if (objects.has_value())
		{
			directory->replaceObjects(*objects, object);
		}
		else
		{
			vWarning() << "failed to fetch objects of" << object.name() << reply.errorCode() << reply.errorMessage();
		}

		// also on failure, otherwise views would request the objects over and over again
		directory->setObjectPopulated(object);
	});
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

	// persistent, visible error state instead of the (possibly stale) objects
	replaceObjects({DirectoryObject(DirectoryObject::Type::Label, tr("Directory not available: %1").arg(message))}, rootObject());
	setObjectPopulated(rootObject());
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
