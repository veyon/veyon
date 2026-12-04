// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCryptographicHash>
#include <QJsonObject>

#include "DirectoryObject.h"
#include "HostAddress.h"


const QUuid DirectoryObject::directoryObjectNamespace(QStringLiteral("8a6c479e-243e-4ccb-8e5a-0ddf5cf3c7d0"));


namespace {

// the same as QUuid::createUuidV5(), but with one hash object per thread: with some backends of
// QCryptographicHash creating a hash object is expensive (Qt with OpenSSL 3, e.g. Homebrew's on macOS,
// fetches the algorithm every time, about 100 µs), which made listing large directories exceed the
// time budgets of the directory broker
QUuid nameBasedUuid(const QUuid& namespaceUuid, const QByteArray& name)
{
	thread_local QCryptographicHash hash(QCryptographicHash::Sha1);
	hash.reset();
	hash.addData(namespaceUuid.toRfc4122());
	hash.addData(name);

	auto uuid = QUuid::fromRfc4122(hash.result().left(16));
	// version 5 (name based, SHA-1), variant RFC 4122
	uuid.data3 = ushort((uuid.data3 & 0x0fff) | (5 << 12));
	uuid.data4[0] = uchar((uuid.data4[0] & 0x3f) | 0x80);

	return uuid;
}

}



DirectoryObject::DirectoryObject(const DirectoryObject& other) :
	m_type(other.type()),
	m_name(other.name()),
	m_hostAddress(other.hostAddress()),
	m_macAddress(other.macAddress()),
	m_directoryAddress(other.directoryAddress()),
	m_dnsHostName(other.dnsHostName()),
	m_addressIsAuthoritative(other.isAddressAuthoritative()),
	m_uid(other.uid()),
	m_parentUid(other.parentUid()),
	m_populated(other.isPopulated())
{
}



DirectoryObject::DirectoryObject(DirectoryObject::Type type,
								 const Name& name,
								 const QString& hostAddress,
								 const QString& macAddress,
								 const QString& directoryAddress,
								 Uid uid,
								 Uid parentUid) :
	m_type(type),
	m_name(name),
	m_hostAddress(hostAddress),
	m_macAddress(macAddress),
	m_directoryAddress(directoryAddress),
	m_uid(uid),
	m_parentUid(parentUid),
	m_populated(false)
{
	if (m_uid.isNull())
	{
		m_uid = calculateUid();
	}
}



DirectoryObject::DirectoryObject(const QJsonObject& jsonObject) :
	m_type(static_cast<Type>(jsonObject.value(QStringLiteral("Type")).toInt())),
	m_name(jsonObject.value(QStringLiteral("Name")).toString()),
	m_hostAddress(jsonObject.value(QStringLiteral("HostAddress")).toString()),
	m_macAddress(jsonObject.value(QStringLiteral("MacAddress")).toString()),
	m_directoryAddress(jsonObject.value(QStringLiteral("DirectoryAddress")).toString()),
	m_dnsHostName(jsonObject.value(QStringLiteral("DnsHostName")).toString()),
	m_addressIsAuthoritative(jsonObject.value(QStringLiteral("AddressIsAuthoritative")).toBool(true)),
	m_uid(jsonObject.value(QStringLiteral("Uid")).toString()),
	m_parentUid(jsonObject.value(QStringLiteral("ParentUid")).toString()),
	m_populated(false)
{
}



DirectoryObject& DirectoryObject::operator=(const DirectoryObject& other)
{
	if (this == &other)
	{
		return *this;
	}

	m_type = other.type();
	m_name = other.name();
	m_hostAddress = other.hostAddress();
	m_macAddress = other.macAddress();
	m_directoryAddress = other.directoryAddress();
	m_dnsHostName = other.dnsHostName();
	m_addressIsAuthoritative = other.isAddressAuthoritative();
	m_uid = other.uid();
	m_parentUid = other.parentUid();

	return *this;
}



bool DirectoryObject::operator==(const DirectoryObject& other) const
{
	return uid() == other.uid();
}



bool DirectoryObject::exactMatch(const DirectoryObject& other) const
{
	return uid() == other.uid() &&
		type() == other.type() &&
		name() == other.name() &&
		hostAddress() == other.hostAddress() &&
		macAddress() == other.macAddress() &&
		directoryAddress() == other.directoryAddress() &&
		dnsHostName() == other.dnsHostName() &&
		isAddressAuthoritative() == other.isAddressAuthoritative() &&
		parentUid() == other.parentUid();
}



DirectoryObject::ModelId DirectoryObject::modelId() const
{
	if (type() == Type::Root)
	{
		return 0;
	}

	auto id =
		(static_cast<quint64>(uid().data1) << 0u) +
		(static_cast<quint64>(uid().data2) << 32u) +
		(static_cast<quint64>(uid().data3) << 48u) +
		(static_cast<quint64>(uid().data4[0]) << 0u) +
		(static_cast<quint64>(uid().data4[1]) << 8u) +
		(static_cast<quint64>(uid().data4[2]) << 16u) +
		(static_cast<quint64>(uid().data4[3]) << 24u) +
		(static_cast<quint64>(uid().data4[4]) << 32u) +
		(static_cast<quint64>(uid().data4[5]) << 40u) +
		(static_cast<quint64>(uid().data4[6]) << 48u) +
		(static_cast<quint64>(uid().data4[7]) << 56u);

	return static_cast<ModelId>(id);
}



QJsonObject DirectoryObject::toJson() const
{
	QJsonObject json;
	json[QStringLiteral("Type")] = static_cast<int>(type());
	json[QStringLiteral("Uid")] = uid().toString();
	json[QStringLiteral("Name")] = name();

	if (hostAddress().isEmpty() == false)
	{
		json[QStringLiteral("HostAddress")] = hostAddress();
	}

	if (macAddress().isEmpty() == false)
	{
		json[QStringLiteral("MacAddress")] = macAddress();
	}

	if (directoryAddress().isEmpty() == false)
	{
		json[QStringLiteral("DirectoryAddress")] = directoryAddress();
	}

	if (parentUid().isNull() == false)
	{
		json[QStringLiteral("ParentUid")] = parentUid().toString();
	}

	if (dnsHostName().isEmpty() == false)
	{
		json[QStringLiteral("DnsHostName")] = dnsHostName();
	}

	if (isAddressAuthoritative() == false)
	{
		json[QStringLiteral("AddressIsAuthoritative")] = false;
	}

	return json;
}



QVariant DirectoryObject::attributeValue(DirectoryObject::Attribute attribute) const
{
	switch (attribute)
	{
	case Attribute::None: return {};
	case Attribute::Type: return QVariant::fromValue(type());
	case Attribute::Name: return name();
	case Attribute::HostAddress: return hostAddress();
	case Attribute::MacAddress: return macAddress();
	case Attribute::DirectoryAddress: return directoryAddress();
	case Attribute::Uid: return uid();
	case Attribute::ParentUid: return parentUid();
	case Attribute::DnsHostName: return dnsHostName();
	}

	return {};
}



bool DirectoryObject::isAttributeValueEqual(DirectoryObject::Attribute attribute,
											const QVariant& value, Qt::CaseSensitivity cs) const
{
	const auto myValue = attributeValue(attribute);
	const auto myValueType = myValue.userType();

	if (myValueType == value.userType() &&
		myValueType == QMetaType::QString)
	{
		// make sure to compare host addresses in the same format
		if (attribute == DirectoryObject::Attribute::HostAddress)
		{
			const HostAddress myHostAddress(myValue.toString());
			const auto otherHost = HostAddress(value.toString()).convert(myHostAddress.type());

			return myValue.toString().compare(otherHost, cs) == 0;
		}

		return myValue.toString().compare(value.toString(), cs) == 0;
	}

	return myValue == value;
}



DirectoryObject::Uid DirectoryObject::calculateUid() const
{
	// if a directory address is set (e.g. full DN in LDAP) it should be unique and can be
	// used for hashing
	if (directoryAddress().isEmpty() == false)
	{
		return nameBasedUuid(directoryObjectNamespace, directoryAddress().toUtf8());
	}
	else if (type() == Type::Root)
	{
		return nameBasedUuid(directoryObjectNamespace, QByteArrayLiteral("Root"));
	}

	return nameBasedUuid(directoryObjectNamespace,
						 (name() + hostAddress() + macAddress() + parentUid().toString()).toUtf8());
}
