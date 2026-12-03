// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <Foundation/Foundation.h>
#import <OpenDirectory/OpenDirectory.h>

#include "Logger.h"
#include "MacOSUserNative.h"

namespace MacOSUserNative
{

QStringList localGroupNames()
{
	QStringList names;

	@try
	{
		@autoreleasepool
		{
			NSError* error = nil;
			ODNode* node = [ODNode nodeWithSession:[ODSession defaultSession] name:@"/Local/Default" error:&error];
			ODQuery* query = node ? [ODQuery queryWithNode:node forRecordTypes:kODRecordTypeGroups attribute:nil
												 matchType:kODMatchAny queryValues:nil returnAttributes:nil
											maximumResults:0 error:&error] : nil;
			NSArray* records = query ? [query resultsAllowingPartial:NO error:&error] : nil;
			if (records == nil)
			{
				vCritical() << "could not query the groups of the local directory node, error" << int(error.code);
				return {};
			}

			for (ODRecord* record in records)
			{
				names.append(QString::fromNSString(record.recordName)); // clazy:exclude=reserve-candidates
			}
		}
	}
	@catch (NSException* exception)
	{
		vCritical() << "Objective-C exception" << QString::fromNSString(exception.name);
		return {};
	}

	return names;
}

}
