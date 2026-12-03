// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <Foundation/Foundation.h>
#import <ServiceManagement/ServiceManagement.h>

#include "MacOSLaunchd.h"

// Background Task Management state of a plain launchd plist: RequiresApproval means that an admin switched the
// item off in System Settings > General > Login Items (it is Enabled whether or not the job is loaded)
MacOSLaunchdJob::LegacyStatus MacOSLaunchdJob::legacyStatus() const
{
	@autoreleasepool
	{
		NSURL* url = [NSURL fileURLWithPath:plistPath().toNSString()];
		return LegacyStatus( [SMAppService statusForLegacyURL:url] );
	}
}
