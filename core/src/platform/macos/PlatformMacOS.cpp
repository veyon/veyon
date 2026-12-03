// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Platform.h"

#include <csignal>

namespace Veyon::Platform {

// no state on macOS, so d stays null; defined only for the destructor of std::unique_ptr
class PlatformPrivate
{
};



Platform::Platform()
{
	// don't abort with SIGPIPE when writing to closed sockets e.g. while shutting down VncConnection
	::signal(SIGPIPE, SIG_IGN);
}



Platform::~Platform() = default;

} // namespace Veyon::Platform
