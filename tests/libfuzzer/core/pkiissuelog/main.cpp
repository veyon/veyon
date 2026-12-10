// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiIssueLog.h"
#include "PkiState.h"

#include <cstdlib>

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



// parsers of the CA-host PKI state (06-pki.md §3): the issue log and the state are read from the
// SecretStore, but a damaged or restored file (CA key backup, 06-pki.md §11.1) must never crash the
// service; accepted documents must survive a serialise/parse round trip unchanged
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	const auto input = Veyon::Crypto::ByteView(data, qsizetype(size));

	if (const auto log = PkiIssueLog::parse(input); log.has_value())
	{
		const auto json = log->toJson();
		const auto reparsed = PkiIssueLog::parse(json);
		if (reparsed.has_value() == false || reparsed->toJson() != json ||
			reparsed->entries().size() != log->entries().size())
		{
			abort();
		}
	}

	if (const auto state = PkiState::parse(input); state.has_value())
	{
		const auto reparsed = PkiState::parse(state->toJson());
		if (reparsed.has_value() == false || *reparsed != *state)
		{
			abort();
		}
	}

	return 0;
}
