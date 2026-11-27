/*
 * OsXNetworkFunctions.h - declaration of OsXNetworkFunctions class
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

#include "PlatformNetworkFunctions.h"

class OsXNetworkFunctions : public PlatformNetworkFunctions
{
public:
	PingResult ping(const QString& hostAddress) override;
	bool configureFirewallException(const QString& applicationPath, const QString& description, bool enabled) override;
	bool configureSocketKeepalive(Socket socket, bool enabled, int idleTime, int interval, int probes) override;
	QNetworkInterface defaultRouteNetworkInterface() override;
	int networkInterfaceSpeedInMBitPerSecond(const QNetworkInterface& networkInterface) override;

	enum class FirewallApplicationState {
		NotListed,
		Allowed,
		NotAllowed
	};

	// pure helpers (public for the unit tests)

	// value of "(State = n)" printed by socketfilterfw --getglobalstate, -1 if not found
	static int parseFirewallGlobalState(const QString& output);

	// state of an application (exact path match) in the output of socketfilterfw --listapps
	static FirewallApplicationState parseFirewallApplicationState(const QString& output, const QString& applicationPath);

	// speed in MBit/s of an Ethernet media word (ifm_active of SIOCGIFMEDIA), 0 if unknown
	static int speedFromEthernetMedia(int mediaActive);
};
