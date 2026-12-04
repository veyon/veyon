// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>

#include "LinuxServerHostKeyPolicy.h"

#include <linux/magic.h>
#include <sys/stat.h>


QString LinuxServerHostKeyPolicy::refusal(const Conditions& conditions)
{
	if (conditions.runAsSessionUser == false || conditions.ptraceRestricted)
	{
		return {};
	}

	if (conditions.launchedThroughSystemdRun)
	{
		return QStringLiteral("processes of the session user can attach to veyon-server during start-up "
							  "(kernel.yama.ptrace_scope is 0 and the server is started through systemd-run) - "
							  "set kernel.yama.ptrace_scope >= 1");
	}

	if (conditions.nonDumpableFromExecFailure.isEmpty())
	{
		return {};
	}

	return QStringLiteral("processes of the session user can attach to veyon-server during start-up "
						  "(kernel.yama.ptrace_scope is 0 and %1) - set kernel.yama.ptrace_scope >= 1 "
						  "or install veyon-server with mode 0711 on a local file system")
		.arg(conditions.nonDumpableFromExecFailure);
}



bool LinuxServerHostKeyPolicy::isPossiblyWithheld(const QString& logindSessionType, bool ptraceRestricted)
{
	return ptraceRestricted == false && logindSessionType != QLatin1String("x11");
}



bool LinuxServerHostKeyPolicy::isPtraceRestricted()
{
	QFile ptraceScopeFile(QStringLiteral("/proc/sys/kernel/yama/ptrace_scope"));
	return ptraceScopeFile.open(QFile::ReadOnly) && ptraceScopeFile.readAll().trimmed().toInt() >= 1;
}



QString LinuxServerHostKeyPolicy::nonDumpableFromExecFailure(const QString& serverFilePath, bool statSucceeded,
															 uid_t owner, mode_t mode, quint32 fileSystemType,
															 const QByteArray& suidDumpable)
{
	// execve() of a binary the user cannot read sets the dumpable flag to fs.suid_dumpable, which
	// keeps the process non-dumpable unless it is 1
	if (statSucceeded == false || owner != 0 || (mode & (S_IRGRP | S_IROTH)) != 0)
	{
		return QStringLiteral("%1 is readable by the session user").arg(serverFilePath);
	}

	// the kernel decides with inode_permission(), which matches the mode bits only on these
	if (isModeEnforcingFileSystem(fileSystemType) == false)
	{
		return QStringLiteral("%1 is on a file system on which its mode can't be relied on (type 0x%2)")
			.arg(serverFilePath)
			.arg(fileSystemType, 0, 16);
	}

	const auto value = suidDumpable.trimmed();
	if (value != QByteArrayLiteral("0") && value != QByteArrayLiteral("2"))
	{
		return QStringLiteral("fs.suid_dumpable is not 0 or 2");
	}

	return {};
}



bool LinuxServerHostKeyPolicy::isModeEnforcingFileSystem(quint32 fileSystemType)
{
	// not in linux/magic.h
	static constexpr quint32 ZfsSuperMagic = 0x2fc12fc1;
	static constexpr quint32 BcachefsSuperMagic = 0xca451a4e;

	switch (fileSystemType)
	{
	case EXT4_SUPER_MAGIC: // also ext2 and ext3
	case XFS_SUPER_MAGIC:
	case BTRFS_SUPER_MAGIC:
	case F2FS_SUPER_MAGIC:
	case TMPFS_MAGIC:
	case OVERLAYFS_SUPER_MAGIC: // e.g. composefs (Fedora Atomic, bootc), live systems
	case ZfsSuperMagic:
	case BcachefsSuperMagic:
		return true;
	default:
		break;
	}

	return false;
}
