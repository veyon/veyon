// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Grabs all input devices (EVIOCGRAB) for the Veyon process which started it, so that a session
// with a compositor which offers no such function (Wayland) receives no input while it is locked.
//
// The program is installed setuid root and can thus be started by every user. It therefore serves
// - only its parent process and only through the descriptors inherited from it (commands on
//   stdin, answers on stdout),
// - only if the parent is a Veyon worker or server which descends from the Veyon service of the
//   system (see is_parent_trusted()),
// - only while the user it was started by is the user of the active session of a seat, i.e.
//   sits at this computer (see is_user_active()). A request made at another time is kept and
//   carried out as soon as that is the case.
// The devices are released whenever the helper ends, also when the parent is gone.
//
// The restriction to the active session needs a login manager which records the seats in
// /run/systemd/seats (systemd-logind, elogind). Where that directory does not exist (seatd,
// ConsoleKit), every trusted parent is served at any time. Where it exists, a session without
// seat (a remote one) never gets the devices: they are those of the console and never were the
// input of such a session. With several seats the devices of all seats are grabbed for a user
// who is active on one of them.
//
// What remains: a program which a Veyon server starts for the session user on request of a
// teacher ("start application", session workers) is a child of that server and runs code chosen
// by the user. It can execute the Veyon worker with code of its own (e.g. LD_PRELOAD) and then
// passes the check of the parent. Such a user can block the input devices, but only those of
// the computer the user sits at and only while the own session is the active one; users of
// remote or background sessions are refused.
//
// Commands (one per line): "block" and "unblock". Answers to "block": "ok", "partial" (blocking
// is in effect, but not all devices could be grabbed yet; the helper keeps trying), "waiting"
// (blocking takes effect as soon as the session of the user is the active one of a seat) and
// "err". While blocking is in effect, devices which appear later are grabbed as well.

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
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_DEVICES 256
#define MAX_DEVICE_NAME_LENGTH 32
#define MAX_COMMAND_LENGTH 16
#define POLL_INTERVAL 1000
// worker (parent), server, service
#define MAX_ANCESTORS 3

struct device
{
	int fd;
	int present;
	char name[MAX_DEVICE_NAME_LENGTH];
};

static volatile sig_atomic_t g_running = 1;
static struct device g_devices[MAX_DEVICES];
static int g_device_count = 0;
// whether the parent wants the devices to be blocked
static int g_blocking = 0;

#ifdef VEYON_INPUT_HELPER_TEST
// Test builds (never installed) take the directories and the trusted program from the
// environment, need no privileges and lock the "devices", which are regular files, instead of
// grabbing them.
static const char* device_directory(void)
{
	return getenv("VEYON_INPUT_HELPER_TEST_DEVICE_DIRECTORY");
}

static const char* seat_directory(void)
{
	return getenv("VEYON_INPUT_HELPER_TEST_SEAT_DIRECTORY");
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

static int is_privileged_user(void)
{
	return 0;
}

static int grab_device(int fd)
{
	return flock(fd, LOCK_EX | LOCK_NB);
}

static int is_device_gone(int fd)
{
	struct stat status;
	return fstat(fd, &status) != 0 || status.st_nlink == 0;
}

static int set_effective_user(uid_t user)
{
	(void)user;
	return prctl(PR_SET_PDEATHSIG, SIGTERM);
}
#else
static const char* device_directory(void)
{
	return "/dev/input";
}

static const char* seat_directory(void)
{
	return "/run/systemd/seats";
}

static const char* trusted_program(const char* path)
{
	return path;
}

static uid_t service_user(void)
{
	return 0;
}

static int is_privileged_user(void)
{
	return getuid() == 0;
}

static int grab_device(int fd)
{
	return ioctl(fd, EVIOCGRAB, (void*)1L);
}

static int is_device_gone(int fd)
{
	int version = 0;
	return ioctl(fd, EVIOCGVERSION, &version) < 0 && errno == ENODEV;
}

// The kernel clears the parent death signal whenever the effective user ID changes, so it is
// requested again each time.
static int set_effective_user(uid_t user)
{
	if (seteuid(user) != 0 || geteuid() != user)
		return -1;

	return prctl(PR_SET_PDEATHSIG, SIGTERM);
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

static ssize_t read_file(int directory_fd, const char* name, char* buffer, size_t size)
{
	const int fd = openat(directory_fd, name, O_RDONLY | O_CLOEXEC | O_NOCTTY);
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
	if (read_file(process_fd, "stat", buffer, sizeof(buffer)) <= 0)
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
	if (read_file(process_fd, "status", buffer, sizeof(buffer)) <= 0)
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

// Whether the user who started the helper is the user of the active session of a seat according
// to the login manager, which keeps one file per seat with a line "ACTIVE_UID=<uid>". The files
// are those read by sd_seat_get_active(); a library is deliberately not loaded into this program.
// Sessions without seat (remote ones) and sessions in the background are never active. Without
// the directory of the seats there is no such login manager and nothing to tell users apart by.
static int is_user_active(void)
{
	if (is_privileged_user())
		return 1;

	const char* directory = seat_directory();
	if (directory == NULL)
		return 0;

	DIR* dir = opendir(directory);
	if (dir == NULL)
		return errno == ENOENT;

	int active = 0;
	struct dirent* entry;
	while (active == 0 && (entry = readdir(dir)) != NULL)
	{
		if (entry->d_name[0] == '.')
			continue;

		char buffer[4096];
		if (read_file(dirfd(dir), entry->d_name, buffer, sizeof(buffer)) <= 0)
			continue;

		const char* line = strncmp(buffer, "ACTIVE_UID=", 11) == 0 ? buffer : strstr(buffer, "\nACTIVE_UID=");
		if (line == NULL)
			continue;

		char* end = NULL;
		const char* value = strchr(line, '=') + 1;
		const unsigned long user = strtoul(value, &end, 10);
		active = end != value && (*end == '\n' || *end == '\0') && user == (unsigned long)getuid();
	}
	closedir(dir);

	return active;
}

static void release_devices(void)
{
	// closing the descriptor releases the device
	for (int i = 0; i < g_device_count; i++)
		close(g_devices[i].fd);

	g_device_count = 0;
}

static struct device* find_device(const char* name)
{
	for (int i = 0; i < g_device_count; i++)
	{
		if (strcmp(g_devices[i].name, name) == 0)
			return &g_devices[i];
	}

	return NULL;
}

// Brings the grabbed devices in line with what is wanted: nothing unless blocking is requested
// and the user is active, otherwise all event devices which exist now.
enum update_result {
	// the devices can't be grabbed at all
	UPDATE_FAILED,
	// nothing is grabbed until the user is active
	UPDATE_WAITING,
	// some devices are left out
	UPDATE_INCOMPLETE,
	UPDATE_COMPLETE
};

static enum update_result update_devices(void)
{
	if (g_blocking == 0)
	{
		release_devices();
		return UPDATE_COMPLETE;
	}

	if (is_user_active() == 0)
	{
		release_devices();
		return UPDATE_WAITING;
	}

	const char* directory = device_directory();
	if (directory == NULL)
		return UPDATE_FAILED;

	// privileges are only used for opening the devices
	const uid_t user = geteuid();
	if (set_effective_user(0) != 0)
	{
		if (set_effective_user(user) != 0)
			_exit(1);
		return UPDATE_FAILED;
	}

	enum update_result result = UPDATE_FAILED;

	DIR* dir = opendir(directory);
	if (dir != NULL)
	{
		result = UPDATE_COMPLETE;

		// A device which was removed is forgotten, also if another one has appeared under its
		// name since, so that the new one is grabbed below.
		for (int i = 0; i < g_device_count;)
		{
			if (is_device_gone(g_devices[i].fd) == 0)
			{
				g_devices[i++].present = 0;
				continue;
			}

			close(g_devices[i].fd);
			g_devices[i] = g_devices[--g_device_count];
		}

		struct dirent* entry;
		while ((entry = readdir(dir)) != NULL)
		{
			if (strncmp(entry->d_name, "event", 5) != 0)
				continue;

			struct device* device = find_device(entry->d_name);
			if (device != NULL)
			{
				device->present = 1;
				continue;
			}

			if (g_device_count >= MAX_DEVICES || strlen(entry->d_name) >= MAX_DEVICE_NAME_LENGTH)
			{
				result = UPDATE_INCOMPLETE;
				continue;
			}

			const int fd = openat(dirfd(dir), entry->d_name, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY);
			if (fd < 0)
			{
				result = UPDATE_INCOMPLETE;
				continue;
			}

			// fails e.g. while another process has grabbed the device
			if (grab_device(fd) < 0)
			{
				close(fd);
				result = UPDATE_INCOMPLETE;
				continue;
			}

			device = &g_devices[g_device_count++];
			device->fd = fd;
			device->present = 1;
			strcpy(device->name, entry->d_name);
		}

		closedir(dir);

		// forget devices which were removed, so that one which appears under the same name
		// again is grabbed
		for (int i = 0; i < g_device_count;)
		{
			if (g_devices[i].present)
			{
				i++;
				continue;
			}

			close(g_devices[i].fd);
			g_devices[i] = g_devices[--g_device_count];
		}
	}

	if (set_effective_user(user) != 0)
		_exit(1);

	return result;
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
		g_blocking = 1;

		switch (update_devices())
		{
		case UPDATE_COMPLETE:
			return reply("ok\n");
		case UPDATE_INCOMPLETE:
			return reply("partial\n");
		case UPDATE_WAITING:
			return reply("waiting\n");
		case UPDATE_FAILED:
			break;
		}

		g_blocking = 0;
		release_devices();
		return reply("err\n");
	}

	if (strcmp(command, "unblock") == 0)
	{
		g_blocking = 0;
		release_devices();
		return reply("ok\n");
	}

	return reply("err\n");
}

static void discard_events(int fd)
{
	char buffer[4096];
	while (read(fd, buffer, sizeof(buffer)) > 0)
	{
	}
}

int main(void)
{
	const uid_t user = getuid();
	const pid_t parent = getppid();

#ifndef VEYON_INPUT_HELPER_TEST
	if (geteuid() != 0)
	{
		fprintf(stderr, "veyon-input-helper: not running as root (euid=%ld)\n", (long)geteuid());
		return 1;
	}
#endif

	// processes of other users can only be examined with privileges
	const int trusted = is_parent_trusted(parent);

	if (set_effective_user(user) != 0)
		return 1;

	if (trusted == 0)
	{
		fprintf(stderr, "veyon-input-helper: not started by a Veyon process of this system\n");
		return 1;
	}

	signal(SIGPIPE, SIG_IGN);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_signal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	// wakes up the loop below when devices appear; it looks for them periodically anyway
	const int notify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (notify_fd >= 0 && device_directory() != NULL)
		inotify_add_watch(notify_fd, device_directory(), IN_CREATE | IN_DELETE | IN_ATTRIB);

	char command[MAX_COMMAND_LENGTH];
	size_t command_length = 0;

	// The parent death signal ends the loop at once. A parent which is gone is also noticed by
	// its changed ID and usually by the end of stdin (unless another process inherited it).
	while (g_running && getppid() == parent)
	{
		struct pollfd fds[2] = {
			{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
			{.fd = notify_fd, .events = POLLIN, .revents = 0},
		};
		const int ret = poll(fds, notify_fd >= 0 ? 2 : 1, POLL_INTERVAL);
		if (ret < 0 && errno != EINTR)
			break;
		if (ret < 0)
			continue;

		if (fds[1].revents != 0)
			discard_events(notify_fd);

		// new and removed devices, a session which became active or inactive, devices released
		// by another process
		if (g_blocking && (ret == 0 || fds[1].revents != 0))
			update_devices();

		if (fds[0].revents == 0)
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
