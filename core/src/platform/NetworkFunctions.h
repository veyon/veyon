// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QNetworkInterface>

#include "VeyonCore.h"

namespace Veyon::Platform {

// network functions of the platform (NetworkFunctionsLinux.cpp, NetworkFunctionsWindows.cpp)
class VEYON_CORE_EXPORT NetworkFunctions
{
public:
	using Socket = uintptr_t;

	static constexpr int PingTimeout = 1000;
	static constexpr int PingProcessTimeout = 5000;

	enum class PingResult {
		Unknown,
		ReplyReceived,
		TimedOut,
		NameResolutionFailed
	};

	NetworkFunctions();

	PingResult ping(const QString& hostAddress);
	bool configureFirewallException(const QString& applicationPath, const QString& description, bool enabled);

	bool configureSocketKeepalive(Socket socket, bool enabled, int idleTime, int interval, int probes);

	QNetworkInterface defaultRouteNetworkInterface();
	int networkInterfaceSpeedInMBitPerSecond(const QNetworkInterface& networkInterface);
};

} // namespace Veyon::Platform
