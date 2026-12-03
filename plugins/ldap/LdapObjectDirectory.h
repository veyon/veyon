// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: LGPL-2.0-or-later

#pragma once

#include "LdapDirectory.h"
#include "ObjectDirectory.h"

class LdapObjectDirectory : public ObjectDirectory
{
	Q_OBJECT
public:
	LdapObjectDirectory(const LdapConfiguration& ldapConfiguration, QObject* parent);

	DirectoryObjectList queryObjects(DirectoryObject::Type type,
									 DirectoryObject::Attribute attribute, const QVariant& value) override;
	DirectoryObjectList queryParents(const DirectoryObject& childId) override;

	// std::nullopt if the LDAP server is not available (no "empty" results for access control)
	std::optional<DirectoryObjectList> tryQueryObjects(DirectoryObject::Type type,
													   DirectoryObject::Attribute attribute, const QVariant& value) override;
	std::optional<DirectoryObjectList> tryQueryParents(const DirectoryObject& child) override;

	// veyon-service never resolves host names sent by clients (the session server sends the FQDN),
	// so that a client cannot block the directory worker with name lookups
	void setHostNameResolutionEnabled(bool enabled)
	{
		m_hostNameResolutionEnabled = enabled;
	}

	static DirectoryObject computerToObject(LdapDirectory* directory, const QString& computerDn);
	static DirectoryObject computerToObject(LdapDirectory* directory, const QString& computerDn,
											const QMap<QString, QStringList>& attributes);

private:
	void update() override;
	void fetchObjects(const DirectoryObject& parent) override;

	void updateObjects(const DirectoryObject& parent);

	DirectoryObjectList queryLocations(DirectoryObject::Attribute attribute, const QVariant& value);
	DirectoryObjectList queryHosts(DirectoryObject::Attribute attribute, const QVariant& value);

	static QString computerHostNameAttribute(LdapDirectory* directory);
	static QStringList computerAttributes(LdapDirectory* directory);

	void updateLocations(const DirectoryObject& parent);
	void updateComputers(const DirectoryObject& parent);

	LdapDirectory m_ldapDirectory;
	bool m_hostNameResolutionEnabled = true;
};
