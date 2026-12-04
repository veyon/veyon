// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QJsonObject>
#include <QString>
#include <QUuid>

#include "HashList.h"
#include "VeyonCore.h"

class VEYON_CORE_EXPORT DirectoryObject
{
	Q_GADGET
public:
	using Uid = QUuid;
	using Name = QString;
	using ModelId = quintptr;

	enum class Type {
		None,
		Root,
		Location,
		Host,
		Label,
		DesktopGroup
	};
	Q_ENUM(Type)

	enum class Attribute {
		None,
		Type,
		Name,
		HostAddress,
		MacAddress,
		DirectoryAddress,
		Uid,
		ParentUid,
		DnsHostName,
	};
	Q_ENUM(Attribute)

	DirectoryObject(const DirectoryObject& other);
	explicit DirectoryObject(Type type = Type::None,
							 const Name& name = {},
							 const QString& hostAddress = {},
							 const QString& macAddress = {},
							 const QString& directoryAddress = {},
							 Uid uid = {},
							 Uid parentUid = {});
	// AddressIsAuthoritative is not taken from JSON: a directory's own data (e.g. the builtin
	// directory's configuration) must not mark its objects; it is set by the directory
	// (ObjectDirectory::addressesAreAuthoritative()) or, for objects passed on by the directory
	// broker, by DirectoryBrokerMessage::objectFromVariant()
	explicit DirectoryObject(const QJsonObject& jsonObject);
	~DirectoryObject() = default;

	DirectoryObject& operator=(const DirectoryObject& other);

	bool operator==(const DirectoryObject& other) const;
	bool exactMatch(const DirectoryObject& other) const;

	bool isValid() const
	{
		return type() != Type::None;
	}

	bool isPopulated() const
	{
		return m_populated;
	}

	void setPopulated()
	{
		m_populated = true;
	}

	const Uid& uid() const
	{
		return m_uid;
	}

	const Uid& parentUid() const
	{
		return m_parentUid;
	}

	void setParentUid(Uid parentUid)
	{
		m_parentUid = parentUid;
	}

	ModelId modelId() const;

	Type type() const
	{
		return m_type;
	}

	bool isContainer() const
	{
		return isContainer(type());
	}

	static bool isContainer(Type type)
	{
		return type == Type::Location ||
			type == Type::DesktopGroup;
	}

	const Name& name() const
	{
		return m_name;
	}

	const QString& hostAddress() const
	{
		return m_hostAddress;
	}

	const QString& macAddress() const
	{
		return m_macAddress;
	}

	const QString& directoryAddress() const
	{
		return m_directoryAddress;
	}

	// the computer's DNS name as declared by the directory itself (e.g. an LDAP attribute that holds
	// it), never derived from the display name; used to verify TLS peers reached by IP address
	// (05-tls.md §5.1/§5.2). Empty if the directory has no such attribute.
	const QString& dnsHostName() const
	{
		return m_dnsHostName;
	}

	void setDnsHostName(const QString& dnsHostName)
	{
		m_dnsHostName = dnsHostName;
	}

	// false if the directory only found the host at hostAddress() (e.g. a network scan), so the
	// address does not identify it (05-tls.md §5.7, ObjectDirectory::addressesAreAuthoritative())
	bool isAddressAuthoritative() const
	{
		return m_addressIsAuthoritative;
	}

	void setAddressAuthoritative(bool authoritative)
	{
		m_addressIsAuthoritative = authoritative;
	}

	QJsonObject toJson() const;

	QVariant attributeValue(Attribute attribute) const;

	bool isAttributeValueEqual(Attribute attribute, const QVariant& value, Qt::CaseSensitivity cs) const;

private:
	Uid calculateUid() const;

	Type m_type;
	QString m_name;
	QString m_hostAddress;
	QString m_macAddress;
	QString m_directoryAddress;
	QString m_dnsHostName;
	bool m_addressIsAuthoritative = true;
	Uid m_uid;
	Uid m_parentUid;
	bool m_populated;

	static const QUuid directoryObjectNamespace;
};

Q_DECLARE_METATYPE(DirectoryObject::Type)

using DirectoryObjectList = QVector<DirectoryObject>;
using DirectoryObjectUidList = HashList<DirectoryObject::Uid>;
