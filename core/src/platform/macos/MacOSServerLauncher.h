// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

#include "VeyonCore.h"

#include <optional>
#include <sys/types.h>
#include <vector>

// Launch chain of a session server (02-ipc.md §0, macOS row): veyon-service (root LaunchDaemon) starts
//   /bin/launchctl asuser <uid> <helper> --macos-session-server <uid> <server> [arguments]
// launchctl moves into the Mach bootstrap namespace and audit session of the user's GUI login session (WindowServer
// access) and runs the helper (veyon-service itself) as root there. The helper reports its process ID on stdout,
// waits for the service to verify it and register it with the IPC endpoint (a single continue byte on stdin),
// drops privileges to the session user and replaces itself with the server (posix_spawn with POSIX_SPAWN_SETEXEC,
// i.e. same process ID, inherited stdin with the IPC credentials line). The server disclaims the responsibility of
// veyon-service so that macOS privacy permissions (TCC) are checked for veyon-server itself.
// This works whether launchctl executes the helper directly or as its child.
class VEYON_CORE_EXPORT MacOSServerLauncher
{
public:
	static constexpr auto LaunchctlPath = "/bin/launchctl";
	static constexpr auto HelperArgument = "--macos-session-server";
	static constexpr auto ProcessIdLinePrefix = "VEYONPID ";
	static constexpr char ContinueByte = 'S';
	static constexpr int MaximumProcessIdLineLength = 32;
	static constexpr int ContinueTimeout = 10000;

	enum ExitCode {
		InvalidArguments = 120,
		NotRoot,
		NoGuiSession,
		UnknownUser,
		NotConfirmed,
		DropPrivilegesFailed,
		ExecFailed,
	};

	struct HelperArguments
	{
		uid_t userId{0};
		// server executable and its argv (server executable first), all pointing into argv
		std::vector<char*> serverArguments;
	};

	// arguments of /bin/launchctl
	static QStringList launchArguments(uid_t userId, const QString& helperPath, const QString& serverPath,
									   const QStringList& serverArguments = {});

	// argv of the helper: <program> HelperArgument <uid> <server> [arguments]; uid 0 is refused
	static std::optional<HelperArguments> parseHelperArguments(int argc, char** argv);

	static bool isHelperInvocation(int argc, char** argv);

	// "VEYONPID <pid>\n" -> pid, -1 if invalid
	static pid_t parseProcessIdLine(const QByteArray& line);

	// the reported process is the helper started by the launcher process: either launchctl itself (it executed the
	// helper) or its child, runs as root and executes helperPath
	static bool isHelperProcess(pid_t processId, pid_t launcherProcessId, const QString& helperPath);

	// the process exists (not a zombie) and executes one of the given programs
	static bool isProcessOf(pid_t processId, const QStringList& programs);

	// why the TLS host key must not be handed to a server started from these executables, empty if it may
	// (threat model T-PROC-02): a process of the session user can read the memory of a session-user server only
	// through its task port, which macOS hands out to non-root processes only for targets signed with the
	// get-task-allow entitlement (or after an administrator authorised the debugger)
	static QString tlsHostKeyRefusal(const QStringList& executables);

	// main() of the helper, only returns on errors
	static int runHelper(int argc, char** argv);

private:
	static pid_t parentProcessId(pid_t processId);
	static uid_t processUserId(pid_t processId, bool* ok);
	static bool hasGetTaskAllowEntitlement(const QString& executable, QString* error);
};
