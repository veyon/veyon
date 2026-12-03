// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>
#include <QVariantMap>

#include "VeyonCore.h"

#include <sys/types.h>

// a launchd domain together with the directory that holds the plists of its jobs
struct VEYON_CORE_EXPORT MacOSLaunchdDomain
{
	QString target; // "system", "gui/<uid>" or "user/<uid>"
	QString plistDirectory;
	bool requireRootOwnership; // plists (and their directory) must be owned by root and not writable by others

	static MacOSLaunchdDomain system();
	static MacOSLaunchdDomain currentUserGui();
	static MacOSLaunchdDomain gui(uid_t uid, const QString& plistDirectory, bool requireRootOwnership);
};



// one launchd job (label) in one domain; every mutation goes through /bin/launchctl with an argument list
class VEYON_CORE_EXPORT MacOSLaunchdJob
{
public:
	// values of SMAppServiceStatus (ServiceManagement/SMAppService.h)
	enum class LegacyStatus {
		NotRegistered = 0,
		Enabled = 1,
		RequiresApproval = 2,
		NotFound = 3
	};

	// the top-level fields of "launchctl print <target>/<label>" (the output is documented as not being API, so it
	// is parsed in exactly one place)
	struct PrintInfo
	{
		bool loaded{false};
		QString path; // plist the job was loaded from
		QString program;
		QString state;
		pid_t pid{-1};
	};

	// an image dyld would map (or a file it would search) which violates the path trust rule
	struct UntrustedImage
	{
		QString path;
		QString reason;
	};

	MacOSLaunchdJob(const MacOSLaunchdDomain& domain, const QString& label);

	// ^[A-Za-z0-9][A-Za-z0-9.-]{0,127}$ without ".." - the label becomes part of a file path
	static bool isValidLabel(const QString& label);

	// path trust rule: every directory entry traversed while resolving the path (including symbolic links and the
	// final file) passes MacOSFileTrust::untrustedNodeReason(), i.e. can be modified by root only
	static bool isTrustedPath(const QString& path, QString* reason = nullptr);

	// like isTrustedPath(), but a path that does not exist is accepted as long as no user except root
	// can create it; *exists tells which case applies, *canonicalPath receives the resolved path
	static bool isTrustedOrUncreatablePath(const QString& path, bool* exists, QString* canonicalPath = nullptr,
										   QString* reason = nullptr);

	// every on-disk image dyld would map into a process of this executable which loads the given plugins
	// (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB, LC_LAZY_LOAD_DYLIB, LC_LOAD_UPWARD_DYLIB with LC_RPATH,
	// @rpath, @executable_path and @loader_path resolution, all slices of universal files, transitively) that
	// violates the path trust rule; images only present in the dyld shared cache are trusted
	static QList<UntrustedImage> untrustedImages(const QString& executable, const QStringList& plugins = {});

	static PrintInfo parsePrint(const QString& output);
	static QStringList parsePrintDisabled(const QString& output, bool disabled);

	const MacOSLaunchdDomain& domain() const
	{
		return m_domain;
	}

	const QString& label() const
	{
		return m_label;
	}

	bool isValid() const
	{
		return isValidLabel(m_label);
	}

	QString plistPath() const;
	QString serviceTarget() const;

	bool writePlist(const QVariantMap& job) const;
	QVariantMap readPlist() const; // empty if missing, unparsable or not trusted
	bool removePlist() const;
	bool hasValidPlist() const; // plist exists, parses, Label matches and (if required) is owned by root

	// true only if the job loaded afterwards is the one from plistPath() (launchctl reports error 5 both for
	// "already loaded" and "disabled", and a foreign job may occupy the label)
	bool bootstrap() const;
	// boots the job out and waits until it is gone (launchd sends SIGTERM and SIGKILL after ExitTimeOut)
	bool bootout() const;
	// asks launchd to boot the job out without waiting for its process to exit
	bool requestBootout() const;
	bool kickstart() const;
	bool kill(int signalNumber) const;
	bool setEnabled(bool enabled) const;
	bool isDisabled() const; // launchctl print-disabled <domain>

	bool isLoaded() const;
	pid_t pid() const;
	PrintInfo print() const;

	// the loaded job was loaded from plistPath(), runs the given program and its process (if any) is that program
	bool isOwnJob(const PrintInfo& info, const QString& program) const;

	LegacyStatus legacyStatus() const; // [SMAppService statusForLegacyURL:], implemented in MacOSLaunchdNative.mm

	static QString processPath(pid_t pid);

private:
	static constexpr auto LaunchctlTimeout = 10000;
	static constexpr auto BootoutTimeout = 45000;
	static constexpr auto PollInterval = 100;

	int launchctl(const QStringList& arguments, QString* output = nullptr, int timeout = LaunchctlTimeout) const;
	bool isPlistFileTrusted() const;

	MacOSLaunchdDomain m_domain;
	QString m_label;
};
