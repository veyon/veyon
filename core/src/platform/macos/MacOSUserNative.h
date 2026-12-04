// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "SecureBuffer.h"

// Objective-C++ helpers (OpenDirectory) used by UserFunctions and veyon-service
namespace MacOSUserNative {

enum class PasswordVerification {
	Verified,
	Failed, // unknown or non-canonical user name, wrong password, account policy, service access list
	Error,	// no verdict: OpenDirectory failed or did not answer in time
};

// upper bound for one verification, below the server's IPC wait (IpcAuthenticationRequest::CallTimeout)
constexpr int PasswordVerificationTimeout = 10000;

// duration of every verification that does not succeed, in milliseconds from the start of the call, so that the
// time of the answer does not tell which accounts exist: unknown names are refused without a directory round trip,
// while checking the password of an existing account takes its key derivation (PBKDF2, a few hundred
// milliseconds) or the round trip to a network node. Well above both; slower failures (e.g. an unreachable node)
// are not delayed further.
constexpr int FailedVerificationDelay = 1000;

// verifies the password of a local or directory user through OpenDirectory (veyon-service, 02-ipc.md §6b). Only
// the canonical short name of the user record is accepted, as access control compares the authenticated name
// as a plain string with the names macOS reports; account policies (disabled / expired / locked accounts) are
// evaluated by OpenDirectory, the loginwindow service access list is checked afterwards. No retries, no
// caching, the password is never logged. Blocks, call it from a worker thread.
PasswordVerification verifyPassword(const QString& username, const Veyon::Crypto::SecureBuffer& password,
									int timeout = PasswordVerificationTimeout);

// names of all group records of the local directory node (/Local/Default), i.e. without directory groups
QStringList localGroupNames();

}
