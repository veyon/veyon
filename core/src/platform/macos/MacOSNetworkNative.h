// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>

#define MACOS_NETWORK_NATIVE_EXPORT __attribute__((visibility("default")))

// Objective-C++ helpers (CoreWLAN, SystemConfiguration) used by NetworkFunctions
namespace MacOSNetworkNative {

// current transmit rate of a Wi-Fi interface in MBit/s, 0 if unknown, not associated or not a Wi-Fi interface
MACOS_NETWORK_NATIVE_EXPORT int wifiTransmitRateInMBitPerSecond(const QString& interfaceName);

// name of the primary interface of the given address family (AF_INET or AF_INET6) according to the
// SystemConfiguration dynamic store (State:/Network/Global/IPv4 or IPv6), empty if there is none
MACOS_NETWORK_NATIVE_EXPORT QString primaryInterfaceName(int addressFamily);

}
