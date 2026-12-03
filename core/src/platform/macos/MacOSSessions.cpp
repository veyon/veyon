// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include "MacOSSessions.h"

#include <CoreGraphics/CGSession.h>
#include <SystemConfiguration/SystemConfiguration.h>


namespace {

template<typename T>
class CFReleaser
{
public:
	explicit CFReleaser(T ref) :
		m_ref(ref)
	{
	}
	~CFReleaser()
	{
		if (m_ref)
		{
			CFRelease(m_ref);
		}
	}
	CFReleaser(const CFReleaser&) = delete;
	CFReleaser& operator=(const CFReleaser&) = delete;
	T get() const
	{
		return m_ref;
	}

private:
	T m_ref;
};



bool dictionaryBool(CFDictionaryRef dictionary, CFStringRef key)
{
	const auto value = CFDictionaryGetValue(dictionary, key);
	return value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(static_cast<CFBooleanRef>(value));
}

}



QList<MacOSSessions::GuiSession> MacOSSessions::guiSessions()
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
