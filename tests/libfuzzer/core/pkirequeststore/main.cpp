// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "PkiRequestStore.h"

#include <cstdlib>

static void discardLogMessage(QtMsgType, const QMessageLogContext&, const QString&)
{
}



// parser of the enrollment request store (pki/requests, WP11d): read from the SecretStore, but a
// damaged document must never crash the service; accepted documents must survive a serialise/parse
// round trip unchanged, and expiry and shrinking must keep them valid
extern "C" int LLVMFuzzerTestOneInput(const char* data, size_t size)
{
	static const auto previousMessageHandler = qInstallMessageHandler(discardLogMessage);
	Q_UNUSED(previousMessageHandler)

	auto store = PkiRequestStore::parse(Veyon::Crypto::ByteView(data, qsizetype(size)));
	if (store.has_value() == false)
	{
		return 0;
	}

	const auto json = store->toJson();
	const auto reparsed = PkiRequestStore::parse(json);
	if (reparsed.has_value() == false || reparsed->toJson() != json ||
		reparsed->requests().size() != store->requests().size())
	{
		abort();
	}

	store->applyExpiry(1798761600);
	(void)store->shrinkToFit();
	if (PkiRequestStore::parse(store->toJson()).has_value() == false)
	{
		abort();
	}

	return 0;
}
