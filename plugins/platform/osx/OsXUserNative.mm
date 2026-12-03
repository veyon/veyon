// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <Foundation/Foundation.h>
#import <OpenDirectory/OpenDirectory.h>

#include <dispatch/dispatch.h>
#include <membership.h>

#include <atomic>
#include <cerrno>
#include <memory>
#include <thread>

#include "Logger.h"
#include "OsXUserNative.h"

namespace OsXUserNative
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



ODNode* searchNode()
{
	NSError* error = nil;
	ODNode* node = [ODNode nodeWithSession:[ODSession defaultSession] type:kODNodeTypeAuthentication error:&error];
	if (node == nil)
	{
		vCritical() << "could not open OpenDirectory authentication node, error" << int(error.code);
	}
	return node;
}



// looks up the user record and returns it only if username is its canonical short name. The record lookup also
// matches aliases (other RecordName values such as Apple ID record names), the full name and differently cased
// names; access control compares the authenticated name as a plain string with the names macOS reports
// (getpwuid() = canonical short name), so every other form is refused before any password is checked.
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
		const auto canonicalName = QString::fromNSString(record.recordName);
		if (canonicalName.normalized(QString::NormalizationForm_C) == username.normalized(QString::NormalizationForm_C))
		{
			vWarning() << "user name" << username << "differs from the account name" << canonicalName
					   << "in Unicode normalisation only - log in with the account name exactly as stored";
		}
		else
		{
			vWarning() << "user name" << username << "is an alias, the full name or a differently cased form of"
					   << "the account" << canonicalName << "- log in with the account name" << canonicalName;
		}
		return nil;
	}

	return record;
}



// coarse class of a failed -[ODRecord verifyPassword:error:] for the log (ODFrameworkErrors of CFOpenDirectory)
const char* verificationErrorClass(NSError* error)
{
	if (error == nil || [error.domain isEqualToString:ODFrameworkErrorDomain] == NO)
	{
		return "other";
	}

	switch (error.code)
	{
	case kODErrorCredentialsInvalid:
		return "bad credentials";
	case kODErrorCredentialsAccountDisabled:
	case kODErrorCredentialsAccountExpired:
	case kODErrorCredentialsAccountInactive:
		return "account disabled";
	case kODErrorCredentialsAccountTemporarilyLocked:
	case kODErrorCredentialsAccountLocked:
		return "account locked";
	default:
		return "other";
	}
}



std::atomic<int> s_failedAuthenticationDelay{FailedAuthenticationDelay};



bool verifyPasswordWithoutDelay(const QString& username, const CryptoCore::SecureArray& password, int timeout)
{
	if (isAcceptableUserName(username) == false || password.isEmpty())
	{
		vWarning() << "rejecting authentication request with empty or invalid credentials";
		return false;
	}

	// the only copy of the password outside SecureArray: it is owned by the operation below and released together
	// with it, so the caller's SecureArray is never touched by the helper thread (even after a timeout)
	NSString* passwordString = nil;
	@autoreleasepool
	{
		passwordString = [[NSString alloc] initWithBytes:password.constData()
												  length:NSUInteger(password.size())
												encoding:NSUTF8StringEncoding];
	}
	if (passwordString == nil)
	{
		vDebug() << "password for" << username << "is not valid UTF-8";
		return false;
	}

	// OpenDirectory calls are synchronous: with an unreachable network directory node in the search policy a
	// lookup or verification blocks for that node's own timeout, therefore the whole sequence is bounded here
	const auto verified = runWithDeadline(timeout, [username, passwordString]() -> bool {
		ODNode* node = searchNode();
		if (node == nil)
		{
			return false;
		}

		ODRecord* record = canonicalUserRecord(node, username);
		if (record == nil)
		{
			return false;
		}

		// account policy (disabled / expired / locked) is evaluated by verifyPassword:error: itself
		NSError* error = nil;
		if ([record verifyPassword:passwordString error:&error] == NO)
		{
			vDebug() << "password verification for" << username << "failed:" << verificationErrorClass(error)
					 << "- error" << int(error.code);
			return false;
		}

		// a login service has to enforce the service access list itself, and only after the password was
		// verified, so that the result cannot be used to learn SACL memberships without credentials
		int isMember = 0;
		const auto result = checkServiceMembership(username, "loginwindow", &isMember);
		if (isServiceAccessAllowed(result, isMember) == false)
		{
			vWarning() << "user" << username << "is not allowed to log in (service access list"
					   << "com.apple.access_loginwindow, result" << result << ")";
			return false;
		}

		return true;
	});
	passwordString = nil;

	if (verified == false)
	{
		vDebug() << "authentication of" << username << "failed or did not finish within" << timeout << "ms";
	}

	return verified;
}

}



bool verifyPassword(const QString& username, const CryptoCore::SecureArray& password, int timeout)
{
	const auto start = AuthenticationClock::now();

	if (verifyPasswordWithoutDelay(username, password, timeout))
	{
		return true;
	}

	// whatever the reason (input refused, no such user, alias, wrong password, account policy, service access
	// list, deadline), the caller must not be able to tell it from the time the answer takes
	delayFailedAuthentication(start);

	return false;
}



int failedAuthenticationDelay()
{
	return s_failedAuthenticationDelay.load();
}



void setFailedAuthenticationDelay(int milliseconds)
{
	s_failedAuthenticationDelay.store(milliseconds);
}



void delayFailedAuthentication(AuthenticationClock::time_point start)
{
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(AuthenticationClock::now() - start);
	vDebug() << "authentication failed after" << int(elapsed.count()) << "ms, minimum duration"
			 << failedAuthenticationDelay() << "ms";

	// sleep_until() returns at once for a time in the past, i.e. for a failure which took long enough
	std::this_thread::sleep_until(start + std::chrono::milliseconds(failedAuthenticationDelay()));
}



bool isCanonicalUserName(const QString& username)
{
	if (isAcceptableUserName(username) == false)
	{
		return false;
	}

	@try
	{
		@autoreleasepool
		{
			ODNode* node = searchNode();
			return node != nil && canonicalUserRecord(node, username) != nil;
		}
	}
	@catch (NSException* exception)
	{
		vCritical() << "Objective-C exception" << QString::fromNSString(exception.name);
	}

	return false;
}



int checkServiceMembership(const QString& username, const char* service, int* isMember)
{
	*isMember = 0;

	const auto name = username.toUtf8();
	uuid_t uuid{};
	const auto uuidResult = mbr_identifier_to_uuid(ID_TYPE_USERNAME, name.constData(), size_t(name.size()), uuid);
	if (uuidResult != 0)
	{
		return uuidResult == ENOENT ? EINVAL : uuidResult; // ENOENT is reserved for "no service ACL"
	}

	return mbr_check_service_membership(uuid, service, isMember);
}



bool isServiceAccessAllowed(int checkResult, int isMember)
{
	if (checkResult == ENOENT)
	{
		return true;
	}

	return checkResult == 0 && isMember == 1;
}



bool runWithDeadline(int timeout, const std::function<bool()>& operation)
{
	const auto result = std::make_shared<std::atomic<bool>>(false);
	dispatch_semaphore_t finished = dispatch_semaphore_create(0);
	const std::function<bool()> ownedOperation = operation;

	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		@try
		{
			@autoreleasepool
			{
				result->store(ownedOperation());
			}
		}
		@catch (NSException* exception)
		{
			vCritical() << "Objective-C exception" << QString::fromNSString(exception.name)
						<< QString::fromNSString(exception.reason);
			result->store(false);
		}
		dispatch_semaphore_signal(finished);
	});

	if (dispatch_semaphore_wait(finished, dispatch_time(DISPATCH_TIME_NOW, int64_t(timeout) * int64_t(NSEC_PER_MSEC))) != 0)
	{
		vWarning() << "operation did not finish within" << timeout << "ms";
		return false;
	}

	return result->load();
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
