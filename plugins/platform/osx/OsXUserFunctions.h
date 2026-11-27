/*
 * OsXUserFunctions.h - declaration of OsXUserFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#pragma once

#include "PlatformUserFunctions.h"

class OsXUserFunctions : public PlatformUserFunctions
{
public:
	QString queryCurrentUserProperty(UserProperty property) override;

	QStringList userGroups(bool queryDomainGroups) override;
	QStringList groupsOfUser(const QString& username, bool queryDomainGroups) override;
	QString userGroupSecurityIdentifier(const QString& groupName) override;

	bool isAnyUserLoggedOn() override;

	bool prepareLogon(const QString& username, const Password& password) override;
	bool performLogon(const QString& username, const Password& password) override;
	void logoff() override;

	bool authenticate(const QString& username, const Password& password) override;

	// names of this computer: LocalHostName (+ ".local"), ComputerName, gethostname() and its first label
	static QStringList localHostNames();

	// names of the groups the user is a member of (getgrouplist(), grows the buffer starting at initialBufferSize)
	static QStringList groupMembershipsOf(const QByteArray& user, size_t initialBufferSize);

	// system groups that are not offered for access control rules (analogue of the ignore list on Linux)
	static bool isIgnoredGroup(const QString& groupName);

	// asks loginwindow to log out the current user (no dialog); false if the Automation grant is missing or
	// sending failed
	static bool requestLogoff();

private:
	static constexpr size_t DefaultGroupBufferSize = 64;
};
