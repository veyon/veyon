// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QScopeGuard>

#include "TlsDefaultHostCertificate.h"

#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static constexpr mode_t CertificateDirectoryMode = 0755;


// owned by root or the service's user and not writable by others (or, for ancestors only, sticky
// like /tmp: others can't rename or replace what belongs to root or the service's user); the target
// directory must belong to the service's user
static bool isTrustedCertificateDirectory(const struct stat& status, bool isTarget)
{
	if (S_ISDIR(status.st_mode) == false)
	{
		return false;
	}

	if (isTarget)
	{
		return status.st_uid == geteuid() && (status.st_mode & (S_IWGRP | S_IWOTH)) == 0;
	}

	return (status.st_uid == 0 || status.st_uid == geteuid()) &&
		((status.st_mode & (S_IWGRP | S_IWOTH)) == 0 || (status.st_mode & S_ISVTX) != 0);
}



bool TlsDefaultHostCertificate::prepareDefaultCertificateDirectory()
{
	// /var/lib is writable by root only; withCertificateFile() verifies and creates the directories
	return true;
}



bool TlsDefaultHostCertificate::withCertificateFile(const QString& path, const CertificateFileWriter& writer)
{
	static constexpr int MaximumSymbolicLinks = 40;

	const auto cleanPath = QDir::cleanPath(path);
	const auto fileInfo = QFileInfo(cleanPath);
	const auto fileName = QFile::encodeName(fileInfo.fileName());
	if (QDir::isAbsolutePath(cleanPath) == false || fileName.isEmpty())
	{
		vCritical() << "tls: invalid host certificate file path" << path;
		return false;
	}

	const auto refuse = [&path](const QString& reason) {
		vCritical() << "tls: refusing to write the host certificate" << path << "-" << qUtf8Printable(reason);
		return false;
	};

	auto directoryFd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	const auto closeDirectory = qScopeGuard([&directoryFd]() {
		if (directoryFd >= 0)
		{
			close(directoryFd);
		}
	});

	// resolved from the root by descriptor; resolvedComponents never contains a symbolic link
	auto pendingComponents = fileInfo.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
	QStringList resolvedComponents;
	int symbolicLinks = 0;

	struct stat status{};
	if (directoryFd < 0 || fstat(directoryFd, &status) != 0 ||
		isTrustedCertificateDirectory(status, pendingComponents.isEmpty()) == false)
	{
		return refuse(QStringLiteral("untrusted root directory"));
	}
	auto directoryStatus = status;

	const auto changeDirectory = [&](int nextFd) {
		close(directoryFd);
		directoryFd = nextFd;
	};

	while (pendingComponents.isEmpty() == false)
	{
		const auto componentName = pendingComponents.takeFirst();
		if (componentName == QLatin1String("."))
		{
			continue;
		}

		const auto component = QFile::encodeName(componentName);
		const auto isTarget = pendingComponents.isEmpty();

		bool created = false;
		auto nextFd = openat(directoryFd, component.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (nextFd < 0 && errno == ENOENT && componentName != QLatin1String(".."))
		{
			if (mkdirat(directoryFd, component.constData(), CertificateDirectoryMode) == 0)
			{
				created = true;
			}
			else if (errno != EEXIST)
			{
				return refuse(QStringLiteral("failed to create directory %1: %2").arg(componentName, QString::fromLocal8Bit(strerror(errno))));
			}
			nextFd = openat(directoryFd, component.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		}

		if (nextFd < 0 && (errno == ELOOP || errno == ENOTDIR))
		{
			// a symbolic link: as trustworthy as the directory it lies in (already verified), except
			// in a sticky directory, where only links of root or the service user count
			struct stat linkStatus{};
			if (fstatat(directoryFd, component.constData(), &linkStatus, AT_SYMLINK_NOFOLLOW) != 0 ||
				S_ISLNK(linkStatus.st_mode) == false)
			{
				return refuse(QStringLiteral("%1 is not a directory").arg(componentName));
			}
			if ((directoryStatus.st_mode & (S_IWGRP | S_IWOTH)) != 0 && linkStatus.st_uid != 0 &&
				linkStatus.st_uid != geteuid())
			{
				return refuse(QStringLiteral("symbolic link %1 in a shared directory belongs to another user").arg(componentName));
			}
			if (++symbolicLinks > MaximumSymbolicLinks)
			{
				return refuse(QStringLiteral("too many symbolic links"));
			}

			QByteArray target(PATH_MAX, 0);
			const auto length = readlinkat(directoryFd, component.constData(), target.data(), size_t(target.size()));
			if (length <= 0 || length >= target.size())
			{
				return refuse(QStringLiteral("can't read symbolic link %1").arg(componentName));
			}
			target.truncate(length);

			const auto targetComponents = QFile::decodeName(target).split(QLatin1Char('/'), Qt::SkipEmptyParts);
			pendingComponents = targetComponents + pendingComponents;
			if (target.startsWith('/'))
			{
				const auto rootFd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
				if (rootFd < 0 || fstat(rootFd, &directoryStatus) != 0 ||
					isTrustedCertificateDirectory(directoryStatus, pendingComponents.isEmpty()) == false)
				{
					if (rootFd >= 0)
					{
						close(rootFd);
					}
					return refuse(QStringLiteral("untrusted root directory"));
				}
				changeDirectory(rootFd);
				resolvedComponents.clear();
			}
			continue;
		}

		if (nextFd < 0)
		{
			return refuse(QStringLiteral("can't open directory %1: %2").arg(componentName, QString::fromLocal8Bit(strerror(errno))));
		}

		changeDirectory(nextFd);
		if (componentName == QLatin1String(".."))
		{
			if (resolvedComponents.isEmpty() == false)
			{
				resolvedComponents.removeLast();
			}
		}
		else
		{
			resolvedComponents.append(componentName);
		}

		// mkdirat() applies the umask
		if (created && fchmod(directoryFd, CertificateDirectoryMode) != 0)
		{
			return refuse(QStringLiteral("failed to set the permissions of directory %1: %2").arg(componentName, QString::fromLocal8Bit(strerror(errno))));
		}

		if (fstat(directoryFd, &directoryStatus) != 0 || isTrustedCertificateDirectory(directoryStatus, isTarget) == false)
		{
			return refuse(QStringLiteral("directory %1 is not owned by the service user or root or is writable by other users")
							  .arg(QLatin1Char('/') + resolvedComponents.join(QLatin1Char('/'))));
		}
	}

	// QSaveFile follows a symbolic link at the target, so there must be none
	if (fstatat(directoryFd, fileName.constData(), &status, AT_SYMLINK_NOFOLLOW) == 0)
	{
		if (S_ISREG(status.st_mode) == false)
		{
			return refuse(QStringLiteral("not a regular file"));
		}
	}
	else if (errno != ENOENT)
	{
		return refuse(QString::fromLocal8Bit(strerror(errno)));
	}

	return writer(QLatin1Char('/') + resolvedComponents.join(QLatin1Char('/')) +
				  (resolvedComponents.isEmpty() ? QString() : QStringLiteral("/")) + fileInfo.fileName());
}
