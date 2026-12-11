// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "pki/PkiEnrollmentClientState.h"

#include <cstdlib>

using State = PkiEnrollmentClientState;

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



// enrollment.json of the enrollment client (06-pki.md §10, WP11e): written by veyon-service, but read
// back after crashes, disk errors or edits; accepted states must survive a round trip unchanged and
// stay within the limits of the file
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	const auto state = State::fromJson(QByteArray(data, qsizetype(size)));
	if (state.has_value() == false)
	{
		return 0;
	}

	const auto json = state->toJson();
	const auto reparsed = State::fromJson(json);
	if (json.size() > State::MaximumSize || reparsed.has_value() == false || reparsed->toJson() != json ||
		state->lastError.size() > State::MaximumErrorSize || state->attempt < 0 || state->attempt > State::MaximumAttempt)
	{
		abort();
	}

	return 0;
}
