// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFileInfo>
#include <QScopeGuard>
#include <QUrl>

#include "MacOSLaunchd.h"
#include "MacOSServerLauncher.h"

#include <Security/AuthSession.h>
#include <Security/SecBase.h>
#include <Security/SecCode.h>
#include <Security/SecStaticCode.h>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <grp.h>
#include <libproc.h>
#include <limits>
#include <poll.h>
#include <pwd.h>
#include <spawn.h>
#include <string>
#include <sys/proc_info.h>
#include <unistd.h>
#include <vector>


namespace {

// private, but stable since macOS 10.14 and used by e.g. Chromium and Qt Creator: makes the spawned process
// responsible for itself, so that TCC checks the permissions of the server and not those of veyon-service
using SetDisclaimFunction = int (*)(posix_spawnattr_t*, int);

constexpr auto UserProgramSearchPath = "/usr/bin:/bin:/usr/sbin:/sbin";

void helperError(const char* message)
{
	fprintf(stderr, "veyon-service (session server helper): %s\n", message);
}



bool parseUserId(const char* text, uid_t* userId)
{
	if (text == nullptr || *text < '0' || *text > '9')
	{
		return false;
	}

	char* end = nullptr;
	errno = 0;
	const auto value = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || value > UINT_MAX - 1)
	{
		return false;
	}

	*userId = uid_t(value);
	return true;
}



bool writeAll(int fd, const char* data, size_t size)
{
	while (size > 0)
	{
		const auto written = write(fd, data, size);
		if (written < 0 && errno == EINTR)
		{
			continue;
		}
		if (written <= 0)
		{
			return false;
		}
		data += written;
		size -= size_t(written);
	}

	return true;
}



// reads exactly one byte: everything after it (the IPC credentials line) is left for the server
bool waitForContinue(int fd, int timeout)
{
	pollfd pollFd{fd, POLLIN, 0};
	int result = 0;
	do
	{
		result = poll(&pollFd, 1, timeout);
	} while (result < 0 && errno == EINTR);

	if (result <= 0)
	{
		return false;
	}

	char byte = 0;
	ssize_t bytesRead = 0;
	do
	{
		bytesRead = read(fd, &byte, 1);
	} while (bytesRead < 0 && errno == EINTR);

	return bytesRead == 1 && byte == MacOSServerLauncher::ContinueByte;
}

}



QStringList MacOSServerLauncher::launchArguments(uid_t userId, const QString& helperPath, const QString& serverPath,
												 const QStringList& serverArguments)
{
	return QStringList{QStringLiteral("asuser"), QString::number(userId), helperPath,
					   QString::fromLatin1(HelperArgument), QString::number(userId), serverPath} +
		serverArguments;
}



std::optional<MacOSServerLauncher::HelperArguments> MacOSServerLauncher::parseHelperArguments(int argc, char** argv)
{
	if (isHelperInvocation(argc, argv) == false || argc < 4)
	{
		return std::nullopt;
	}

	HelperArguments arguments;
	if (parseUserId(argv[2], &arguments.userId) == false || arguments.userId == 0)
	{
		return std::nullopt;
	}

	if (argv[3] == nullptr || argv[3][0] != '/')
	{
		return std::nullopt;
	}

	for (int i = 3; i < argc; ++i)
	{
		arguments.serverArguments.push_back(argv[i]);
	}

	return arguments;
}



bool MacOSServerLauncher::isHelperInvocation(int argc, char** argv)
{
	return argc >= 2 && argv[1] != nullptr && strcmp(argv[1], HelperArgument) == 0;
}



pid_t MacOSServerLauncher::parseProcessIdLine(const QByteArray& line)
{
	const auto prefix = QByteArray(ProcessIdLinePrefix);
	if (line.size() > MaximumProcessIdLineLength || line.startsWith(prefix) == false || line.endsWith('\n') == false)
	{
		return -1;
	}

	const auto number = line.mid(prefix.size(), line.size() - prefix.size() - 1);
	if (number.isEmpty() || number.size() > 10 || number.startsWith('0'))
	{
		return -1;
	}
	for (const auto character : number)
	{
		if (character < '0' || character > '9')
		{
			return -1;
		}
	}

	bool ok = false;
	const auto processId = number.toLongLong(&ok);
	return ok && processId > 1 && processId <= std::numeric_limits<pid_t>::max() ? pid_t(processId) : -1;
}



bool MacOSServerLauncher::isHelperProcess(pid_t processId, pid_t launcherProcessId, const QString& helperPath)
{
	if (processId <= 1 || launcherProcessId <= 1 ||
		(processId != launcherProcessId && parentProcessId(processId) != launcherProcessId))
	{
		return false;
	}

	bool ok = false;
	return processUserId(processId, &ok) == 0 && ok && isProcessOf(processId, {helperPath});
}



bool MacOSServerLauncher::isProcessOf(pid_t processId, const QStringList& programs)
{
	if (processId <= 1)
	{
		return false;
	}

	// empty for zombies
	const auto path = MacOSLaunchdJob::processPath(processId);
	if (path.isEmpty())
	{
		return false;
	}

	const auto canonicalPath = QFileInfo(path).canonicalFilePath();
	for (const auto& program : programs)
	{
		const auto canonicalProgram = QFileInfo(program).canonicalFilePath();
		if (canonicalProgram.isEmpty() == false && canonicalProgram == canonicalPath)
		{
			return true;
		}
	}

	return false;
}



QString MacOSServerLauncher::tlsHostKeyRefusal(const QStringList& executables)
{
	for (const auto& executable : executables)
	{
		const auto refusal = codeSignatureRefusal(executable);
		if (refusal.isEmpty() == false)
		{
			return QStringLiteral("%1: %2 - the session server does not get the TLS host key (sign veyon-server and "
								  "veyon-service with a Developer ID and the hardened runtime)")
				.arg(executable, refusal);
		}
	}

	return {};
}



int MacOSServerLauncher::runHelper(int argc, char** argv)
{
	const auto arguments = parseHelperArguments(argc, argv);
	if (arguments.has_value() == false)
	{
		helperError("invalid arguments");
		return InvalidArguments;
	}

	if (getuid() != 0 || geteuid() != 0)
	{
		helperError("must be started by veyon-service as root");
		return NotRoot;
	}

	// launchctl asuser has to have moved this process into the user's GUI login session, otherwise the server
	// would run without access to the window server
	SecuritySessionId securitySessionId = 0;
	SessionAttributeBits sessionAttributes = 0;
	if (SessionGetInfo(callerSecuritySession, &securitySessionId, &sessionAttributes) != errSecSuccess ||
		(sessionAttributes & sessionHasGraphicAccess) == 0)
	{
		helperError("not running in a GUI login session");
		return NoGuiSession;
	}

	auto bufferSize = sysconf(_SC_GETPW_R_SIZE_MAX);
	std::vector<char> buffer(size_t(bufferSize > 0 ? bufferSize : 16384));
	passwd passwordEntry{};
	passwd* user = nullptr;
	if (getpwuid_r(arguments->userId, &passwordEntry, buffer.data(), buffer.size(), &user) != 0 || user == nullptr ||
		user->pw_name == nullptr || user->pw_dir == nullptr)
	{
		helperError("unknown user");
		return UnknownUser;
	}

	const std::string userName = user->pw_name;
	const std::string homeDirectory = user->pw_dir;
	const std::string shell = user->pw_shell && user->pw_shell[0] == '/' ? user->pw_shell : "/bin/zsh";
	const auto groupId = user->pw_gid;

	// veyon-service registers this process ID with the IPC endpoint and only then lets the server start
	char processIdLine[MaximumProcessIdLineLength + 1];
	const auto lineLength = snprintf(processIdLine, sizeof(processIdLine), "%s%d\n", ProcessIdLinePrefix, int(getpid()));
	if (lineLength <= 0 || lineLength >= int(sizeof(processIdLine)) ||
		writeAll(STDOUT_FILENO, processIdLine, size_t(lineLength)) == false ||
		waitForContinue(STDIN_FILENO, ContinueTimeout) == false)
	{
		helperError("veyon-service did not confirm the start");
		return NotConfirmed;
	}

	// the server's own output must not end up in the channel of the process ID line
	if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
	{
		helperError("failed to redirect stdout");
		return ExecFailed;
	}

	if (initgroups(userName.c_str(), int(groupId)) != 0 || setgid(groupId) != 0 || setuid(arguments->userId) != 0 ||
		getuid() != arguments->userId || geteuid() != arguments->userId || getgid() != groupId ||
		getegid() != groupId || setuid(0) == 0)
	{
		helperError("failed to drop privileges");
		return DropPrivilegesFailed;
	}

	// per-user temporary directory (created on demand), as in every other process of the user
	char temporaryDirectory[PATH_MAX] = {0};
	if (confstr(_CS_DARWIN_USER_TEMP_DIR, temporaryDirectory, sizeof(temporaryDirectory)) == 0)
	{
		strlcpy(temporaryDirectory, "/tmp/", sizeof(temporaryDirectory));
	}

	if (chdir(homeDirectory.c_str()) != 0 && chdir("/") != 0)
	{
		helperError("failed to change the working directory");
		return ExecFailed;
	}

	const auto environmentEntry = [](const char* name, const std::string& value) {
		return std::string(name) + "=" + value;
	};
	const std::vector<std::string> environment{
		environmentEntry("HOME", homeDirectory),
		environmentEntry("USER", userName),
		environmentEntry("LOGNAME", userName),
		environmentEntry("SHELL", shell),
		environmentEntry("PATH", UserProgramSearchPath),
		environmentEntry("TMPDIR", temporaryDirectory),
	};
	std::vector<char*> environmentPointers;
	for (const auto& entry : environment)
	{
		environmentPointers.push_back(const_cast<char*>(entry.c_str()));
	}
	environmentPointers.push_back(nullptr);

	auto serverArguments = arguments->serverArguments;
	serverArguments.push_back(nullptr);

	posix_spawnattr_t attributes;
	posix_spawn_file_actions_t fileActions;
	if (posix_spawnattr_init(&attributes) != 0 || posix_spawn_file_actions_init(&fileActions) != 0)
	{
		helperError("posix_spawn initialisation failed");
		return ExecFailed;
	}

	// replace this process (same process ID), only stdin, stdout and stderr are inherited, default signal
	// handling (veyon-service ignores SIGTERM and SIGINT) and nothing blocked
	sigset_t allSignals;
	sigset_t noSignals;
	sigfillset(&allSignals);
	sigemptyset(&noSignals);
	const auto flags = POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF |
		POSIX_SPAWN_SETSIGMASK;
	if (posix_spawnattr_setflags(&attributes, short(flags)) != 0 ||
		posix_spawnattr_setsigdefault(&attributes, &allSignals) != 0 ||
		posix_spawnattr_setsigmask(&attributes, &noSignals) != 0 ||
		posix_spawn_file_actions_addinherit_np(&fileActions, STDIN_FILENO) != 0 ||
		posix_spawn_file_actions_addinherit_np(&fileActions, STDOUT_FILENO) != 0 ||
		posix_spawn_file_actions_addinherit_np(&fileActions, STDERR_FILENO) != 0)
	{
		helperError("posix_spawn initialisation failed");
		return ExecFailed;
	}

	const auto setDisclaim = reinterpret_cast<SetDisclaimFunction>(dlsym(RTLD_DEFAULT, "responsibility_spawnattrs_setdisclaim"));
	if (setDisclaim == nullptr || setDisclaim(&attributes, 1) != 0)
	{
		helperError("could not disclaim responsibility - privacy permissions are checked for veyon-service");
	}

	const auto error = posix_spawn(nullptr, serverArguments[0], &fileActions, &attributes, serverArguments.data(),
								   environmentPointers.data());

	// only reached on errors
	posix_spawn_file_actions_destroy(&fileActions);
	posix_spawnattr_destroy(&attributes);
	fprintf(stderr, "veyon-service (session server helper): failed to execute %s: %s\n", serverArguments[0],
			strerror(error));

	return ExecFailed;
}



pid_t MacOSServerLauncher::parentProcessId(pid_t processId)
{
	proc_bsdinfo info{};
	if (proc_pidinfo(processId, PROC_PIDTBSDINFO, 0, &info, int(sizeof(info))) != int(sizeof(info)))
	{
		return -1;
	}

	return pid_t(info.pbi_ppid);
}



quint64 MacOSServerLauncher::processStartTime(pid_t processId)
{
	proc_bsdinfo info{};
	if (processId <= 0 || proc_pidinfo(processId, PROC_PIDTBSDINFO, 0, &info, int(sizeof(info))) != int(sizeof(info)))
	{
		return 0;
	}

	return quint64(info.pbi_start_tvsec) * 1000000 + quint64(info.pbi_start_tvusec);
}



uid_t MacOSServerLauncher::processUserId(pid_t processId, bool* ok)
{
	proc_bsdinfo info{};
	*ok = proc_pidinfo(processId, PROC_PIDTBSDINFO, 0, &info, int(sizeof(info))) == int(sizeof(info));
	// effective and real user
	*ok = *ok && info.pbi_uid == info.pbi_ruid;

	return *ok ? uid_t(info.pbi_uid) : uid_t(-1);
}



QString MacOSServerLauncher::codeSignatureRefusal(const QString& executable)
{
	const auto url = QUrl::fromLocalFile(executable).toCFURL();
	SecStaticCodeRef code = nullptr;
	auto status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
	CFRelease(url);
	if (status != errSecSuccess || code == nullptr)
	{
		return QStringLiteral("SecStaticCodeCreateWithPath() failed with %1").arg(status);
	}

	const auto releaseCode = qScopeGuard([code]() { CFRelease(code); });

	// fails for unsigned code and for code modified after signing
	status = SecStaticCodeCheckValidity(code, kSecCSDefaultFlags, nullptr);
	if (status != errSecSuccess)
	{
		return QStringLiteral("no valid code signature (%1)").arg(status);
	}

	CFDictionaryRef information = nullptr;
	status = SecCodeCopySigningInformation(code, SecCSFlags(kSecCSSigningInformation | kSecCSRequirementInformation),
										   &information);
	if (status != errSecSuccess || information == nullptr)
	{
		return QStringLiteral("SecCodeCopySigningInformation() failed with %1").arg(status);
	}
	const auto releaseInformation = qScopeGuard([information]() { CFRelease(information); });

	// without the hardened runtime (and for ad-hoc signed code, which a user could replace by an equally valid
	// ad-hoc signed copy of their own) a debugger authorised by an administrator (system.privilege.taskport,
	// DevToolsSecurity) gets the task port of a session server running as the session user
	uint32_t flags = 0;
	const auto flagsValue = CFDictionaryGetValue(information, kSecCodeInfoFlags);
	if (flagsValue == nullptr || CFGetTypeID(flagsValue) != CFNumberGetTypeID() ||
		CFNumberGetValue(static_cast<CFNumberRef>(flagsValue), kCFNumberSInt32Type, &flags) == false)
	{
		return QStringLiteral("no code signature flags");
	}
	if (flags & kSecCodeSignatureAdhoc)
	{
		return QStringLiteral("ad-hoc signature");
	}
	if ((flags & kSecCodeSignatureRuntime) == 0)
	{
		return QStringLiteral("not signed with the hardened runtime");
	}

	const auto teamIdentifier = CFDictionaryGetValue(information, kSecCodeInfoTeamIdentifier);
	if (teamIdentifier == nullptr || CFGetTypeID(teamIdentifier) != CFStringGetTypeID() ||
		CFStringGetLength(static_cast<CFStringRef>(teamIdentifier)) == 0)
	{
		return QStringLiteral("signature without team identifier");
	}

	// with this entitlement any process of the session user may get the task port
	const auto entitlements = CFDictionaryGetValue(information, kSecCodeInfoEntitlementsDict);
	if (entitlements && CFGetTypeID(entitlements) == CFDictionaryGetTypeID())
	{
		const auto value = CFDictionaryGetValue(static_cast<CFDictionaryRef>(entitlements),
												CFSTR("com.apple.security.get-task-allow"));
		if (value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(static_cast<CFBooleanRef>(value)))
		{
			return QStringLiteral("signed with the get-task-allow entitlement");
		}
	}

	return {};
}
