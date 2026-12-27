// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "LinuxUserProcess.h"

#include <cerrno>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>


LinuxUserProcess::LinuxUserProcess(QObject* parent) :
	QProcess(parent)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	setChildProcessModifier([this]() { setupChild(); });
#endif
}



std::optional<LinuxUserProcess::Credentials> LinuxUserProcess::credentials(uid_t userId)
{
	std::vector<char> buffer(16 * 1024);
	struct passwd entry{};
	struct passwd* result = nullptr;

	int error = 0;
	while ((error = getpwuid_r(userId, &entry, buffer.data(), buffer.size(), &result)) == ERANGE &&
		   buffer.size() < 1024 * 1024)
	{
		buffer.resize(buffer.size() * 2);
	}

	if (error != 0 || result == nullptr || result->pw_name == nullptr)
	{
		vCritical() << "no entry for user ID" << userId << "in the password database";
		return std::nullopt;
	}

	Credentials credentials;
	credentials.userId = userId;
	credentials.groupId = result->pw_gid;
	if (result->pw_dir)
	{
		credentials.homeDirectory = QString::fromLocal8Bit(result->pw_dir);
	}

	int groupCount = 64;
	credentials.supplementaryGroupIds.resize(size_t(groupCount));
	if (getgrouplist(result->pw_name, result->pw_gid, credentials.supplementaryGroupIds.data(), &groupCount) < 0)
	{
		// groupCount is the required size now
		if (groupCount <= 0)
		{
			vCritical() << "could not determine the groups of user ID" << userId;
			return std::nullopt;
		}

		credentials.supplementaryGroupIds.resize(size_t(groupCount));
		if (getgrouplist(result->pw_name, result->pw_gid, credentials.supplementaryGroupIds.data(), &groupCount) < 0)
		{
			vCritical() << "could not determine the groups of user ID" << userId;
			return std::nullopt;
		}
	}
	credentials.supplementaryGroupIds.resize(size_t(qMax(0, groupCount)));

	return credentials;
}



bool LinuxUserProcess::switchUser(const Credentials& credentials) noexcept
{
	// the user ID last: the process has no privileges for the other steps afterwards
	if (setgroups(credentials.supplementaryGroupIds.size(), credentials.supplementaryGroupIds.data()) != 0 ||
		setresgid(credentials.groupId, credentials.groupId, credentials.groupId) != 0 ||
		setresuid(credentials.userId, credentials.userId, credentials.userId) != 0)
	{
		return false;
	}

	uid_t realUserId = 0;
	uid_t effectiveUserId = 0;
	uid_t savedUserId = 0;
	gid_t realGroupId = 0;
	gid_t effectiveGroupId = 0;
	gid_t savedGroupId = 0;

	return getresuid(&realUserId, &effectiveUserId, &savedUserId) == 0 &&
		getresgid(&realGroupId, &effectiveGroupId, &savedGroupId) == 0 &&
		realUserId == credentials.userId && effectiveUserId == credentials.userId && savedUserId == credentials.userId &&
		realGroupId == credentials.groupId && effectiveGroupId == credentials.groupId && savedGroupId == credentials.groupId;
}



void LinuxUserProcess::closeInheritedDescriptorsOnExec() noexcept
{
	static constexpr auto FirstDescriptor = STDERR_FILENO + 1;

#ifdef SYS_close_range
	// CLOSE_RANGE_CLOEXEC of <linux/close_range.h> (Linux 5.11), which older build hosts lack
	static constexpr unsigned int CloseRangeCloseOnExec = 1U << 2;
	if (syscall(SYS_close_range, static_cast<unsigned int>(FirstDescriptor), ~0U, CloseRangeCloseOnExec) == 0)
	{
		return;
	}
#endif

	struct rlimit limit{};
	auto descriptorCount = rlim_t(DescriptorLimit);
	if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY && limit.rlim_cur < descriptorCount)
	{
		descriptorCount = limit.rlim_cur;
	}

	for (int descriptor = FirstDescriptor; descriptor < int(descriptorCount); ++descriptor)
	{
		const auto flags = fcntl(descriptor, F_GETFD);
		if (flags >= 0 && (flags & FD_CLOEXEC) == 0)
		{
			fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC);
		}
	}
}



void LinuxUserProcess::setupChild() const noexcept
{
	closeInheritedDescriptorsOnExec();

	if (m_credentials.has_value() && switchUser(*m_credentials) == false)
	{
		_exit(UserSwitchFailedExitCode);
	}
}
