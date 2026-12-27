// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Grabs all input devices (EVIOCGRAB) for the Veyon process which started it, so that a session
// with a compositor which offers no such function (Wayland) receives no input while it is locked.
//
// The program is installed setuid root and can thus be started by every user. It therefore
// serves only its parent process, only through the descriptors inherited from it (commands on
// stdin, answers on stdout) and only if the parent is a Veyon worker or server which descends
// from the Veyon service of the system. The devices are released whenever the helper ends, also
// when the parent is gone.

#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_DEVICES 256
#define MAX_COMMAND_LENGTH 16
#define POLL_INTERVAL 1000
// worker (parent), server, service
#define MAX_ANCESTORS 3

static volatile sig_atomic_t g_running = 1;
static int g_fds[MAX_DEVICES];
static int g_fd_count = 0;

#ifdef VEYON_INPUT_HELPER_TEST
// Test builds (never installed) take the device directory and the trusted program from the
// environment, need no privileges and only open the "devices", which are regular files.
static const char* device_directory(void)
{
	return getenv("VEYON_INPUT_HELPER_TEST_DEVICE_DIRECTORY");
}

static const char* trusted_program(const char* path)
{
	(void)path;
	return getenv("VEYON_INPUT_HELPER_TEST_PROGRAM");
}

static uid_t service_user(void)
{
	return getuid();
}

static int grab_device(int fd)
{
	(void)fd;
	return 0;
}
#else
static const char* device_directory(void)
{
	return "/dev/input";
}

static const char* trusted_program(const char* path)
{
	return path;
}

static uid_t service_user(void)
{
	return 0;
}

static int grab_device(int fd)
{
	return ioctl(fd, EVIOCGRAB, (void*)1L);
}
#endif

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

static int open_process(pid_t pid)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%ld", (long)pid);
	return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static ssize_t read_process_file(int process_fd, const char* name, char* buffer, size_t size)
{
	const int fd = openat(process_fd, name, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;

	size_t length = 0;
	while (length < size - 1)
	{
		const ssize_t n = read(fd, buffer + length, size - 1 - length);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		length += (size_t)n;
	}
	close(fd);

	buffer[length] = '\0';
	return (ssize_t)length;
}

// Whether the process executes the given program. Device and inode of the executable are
// compared instead of names, which say nothing about the file a process executes.
static int runs_program(int process_fd, const char* path)
{
	struct stat executable;
	struct stat program;

	path = trusted_program(path);

	return path != NULL &&
		fstatat(process_fd, "exe", &executable, 0) == 0 &&
		stat(path, &program) == 0 &&
		S_ISREG(program.st_mode) &&
		executable.st_dev == program.st_dev &&
		executable.st_ino == program.st_ino;
}

static pid_t parent_of(int process_fd)
{
	char buffer[1024];
	if (read_process_file(process_fd, "stat", buffer, sizeof(buffer)) <= 0)
		return -1;

	// "pid (name) state ppid ...", where the name may contain spaces and parentheses
	const char* end = strrchr(buffer, ')');
	long parent = -1;
	char state = 0;
	if (end == NULL || sscanf(end + 1, " %c %ld", &state, &parent) != 2)
		return -1;

	return (pid_t)parent;
}

static int has_real_user(int process_fd, uid_t user)
{
	char buffer[4096];
	if (read_process_file(process_fd, "status", buffer, sizeof(buffer)) <= 0)
		return 0;

	const char* line = strstr(buffer, "\nUid:");
	unsigned long real_user = 0;

	return line != NULL && sscanf(line + 5, "%lu", &real_user) == 1 && real_user == (unsigned long)user;
}

// Whether the parent is a Veyon worker or server started (through a server at most) by the Veyon
// service of the system. A process which merely executes one of these programs is not
// sufficient, since every user can start them with code of their own (e.g. LD_PRELOAD).
//
// A descriptor of /proc/<pid> refers to that very process, also after its ID has been reused.
// It is known to be the one of the intended process if that process was still the parent of its
// (still alive) child after the descriptor was opened.
static int is_parent_trusted(pid_t parent)
{
	int process_fd = open_process(parent);
	if (process_fd < 0)
		return 0;

	int trusted = 0;

	if (runs_program(process_fd, VEYON_WORKER_PATH) || runs_program(process_fd, VEYON_SERVER_PATH))
	{
		for (int i = 1; i < MAX_ANCESTORS; i++)
		{
			const pid_t ancestor = parent_of(process_fd);
			if (ancestor <= 1)
				break;

			const int ancestor_fd = open_process(ancestor);
			if (ancestor_fd < 0)
				break;

			if (parent_of(process_fd) != ancestor)
			{
				close(ancestor_fd);
				break;
			}

			close(process_fd);
			process_fd = ancestor_fd;

			if (runs_program(process_fd, VEYON_SERVICE_PATH) && has_real_user(process_fd, service_user()))
			{
				trusted = 1;
				break;
			}

			if (runs_program(process_fd, VEYON_SERVER_PATH) == 0)
				break;
		}
	}

	close(process_fd);

	// the first descriptor was the one of the parent only if the parent is still alive
	return trusted && getppid() == parent;
}

static void grab_devices(void)
{
	if (g_fd_count > 0)
		return;

	const char* directory = device_directory();
	if (directory == NULL)
		return;

	// privileges are only used for opening the devices
	const uid_t user = geteuid();
	if (seteuid(0) != 0 && getuid() == 0)
		return;

	DIR* dir = opendir(directory);
	if (dir != NULL)
	{
		struct dirent* entry;
		char path[PATH_MAX];

		while (g_fd_count < MAX_DEVICES && (entry = readdir(dir)) != NULL)
		{
			if (strncmp(entry->d_name, "event", 5) != 0)
				continue;

			snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
			const int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
			if (fd < 0)
				continue;

			if (grab_device(fd) < 0)
			{
				close(fd);
				continue;
			}

			g_fds[g_fd_count++] = fd;
		}

		closedir(dir);
	}

	if (seteuid(user) != 0)
		_exit(1);
}

static void release_devices(void)
{
	// closing the descriptor releases the device
	for (int i = 0; i < g_fd_count; i++)
		close(g_fds[i]);

	g_fd_count = 0;
}

static int reply(const char* answer)
{
	const size_t length = strlen(answer);
	ssize_t n;
	do
	{
		n = write(STDOUT_FILENO, answer, length);
	} while (n < 0 && errno == EINTR);

	return n == (ssize_t)length;
}

static int handle_command(const char* command)
{
	if (strcmp(command, "block") == 0)
	{
		grab_devices();
		return reply(g_fd_count > 0 ? "ok\n" : "err\n");
	}

	if (strcmp(command, "unblock") == 0)
	{
		release_devices();
		return reply("ok\n");
	}

	return reply("err\n");
}

int main(void)
{
#ifndef VEYON_INPUT_HELPER_TEST
	if (geteuid() != 0)
	{
		fprintf(stderr, "veyon-input-helper: not running as root (euid=%ld)\n", (long)geteuid());
		return 1;
	}
#endif

	const pid_t parent = getppid();

	// set here, since programs with changed credentials don't keep the setting of their parent
	if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || is_parent_trusted(parent) == 0)
	{
		fprintf(stderr, "veyon-input-helper: not started by a Veyon process of this system\n");
		return 1;
	}

	if (seteuid(getuid()) != 0)
		return 1;

	signal(SIGPIPE, SIG_IGN);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_signal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	char command[MAX_COMMAND_LENGTH];
	size_t command_length = 0;

	// a parent which is gone closes stdin as well, unless another process inherited it
	while (g_running && getppid() == parent)
	{
		struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
		const int ret = poll(&pfd, 1, POLL_INTERVAL);
		if (ret < 0 && errno != EINTR)
			break;
		if (ret <= 0)
			continue;

		char c;
		const ssize_t n = read(STDIN_FILENO, &c, 1);
		if (n < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (n <= 0)
			break;

		if (c != '\n')
		{
			// overlong lines are no commands
			if (command_length < sizeof(command))
				command[command_length] = c;
			command_length++;
			continue;
		}

		const int valid = command_length < sizeof(command);
		command[valid ? command_length : 0] = '\0';
		command_length = 0;

		if ((valid ? handle_command(command) : reply("err\n")) == 0)
			break;
	}

	release_devices();

	return 0;
}
