/*
 * OsXSessionFunctions.cpp - implementation of OsXSessionFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QHostInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSettings>
#include <QStringList>

#include "OsXSessionFunctions.h"
#include "PlatformSessionManager.h"
#include "VeyonCore.h"

#include <CoreGraphics/CGSession.h>
#include <Security/AuthSession.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <cmath>
#include <mutex>
#include <pwd.h>
#include <unistd.h>
#include <utmpx.h>


namespace {

template<typename T>
class CFReleaser
{
public:
	explicit CFReleaser(T ref) :
		m_ref(ref) {}
	~CFReleaser()
	{
		if (m_ref)
		{
			CFRelease(m_ref);
		}
	}
	CFReleaser(const CFReleaser&) = delete;
	CFReleaser& operator=(const CFReleaser&) = delete;
	T get() const { return m_ref; }
private:
	T m_ref;
};

bool dictionaryBool(CFDictionaryRef dictionary, CFStringRef key)
{
	const auto value = CFDictionaryGetValue(dictionary, key);
	return value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(static_cast<CFBooleanRef>(value));
}

bool querySessionBits(SessionAttributeBits& bits)
{
	SecuritySessionId id = 0;
	return SessionGetInfo(callerSecuritySession, &id, &bits) == noErr;
}

// getutxent() and getpwuid() work on process-wide static state and the session info is queried from
// several threads (MonitoringMode runs it via QtConcurrent), so the whole scan is serialised
std::mutex g_utmpxMutex;

// finds the utmpx entry of the console login of the current user
bool queryConsoleLogin(utmpx& entry)
{
	const std::lock_guard<std::mutex> lock(g_utmpxMutex);

	passwd pwd{};
	passwd* pw = nullptr;
	char buffer[1024];
	if (getpwuid_r(getuid(), &pwd, buffer, sizeof(buffer), &pw) != 0 || pw == nullptr)
	{
		return false;
	}

	bool found = false;
	setutxent();
	while (const auto record = getutxent())
	{
		if (record->ut_type == USER_PROCESS &&
			strncmp(record->ut_line, "console", sizeof(record->ut_line)) == 0 &&
			strncmp(record->ut_user, pw->pw_name, sizeof(record->ut_user)) == 0)
		{
			// keep the most recent entry
			if (found == false || record->ut_tv.tv_sec > entry.ut_tv.tv_sec)
			{
				entry = *record;
				found = true;
			}
		}
	}
	endutxent();

	return found;
}

QString toQString(CFStringRef string)
{
	const auto length = CFStringGetLength(string);
	QString result(static_cast<qsizetype>(length), Qt::Uninitialized);
	CFStringGetCharacters(string, CFRangeMake(0, length), reinterpret_cast<UniChar*>(result.data()));
	return result;
}

}



bool OsXSessionFunctions::attributesHaveGraphicAccess(quint32 attributeBits)
{
	return (attributeBits & sessionHasGraphicAccess) != 0;
}



QString OsXSessionFunctions::sessionTypeFromAttributes(quint32 attributeBits)
{
	if (attributesHaveGraphicAccess(attributeBits))
	{
		return (attributeBits & sessionIsRemote) ? QStringLiteral("remote") : QStringLiteral("console");
	}

	return QStringLiteral("tty");
}



bool OsXSessionFunctions::sessionDictionaryHasUser(CFDictionaryRef session)
{
	if (session == nullptr)
	{
		return false;
	}

	const auto uidValue = CFDictionaryGetValue(session, kCGSessionUserIDKey);
	SInt64 uid = 0;
	return dictionaryBool(session, kCGSessionLoginDoneKey) &&
		uidValue && CFGetTypeID(uidValue) == CFNumberGetTypeID() &&
		CFNumberGetValue(static_cast<CFNumberRef>(uidValue), kCFNumberSInt64Type, &uid) && uid > 0;
}



QString OsXSessionFunctions::clientAddressFromUtmpHost(const char* host, size_t size)
{
	return QString::fromUtf8(host, static_cast<qsizetype>(strnlen(host, size)));
}



QVariant OsXSessionFunctions::preferencesValueToVariant(CFPropertyListRef value)
{
	if (value == nullptr)
	{
		return {};
	}

	const auto type = CFGetTypeID(value);
	if (type == CFStringGetTypeID())
	{
		return toQString(static_cast<CFStringRef>(value));
	}
	if (type == CFBooleanGetTypeID())
	{
		return CFBooleanGetValue(static_cast<CFBooleanRef>(value)) != 0;
	}
	if (type == CFNumberGetTypeID())
	{
		const auto number = static_cast<CFNumberRef>(value);
		if (CFNumberIsFloatType(number))
		{
			double d = 0;
			CFNumberGetValue(number, kCFNumberDoubleType, &d);
			return d;
		}
		qint64 i = 0;
		CFNumberGetValue(number, kCFNumberSInt64Type, &i);
		return i;
	}
	if (type == CFDateGetTypeID())
	{
		const auto seconds = CFDateGetAbsoluteTime(static_cast<CFDateRef>(value)) + kCFAbsoluteTimeIntervalSince1970;
		return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(std::llround(seconds * 1000)), QTimeZone::UTC);
	}
	if (type == CFDataGetTypeID())
	{
		const auto data = static_cast<CFDataRef>(value);
		return QByteArray(reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
						  static_cast<qsizetype>(CFDataGetLength(data)));
	}
	if (type == CFArrayGetTypeID())
	{
		const auto array = static_cast<CFArrayRef>(value);
		QVariantList list;
		bool allStrings = true;
		const auto count = CFArrayGetCount(array);
		for (CFIndex i = 0; i < count; ++i)
		{
			const auto element = CFArrayGetValueAtIndex(array, i);
			allStrings = allStrings && element && CFGetTypeID(element) == CFStringGetTypeID();
			list.append(preferencesValueToVariant(element));
		}
		if (allStrings)
		{
			QStringList strings;
			for (const auto& element : std::as_const(list))
			{
				strings.append(element.toString());
			}
			return strings;
		}
		return list;
	}

	// dictionaries (and other types) are not supported
	return {};
}



bool OsXSessionFunctions::splitPreferencesKey(const QString& key, QString& domain, QString& preferencesKey)
{
	const auto separator = key.indexOf(QLatin1Char('/'));
	if (separator <= 0 || separator == key.size() - 1)
	{
		return false;
	}

	domain = key.left(separator);
	preferencesKey = key.mid(separator + 1);
	return true;
}



QMap<QString, QString> OsXSessionFunctions::parseLaunchctlEnvironment(const QByteArray& output)
{
	QMap<QString, QString> environment;
	bool inEnvironment = false;
	const auto lines = QString::fromUtf8(output).split(QLatin1Char('\n'));
	for (const auto& line : lines)
	{
		if (inEnvironment == false)
		{
			// top level attribute of the domain: exactly one tab of indentation
			inEnvironment = line == QLatin1String("\tenvironment = {");
			continue;
		}

		if (line == QLatin1String("\t}"))
		{
			break;
		}

		const auto separator = line.indexOf(QLatin1String(" => "));
		if (line.startsWith(QLatin1String("\t\t")) && separator > 2)
		{
			environment.insert(line.mid(2, separator - 2), line.mid(separator + 4));
		}
	}

	return environment;
}



QList<OsXSessionFunctions::GuiSession> OsXSessionFunctions::guiSessions()
{
	QList<GuiSession> sessions;

	const CFReleaser<SCDynamicStoreRef> store(SCDynamicStoreCreate(nullptr, CFSTR("VeyonSessionFunctions"), nullptr, nullptr));
	if (store.get() == nullptr)
	{
		return sessions;
	}

	const CFReleaser<CFStringRef> key(SCDynamicStoreKeyCreateConsoleUser(nullptr));
	const CFReleaser<CFPropertyListRef> value(key.get() ? SCDynamicStoreCopyValue(store.get(), key.get()) : nullptr);

	if (value.get() && CFGetTypeID(value.get()) == CFDictionaryGetTypeID())
	{
		const auto info = static_cast<CFDictionaryRef>(value.get());
		const auto array = CFDictionaryGetValue(info, CFSTR("SessionInfo"));
		if (array && CFGetTypeID(array) == CFArrayGetTypeID())
		{
			const auto count = CFArrayGetCount(static_cast<CFArrayRef>(array));
			for (CFIndex i = 0; i < count; ++i)
			{
				const auto entry = CFArrayGetValueAtIndex(static_cast<CFArrayRef>(array), i);
				if (entry == nullptr || CFGetTypeID(entry) != CFDictionaryGetTypeID())
				{
					continue;
				}
				const auto dictionary = static_cast<CFDictionaryRef>(entry);
				const auto uidValue = CFDictionaryGetValue(dictionary, kCGSessionUserIDKey);
				SInt64 uid = 0;
				if (uidValue == nullptr || CFGetTypeID(uidValue) != CFNumberGetTypeID() ||
					CFNumberGetValue(static_cast<CFNumberRef>(uidValue), kCFNumberSInt64Type, &uid) == false ||
					uid < 0)
				{
					continue;
				}
				sessions.append({static_cast<uid_t>(uid),
								 dictionaryBool(dictionary, kCGSessionOnConsoleKey),
								 dictionaryBool(dictionary, kCGSessionLoginDoneKey)});
			}
		}
	}

	if (sessions.isEmpty())
	{
		// fallback: the single console user (loginwindow shows up as uid 0 / name "loginwindow")
		uid_t uid = 0;
		gid_t gid = 0;
		const CFReleaser<CFStringRef> name(SCDynamicStoreCopyConsoleUser(store.get(), &uid, &gid));
		if (name.get() && uid != 0 && CFStringCompare(name.get(), CFSTR("loginwindow"), 0) != kCFCompareEqualTo)
		{
			sessions.append({uid, true, true});
		}
	}

	return sessions;
}

PlatformSessionFunctions::SessionId OsXSessionFunctions::currentSessionId()
{
	// like on the other platforms the service itself uses the default session (the session manager
	// resolves this as well, but the check below would return Invalid for a root daemon first)
	if (VeyonCore::component() == VeyonCore::Component::Service)
	{
		return DefaultSessionId;
	}

	// only sessions with graphic access are GUI login sessions; SSH, launchd system and similar sessions
	// keep the default session
	SessionAttributeBits bits = 0;
	if (querySessionBits(bits) == false || attributesHaveGraphicAccess(bits) == false)
	{
		return InvalidSessionId;
	}

	return PlatformSessionManager::resolveSessionId(QString::number(getuid()));
}



PlatformSessionFunctions::SessionUptime OsXSessionFunctions::currentSessionUptime() const
{
	utmpx entry{};
	if (queryConsoleLogin(entry) == false)
	{
		return InvalidSessionUptime;
	}

	return static_cast<SessionUptime>(time(nullptr) - entry.ut_tv.tv_sec);
}



QString OsXSessionFunctions::currentSessionClientAddress() const
{
	utmpx entry{};
	if (queryConsoleLogin(entry) == false)
	{
		return {};
	}

	return clientAddressFromUtmpHost(entry.ut_host, sizeof(entry.ut_host));
}



QString OsXSessionFunctions::currentSessionClientName() const
{
	// same as on Linux: the client name is the remote host (one scan, one consistent entry)
	return currentSessionClientAddress();
}



QString OsXSessionFunctions::currentSessionHostName() const
{
	// Linux and Windows return the short computer name (display only, shown as computer name in the master).
	// gethostname() on macOS is the network dependent "<name>.local" form, so use the Bonjour local host name
	// which is what System Settings > Sharing shows
	const CFReleaser<CFStringRef> localHostName(SCDynamicStoreCopyLocalHostName(nullptr));
	if (localHostName.get())
	{
		const auto name = toQString(localHostName.get());
		if (name.isEmpty() == false)
		{
			return name;
		}
	}

	const auto hostName = QHostInfo::localHostName();
	const auto dot = hostName.indexOf(QLatin1Char('.'));
	return dot < 0 ? hostName : hostName.left(dot);
}



QString OsXSessionFunctions::currentSessionType() const
{
	SessionAttributeBits bits = 0;
	if (querySessionBits(bits))
	{
		return sessionTypeFromAttributes(bits);
	}

	return QStringLiteral("tty");
}



bool OsXSessionFunctions::currentSessionHasUser() const
{
	const CFReleaser<CFDictionaryRef> session(CGSessionCopyCurrentDictionary());
	return sessionDictionaryHasUser(session.get());
}



PlatformSessionFunctions::EnvironmentVariables OsXSessionFunctions::currentSessionEnvironmentVariables() const
{
	// Windows reads the environment of the session's shell (explorer.exe), Linux that of the session leader.
	// macOS has no such process: reading the environment of Dock, Finder or loginwindow via KERN_PROCARGS2
	// returns nothing because these are Apple platform binaries. What every application started by
	// launchd/Dock/Finder in the session inherits is the environment of the user's GUI launchd domain
	// (`launchctl setenv`, LaunchAgent EnvironmentVariables), so this process' own environment is
	// overlaid with the current variables of that domain. The domain only contains explicitly set variables,
	// therefore the base is the own environment; variables unset in the domain after this process started
	// stay visible. If launchctl cannot be queried the own environment is returned.
	EnvironmentVariables environment;
	const auto processEnvironment = QProcessEnvironment::systemEnvironment();
	for (const auto& key : processEnvironment.keys())
	{
		environment.insert(key, processEnvironment.value(key));
	}

	QProcess launchctl;
	launchctl.setProcessEnvironment(QProcessEnvironment());
	launchctl.start(QStringLiteral("/bin/launchctl"), {QStringLiteral("print"), QStringLiteral("gui/%1").arg(getuid())});
	if (launchctl.waitForFinished(5000) && launchctl.exitStatus() == QProcess::NormalExit && launchctl.exitCode() == 0)
	{
		const auto domainEnvironment = parseLaunchctlEnvironment(launchctl.readAllStandardOutput());
		for (auto it = domainEnvironment.constBegin(); it != domainEnvironment.constEnd(); ++it)
		{
			environment.insert(it.key(), it.value());
		}
	}
	else
	{
		launchctl.kill();
		launchctl.waitForFinished(1000);
	}

	return environment;
}



QVariant OsXSessionFunctions::querySettingsValueInCurrentSession(const QString& key) const
{
	// "<preferences domain>/<key>" reads the current user's macOS preferences (incl. managed ones), e.g.
	// "com.apple.dock/tilesize" or "NSGlobalDomain/AppleLocale" (same as `defaults read <domain> <key>`).
	// This is the analogue of the registry key path of the Windows implementation. A key without '/'
	// is looked up in the application's own settings like on Linux.
	QString domain;
	QString preferencesKey;
	if (splitPreferencesKey(key, domain, preferencesKey))
	{
		const bool globalDomain = domain == QLatin1String("NSGlobalDomain") ||
			domain == QLatin1String("-g") ||
			domain == QLatin1String("Apple Global Domain");
		const auto domainRef = globalDomain ? nullptr : domain.toCFString();
		const auto keyRef = preferencesKey.toCFString();
		const CFReleaser<CFPropertyListRef> value(CFPreferencesCopyAppValue(keyRef, globalDomain ? kCFPreferencesAnyApplication : domainRef));
		if (domainRef)
		{
			CFRelease(domainRef);
		}
		CFRelease(keyRef);
		return preferencesValueToVariant(value.get());
	}

	return QSettings(QSettings::UserScope, QCoreApplication::organizationName(), QCoreApplication::applicationName()).value(key);
}
