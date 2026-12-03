// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

// paths below /var, /tmp and /etc are reached through symlinks on macOS (/private/...)
class VEYON_CORE_EXPORT MacOSPaths
{
public:
	// resolves symlinks in the existing part of a path
	static QString canonicalPath(const QString& path);
};
