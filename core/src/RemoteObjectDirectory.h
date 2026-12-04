// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QSet>

#include "ObjectDirectory.h"

#include <memory>

class DirectoryBrokerClient;

// Network object directory of components that must not run a directory requiring secrets
// (04-directory-broker.md §3): the model is filled from the directory broker (update() and
// fetchObjects() asynchronously, the query functions synchronously). While the broker is not
// available the root contains a single label object describing the error, the query functions
// return empty results and the try…() variants std::nullopt (fail closed).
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

	enum class Status {
		Idle,		// nothing requested yet
		Connecting, // first update pending: the root contains a busy label
		Ready,
		Failed, // the root contains an error label, see errorString()
	};

	Status status() const
	{
		return m_status;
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

private:
	void setStatus(Status status);
	void setError(const QString& errorString);
	void clearError();

	static std::optional<DirectoryObjectList> toObjects(const std::optional<QVariantList>& items);

	const std::shared_ptr<DirectoryBrokerClient> m_client;

	bool m_updatePending = false;
	QSet<DirectoryObject::Uid> m_pendingFetches;
	QString m_errorString;
	int m_generation = -1;
	Status m_status = Status::Idle;

Q_SIGNALS:
	void statusChanged();
};
