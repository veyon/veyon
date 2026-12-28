// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QThread>

#include "LinuxProcesses.h"

#ifdef HAVE_LIBPROC2
#include <libproc2/pids.h>
#ifdef LIBPROC2_PIDS_VAL_OLD_API
#undef PIDS_VAL
#define PIDS_VAL(relative_enum, type, stack) stack->head[relative_enum].result.type
#endif
#elif defined(HAVE_LIBPROCPS)
#include <proc/readproc.h>
#else
#error Neither libproc2 nor libprocps available
#endif

#include <cerrno>
#include <csignal>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>


#ifdef HAVE_LIBPROC2
void LinuxProcesses::forEachChildProcess(int parentPid, bool visitParent, bool readEnvironment,
										 const std::function<bool(const ProcessInfo&)>& visitor)
{
	pids_info* info = nullptr;
	pids_stack* stack;
	QList<int> ppids;

	std::vector<pids_item> items{PIDS_ID_PID, PIDS_ID_PPID};
	static constexpr auto PidItemIndex = 0;
	static constexpr auto PPidItemIndex = 1;
	static constexpr auto EnvironItemIndex = 2;
	if (readEnvironment)
	{
		items.push_back(PIDS_ENVIRON_V);
	}

	if (procps_pids_new(&info, items.data(), items.size()) < 0)
	{
		return;
	}

	const auto visit = [&](const pids_stack* entry, int pid) {
		ProcessInfo process;
		process.pid = pid;
		if (readEnvironment)
		{
			const auto environment = PIDS_VAL(EnvironItemIndex, strv, entry);
			for (int i = 0; environment && environment[i]; ++i)
			{
				process.environment.append(QString::fromUtf8(environment[i]));
			}
		}
		return visitor(process);
	};

	while ((stack = procps_pids_get(info, PIDS_FETCH_TASKS_ONLY)))
	{
		const auto currentPid = PIDS_VAL(PidItemIndex, s_int, stack);
		const auto currentPPid = PIDS_VAL(PPidItemIndex, s_int, stack);

		if (currentPid == parentPid)
		{
			if (visitParent == false || visit(stack, currentPid))
			{
				ppids.append(currentPid);
			}
		}
		else if (ppids.contains(currentPPid) && visit(stack, currentPid))
		{
			ppids.append(currentPid);
		}
	}

	procps_pids_unref(&info);
}
#else
void LinuxProcesses::forEachChildProcess(int parentPid, bool visitParent, bool readEnvironment,
										 const std::function<bool(const ProcessInfo&)>& visitor)
{
	const auto proc = openproc(PROC_FILLSTAT /* required for proc_t::ppid */ | (readEnvironment ? PROC_FILLENV : 0));
	proc_t* procInfo = nullptr;

	QList<int> ppids;

	const auto visit = [&](const proc_t* info) {
		ProcessInfo process;
		process.pid = info->tgid;
		if (readEnvironment && info->environ != nullptr)
		{
			for (int i = 0; info->environ[i]; ++i)
			{
				process.environment.append(QString::fromUtf8(info->environ[i]));
			}
		}
		return visitor(process);
	};

	while ((procInfo = readproc(proc, nullptr)))
	{
		if (procInfo->tgid == parentPid)
		{
			if (visitParent == false || visit(procInfo))
			{
				ppids.append(procInfo->tgid);
			}
		}
		else if (ppids.contains(procInfo->ppid) && visit(procInfo))
		{
			ppids.append(procInfo->tgid);
		}

		freeproc(procInfo);
	}

	closeproc(proc);
}
#endif



static int parentProcessId(int pid)
{
	QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
	if (statFile.open(QFile::ReadOnly) == false)
	{
		return -1;
	}

	// "pid (name) state ppid ...", where the name may contain spaces and parentheses
	const auto stat = statFile.readAll();
	const auto fields = stat.mid(stat.lastIndexOf(')') + 1).simplified().split(' ');
	bool ok = false;
	const auto parent = fields.value(1).toInt(&ok);
	return ok ? parent : -1;
}



static void sendSignalToChild(int pid, int expectedParentPid, int signal)
{
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
	const auto descriptor = int(syscall(SYS_pidfd_open, pid, 0U));
	if (descriptor >= 0)
	{
		// The descriptor refers to one process whatever happens to its ID. If the process with
		// this ID is a child of the expected parent now, it is that one (or it ended since, and
		// the signal goes nowhere).
		if (parentProcessId(pid) == expectedParentPid &&
			syscall(SYS_pidfd_send_signal, descriptor, signal, nullptr, 0U) != 0 && errno != ESRCH)
		{
			vCritical() << "pidfd_send_signal() failed with" << errno;
		}
		close(descriptor);
		return;
	}

	if (errno != ENOSYS)
	{
		return;
	}
#endif

	// old kernels: check as late as possible
	if (parentProcessId(pid) == expectedParentPid && ::kill(pid, signal) < 0 && errno != ESRCH)
	{
		vCritical() << "kill() failed with" << errno;
	}
}



void LinuxProcesses::sendSignalToProcessTree(int pid, int signal)
{
	if (pid <= 0)
	{
		return;
	}

	// parents before their children
	QList<QPair<int, int>> descendants;
	QList<int> parents{pid};
	const auto processes = QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
	QHash<int, int> parentIds;
	for (const auto& process : processes)
	{
		bool isProcessId = false;
		const auto processId = process.toInt(&isProcessId);
		if (isProcessId && processId > 0)
		{
			parentIds[processId] = parentProcessId(processId);
		}
	}

	for (int i = 0; i < parents.size(); ++i)
	{
		for (auto it = parentIds.constBegin(); it != parentIds.constEnd(); ++it)
		{
			if (it.value() == parents.at(i) && parents.contains(it.key()) == false)
			{
				descendants.append({it.key(), it.value()});
				parents.append(it.key());
			}
		}
	}

	for (const auto& descendant : std::as_const(descendants))
	{
		sendSignalToChild(descendant.first, descendant.second, signal);
	}

	if (::kill(pid, signal) < 0 && errno != ESRCH)
	{
		vCritical() << "kill() failed with" << errno;
	}
}



bool LinuxProcesses::waitForProcess(qint64 pid, int timeout, int sleepInterval)
{
	QElapsedTimer timeoutTimer;
	timeoutTimer.start();

	while (QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid)))
	{
		if (timeoutTimer.elapsed() >= timeout)
		{
			return false;
		}

		QThread::msleep(static_cast<uint64_t>(sleepInterval));
	}

	return true;
}
