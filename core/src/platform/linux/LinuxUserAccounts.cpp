// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFileInfo>

#include "LinuxUserAccounts.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <grp.h>
#include <pwd.h>
#include <unistd.h>
#include <vector>


namespace {

constexpr int MaximumLookupBufferSize = 1024 * 1024;

int initialLookupBufferSize(int name)
{
	const auto suggestedBufferSize = sysconf(name);
	return suggestedBufferSize > 0 ? int(suggestedBufferSize) : 16384;
}

// calls a getpw*_r()/getgr*_r() function with a buffer that grows as long as it reports ERANGE
template<typename Entry, typename Lookup>
bool lookUp(int bufferSizeName, Entry& entry, QByteArray& buffer, const Lookup& lookup)
{
	buffer.resize(initialLookupBufferSize(bufferSizeName));

	Entry* result = nullptr;
	int error = 0;
	while ((error = lookup(&entry, buffer.data(), size_t(buffer.size()), &result)) == ERANGE &&
		   buffer.size() < MaximumLookupBufferSize)
	{
		buffer.resize(buffer.size() * 2);
	}

	return error == 0 && result != nullptr;
}

LinuxUserAccounts::UserEntry toUserEntry(const struct passwd& pwEntry)
{
	LinuxUserAccounts::UserEntry entry;
	entry.name = pwEntry.pw_name;
	entry.userId = pwEntry.pw_uid;
	entry.groupId = pwEntry.pw_gid;
	entry.fullName = pwEntry.pw_gecos;
	entry.homeDirectory = pwEntry.pw_dir;
	entry.shell = pwEntry.pw_shell;
	return entry;
}

} // namespace



std::optional<LinuxUserAccounts::UserEntry> LinuxUserAccounts::userEntry(const QByteArray& username)
{
	struct passwd pwEntry{};
	QByteArray buffer;
	if (lookUp(_SC_GETPW_R_SIZE_MAX, pwEntry, buffer,
			   [&username](struct passwd* entry, char* data, size_t size, struct passwd** result) {
		return getpwnam_r(username.constData(), entry, data, size, result);
	}) == false)
	{
		return std::nullopt;
	}

	return toUserEntry(pwEntry);
}



std::optional<LinuxUserAccounts::UserEntry> LinuxUserAccounts::userEntry(UserId userId)
{
	struct passwd pwEntry{};
	QByteArray buffer;
	if (lookUp(_SC_GETPW_R_SIZE_MAX, pwEntry, buffer,
			   [userId](struct passwd* entry, char* data, size_t size, struct passwd** result) {
		return getpwuid_r(userId, entry, data, size, result);
	}) == false)
	{
		return std::nullopt;
	}

	return toUserEntry(pwEntry);
}



std::optional<LinuxUserAccounts::GroupEntry> LinuxUserAccounts::groupEntry(const QByteArray& groupName)
{
	struct group grEntry{};
	QByteArray buffer;
	if (lookUp(_SC_GETGR_R_SIZE_MAX, grEntry, buffer,
			   [&groupName](struct group* entry, char* data, size_t size, struct group** result) {
		return getgrnam_r(groupName.constData(), entry, data, size, result);
	}) == false)
	{
		return std::nullopt;
	}

	return GroupEntry{grEntry.gr_name, grEntry.gr_gid};
}



std::optional<LinuxUserAccounts::GroupEntry> LinuxUserAccounts::groupEntry(GroupId groupId)
{
	struct group grEntry{};
	QByteArray buffer;
	if (lookUp(_SC_GETGR_R_SIZE_MAX, grEntry, buffer,
			   [groupId](struct group* entry, char* data, size_t size, struct group** result) {
		return getgrgid_r(groupId, entry, data, size, result);
	}) == false)
	{
		return std::nullopt;
	}

	return GroupEntry{grEntry.gr_name, grEntry.gr_gid};
}



LinuxUserAccounts::UserId LinuxUserAccounts::userIdFromName(const QString& username)
{
	const auto entry = userEntry(username.toUtf8());

	return entry ? entry->userId : InvalidUserId;
}



LinuxUserAccounts::GroupId LinuxUserAccounts::userGroupIdFromName(const QString& username)
{
	const auto entry = userEntry(username.toUtf8());

	return entry ? entry->groupId : InvalidGroupId;
}



bool LinuxUserAccounts::setUserEnvironment(QProcessEnvironment& environment, UserId userId)
{
	const auto entry = userEntry(userId);
	if (entry.has_value() == false)
	{
		vWarning() << "could not look up user with ID" << userId;
		return false;
	}

	const auto homeDirectory = QDir::cleanPath(QString::fromUtf8(entry->homeDirectory));
	const auto userName = QString::fromUtf8(entry->name);

	environment.insert(QStringLiteral("HOME"), homeDirectory);
	environment.insert(QStringLiteral("USER"), userName);
	environment.insert(QStringLiteral("LOGNAME"), userName);
	if (entry->shell.isEmpty() == false)
	{
		environment.insert(QStringLiteral("SHELL"), QString::fromUtf8(entry->shell));
	}
	else
	{
		environment.remove(QStringLiteral("SHELL"));
	}

	// keep XDG base directories which are located in the home directory (also if it is reached via a
	// symlink) or in a directory owned by the user (e.g. /var/tmp/<user> with NFS homes), so that
	// values derived from a wrong HOME (e.g. "/.config") or pointing to other users are dropped
	const auto homeDirectoryPrefix = homeDirectory.endsWith(QLatin1Char('/')) ? homeDirectory : homeDirectory + QLatin1Char('/');
	const auto canonicalHomeDirectory = QFileInfo(homeDirectory).canonicalFilePath();
	const auto isUserDirectory = [&](const QString& path) {
		if (QDir::isAbsolutePath(path) == false)
		{
			return false;
		}

		if (QDir::cleanPath(path).startsWith(homeDirectoryPrefix))
		{
			return true;
		}

		const QFileInfo fileInfo(path);
		const auto canonicalPath = fileInfo.canonicalFilePath();
		if (canonicalPath.isEmpty())
		{
			return false;
		}

		return (canonicalHomeDirectory.isEmpty() == false &&
				(canonicalPath == canonicalHomeDirectory ||
				 canonicalPath.startsWith(canonicalHomeDirectory + QLatin1Char('/')))) ||
			QFileInfo(canonicalPath).ownerId() == userId;
	};

	for (const auto& variable : {QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("XDG_DATA_HOME"),
								 QStringLiteral("XDG_CACHE_HOME"), QStringLiteral("XDG_STATE_HOME")})
	{
		if (environment.contains(variable) && isUserDirectory(environment.value(variable)) == false)
		{
			vDebug() << "discarding" << variable << "neither below home directory" << homeDirectory
					 << "nor owned by user";
			environment.remove(variable);
		}
	}

	return true;
}
