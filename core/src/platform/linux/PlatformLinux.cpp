// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Platform.h"

#include <csignal>
#include <execinfo.h>


static QString formattedBacktraceString()
{
	static constexpr int BackTraceMaxDepth = 20;

	void* stackFrame[BackTraceMaxDepth + 1];
	const auto frameCount = backtrace(stackFrame, BackTraceMaxDepth + 1);

	char** humanReadableFrames = backtrace_symbols(stackFrame, frameCount);

	QStringList list{QLatin1String("BACKTRACE:")};
	list.reserve(frameCount);
	for (int i = 1; i < frameCount; i++)
	{
		list.append(QStringLiteral("\t %1").arg(QLatin1String(humanReadableFrames[i])));
	}

	free(humanReadableFrames);

	return list.join(QLatin1String("\n"));
}



static void abortOnSignal(int signal)
{
	vCritical() << "Received signal" << signal;

	qCritical().noquote() << formattedBacktraceString();

	qFatal("Aborting due to severe error");
	::abort();
}



namespace Veyon::Platform {

// no state on Linux, so d stays null; defined only for the destructor of std::unique_ptr
class PlatformPrivate
{
};



Platform::Platform()
{
	// make sure to load global config from default config dirs independent of environment variables
	qunsetenv("XDG_CONFIG_DIRS");

	// don't abort with SIGPIPE when writing to closed sockets e.g. while shutting down VncConnection
	::signal(SIGPIPE, SIG_IGN);

	::signal(SIGKILL, abortOnSignal);
	::signal(SIGBUS, abortOnSignal);
	::signal(SIGSEGV, abortOnSignal);
}



Platform::~Platform() = default;

} // namespace Veyon::Platform
