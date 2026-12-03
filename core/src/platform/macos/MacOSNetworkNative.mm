// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <CoreWLAN/CoreWLAN.h>
#import <SystemConfiguration/SystemConfiguration.h>

#include <sys/socket.h>

#include <cmath>

#include "MacOSNetworkNative.h"

namespace MacOSNetworkNative
{

int wifiTransmitRateInMBitPerSecond(const QString& interfaceName)
{
	@autoreleasepool
	{
		CWInterface* wifiInterface = [[CWWiFiClient sharedWiFiClient] interfaceWithName:interfaceName.toNSString()];
		if (wifiInterface == nil)
		{
			return 0;
		}

		return int(std::lround([wifiInterface transmitRate]));
	}
}



QString primaryInterfaceName(int addressFamily)
{
	@autoreleasepool
	{
		SCDynamicStoreRef store = SCDynamicStoreCreate(kCFAllocatorDefault, CFSTR("Veyon"), nullptr, nullptr);
		if (store == nullptr)
		{
			return {};
		}

		CFStringRef key = SCDynamicStoreKeyCreateNetworkGlobalEntity(kCFAllocatorDefault, kSCDynamicStoreDomainState,
																	 addressFamily == AF_INET6 ? kSCEntNetIPv6 : kSCEntNetIPv4);
		CFPropertyListRef value = key != nullptr ? SCDynamicStoreCopyValue(store, key) : nullptr;

		QString name;
		if (value != nullptr && CFGetTypeID(value) == CFDictionaryGetTypeID())
		{
			const auto interfaceName = static_cast<CFStringRef>(
				CFDictionaryGetValue(static_cast<CFDictionaryRef>(value), CFSTR("PrimaryInterface")));
			if (interfaceName != nullptr && CFGetTypeID(interfaceName) == CFStringGetTypeID())
			{
				name = QString::fromCFString(interfaceName);
			}
		}

		if (value != nullptr)
		{
			CFRelease(value);
		}
		if (key != nullptr)
		{
			CFRelease(key);
		}
		CFRelease(store);

		return name;
	}
}

}
