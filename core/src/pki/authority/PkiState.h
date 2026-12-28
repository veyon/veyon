// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QList>
#include <QStringList>

#include "SecureBuffer.h"

#include <optional>

// CA-host state (06-pki.md §3), stored as the secret pki/state, never in the configuration, so that
// a re-applied configuration export or GPO can't roll it back (T-PKI-17):
//   {"policy":"Auto|Approve|Closed","openUntil":<Unix s>,"tokenGeneration":<int>,
//    "caBackupVerifiedAt":<Unix s>,"issueLogIncompleteSince":<Unix s>,"clockAcceptedIssueTime":<Unix s>,
//    "clockAcceptedAt":<Unix s>,
//    "keyTheftAlarms":[{"names":[…],"serial":"…","currentSerial":"…","sourceAddress":"…",
//                       "time":<Unix s>,"lastTime":<Unix s>,"count":<int>}, …]}
// Missing members take their defaults; members of other types or out of range make the state
// invalid (fail closed); unknown members are ignored.
struct PkiState
{
	enum class Policy {
		Auto,
		Approve,
		Closed,
	};

	static constexpr qsizetype MaximumEncodedSize = 64 * 1024;
	static constexpr qint64 MaximumTokenGeneration = qint64(1) << 52; // exact in a JSON double
	static constexpr int MaximumKeyTheftAlarms = 16;
	static constexpr int MaximumKeyTheftAlarmNames = 8;
	static constexpr int MaximumKeyTheftAlarmCount = 1000000;

	// a renewal with a valid proof of the key of a superseded certificate (06-pki.md §9, T-PKI-06):
	// a copy of that key is in other hands, unless the host lost the answer of a renewal and has
	// renewed with another key since. Kept until an admin acknowledges it (06-pki.md §11.3).
	struct KeyTheftAlarm
	{
		QStringList names;	   // DNS names and IP addresses of the superseded certificate (at most
							   // MaximumKeyTheftAlarmNames)
		QString serial;		   // the superseded serial whose key was used, normalised
		QString currentSerial; // the current certificate of the names, empty if there is none
		QString sourceAddress; // of the first renewal attempt
		qint64 time = 0;	   // first renewal attempt
		qint64 lastTime = 0;   // latest renewal attempt
		int count = 1;		   // renewal attempts with the key (approximate: the enrollment server
							   // writes repeated attempts in batches)

		bool operator==(const KeyTheftAlarm& other) const
		{
			return names == other.names && serial == other.serial && currentSerial == other.currentSerial &&
				sourceAddress == other.sourceAddress && time == other.time && lastTime == other.lastTime &&
				count == other.count;
		}
	};

	Policy policy = Policy::Auto;
	qint64 openUntil = 0; // enrollment window end, 0 = closed
	qint64 tokenGeneration = 1;
	qint64 caBackupVerifiedAt = 0; // last successful PkiAuthority::verifyCaBackup() or import, 0 = never
	// set when the CA key was restored without an issue log (06-pki.md §11.1): renewals of serials
	// missing from the log can't be checked against it (WP11d treats them as `replace`), 0 = complete
	qint64 issueLogIncompleteSince = 0;
	// issue-log entries up to this issue time don't count as a clock rollback although they are later
	// than the current time: an admin declared the clock right after the CA host had issued with a
	// clock that was ahead (PkiAuthority::acceptClock()), 0 = never
	qint64 clockAcceptedIssueTime = 0;
	// when the clock was accepted (by that clock): a later time earlier than this is a clock rollback
	// again, also while the accepted entries are still in the future, 0 = never
	qint64 clockAcceptedAt = 0;
	// unacknowledged alarms, oldest first; a further attempt with the key of an alarm updates it, a
	// new alarm beyond MaximumKeyTheftAlarms drops the oldest one
	QList<KeyTheftAlarm> keyTheftAlarms;
	// new members: extend operator==, parse() and toJson()

	// invalidates all enrollment tokens issued so far (06-pki.md §5)
	void revokeEnrollmentTokens()
	{
		tokenGeneration = qMin(tokenGeneration + 1, MaximumTokenGeneration);
	}

	[[nodiscard]] static std::optional<PkiState> parse(Veyon::Crypto::ByteView json);
	QByteArray toJson() const;

	static QString policyName(Policy policy);

	// adds the alarm, or updates the one of its serial (lastTime, count + alarm.count)
	void addKeyTheftAlarm(const KeyTheftAlarm& alarm);

	// spelled out instead of defaulted: GCC 8 (RHEL 8, Qt 5 builds) has no defaulted comparisons
	bool operator==(const PkiState& other) const
	{
		return policy == other.policy && openUntil == other.openUntil && tokenGeneration == other.tokenGeneration &&
			caBackupVerifiedAt == other.caBackupVerifiedAt &&
			issueLogIncompleteSince == other.issueLogIncompleteSince &&
			clockAcceptedIssueTime == other.clockAcceptedIssueTime && clockAcceptedAt == other.clockAcceptedAt &&
			keyTheftAlarms == other.keyTheftAlarms;
	}

	bool operator!=(const PkiState& other) const
	{
		return (*this == other) == false;
	}
};
