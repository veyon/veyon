// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>

#include "MacOSFileTrust.h"
#include "MacOSLaunchd.h"
#include "VeyonCore.h"

#include <CoreFoundation/CoreFoundation.h>
#include <ServiceManagement/ServiceManagement.h>
#include <libkern/OSByteOrder.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr auto LaunchctlPath = "/bin/launchctl";

// owns a CoreFoundation reference (unique name: the plugin is built as a unity build)
template<typename T>
class LaunchdCFRef
{
public:
	explicit LaunchdCFRef(T ref = nullptr) :
		m_ref(ref)
	{
	}

	~LaunchdCFRef()
	{
		if (m_ref)
		{
			CFRelease(m_ref);
		}
	}

	LaunchdCFRef(const LaunchdCFRef&) = delete;
	LaunchdCFRef& operator=(const LaunchdCFRef&) = delete;

	T get() const
	{
		return m_ref;
	}

private:
	T m_ref;
};



CFPropertyListRef launchdCreatePropertyList(const QVariant& value)
{
	switch (value.typeId())
	{
	case QMetaType::Bool:
		return CFRetain(value.toBool() ? kCFBooleanTrue : kCFBooleanFalse);
	case QMetaType::Int:
	case QMetaType::UInt:
	case QMetaType::LongLong:
	case QMetaType::ULongLong:
	{
		const SInt64 number = value.toLongLong();
		return CFNumberCreate(nullptr, kCFNumberSInt64Type, &number);
	}
	case QMetaType::QString:
		return value.toString().toCFString();
	case QMetaType::QStringList:
	case QMetaType::QVariantList:
	{
		auto array = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
		for (const auto& item : value.toList())
		{
			const LaunchdCFRef<CFPropertyListRef> element(launchdCreatePropertyList(item));
			if (element.get() == nullptr)
			{
				CFRelease(array);
				return nullptr;
			}
			CFArrayAppendValue(array, element.get());
		}
		return array;
	}
	case QMetaType::QVariantMap:
	{
		auto dictionary = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
													&kCFTypeDictionaryValueCallBacks);
		const auto map = value.toMap();
		for (auto it = map.constBegin(); it != map.constEnd(); ++it)
		{
			const LaunchdCFRef<CFStringRef> key(it.key().toCFString());
			const LaunchdCFRef<CFPropertyListRef> element(launchdCreatePropertyList(it.value()));
			if (element.get() == nullptr)
			{
				CFRelease(dictionary);
				return nullptr;
			}
			CFDictionarySetValue(dictionary, key.get(), element.get());
		}
		return dictionary;
	}
	default:
		break;
	}

	vCritical() << "unsupported property list value" << value;
	return nullptr;
}



QVariant launchdToVariant(CFTypeRef value)
{
	if (value == nullptr)
	{
		return {};
	}

	const auto type = CFGetTypeID(value);
	if (type == CFStringGetTypeID())
	{
		return QString::fromCFString(static_cast<CFStringRef>(value));
	}
	if (type == CFBooleanGetTypeID())
	{
		return bool(CFBooleanGetValue(static_cast<CFBooleanRef>(value)));
	}
	if (type == CFNumberGetTypeID())
	{
		SInt64 number = 0;
		CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt64Type, &number);
		return qint64(number);
	}
	if (type == CFArrayGetTypeID())
	{
		QVariantList list;
		const auto array = static_cast<CFArrayRef>(value);
		for (CFIndex i = 0, count = CFArrayGetCount(array); i < count; ++i)
		{
			list.append(launchdToVariant(CFArrayGetValueAtIndex(array, i)));
		}
		return list;
	}
	if (type == CFDictionaryGetTypeID())
	{
		QVariantMap map;
		const auto dictionary = static_cast<CFDictionaryRef>(value);
		const auto count = CFDictionaryGetCount(dictionary);
		QList<const void*> keys(count);
		QList<const void*> values(count);
		CFDictionaryGetKeysAndValues(dictionary, keys.data(), values.data());
		for (CFIndex i = 0; i < count; ++i)
		{
			if (keys[i] && CFGetTypeID(keys[i]) == CFStringGetTypeID())
			{
				map[QString::fromCFString(static_cast<CFStringRef>(keys[i]))] = launchdToVariant(values[i]);
			}
		}
		return map;
	}

	return {};
}



// ServiceManagement can only query the system domain and the caller's own GUI domain
CFStringRef launchdServiceManagementDomain(const QString& target)
{
	if (target == QLatin1String("system"))
	{
		return kSMDomainSystemLaunchd;
	}
	if (getuid() != 0 && target == QStringLiteral("gui/%1").arg(getuid()))
	{
		return kSMDomainUserLaunchd;
	}
	return nullptr;
}



// resolves a path component by component like the kernel does and applies the trust rule to every directory
// entry that is traversed, including symbolic links (realpath() followed by a check of the result would miss
// links in untrusted directories which dyld or launchd follow later); a missing entry ends the resolution and
// is acceptable as the trusted directory holding it can only be written by root
bool launchdResolveTrusted(const QString& path, bool* exists, QString* canonicalPath, QString* reason)
{
	static constexpr auto MaximumSymlinks = 32;

	const auto fail = [reason](const QString& message) {
		if (reason)
		{
			*reason = message;
		}
		return false;
	};

	*exists = false;

	if (path.isEmpty() || path.startsWith(QLatin1Char('/')) == false)
	{
		return fail(QStringLiteral("path \"%1\" is not absolute").arg(path));
	}

	struct stat st{};
	if (lstat("/", &st) != 0 || MacOSFileTrust::untrustedNodeReason(QStringLiteral("/"), st).isEmpty() == false)
	{
		return fail(QStringLiteral("root directory is not trusted"));
	}

	QStringList pending = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
	QString current = QStringLiteral("/");
	int symlinks = 0;

	while (pending.isEmpty() == false)
	{
		const auto component = pending.takeFirst();
		if (component == QLatin1String("."))
		{
			continue;
		}
		if (component == QLatin1String(".."))
		{
			current = QFileInfo(current).absolutePath();
			continue;
		}

		const QString candidate = current == QLatin1String("/") ? QString(current + component) : QString(current + QLatin1Char('/') + component);
		const auto candidateBytes = candidate.toUtf8();
		if (lstat(candidateBytes.constData(), &st) != 0)
		{
			if (errno == ENOENT)
			{
				if (canonicalPath)
				{
					pending.prepend(candidate);
					*canonicalPath = pending.join(QLatin1Char('/'));
				}
				return true;
			}
			return fail(QStringLiteral("can not stat \"%1\"").arg(candidate));
		}

		const auto nodeReason = MacOSFileTrust::untrustedNodeReason(candidate, st);
		if (nodeReason.isEmpty() == false)
		{
			return fail(nodeReason);
		}

		if (S_ISLNK(st.st_mode))
		{
			if (++symlinks > MaximumSymlinks)
			{
				return fail(QStringLiteral("too many symbolic links in \"%1\"").arg(path));
			}
			char target[PATH_MAX]{};
			const auto length = readlink(candidateBytes.constData(), target, sizeof(target) - 1);
			if (length <= 0)
			{
				return fail(QStringLiteral("can not read symbolic link \"%1\"").arg(candidate));
			}
			const auto targetPath = QString::fromUtf8(target, length);
			pending = targetPath.split(QLatin1Char('/'), Qt::SkipEmptyParts) + pending;
			if (targetPath.startsWith(QLatin1Char('/')))
			{
				current = QStringLiteral("/");
			}
			continue;
		}

		if (pending.isEmpty() == false && S_ISDIR(st.st_mode) == false)
		{
			return fail(QStringLiteral("\"%1\" is not a directory").arg(candidate));
		}

		current = candidate;
	}

	*exists = true;
	if (canonicalPath)
	{
		*canonicalPath = current;
	}

	return true;
}



enum class LaunchdImageFormat {
	MachO,
	Script,
	Other,
	Invalid
};

struct LaunchdMachOSlice
{
	QList<QPair<uint32_t, QString>> libraries;
	QStringList rpaths;
	bool dyldEnvironment{false};
};



// reads the load commands of every slice of a (universal) Mach-O file without mapping it
LaunchdImageFormat launchdReadImage(const QString& path, QList<LaunchdMachOSlice>* slices, QString* interpreter,
									QString* error)
{
	static constexpr auto MaximumSlices = 32;
	static constexpr uint32_t MaximumCommandsSize = 32 * 1024 * 1024;

	QFile file(path);
	if (file.open(QFile::ReadOnly) == false)
	{
		*error = QStringLiteral("can not open \"%1\"").arg(path);
		return LaunchdImageFormat::Invalid;
	}

	const auto readAt = [&file](qint64 offset, qint64 size) -> QByteArray {
		if (offset < 0 || file.seek(offset) == false)
		{
			return {};
		}
		const auto data = file.read(size);
		return data.size() == size ? data : QByteArray();
	};

	const auto head = readAt(0, 8);
	if (head.size() < 8)
	{
		return LaunchdImageFormat::Other;
	}

	if (head.startsWith("#!"))
	{
		file.seek(2);
		const auto line = QString::fromUtf8(file.readLine(1024)).trimmed();
		*interpreter = line.section(QLatin1Char(' '), 0, 0, QString::SectionSkipEmpty);
		return LaunchdImageFormat::Script;
	}

	const auto parseSlice = [&](qint64 offset) -> bool {
		const auto headerData = readAt(offset, sizeof(mach_header_64));
		if (headerData.isEmpty())
		{
			return false;
		}
		mach_header header{};
		memcpy(&header, headerData.constData(), sizeof(header));
		qint64 headerSize = 0;
		if (header.magic == MH_MAGIC_64)
		{
			headerSize = sizeof(mach_header_64);
		}
		else if (header.magic == MH_MAGIC)
		{
			headerSize = sizeof(mach_header);
		}
		else
		{
			return false;
		}
		if (header.sizeofcmds > MaximumCommandsSize)
		{
			return false;
		}

		const auto commands = readAt(offset + headerSize, header.sizeofcmds);
		if (commands.size() != qint64(header.sizeofcmds))
		{
			return false;
		}

		LaunchdMachOSlice slice;
		uint32_t position = 0;
		for (uint32_t i = 0; i < header.ncmds; ++i)
		{
			load_command command{};
			if (position + sizeof(command) > header.sizeofcmds)
			{
				return false;
			}
			memcpy(&command, commands.constData() + position, sizeof(command));
			if (command.cmdsize < sizeof(command) || command.cmdsize > header.sizeofcmds - position)
			{
				return false;
			}

			const auto base = commands.constData() + position;
			const auto stringAt = [base, &command](uint32_t stringOffset) -> QString {
				if (stringOffset >= command.cmdsize)
				{
					return {};
				}
				const auto maximumLength = command.cmdsize - stringOffset;
				const auto length = strnlen(base + stringOffset, maximumLength);
				return length < maximumLength ? QString::fromUtf8(base + stringOffset, qsizetype(length)) : QString();
			};

			switch (command.cmd)
			{
			case LC_LOAD_DYLIB:
			case LC_LOAD_WEAK_DYLIB:
			case LC_REEXPORT_DYLIB:
			case LC_LAZY_LOAD_DYLIB:
			case LC_LOAD_UPWARD_DYLIB:
			case LC_LOAD_DYLINKER:
			{
				// dylib_command and dylinker_command both start with the lc_str offset of the name
				if (command.cmdsize < sizeof(dylinker_command))
				{
					return false;
				}
				dylinker_command nameCommand{};
				memcpy(&nameCommand, base, sizeof(nameCommand));
				const auto name = stringAt(nameCommand.name.offset);
				if (name.isEmpty())
				{
					return false;
				}
				slice.libraries.append({command.cmd, name});
				break;
			}
			case LC_RPATH:
			{
				if (command.cmdsize < sizeof(rpath_command))
				{
					return false;
				}
				rpath_command rpathCommand{};
				memcpy(&rpathCommand, base, sizeof(rpathCommand));
				const auto rpath = stringAt(rpathCommand.path.offset);
				if (rpath.isEmpty())
				{
					return false;
				}
				slice.rpaths.append(rpath);
				break;
			}
			case LC_DYLD_ENVIRONMENT:
				slice.dyldEnvironment = true;
				break;
			default:
				break;
			}

			position += command.cmdsize;
		}

		slices->append(slice);
		return true;
	};

	uint32_t magic = 0;
	memcpy(&magic, head.constData(), sizeof(magic));

	if (magic == FAT_CIGAM || magic == FAT_CIGAM_64)
	{
		const auto is64 = magic == FAT_CIGAM_64;
		uint32_t count = 0;
		memcpy(&count, head.constData() + 4, sizeof(count));
		count = OSSwapBigToHostInt32(count);
		if (count == 0 || count > MaximumSlices)
		{
			*error = QStringLiteral("\"%1\" has an invalid universal header").arg(path);
			return LaunchdImageFormat::Invalid;
		}

		const qint64 entrySize = is64 ? sizeof(fat_arch_64) : sizeof(fat_arch);
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto entry = readAt(8 + i * entrySize, entrySize);
			qint64 offset = -1;
			if (is64 && entry.size() == entrySize)
			{
				fat_arch_64 arch{};
				memcpy(&arch, entry.constData(), sizeof(arch));
				offset = qint64(OSSwapBigToHostInt64(arch.offset));
			}
			else if (entry.size() == entrySize)
			{
				fat_arch arch{};
				memcpy(&arch, entry.constData(), sizeof(arch));
				offset = OSSwapBigToHostInt32(arch.offset);
			}
			if (offset <= 0 || parseSlice(offset) == false)
			{
				*error = QStringLiteral("\"%1\" has an invalid slice %2").arg(path).arg(i);
				return LaunchdImageFormat::Invalid;
			}
		}
		return LaunchdImageFormat::MachO;
	}

	if (magic == MH_MAGIC_64 || magic == MH_MAGIC)
	{
		if (parseSlice(0) == false)
		{
			*error = QStringLiteral("\"%1\" has invalid load commands").arg(path);
			return LaunchdImageFormat::Invalid;
		}
		return LaunchdImageFormat::MachO;
	}

	return LaunchdImageFormat::Other;
}



// follows the load commands like dyld does and collects every image (or search location) which violates the
// trust rule; untrusted images are still walked so that the result lists all offenders
class LaunchdImageWalker
{
public:
	explicit LaunchdImageWalker(const QString& executable) :
		m_executableDirectory(QFileInfo(QFileInfo(executable).canonicalFilePath()).absolutePath())
	{
	}

	const QList<MacOSLaunchdJob::UntrustedImage>& untrustedImages() const
	{
		return m_untrustedImages;
	}

	// returns the run path stack of the image (own LC_RPATHs followed by the inherited ones of its loaders)
	QStringList walk(const QString& path, const QStringList& inheritedRpaths, bool weak)
	{
		static constexpr auto MaximumDepth = 64;
		static constexpr auto MaximumImages = 20000;

		if (m_depth >= MaximumDepth || m_walkedImages >= MaximumImages)
		{
			addUntrusted(path, QStringLiteral("dependency graph too large"));
			return {};
		}

		bool exists = false;
		QString canonicalPath;
		QString reason;
		const auto trusted = launchdResolveTrusted(path, &exists, &canonicalPath, &reason);
		if (trusted == false)
		{
			// the resolution stopped at the untrusted entry
			exists = QFileInfo::exists(path);
		}

		if (exists == false)
		{
			// libraries of the OS only exist in the dyld shared cache on the signed system volume
			if (isInSharedCache(path))
			{
				return {};
			}
			if (trusted == false)
			{
				addUntrusted(path, reason);
			}
			else if (weak == false)
			{
				addUntrusted(path, QStringLiteral("\"%1\" does not exist").arg(path));
			}
			return {};
		}

		if (trusted == false)
		{
			addUntrusted(path, reason);
			char resolved[PATH_MAX]{};
			if (realpath(path.toUtf8().constData(), resolved) == nullptr)
			{
				return {};
			}
			canonicalPath = QString::fromUtf8(resolved);
		}

		const QString key = canonicalPath + QLatin1Char('\n') + inheritedRpaths.join(QLatin1Char('\n'));
		if (m_visited.contains(key))
		{
			return m_visited.value(key);
		}
		m_visited.insert(key, {});
		++m_walkedImages;

		QList<LaunchdMachOSlice> slices;
		QString interpreter;
		QString error;
		switch (launchdReadImage(canonicalPath, &slices, &interpreter, &error))
		{
		case LaunchdImageFormat::MachO:
			break;
		case LaunchdImageFormat::Script:
			++m_depth;
			walk(interpreter, {}, false);
			--m_depth;
			return {};
		case LaunchdImageFormat::Other:
			addUntrusted(path, QStringLiteral("\"%1\" is not a Mach-O image").arg(path));
			return {};
		case LaunchdImageFormat::Invalid:
			addUntrusted(path, error);
			return {};
		}

		// @loader_path is the directory of the image as dyld opened it; check both spellings if they differ
		QStringList loaderDirectories{QFileInfo(path).path()};
		if (loaderDirectories.contains(QFileInfo(canonicalPath).path()) == false)
		{
			loaderDirectories.append(QFileInfo(canonicalPath).path());
		}

		QStringList firstRunPaths;
		++m_depth;
		for (const auto& slice : std::as_const(slices))
		{
			if (slice.dyldEnvironment)
			{
				addUntrusted(path, QStringLiteral("\"%1\" contains LC_DYLD_ENVIRONMENT").arg(path));
			}

			QStringList runPaths;
			for (const auto& rpath : slice.rpaths)
			{
				runPaths.append(expand(rpath, loaderDirectories, path));
			}
			runPaths.append(inheritedRpaths);

			for (const auto& library : slice.libraries)
			{
				const auto weakLibrary = library.first == LC_LOAD_WEAK_DYLIB;
				const auto& name = library.second;
				if (name.startsWith(QLatin1String("@rpath/")))
				{
					walkRunPathLibrary(name, runPaths, weakLibrary);
					continue;
				}
				for (const auto& candidate : expand(name, loaderDirectories, path))
				{
					walk(candidate, runPaths, weakLibrary);
				}
			}

			if (firstRunPaths.isEmpty())
			{
				firstRunPaths = runPaths;
			}
		}
		--m_depth;

		m_visited[key] = firstRunPaths;
		return firstRunPaths;
	}

private:
	static bool isInSharedCache(const QString& path)
	{
		return _dyld_shared_cache_contains_path(path.toUtf8().constData());
	}

	void walkRunPathLibrary(const QString& name, const QStringList& runPaths, bool weak)
	{
		const auto relativeName = name.mid(7);
		for (const auto& runPath : runPaths)
		{
			const QString candidate = runPath + QLatin1Char('/') + relativeName;
			bool exists = false;
			QString reason;
			const auto trusted = launchdResolveTrusted(candidate, &exists, nullptr, &reason);
			if (exists || (trusted == false && QFileInfo::exists(candidate)) || isInSharedCache(candidate))
			{
				// dyld takes the first run path that contains the library
				walk(candidate, runPaths, weak);
				return;
			}
			if (trusted == false)
			{
				// a non-root user could place a library here which dyld would then load first
				addUntrusted(candidate, reason);
			}
		}

		if (weak == false)
		{
			addUntrusted(name, QStringLiteral("\"%1\" is not found in any LC_RPATH").arg(name));
		}
	}

	QStringList expand(const QString& path, const QStringList& loaderDirectories, const QString& image)
	{
		if (path.startsWith(QLatin1String("@executable_path/")))
		{
			return {m_executableDirectory + path.mid(16)};
		}
		if (path.startsWith(QLatin1String("@loader_path/")) || path == QLatin1String("@loader_path"))
		{
			QStringList paths;
			for (const auto& directory : loaderDirectories)
			{
				paths.append(directory + path.mid(12));
			}
			return paths;
		}
		if (path.startsWith(QLatin1Char('/')))
		{
			return {path};
		}

		// relative to the working directory or an unknown token
		addUntrusted(path, QStringLiteral("\"%1\" references the relative path \"%2\"").arg(image, path));
		return {};
	}

	void addUntrusted(const QString& path, const QString& reason)
	{
		const auto displayPath = QDir::cleanPath(path);
		for (const auto& image : std::as_const(m_untrustedImages))
		{
			if (image.path == displayPath)
			{
				return;
			}
		}
		m_untrustedImages.append({displayPath, reason});
	}

	const QString m_executableDirectory;
	QHash<QString, QStringList> m_visited;
	QList<MacOSLaunchdJob::UntrustedImage> m_untrustedImages;
	int m_depth{0};
	int m_walkedImages{0};
};

}



MacOSLaunchdDomain MacOSLaunchdDomain::system()
{
	return {QStringLiteral("system"), QStringLiteral("/Library/LaunchDaemons"), true};
}



MacOSLaunchdDomain MacOSLaunchdDomain::currentUserGui()
{
	return {QStringLiteral("gui/%1").arg(getuid()), QDir::homePath() + QStringLiteral("/Library/LaunchAgents"), false};
}



MacOSLaunchdDomain MacOSLaunchdDomain::gui(uid_t uid, const QString& plistDirectory, bool requireRootOwnership)
{
	return {QStringLiteral("gui/%1").arg(uid), plistDirectory, requireRootOwnership};
}



MacOSLaunchdJob::MacOSLaunchdJob(const MacOSLaunchdDomain& domain, const QString& label) :
	m_domain(domain),
	m_label(label)
{
}



bool MacOSLaunchdJob::isValidLabel(const QString& label)
{
	static const QRegularExpression labelExpression(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9.-]{0,127}$"));

	return labelExpression.match(label).hasMatch() && label.contains(QStringLiteral("..")) == false;
}



bool MacOSLaunchdJob::isTrustedPath(const QString& path, QString* reason)
{
	bool exists = false;
	if (launchdResolveTrusted(path, &exists, nullptr, reason) == false)
	{
		return false;
	}

	if (exists == false)
	{
		if (reason)
		{
			*reason = QStringLiteral("path \"%1\" does not exist").arg(path);
		}
		return false;
	}

	return true;
}



bool MacOSLaunchdJob::isTrustedOrUncreatablePath(const QString& path, bool* exists, QString* canonicalPath, QString* reason)
{
	return launchdResolveTrusted(path, exists, canonicalPath, reason);
}



QList<MacOSLaunchdJob::UntrustedImage> MacOSLaunchdJob::untrustedImages(const QString& executable, const QStringList& plugins)
{
	LaunchdImageWalker walker(executable);

	const auto executableRunPaths = walker.walk(executable, {}, false);
	for (const auto& plugin : plugins)
	{
		walker.walk(plugin, executableRunPaths, false);
	}

	return walker.untrustedImages();
}



MacOSLaunchdJob::PrintInfo MacOSLaunchdJob::parsePrint(const QString& output)
{
	PrintInfo info;

	const auto lines = output.split(QLatin1Char('\n'));
	if (lines.isEmpty() || lines.first().endsWith(QLatin1String(" = {")) == false)
	{
		return info;
	}
	info.loaded = true;

	// only the top level of the job's dictionary (one tab); nested blocks are indented further
	static const QRegularExpression fieldExpression(QStringLiteral("^\t([a-z][a-z ]*) = (.*)$"));
	QSet<QString> seen;
	for (const auto& line : lines)
	{
		const auto match = fieldExpression.match(line);
		if (match.hasMatch() == false)
		{
			continue;
		}
		const auto key = match.captured(1);
		if (seen.contains(key))
		{
			continue;
		}
		seen.insert(key);

		const auto value = match.captured(2);
		if (key == QLatin1String("path"))
		{
			info.path = value;
		}
		else if (key == QLatin1String("program"))
		{
			info.program = value;
		}
		else if (key == QLatin1String("state"))
		{
			info.state = value;
		}
		else if (key == QLatin1String("pid"))
		{
			bool ok = false;
			const auto pid = value.toInt(&ok);
			info.pid = ok && pid > 0 ? pid_t(pid) : -1;
		}
	}

	return info;
}



QStringList MacOSLaunchdJob::parsePrintDisabled(const QString& output, bool disabled)
{
	// '\t\t"label" => disabled' inside "disabled services = {" (older releases print true for disabled)
	static const QRegularExpression entryExpression(QStringLiteral("^\t+\"([^\"]+)\" => (\\w+)$"),
													QRegularExpression::MultilineOption);

	QStringList labels;
	auto it = entryExpression.globalMatch(output);
	while (it.hasNext())
	{
		const auto match = it.next();
		const auto state = match.captured(2);
		const auto isDisabled = state == QLatin1String("disabled") || state == QLatin1String("true");
		if (isDisabled == disabled)
		{
			labels.append(match.captured(1));
		}
	}

	return labels;
}



QString MacOSLaunchdJob::plistPath() const
{
	return m_domain.plistDirectory + QLatin1Char('/') + m_label + QStringLiteral(".plist");
}



QString MacOSLaunchdJob::serviceTarget() const
{
	return m_domain.target + QLatin1Char('/') + m_label;
}



bool MacOSLaunchdJob::writePlist(const QVariantMap& job) const
{
	if (isValid() == false || job.value(QStringLiteral("Label")).toString() != m_label)
	{
		vCritical() << "invalid label" << m_label;
		return false;
	}

	const LaunchdCFRef<CFPropertyListRef> plist(launchdCreatePropertyList(job));
	if (plist.get() == nullptr)
	{
		return false;
	}

	CFErrorRef error = nullptr;
	const LaunchdCFRef<CFDataRef> data(CFPropertyListCreateData(nullptr, plist.get(), kCFPropertyListXMLFormat_v1_0,
																0, &error));
	if (data.get() == nullptr)
	{
		vCritical() << "failed to serialize property list for" << m_label;
		if (error)
		{
			CFRelease(error);
		}
		return false;
	}

	const auto directory = m_domain.plistDirectory;
	if (QFileInfo::exists(directory) == false)
	{
		if (QDir().mkpath(directory) == false ||
			chmod(directory.toUtf8().constData(), 0755) != 0 ||
			(m_domain.requireRootOwnership && chown(directory.toUtf8().constData(), 0, 0) != 0))
		{
			vCritical() << "failed to create directory" << directory;
			return false;
		}
	}

	if (m_domain.requireRootOwnership && isTrustedPath(directory) == false)
	{
		vCritical() << "refusing to write into untrusted directory" << directory;
		return false;
	}

	QSaveFile file(plistPath());
	if (file.open(QFile::WriteOnly) == false ||
		file.write(reinterpret_cast<const char*>(CFDataGetBytePtr(data.get())), CFDataGetLength(data.get())) != CFDataGetLength(data.get()) ||
		file.commit() == false)
	{
		vCritical() << "failed to write" << plistPath() << file.errorString();
		return false;
	}

	const auto path = plistPath().toUtf8();
	if (chmod(path.constData(), 0644) != 0 ||
		(m_domain.requireRootOwnership && chown(path.constData(), 0, 0) != 0))
	{
		vCritical() << "failed to set ownership/permissions of" << plistPath();
		return false;
	}

	return true;
}



QVariantMap MacOSLaunchdJob::readPlist() const
{
	if (isValid() == false || isPlistFileTrusted() == false)
	{
		return {};
	}

	QFile file(plistPath());
	if (file.open(QFile::ReadOnly) == false)
	{
		return {};
	}

	const auto content = file.readAll();
	const LaunchdCFRef<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(content.constData()),
													content.size()));
	const LaunchdCFRef<CFPropertyListRef> plist(CFPropertyListCreateWithData(nullptr, data.get(), kCFPropertyListImmutable,
																			 nullptr, nullptr));
	if (plist.get() == nullptr || CFGetTypeID(plist.get()) != CFDictionaryGetTypeID())
	{
		return {};
	}

	return launchdToVariant(plist.get()).toMap();
}



bool MacOSLaunchdJob::removePlist() const
{
	if (isValid() == false)
	{
		return false;
	}

	const auto path = plistPath().toUtf8();
	return unlink(path.constData()) == 0 || errno == ENOENT;
}



bool MacOSLaunchdJob::hasValidPlist() const
{
	return readPlist().value(QStringLiteral("Label")).toString() == m_label;
}



bool MacOSLaunchdJob::bootstrap() const
{
	if (isValid() == false)
	{
		return false;
	}

	// exit code 5 means "already loaded", "disabled" and "label occupied by another job", so the result is decided
	// by what is loaded afterwards
	const auto exitCode = launchctl({QStringLiteral("bootstrap"), m_domain.target, plistPath()});
	const auto info = print();
	if (info.loaded == false)
	{
		vWarning() << "failed to bootstrap" << serviceTarget() << "exit code" << exitCode;
		return false;
	}

	const auto loadedPlist = QFileInfo(info.path).canonicalFilePath();
	if (loadedPlist.isEmpty() || loadedPlist != QFileInfo(plistPath()).canonicalFilePath())
	{
		vDebug() << serviceTarget() << "is occupied by a job loaded from" << info.path;
		return false;
	}

	return true;
}



bool MacOSLaunchdJob::bootout() const
{
	if (requestBootout() == false)
	{
		return false;
	}

	QElapsedTimer timer;
	timer.start();
	while (isLoaded())
	{
		if (timer.elapsed() > BootoutTimeout)
		{
			vWarning() << "failed to boot out" << serviceTarget();
			return false;
		}
		QThread::msleep(PollInterval);
	}

	return true;
}



bool MacOSLaunchdJob::requestBootout() const
{
	// launchctl returns at once (exit code 3: not loaded); launchd then sends SIGTERM and SIGKILL after ExitTimeOut
	return isValid() && launchctl({QStringLiteral("bootout"), serviceTarget()}) >= 0;
}



bool MacOSLaunchdJob::kickstart() const
{
	return isValid() && launchctl({QStringLiteral("kickstart"), serviceTarget()}) == 0;
}



bool MacOSLaunchdJob::kill(int signalNumber) const
{
	return isValid() &&
		launchctl({QStringLiteral("kill"), QString::number(signalNumber), serviceTarget()}) == 0;
}



bool MacOSLaunchdJob::setEnabled(bool enabled) const
{
	return isValid() &&
		launchctl({enabled ? QStringLiteral("enable") : QStringLiteral("disable"), serviceTarget()}) == 0;
}



bool MacOSLaunchdJob::isDisabled() const
{
	QString output;
	if (isValid() == false || launchctl({QStringLiteral("print-disabled"), m_domain.target}, &output) != 0)
	{
		return false;
	}

	return parsePrintDisabled(output, true).contains(m_label);
}



bool MacOSLaunchdJob::isLoaded() const
{
	if (isValid() == false)
	{
		return false;
	}

	const auto smDomain = launchdServiceManagementDomain(m_domain.target);
	if (smDomain == nullptr)
	{
		// other users' domains are not queryable via ServiceManagement (the daemon needs this for gui/<uid>)
		return launchctl({QStringLiteral("print"), serviceTarget()}) == 0;
	}

	const LaunchdCFRef<CFStringRef> label(m_label.toCFString());
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	const LaunchdCFRef<CFDictionaryRef> job(SMJobCopyDictionary(smDomain, label.get()));
#pragma clang diagnostic pop

	return job.get() != nullptr;
}



pid_t MacOSLaunchdJob::pid() const
{
	if (isValid() == false)
	{
		return -1;
	}

	qint64 pid = -1;
	QString program;

	const auto smDomain = launchdServiceManagementDomain(m_domain.target);
	if (smDomain == nullptr)
	{
		const auto info = print();
		pid = info.pid;
		program = info.program;
	}
	else
	{
		const LaunchdCFRef<CFStringRef> label(m_label.toCFString());
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		const LaunchdCFRef<CFDictionaryRef> job(SMJobCopyDictionary(smDomain, label.get()));
#pragma clang diagnostic pop
		if (job.get() == nullptr)
		{
			return -1;
		}

		const auto jobInfo = launchdToVariant(job.get()).toMap();
		pid = jobInfo.value(QStringLiteral("PID"), -1).toLongLong();
		program = jobInfo.value(QStringLiteral("Program")).toString();
		if (program.isEmpty())
		{
			program = jobInfo.value(QStringLiteral("ProgramArguments")).toList().value(0).toString();
		}
	}

	if (pid <= 0)
	{
		return -1;
	}

	const auto canonicalProgram = QFileInfo(program).canonicalFilePath();
	if (canonicalProgram.isEmpty() || processPath(pid_t(pid)) != canonicalProgram)
	{
		vDebug() << "PID" << pid << "of" << serviceTarget() << "does not belong to" << program;
		return -1;
	}

	return pid_t(pid);
}



MacOSLaunchdJob::PrintInfo MacOSLaunchdJob::print() const
{
	QString output;
	if (isValid() == false || launchctl({QStringLiteral("print"), serviceTarget()}, &output) != 0)
	{
		return {};
	}

	return parsePrint(output);
}



bool MacOSLaunchdJob::isOwnJob(const PrintInfo& info, const QString& program) const
{
	const auto canonicalPlist = QFileInfo(plistPath()).canonicalFilePath();
	const auto canonicalProgram = QFileInfo(program).canonicalFilePath();

	if (info.loaded == false ||
		canonicalPlist.isEmpty() || QFileInfo(info.path).canonicalFilePath() != canonicalPlist ||
		canonicalProgram.isEmpty() || QFileInfo(info.program).canonicalFilePath() != canonicalProgram)
	{
		return false;
	}

	if (info.pid <= 0)
	{
		return true;
	}

	// right after the spawn the process is still launchd's trampoline (it execs the program), and it may have
	// exited in the meantime; the plist path above is what identifies the job
	const auto path = processPath(info.pid);
	return path.isEmpty() || path == canonicalProgram || path == QLatin1String("/usr/libexec/xpcproxy");
}



QString MacOSLaunchdJob::processPath(pid_t pid)
{
	char path[PROC_PIDPATHINFO_MAXSIZE]{};
	if (pid <= 0 || proc_pidpath(int(pid), path, sizeof(path)) <= 0)
	{
		return {};
	}

	return QString::fromUtf8(path);
}



int MacOSLaunchdJob::launchctl(const QStringList& arguments, QString* output, int timeout) const
{
	QProcess process;
	process.setProgram(QString::fromLatin1(LaunchctlPath));
	process.setArguments(arguments);
	process.start();

	if (process.waitForStarted() == false)
	{
		vCritical() << "failed to run launchctl" << arguments;
		return -1;
	}

	if (process.waitForFinished(timeout) == false)
	{
		vWarning() << "launchctl" << arguments << "timed out";
		process.kill();
		process.waitForFinished();
		return -1;
	}

	if (process.exitStatus() != QProcess::NormalExit)
	{
		return -1;
	}

	if (output)
	{
		*output = QString::fromUtf8(process.readAllStandardOutput());
	}

	if (process.exitCode() != 0)
	{
		vDebug() << "launchctl" << arguments << "exit code" << process.exitCode()
				 << process.readAllStandardError().trimmed();
	}

	return process.exitCode();
}



bool MacOSLaunchdJob::isPlistFileTrusted() const
{
	struct stat st{};
	if (lstat(plistPath().toUtf8().constData(), &st) != 0 || S_ISREG(st.st_mode) == false)
	{
		return false;
	}

	if (m_domain.requireRootOwnership)
	{
		return MacOSFileTrust::untrustedNodeReason(plistPath(), st).isEmpty() && (st.st_mode & S_IWGRP) == 0;
	}

	// plists of user domains must not be writable by others either (launchd refuses them)
	return (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}
