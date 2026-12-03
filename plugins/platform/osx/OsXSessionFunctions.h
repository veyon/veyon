/*
 * OsXSessionFunctions.h - declaration of OsXSessionFunctions class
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

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QVariant>

#include "PlatformSessionFunctions.h"

#include <CoreFoundation/CoreFoundation.h>

class OsXSessionFunctions : public PlatformSessionFunctions
{
public:
	struct GuiSession
	{
		uid_t uid;
		bool onConsole;
		bool loginDone;
	};

	// GUI login sessions as published by the system in State:/Users/ConsoleUser (SessionInfo array)
	static QList<GuiSession> guiSessions();

	// decisions factored out of the methods below so that they can be tested with synthetic input
	// SessionGetInfo attribute bits -> "console" (local GUI), "remote" (GUI via screen sharing), "tty" (no GUI)
	static QString sessionTypeFromAttributes(quint32 attributeBits);
	static bool attributesHaveGraphicAccess(quint32 attributeBits);
	// CGSessionCopyCurrentDictionary() content: a user is present when login is done and the uid is not root
	static bool sessionDictionaryHasUser(CFDictionaryRef session);
	// utmpx ut_host field (not necessarily NUL terminated) -> client address
	static QString clientAddressFromUtmpHost(const char* host, size_t size);
	// CFPreferences value -> QVariant (string, number, bool, date, data, array); dictionaries are not supported
	static QVariant preferencesValueToVariant(CFPropertyListRef value);
	// "<domain>/<key>" -> domain, key; domain "NSGlobalDomain" / "-g" / "Apple Global Domain" -> kCFPreferencesAnyApplication
	static bool splitPreferencesKey(const QString& key, QString& domain, QString& preferencesKey);
	// parses the "environment = { NAME => value }" block of `launchctl print gui/<uid>`
	static QMap<QString, QString> parseLaunchctlEnvironment(const QByteArray& output);

	SessionId currentSessionId() override;

	SessionUptime currentSessionUptime() const override;
	QString currentSessionClientAddress() const override;
	QString currentSessionClientName() const override;
	QString currentSessionHostName() const override;

	QString currentSessionType() const override;
	bool currentSessionHasUser() const override;

	EnvironmentVariables currentSessionEnvironmentVariables() const override;
	QVariant querySettingsValueInCurrentSession(const QString& key) const override;
};
