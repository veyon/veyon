// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QProcess>

#include "VeyonCore.h"

#include <optional>
#include <sys/types.h>
#include <vector>

// clazy:excludeall=copyable-polymorphic

// A process started by a privileged process for another user: the child switches to the user
// before the program is executed and passes on no descriptors but stdin, stdout and stderr.
class VEYON_CORE_EXPORT LinuxUserProcess : public QProcess
{
	Q_OBJECT
public:
	struct Credentials
	{
		uid_t userId = 0;
		gid_t groupId = 0;
		std::vector<gid_t> supplementaryGroupIds;
		QString homeDirectory;
	};

	explicit LinuxUserProcess(QObject* parent = nullptr);

	// primary group, supplementary groups and home directory from the password and group database; to be
	// called in the parent, since the database must not be queried between fork() and execve()
	static std::optional<Credentials> credentials(uid_t userId);

	// the user the child switches to; the child exits instead of running the program with
	// other credentials if that fails
	void setUser(const Credentials& credentials)
	{
		m_credentials = credentials;
	}

	void unsetUser()
	{
		m_credentials.reset();
	}

	// both for use between fork() and execve() of a multi-threaded process (async-signal-safe)

	// whether the process has exactly the given credentials afterwards
	static bool switchUser(const Credentials& credentials) noexcept;

	// marks all descriptors but stdin, stdout and stderr to be closed by execve()
	static void closeInheritedDescriptorsOnExec() noexcept;

protected:
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	void setupChildProcess() override
	{
		setupChild();
	}
#endif

private:
	void setupChild() const noexcept;

	static constexpr auto UserSwitchFailedExitCode = 126;
	static constexpr auto DescriptorLimit = 65536;

	std::optional<Credentials> m_credentials;
};
