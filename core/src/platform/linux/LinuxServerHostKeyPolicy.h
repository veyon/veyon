// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>
#include <QtGlobal>

#include "VeyonCore.h"

#include <sys/types.h>

// Decides whether veyon-service may hand the TLS host key to a session server (threat model
// T-PROC-02, 02-ipc.md §1a.4, §6): a server running as the session user (Wayland) makes itself
// non-dumpable only in main(), so a process of the session user may attach before. That is
// prevented by Yama (kernel.yama.ptrace_scope >= 1) or, for a server the service's child execs
// directly after setuid(), by the kernel making it non-dumpable at execve(): the binary is owned by
// root and not readable by group/other, and fs.suid_dumpable is not 1. The latter does not hold
// when the server is started through systemd-run: systemd-run runs as the session user and is
// dumpable, and a ptrace attachment to it survives the execve() of the server.
class VEYON_CORE_EXPORT LinuxServerHostKeyPolicy
{
public:
	struct Conditions
	{
		bool runAsSessionUser = true;
		bool ptraceRestricted = false;
		bool launchedThroughSystemdRun = true;
		// see nonDumpableFromExecFailure(), empty if the condition holds
		QString nonDumpableFromExecFailure = QStringLiteral("unknown");
	};

	// empty if the server may get the host key, else the cause and remedy
	static QString refusal(const Conditions& conditions);

	// kernel.yama.ptrace_scope >= 1
	static bool isPtraceRestricted();

	// as seen from the session (master, CLI, WebAPI): whether the server of the session may lack
	// the host key. logindSessionType is the logind Type of the session as veyon-service decides
	// with it (empty if unknown); only "x11" is sure, every other type (wayland, tty, none) may run
	// the server as the session user. The further launch conditions of refusal() are not known
	// there, so this is true whenever refusal() could be non-empty.
	static bool isPossiblyWithheld(const QString& logindSessionType, bool ptraceRestricted);

	// why the server binary would not be non-dumpable from execve() on, empty if it would be;
	// statSucceeded false, fileSystemType 0 (statfs() failed) or suidDumpable empty (unreadable)
	// fail closed
	static QString nonDumpableFromExecFailure(const QString& serverFilePath, bool statSucceeded, uid_t owner,
											  mode_t mode, quint32 fileSystemType, const QByteArray& suidDumpable);

	// local file systems on which the kernel decides about read access by the mode bits checked
	// here (f_type of statfs(), as unsigned 32 bit value, since f_type is signed on 32 bit
	// systems); on others permissions are decided elsewhere (NFS server, FUSE daemon), so mode 0711
	// can coexist with read access. overlayfs checks the mode of the overlay inode first and can
	// only be stricter.
	static bool isModeEnforcingFileSystem(quint32 fileSystemType);
};
