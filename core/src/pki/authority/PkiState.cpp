// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonDocument>
#include <QJsonObject>

#include "PkiState.h"

#include <cmath>

namespace PkiStateKeys {
inline constexpr auto Policy = QLatin1String("policy");
inline constexpr auto OpenUntil = QLatin1String("openUntil");
inline constexpr auto TokenGeneration = QLatin1String("tokenGeneration");
inline constexpr auto CaBackupVerifiedAt = QLatin1String("caBackupVerifiedAt");
inline constexpr auto IssueLogIncompleteSince = QLatin1String("issueLogIncompleteSince");
}

// 9999-12-31T23:59:59Z
static constexpr qint64 MaximumStateTime = 253402300799LL;
static constexpr qint64 MaximumStateTokenGeneration = qint64(1) << 52;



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
		readInteger(object, PkiStateKeys::TokenGeneration, 1, MaximumStateTokenGeneration, state.tokenGeneration) == false ||
		readInteger(object, PkiStateKeys::CaBackupVerifiedAt, 0, MaximumStateTime, state.caBackupVerifiedAt) == false ||
		readInteger(object, PkiStateKeys::IssueLogIncompleteSince, 0, MaximumStateTime, state.issueLogIncompleteSince) == false)
	{
		return {};
	}

	return state;
}



QByteArray PkiState::toJson() const
{
	return QJsonDocument(QJsonObject{
							 {PkiStateKeys::Policy, policyName(policy)},
							 {PkiStateKeys::OpenUntil, openUntil},
							 {PkiStateKeys::TokenGeneration, tokenGeneration},
							 {PkiStateKeys::CaBackupVerifiedAt, caBackupVerifiedAt},
							 {PkiStateKeys::IssueLogIncompleteSince, issueLogIncompleteSince},
						 })
		.toJson(QJsonDocument::Compact);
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
