/*
 * OsXFilesystemFunctions.h - declaration of OsXFilesystemFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#pragma once

#include "PlatformFilesystemFunctions.h"

#include <sys/types.h>

class OsXFilesystemFunctions : public PlatformFilesystemFunctions
{
public:
	QString personalAppDataPath() const override;
	QString globalAppDataPath() const override;
	QString globalTempPath() const override;

	QString fileOwnerGroup(const QString& filePath) override;
	bool setFileOwnerGroup(const QString& filePath, const QString& ownerGroup) override;
	bool setFileOwnerGroupPermissions(const QString& filePath, QFile::Permissions permissions) override;

	bool openFileSafely(QFile* file, QFile::OpenMode openMode, QFile::Permissions permissions) override;

	PlatformCoreFunctions::ProcessId findFileLockingProcess(const QString& filePath) const override;

	// resolves symlinks in the existing part of a path
	static QString canonicalPath(const QString& path);

	// creates the directory (mode 0755) or fixes owner/mode of an existing one, refuses symlinks
	static bool ensureRootOnlyDirectory(const QString& path, uid_t owner);
};
