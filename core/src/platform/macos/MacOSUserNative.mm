// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <Foundation/Foundation.h>
#import <OpenDirectory/OpenDirectory.h>

#include <dispatch/dispatch.h>
#include <membership.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <memory>
#include <thread>

#include "Logger.h"
#include "MacOSUserNative.h"

namespace MacOSUserNative
{

namespace
{

// short names of macOS accounts never contain control characters, ':', '/' or '\'
// (these would also break passwd style records, directory paths and DOMAIN\user names)
constexpr int MaximumUserNameLength = 255;

bool isAcceptableUserName(const QString& username)
{
	if (username.isEmpty() || username.size() > MaximumUserNameLength)
	{
		return false;
	}

	for (const auto character : username)
	{
		if (character.category() == QChar::Other_Control || character == QLatin1Char(':') ||
			character == QLatin1Char('/') || character == QLatin1Char('\\'))
		{
			return false;
		}
	}

	return true;
}



// looks up the user record and returns it only if username is its canonical short name. The record lookup also
// matches aliases (other RecordName values), the full name and differently cased names, which access control
// would treat as different users.
ODRecord* canonicalUserRecord(ODNode* node, const QString& username)
{
	NSError* error = nil;
	NSString* name = username.toNSString();
	ODRecord* record = [node recordWithRecordType:kODRecordTypeUsers name:name attributes:nil error:&error];
	if (record == nil)
	{
		vDebug() << "no user record for" << username << "error" << int(error.code);
		return nil;
	}

	if ([record.recordName isEqualToString:name] == NO)
	{
		vWarning() << "user name" << username << "is not the account name" << QString::fromNSString(record.recordName)
				   << "- log in with the account name exactly as stored";
		return nil;
	}

	return record;
}



// a login service has to enforce the service access list itself; ENOENT means no list is configured
bool isLoginAllowed(const QString& username)
{
	const auto name = username.toUtf8();
	uuid_t uuid{};
	if (mbr_identifier_to_uuid(ID_TYPE_USERNAME, name.constData(), size_t(name.size()), uuid) != 0)
	{
		return false;
	}

	int isMember = 0;
	const auto result = mbr_check_service_membership(uuid, "loginwindow", &isMember);
	if (result == ENOENT)
	{
		return true;
	}

	if (result != 0 || isMember != 1)
	{
		vWarning() << "user" << username << "is not allowed to log in (service access list"
				   << "com.apple.access_loginwindow, result" << result << ")";
		return false;
	}

	return true;
}



// OpenDirectory calls are synchronous: with an unreachable network node in the search policy a lookup blocks for
// that node's own timeout, therefore the verification runs on a queue of its own and is abandoned after timeout
PasswordVerification verifyWithDeadline(const QString& user, NSString* password, int timeout)
{
	// the block may outlive this call (timeout), so it owns copies of everything it uses
	const QString username = user;
	const auto result = std::make_shared<std::atomic<PasswordVerification>>(PasswordVerification::Error);
	dispatch_semaphore_t finished = dispatch_semaphore_create(0);

	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		@try
		{
			@autoreleasepool
			{
				NSError* error = nil;
				ODNode* node = [ODNode nodeWithSession:[ODSession defaultSession] type:kODNodeTypeAuthentication
												 error:&error];
				if (node == nil)
				{
					vCritical() << "could not open OpenDirectory authentication node, error" << int(error.code);
				}
				else if (ODRecord* record = canonicalUserRecord(node, username); record == nil)
				{
					result->store(PasswordVerification::Failed);
				}
				else if ([record verifyPassword:password error:&error] == NO)
				{
					// account policies (disabled / expired / locked) end up here as well
					vDebug() << "password verification for" << username << "failed, error" << int(error.code);
					result->store(PasswordVerification::Failed);
				}
				else
				{
					result->store(isLoginAllowed(username) ? PasswordVerification::Verified : PasswordVerification::Failed);
				}
			}
		}
		@catch (NSException* exception)
		{
			vCritical() << "Objective-C exception" << QString::fromNSString(exception.name);
			result->store(PasswordVerification::Error);
		}
		dispatch_semaphore_signal(finished);
	});

	if (dispatch_semaphore_wait(finished, dispatch_time(DISPATCH_TIME_NOW, int64_t(timeout) * int64_t(NSEC_PER_MSEC))) != 0)
	{
		vWarning() << "password verification did not finish within" << timeout << "ms";
		return PasswordVerification::Error;
	}

	return result->load();
}

}



PasswordVerification verifyPassword(const QString& username, const Veyon::Crypto::SecureBuffer& password, int timeout)
{
	const auto start = std::chrono::steady_clock::now();

	auto result = PasswordVerification::Failed;

	if (isAcceptableUserName(username) == false || password.isEmpty())
	{
		vWarning() << "rejecting authentication request with empty or invalid credentials";
	}
	else
	{
		@autoreleasepool
		{
			// the only copy of the password outside SecureBuffer, owned by the verification block
			NSString* passwordString = [[NSString alloc] initWithBytes:password.constData()
																length:NSUInteger(password.size())
															  encoding:NSUTF8StringEncoding];
			if (passwordString == nil)
			{
				vDebug() << "password for" << username << "is not valid UTF-8";
			}
			else
			{
				result = verifyWithDeadline(username, passwordString, timeout);
			}
		}
	}

	if (result != PasswordVerification::Verified)
	{
		std::this_thread::sleep_until(start + std::chrono::milliseconds(FailedVerificationDelay));
	}

	return result;
}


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
