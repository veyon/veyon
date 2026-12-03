// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>
#include <QStringList>

#include "CryptoCore.h"

#include <chrono>
#include <functional>

// Objective-C++ helpers (OpenDirectory, membership API) used by OsXUserFunctions
namespace OsXUserNative {

// upper bound for one authentication like LinuxUserFunctions::AuthHelperTimeout
constexpr int AuthenticationTimeout = 15000;

// verifies the password of a local or directory user through OpenDirectory in-process (no helper, no root).
// Only the canonical short name of the user record is accepted. Account policies (disabled / expired / locked
// accounts) are evaluated by OpenDirectory as part of the verification, the loginwindow service access list
// is checked afterwards. Returns false if everything together does not finish within timeout milliseconds.
// Every failed authentication takes at least failedAuthenticationDelay() from the start of the call (see below),
// a successful one returns immediately.
bool verifyPassword(const QString& username, const CryptoCore::SecureArray& password,
					int timeout = AuthenticationTimeout);

// Minimum duration of a failed authentication in milliseconds, measured from the start of the call. Without it
// an unknown or non-canonical user name is refused at once while a wrong password takes a directory round trip,
// which tells a client which accounts exist. The server calls authenticate() in its event loop, so the delay
// also holds up every other connection of that server: it is kept well below the 2 s Apple's pam_opendirectory
// waits and only has to cover the round trip to a local directory node (a few to about a hundred milliseconds).
// A failure which already took longer is not delayed any further.
constexpr int FailedAuthenticationDelay = 250;

// the delay in effect, FailedAuthenticationDelay unless changed (unit tests only; negative values mean no delay)
int failedAuthenticationDelay();
void setFailedAuthenticationDelay(int milliseconds);

// blocks the calling thread until failedAuthenticationDelay() has passed since start (monotonic clock); for
// authentication requests which are refused without calling verifyPassword()
using AuthenticationClock = std::chrono::steady_clock;
void delayFailedAuthentication(AuthenticationClock::time_point start);

// lookup only (never verifies a password): true if username exists in the OpenDirectory search policy and is
// the canonical short name of its user record (not an alias, not a differently cased or normalised variant)
bool isCanonicalUserName(const QString& username);

// result of mbr_check_service_membership() for the user's UUID and the given service (e.g. "loginwindow"
// for the com.apple.access_loginwindow group); isMember is only valid if the result is 0
int checkServiceMembership(const QString& username, const char* service, int* isMember);

// decision for a checkServiceMembership() result: ENOENT means no service ACL is configured (no restriction),
// 0 requires membership, any other error refuses access
bool isServiceAccessAllowed(int checkResult, int isMember);

// runs operation on a helper thread and returns its result, or false if it does not finish within timeout
// milliseconds or raises an Objective-C exception. After a timeout the operation keeps running in the
// background until it returns, so it must own (capture by value) everything it uses.
bool runWithDeadline(int timeout, const std::function<bool()>& operation);

// names of all group records of the local directory node (/Local/Default), i.e. without directory groups
QStringList localGroupNames();

}
