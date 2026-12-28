// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "PkiIssueLog.h"
#include "PkiState.h"

#include <algorithm>
#include <cmath>

namespace PkiStateKeys {
inline constexpr auto Policy = QLatin1String("policy");
inline constexpr auto OpenUntil = QLatin1String("openUntil");
inline constexpr auto TokenGeneration = QLatin1String("tokenGeneration");
inline constexpr auto CaBackupVerifiedAt = QLatin1String("caBackupVerifiedAt");
inline constexpr auto IssueLogIncompleteSince = QLatin1String("issueLogIncompleteSince");
inline constexpr auto ClockAcceptedIssueTime = QLatin1String("clockAcceptedIssueTime");
inline constexpr auto ClockAcceptedAt = QLatin1String("clockAcceptedAt");
inline constexpr auto KeyTheftAlarms = QLatin1String("keyTheftAlarms");
inline constexpr auto Names = QLatin1String("names");
inline constexpr auto Serial = QLatin1String("serial");
inline constexpr auto CurrentSerial = QLatin1String("currentSerial");
inline constexpr auto SourceAddress = QLatin1String("sourceAddress");
inline constexpr auto Time = QLatin1String("time");
inline constexpr auto LastTime = QLatin1String("lastTime");
inline constexpr auto Count = QLatin1String("count");
}

// longest DNS name
static constexpr int MaximumAlarmNameLength = 253;

// 9999-12-31T23:59:59Z
static constexpr qint64 MaximumStateTime = 253402300799LL;



// absent members keep their default; present ones must be integers in range
static bool readInteger(const QJsonObject& object, QLatin1String key, qint64 minimum, qint64 maximum, qint64& value)
{
	if (object.contains(key) == false)
	{
		return true;
	}

	const auto member = object.value(key);
	if (member.isDouble() == false)
	{
		return false;
	}

	const auto number = member.toDouble();
	if (std::isfinite(number) == false || std::floor(number) != number ||
		number < double(minimum) || number > double(maximum))
	{
		return false;
	}

	value = qint64(number);
	return true;
}



static std::optional<PkiState::KeyTheftAlarm> parseKeyTheftAlarm(const QJsonValue& value)
{
	if (value.isObject() == false)
	{
		return {};
	}
	const auto object = value.toObject();

	PkiState::KeyTheftAlarm alarm;

	const auto names = object.value(PkiStateKeys::Names);
	if (names.isArray() == false || names.toArray().size() > PkiState::MaximumKeyTheftAlarmNames)
	{
		return {};
	}
	for (const auto& name : names.toArray())
	{
		if (name.isString() == false || name.toString().size() > MaximumAlarmNameLength ||
			(PkiIssueLog::normalizedDnsName(name.toString()) != name.toString() &&
			 PkiIssueLog::normalizedIpAddress(name.toString()) != name.toString()))
		{
			return {};
		}
		alarm.names.append(name.toString());
	}

	const auto serial = object.value(PkiStateKeys::Serial);
	const auto currentSerial = object.value(PkiStateKeys::CurrentSerial);
	const auto sourceAddress = object.value(PkiStateKeys::SourceAddress);
	if (serial.isString() == false || currentSerial.isString() == false || sourceAddress.isString() == false)
	{
		return {};
	}
	alarm.serial = serial.toString();
	alarm.currentSerial = currentSerial.toString();
	alarm.sourceAddress = sourceAddress.toString();
	if (alarm.serial.isEmpty() || PkiIssueLog::normalizedSerial(alarm.serial) != alarm.serial ||
		PkiIssueLog::normalizedSerial(alarm.currentSerial) != alarm.currentSerial ||
		PkiIssueLog::normalizedIpAddress(alarm.sourceAddress) != alarm.sourceAddress)
	{
		return {};
	}

	qint64 count = 0;
	if (object.contains(PkiStateKeys::Time) == false || object.contains(PkiStateKeys::LastTime) == false ||
		object.contains(PkiStateKeys::Count) == false ||
		readInteger(object, PkiStateKeys::Time, 0, MaximumStateTime, alarm.time) == false ||
		readInteger(object, PkiStateKeys::LastTime, alarm.time, MaximumStateTime, alarm.lastTime) == false ||
		readInteger(object, PkiStateKeys::Count, 1, PkiState::MaximumKeyTheftAlarmCount, count) == false)
	{
		return {};
	}
	alarm.count = int(count);

	return alarm;
}



std::optional<PkiState> PkiState::parse(Veyon::Crypto::ByteView json)
{
	if (json.size() > MaximumEncodedSize)
	{
		return {};
	}

	QJsonParseError parseError{};
	const auto document = QJsonDocument::fromJson(QByteArray::fromRawData(json.data(), json.size()), &parseError);
	if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
	{
		return {};
	}

	const auto object = document.object();

	PkiState state;

	if (object.contains(PkiStateKeys::Policy))
	{
		const auto policy = object.value(PkiStateKeys::Policy);
		if (policy == policyName(Policy::Auto))
		{
			state.policy = Policy::Auto;
		}
		else if (policy == policyName(Policy::Approve))
		{
			state.policy = Policy::Approve;
		}
		else if (policy == policyName(Policy::Closed))
		{
			state.policy = Policy::Closed;
		}
		else
		{
			return {};
		}
	}

	if (readInteger(object, PkiStateKeys::OpenUntil, 0, MaximumStateTime, state.openUntil) == false ||
		readInteger(object, PkiStateKeys::TokenGeneration, 1, PkiState::MaximumTokenGeneration, state.tokenGeneration) == false ||
		readInteger(object, PkiStateKeys::CaBackupVerifiedAt, 0, MaximumStateTime, state.caBackupVerifiedAt) == false ||
		readInteger(object, PkiStateKeys::IssueLogIncompleteSince, 0, MaximumStateTime, state.issueLogIncompleteSince) == false ||
		readInteger(object, PkiStateKeys::ClockAcceptedIssueTime, 0, MaximumStateTime, state.clockAcceptedIssueTime) == false ||
		readInteger(object, PkiStateKeys::ClockAcceptedAt, 0, MaximumStateTime, state.clockAcceptedAt) == false)
	{
		return {};
	}

	if (object.contains(PkiStateKeys::KeyTheftAlarms))
	{
		const auto alarms = object.value(PkiStateKeys::KeyTheftAlarms);
		if (alarms.isArray() == false || alarms.toArray().size() > MaximumKeyTheftAlarms)
		{
			return {};
		}
		for (const auto& value : alarms.toArray())
		{
			const auto alarm = parseKeyTheftAlarm(value);
			if (alarm.has_value() == false ||
				std::any_of(state.keyTheftAlarms.cbegin(), state.keyTheftAlarms.cend(),
							[&alarm](const KeyTheftAlarm& other) { return other.serial == alarm->serial; }))
			{
				return {};
			}
			state.keyTheftAlarms.append(*alarm);
		}
	}

	return state;
}



QByteArray PkiState::toJson() const
{
	QJsonObject object{
		{PkiStateKeys::Policy, policyName(policy)},
		{PkiStateKeys::OpenUntil, openUntil},
		{PkiStateKeys::TokenGeneration, tokenGeneration},
		{PkiStateKeys::CaBackupVerifiedAt, caBackupVerifiedAt},
		{PkiStateKeys::IssueLogIncompleteSince, issueLogIncompleteSince},
	};
	if (clockAcceptedIssueTime != 0)
	{
		object[PkiStateKeys::ClockAcceptedIssueTime] = clockAcceptedIssueTime;
	}
	if (clockAcceptedAt != 0)
	{
		object[PkiStateKeys::ClockAcceptedAt] = clockAcceptedAt;
	}

	if (keyTheftAlarms.isEmpty() == false)
	{
		QJsonArray alarms;
		for (const auto& alarm : keyTheftAlarms)
		{
			alarms.append(QJsonObject{
				{PkiStateKeys::Names, QJsonArray::fromStringList(alarm.names)},
				{PkiStateKeys::Serial, alarm.serial},
				{PkiStateKeys::CurrentSerial, alarm.currentSerial},
				{PkiStateKeys::SourceAddress, alarm.sourceAddress},
				{PkiStateKeys::Time, alarm.time},
				{PkiStateKeys::LastTime, alarm.lastTime},
				{PkiStateKeys::Count, alarm.count},
			});
		}
		object[PkiStateKeys::KeyTheftAlarms] = alarms;
	}

	return QJsonDocument(object).toJson(QJsonDocument::Compact);
}



void PkiState::addKeyTheftAlarm(const KeyTheftAlarm& alarm)
{
	for (auto& existing : keyTheftAlarms)
	{
		if (existing.serial == alarm.serial)
		{
			existing.lastTime = qMax(existing.lastTime, alarm.lastTime);
			existing.count = qMin(existing.count + qMax(alarm.count, 1), MaximumKeyTheftAlarmCount);
			if (existing.currentSerial.isEmpty())
			{
				existing.currentSerial = alarm.currentSerial;
			}
			return;
		}
	}

	auto newAlarm = alarm;
	newAlarm.names = newAlarm.names.mid(0, MaximumKeyTheftAlarmNames);
	newAlarm.count = qBound(1, alarm.count, MaximumKeyTheftAlarmCount);
	newAlarm.lastTime = qMax(newAlarm.time, newAlarm.lastTime);
	while (keyTheftAlarms.size() >= MaximumKeyTheftAlarms)
	{
		keyTheftAlarms.removeFirst();
	}
	keyTheftAlarms.append(newAlarm);
}



QString PkiState::policyName(Policy policy)
{
	switch (policy)
	{
	case Policy::Auto: return QStringLiteral("Auto");
	case Policy::Approve: return QStringLiteral("Approve");
	case Policy::Closed: return QStringLiteral("Closed");
	}

	return {};
}
