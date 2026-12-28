// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include "PkiEnrollmentClientState.h"
#include "PkiEnrollmentProtocol.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentials.h"

#include <array>
#include <cmath>
#include <utility>

namespace {

using Phase = PkiEnrollmentClientState::Phase;
using Result = PkiEnrollmentClientState::Result;
using Backoff = PkiEnrollmentClientState::Backoff;

// Unix seconds up to the year 9999
constexpr qint64 MaximumTime = 253402300799;

const std::array<std::pair<Phase, const char*>, 6> PhaseNames{{
	{Phase::Inactive, "inactive"},
	{Phase::Enrolling, "enrolling"},
	{Phase::Pending, "pending"},
	{Phase::Enrolled, "enrolled"},
	{Phase::Renewing, "renewing"},
	{Phase::Failed, "failed"},
}};

const std::array<std::pair<Result, const char*>, 18> ResultNames{{
	{Result::None, "none"},
	{Result::Issued, "issued"},
	{Result::Pending, "pending"},
	{Result::Denied, "denied"},
	{Result::Expired, "expired"},
	{Result::Unreachable, "unreachable"},
	{Result::InvalidResponse, "invalid-response"},
	{Result::InvalidCertificate, "invalid-certificate"},
	{Result::RateLimited, "rate-limited"},
	{Result::InvalidToken, "invalid-token"},
	{Result::EnrollmentClosed, "enrollment-closed"},
	{Result::BadRequest, "bad-request"},
	{Result::NotFound, "not-found"},
	{Result::ServerError, "server-error"},
	{Result::NoToken, "no-token"},
	{Result::ClockSkew, "clock-skew"},
	{Result::LocalError, "local-error"},
	{Result::Verification, "verification"},
}};

const std::array<std::pair<Backoff, const char*>, 5> BackoffNames{{
	{Backoff::None, "none"},
	{Backoff::Network, "network"},
	{Backoff::Pending, "pending"},
	{Backoff::Closed, "closed"},
	{Backoff::Denied, "denied"},
}};

template<typename T, std::size_t N>
QString nameOf(const std::array<std::pair<T, const char*>, N>& names, T value)
{
	for (const auto& entry : names)
	{
		if (entry.first == value)
		{
			return QString::fromLatin1(entry.second);
		}
	}
	return {};
}

template<typename T, std::size_t N>
std::optional<T> valueOf(const std::array<std::pair<T, const char*>, N>& names, const QJsonValue& value)
{
	if (value.isString() == false)
	{
		return std::nullopt;
	}
	for (const auto& entry : names)
	{
		if (value.toString() == QLatin1String(entry.second))
		{
			return entry.first;
		}
	}
	return std::nullopt;
}

// integral JSON number in 0..maximum
std::optional<qint64> integer(const QJsonValue& value, qint64 maximum)
{
	if (value.isDouble() == false)
	{
		return std::nullopt;
	}
	const auto number = value.toDouble();
	if (std::isfinite(number) == false || number < 0 || number > double(maximum) || std::floor(number) != number)
	{
		return std::nullopt;
	}
	return qint64(number);
}

bool isLowerHex(const QString& text, qsizetype maximumSize)
{
	if (text.size() > maximumSize)
	{
		return false;
	}
	for (const auto c : text)
	{
		if ((c < QLatin1Char('0') || c > QLatin1Char('9')) && (c < QLatin1Char('a') || c > QLatin1Char('f')))
		{
			return false;
		}
	}
	return true;
}

bool isPrintableAscii(const QString& text)
{
	for (const auto c : text)
	{
		if (c.unicode() < 0x20 || c.unicode() > 0x7e)
		{
			return false;
		}
	}
	return true;
}

}



std::optional<PkiEnrollmentClientState> PkiEnrollmentClientState::fromJson(const QByteArray& json)
{
	if (json.size() > MaximumSize)
	{
		return std::nullopt;
	}

	const auto object = PkiEnrollmentProtocol::parseJsonObject(json, MaximumSize, MaximumMembers);
	if (object.has_value() == false)
	{
		return std::nullopt;
	}

	const auto version = integer(object->value(QStringLiteral("v")), Version);
	if (version.has_value() == false || *version != Version)
	{
		return std::nullopt;
	}

	PkiEnrollmentClientState state;
	bool valid = true;

	const auto readTime = [&](const char* key, qint64& target) {
		const auto value = object->value(QLatin1String(key));
		if (value.isUndefined())
		{
			return;
		}
		const auto time = integer(value, MaximumTime);
		valid = valid && time.has_value();
		target = time.value_or(0);
	};

	const auto readEnum = [&](const char* key, auto& names, auto& target) {
		const auto value = object->value(QLatin1String(key));
		if (value.isUndefined())
		{
			return;
		}
		const auto parsed = valueOf(names, value);
		valid = valid && parsed.has_value();
		if (parsed.has_value())
		{
			target = *parsed;
		}
	};

	const auto readString = [&](const char* key, QString& target, qsizetype maximumSize, bool hex) {
		const auto value = object->value(QLatin1String(key));
		if (value.isUndefined())
		{
			return;
		}
		const auto text = value.toString();
		valid = valid && value.isString() && text.size() <= maximumSize &&
			(hex ? isLowerHex(text, maximumSize) : isPrintableAscii(text));
		target = text;
	};

	readEnum("phase", PhaseNames, state.phase);
	readTime("since", state.since);
	readTime("lastAttempt", state.lastAttempt);
	readTime("lastContact", state.lastContact);
	readEnum("lastResult", ResultNames, state.lastResult);
	readString("lastError", state.lastError, MaximumErrorSize, false);
	readTime("nextAttempt", state.nextAttempt);
	readEnum("backoff", BackoffNames, state.backoff);
	readString("pendingRef", state.pendingReference, PendingReferenceSize, true);
	// written by earlier versions
	readString("pendingId", state.pendingId, PkiEnrollmentProtocol::RequestIdSize, true);
	readTime("pendingSince", state.pendingSince);
	readString("renewalDeniedSerial", state.renewalDeniedSerial, 64, true);
	readTime("renewalDeniedAt", state.renewalDeniedAt);
	readString("configurationHash", state.configurationHash, 64, true);

	const auto attempt = object->value(QStringLiteral("attempt"));
	if (attempt.isUndefined() == false)
	{
		const auto value = integer(attempt, MaximumAttempt);
		valid = valid && value.has_value();
		state.attempt = int(value.value_or(0));
	}

	const auto renewalDenials = object->value(QStringLiteral("renewalDenials"));
	if (renewalDenials.isUndefined() == false)
	{
		const auto value = integer(renewalDenials, MaximumRenewalDenials);
		valid = valid && value.has_value();
		state.renewalDenials = int(value.value_or(0));
	}

	// the installed certificate (an object of its own: the protocol parser limits the members)
	const auto installed = object->value(QStringLiteral("installed"));
	if (installed.isUndefined() == false)
	{
		valid = valid && installed.isObject();
		const auto installedObject = installed.toObject();
		const auto serial = installedObject.value(QStringLiteral("serial"));
		const auto hostName = installedObject.value(QStringLiteral("hostName"));
		const auto foreign = installedObject.value(QStringLiteral("foreign"));
		const auto foreignSerial = installedObject.value(QStringLiteral("foreignSerial"));
		const auto at = installedObject.value(QStringLiteral("at"));
		if (at.isUndefined() == false)
		{
			// written with the serial only
			const auto time = integer(at, MaximumTime);
			valid = valid && time.has_value() && serial.isString();
			state.installedAt = time.value_or(0);
		}
		state.foreignSerial = foreignSerial.toString();
		state.installedSerial = serial.toString();
		state.installedHostName = hostName.toString();
		state.foreignCertificate = foreign.toBool();
		valid = valid && installedObject.size() <= 5 && (serial.isUndefined() || serial.isString()) &&
			(foreignSerial.isUndefined() || foreignSerial.isString()) && isLowerHex(state.foreignSerial, 64) &&
			isLowerHex(state.installedSerial, 64) && (hostName.isUndefined() || hostName.isString()) &&
			state.installedHostName.size() <= PkiEnrollmentProtocol::MaximumHostnameSize &&
			isPrintableAscii(state.installedHostName) && (foreign.isUndefined() || foreign.isBool());
	}

	const auto mismatch = object->value(QStringLiteral("mismatch"));
	if (mismatch.isUndefined() == false)
	{
		valid = valid && mismatch.isObject();
		const auto mismatchObject = mismatch.toObject();
		const auto serial = mismatchObject.value(QStringLiteral("serial"));
		const auto hostName = mismatchObject.value(QStringLiteral("hostName"));
		const auto seconds = integer(mismatchObject.value(QStringLiteral("seconds")), MaximumMismatchSeconds);
		const auto steps = integer(mismatchObject.value(QStringLiteral("steps")), MaximumMismatchSteps);
		state.mismatchSerial = serial.toString();
		state.mismatchHostName = hostName.toString();
		state.mismatchSeconds = seconds.value_or(0);
		state.mismatchSteps = int(steps.value_or(0));
		valid = valid && mismatchObject.size() <= 4 && serial.isString() && state.mismatchSerial.isEmpty() == false &&
			isLowerHex(state.mismatchSerial, 64) && (hostName.isUndefined() || hostName.isString()) &&
			state.mismatchHostName.size() <= PkiEnrollmentProtocol::MaximumHostnameSize &&
			isPrintableAscii(state.mismatchHostName) && seconds.has_value() && steps.has_value();
	}

	const auto requested = object->value(QStringLiteral("requested"));
	if (requested.isUndefined() == false)
	{
		valid = valid && requested.isObject();
		const auto requestedObject = requested.toObject();
		const auto key = requestedObject.value(QStringLiteral("key"));
		const auto hostName = requestedObject.value(QStringLiteral("hostName"));
		state.requestedKey = key.toString();
		state.requestedHostName = hostName.toString();
		valid = valid && requestedObject.size() <= 2 && key.isString() && state.requestedKey.size() == 64 &&
			isLowerHex(state.requestedKey, 64) && (hostName.isUndefined() || hostName.isString()) &&
			state.requestedHostName.size() <= PkiEnrollmentProtocol::MaximumHostnameSize &&
			isPrintableAscii(state.requestedHostName);
	}

	const auto enrollmentUnanswered = object->value(QStringLiteral("enrollmentUnanswered"));
	if (enrollmentUnanswered.isUndefined() == false)
	{
		valid = valid && enrollmentUnanswered.isBool();
		state.enrollmentUnanswered = enrollmentUnanswered.toBool();
	}

	const auto pendingRenewal = object->value(QStringLiteral("pendingRenewal"));
	if (pendingRenewal.isUndefined() == false)
	{
		valid = valid && pendingRenewal.isBool();
		state.pendingRenewal = pendingRenewal.toBool();
	}

	if (valid == false ||
		(state.pendingId.isEmpty() == false && PkiEnrollmentProtocol::isValidRequestId(state.pendingId) == false) ||
		(state.pendingReference.isEmpty() == false && state.pendingReference.size() != PendingReferenceSize))
	{
		return std::nullopt;
	}
	if (state.pendingId.isEmpty() == false)
	{
		if (state.pendingReference.isEmpty() == false && state.pendingId.startsWith(state.pendingReference) == false)
		{
			return std::nullopt;
		}
		state.pendingReference = state.pendingId.left(PendingReferenceSize);
	}

	return state;
}



QByteArray PkiEnrollmentClientState::toJson() const
{
	QJsonObject object{
		{QStringLiteral("v"), Version},
		{QStringLiteral("phase"), phaseName(phase)},
		{QStringLiteral("since"), since},
		{QStringLiteral("lastAttempt"), lastAttempt},
		{QStringLiteral("lastContact"), lastContact},
		{QStringLiteral("lastResult"), resultName(lastResult)},
		{QStringLiteral("nextAttempt"), nextAttempt},
		{QStringLiteral("backoff"), backoffName(backoff)},
		{QStringLiteral("attempt"), attempt},
	};

	// only printable ASCII, so that the file always parses again
	auto error = lastError.left(MaximumErrorSize);
	for (auto& c : error)
	{
		if (c.unicode() < 0x20 || c.unicode() > 0x7e)
		{
			c = QLatin1Char('?');
		}
	}
	if (error.isEmpty() == false)
	{
		object[QStringLiteral("lastError")] = error;
	}
	if (isPending())
	{
		object[QStringLiteral("pendingRef")] = pendingId.isEmpty() ? pendingReference : pendingId.left(PendingReferenceSize);
		object[QStringLiteral("pendingSince")] = pendingSince;
		object[QStringLiteral("pendingRenewal")] = pendingRenewal;
	}
	if (enrollmentUnanswered)
	{
		object[QStringLiteral("enrollmentUnanswered")] = true;
	}
	if (renewalDeniedSerial.isEmpty() == false)
	{
		object[QStringLiteral("renewalDeniedSerial")] = renewalDeniedSerial;
		object[QStringLiteral("renewalDenials")] = renewalDenials;
		if (renewalDeniedAt != 0)
		{
			object[QStringLiteral("renewalDeniedAt")] = renewalDeniedAt;
		}
	}
	if (configurationHash.isEmpty() == false)
	{
		object[QStringLiteral("configurationHash")] = configurationHash;
	}
	if (installedSerial.isEmpty() == false || foreignCertificate)
	{
		QJsonObject installed;
		if (installedSerial.isEmpty() == false)
		{
			installed[QStringLiteral("serial")] = installedSerial;
			installed[QStringLiteral("hostName")] = installedHostName;
			if (installedAt > 0)
			{
				installed[QStringLiteral("at")] = installedAt;
			}
		}
		if (foreignCertificate)
		{
			installed[QStringLiteral("foreign")] = true;
			if (foreignSerial.isEmpty() == false)
			{
				installed[QStringLiteral("foreignSerial")] = foreignSerial;
			}
		}
		object[QStringLiteral("installed")] = installed;
	}
	if (mismatchSerial.isEmpty() == false)
	{
		object[QStringLiteral("mismatch")] = QJsonObject{{QStringLiteral("serial"), mismatchSerial},
														 {QStringLiteral("hostName"), mismatchHostName},
														 {QStringLiteral("seconds"), mismatchSeconds},
														 {QStringLiteral("steps"), mismatchSteps}};
	}
	if (requestedKey.isEmpty() == false)
	{
		object[QStringLiteral("requested")] =
			QJsonObject{{QStringLiteral("key"), requestedKey}, {QStringLiteral("hostName"), requestedHostName}};
	}

	return QJsonDocument(object).toJson(QJsonDocument::Indented);
}



QString PkiEnrollmentClientState::filePath(const VeyonConfiguration& configuration)
{
	return QFileInfo(TlsHostCredentials::certificateFilePath(configuration)).absolutePath() + QLatin1Char('/') +
		fileName();
}



QString PkiEnrollmentClientState::fileName()
{
	return QStringLiteral("enrollment.json");
}



QString PkiEnrollmentClientState::requestIdSecret()
{
	return QStringLiteral("tls/enrollmentRequestId");
}



std::optional<PkiEnrollmentClientState> PkiEnrollmentClientState::load(const QString& path)
{
	QFile file(path);
	if (file.exists() == false)
	{
		return PkiEnrollmentClientState{};
	}
	if (file.open(QFile::ReadOnly) == false)
	{
		return std::nullopt;
	}
	const auto json = file.read(MaximumSize + 1);
	return fromJson(json);
}



bool PkiEnrollmentClientState::save(const QString& path) const
{
	return TlsDefaultHostCertificate::writeCertificateFile(path, toJson());
}



QString PkiEnrollmentClientState::phaseName(Phase phase)
{
	return nameOf(PhaseNames, phase);
}



QString PkiEnrollmentClientState::resultName(Result result)
{
	return nameOf(ResultNames, result);
}



QString PkiEnrollmentClientState::backoffName(Backoff backoff)
{
	return nameOf(BackoffNames, backoff);
}
