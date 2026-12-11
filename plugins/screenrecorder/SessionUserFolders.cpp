// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - folders of the user logged on to the desktop

#include <QDir>
#include <QFileInfo>

#include "SessionUserFolders.h"

#ifdef Q_OS_WIN

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

namespace
{

const wchar_t* wide(const QString& string)
{
	return reinterpret_cast<const wchar_t*>(string.utf16());
}



QString sidToString(PSID sid)
{
	QString result;
	LPWSTR sidString = nullptr;

	if (sid && IsValidSid(sid) && ConvertSidToStringSidW(sid, &sidString) && sidString)
	{
		result = QString::fromWCharArray(sidString);
	}

	if (sidString)
	{
		LocalFree(sidString);
	}

	return result;
}



QString processUserSid()
{
	QString result;
	HANDLE token = nullptr;

	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE)
	{
		return result;
	}

	DWORD size = 0;
	GetTokenInformation(token, TokenUser, nullptr, 0, &size);

	if (size > 0)
	{
		QByteArray buffer(int(size), '\0');
		if (GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
		{
			result = sidToString(reinterpret_cast<const TOKEN_USER*>(buffer.constData())->User.Sid);
		}
	}

	CloseHandle(token);

	return result;
}



QString sessionInformation(DWORD sessionId, WTS_INFO_CLASS infoClass)
{
	QString result;
	LPWSTR buffer = nullptr;
	DWORD bytes = 0;

	if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, infoClass, &buffer, &bytes) && buffer)
	{
		result = QString::fromWCharArray(buffer);
	}

	if (buffer)
	{
		WTSFreeMemory(buffer);
	}

	return result;
}



QString accountSid(const QString& account)
{
	BYTE sid[SECURITY_MAX_SID_SIZE];
	DWORD sidSize = sizeof(sid);
	wchar_t domain[512];
	DWORD domainSize = sizeof(domain) / sizeof(domain[0]);
	SID_NAME_USE use = SidTypeUnknown;

	if (LookupAccountNameW(nullptr, wide(account), sid, &sidSize, domain, &domainSize, &use) && use == SidTypeUser)
	{
		return sidToString(sid);
	}

	return {};
}



// returns the unmodified data of a string value (variables are not expanded as they can refer
// to the environment of a different user)
QString registryString(HKEY root, const QString& subKey, const QString& valueName)
{
	static constexpr DWORD MaximumSize = 32768;

	QString result;
	HKEY key = nullptr;

	if (RegOpenKeyExW(root, wide(subKey), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
	{
		return result;
	}

	DWORD type = 0;
	DWORD size = 0;

	if (RegQueryValueExW(key, wide(valueName), nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
		(type == REG_SZ || type == REG_EXPAND_SZ) && size > 0 && size < MaximumSize)
	{
		// the data is not necessarily terminated
		QByteArray data(int(size + 2 * sizeof(wchar_t)), '\0');
		if (RegQueryValueExW(key, wide(valueName), nullptr, &type, reinterpret_cast<LPBYTE>(data.data()), &size) == ERROR_SUCCESS)
		{
			result = QString::fromWCharArray(reinterpret_cast<const wchar_t*>(data.constData()));
		}
	}

	RegCloseKey(key);

	return result;
}



QString expandSystemVariables(const QString& path)
{
	wchar_t buffer[MAX_PATH * 4];
	const auto length = ExpandEnvironmentStringsW(wide(path), buffer, sizeof(buffer) / sizeof(buffer[0]));

	if (length > 0 && length <= sizeof(buffer) / sizeof(buffer[0]))
	{
		return QString::fromWCharArray(buffer);
	}

	return path;
}

} // namespace



SessionUserFolders SessionUserFolders::query()
{
	DWORD sessionId = 0;
	if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) == FALSE)
	{
		return {};
	}

	const auto processSid = processUserSid();
	if (processSid.isEmpty())
	{
		return {};
	}

	// Windows records who is logged on to a session here as well
	const auto sessionDataKey = QStringLiteral("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\"
											   "LogonUI\\SessionData\\%1").arg(sessionId);

	auto userName = sessionInformation(sessionId, WTSUserName);
	const auto domainName = sessionInformation(sessionId, WTSDomainName);

	QString sessionSid;
	if (userName.isEmpty() == false)
	{
		sessionSid = accountSid(domainName.isEmpty() ? userName : domainName + QLatin1Char('\\') + userName);
	}

	if (sessionSid.isEmpty())
	{
		sessionSid = registryString(HKEY_LOCAL_MACHINE, sessionDataKey, QStringLiteral("LoggedOnUserSID"));
	}

	if (userName.isEmpty())
	{
		userName = registryString(HKEY_LOCAL_MACHINE, sessionDataKey, QStringLiteral("LoggedOnSAMUser"));
	}

	if (sessionSid.isEmpty() || sessionSid.compare(processSid, Qt::CaseInsensitive) == 0)
	{
		// the usual case: Veyon Master is run by the user who is logged on
		return {};
	}

	return forUser(userName, sessionSid);
}



SessionUserFolders SessionUserFolders::forUser(const QString& userName, const QString& securityIdentifier)
{
	SessionUserFolders folders;

	if (securityIdentifier.isEmpty())
	{
		return folders;
	}

	const auto profilePath = expandSystemVariables(
		registryString(HKEY_LOCAL_MACHINE,
					   QStringLiteral("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\") + securityIdentifier,
					   QStringLiteral("ProfileImagePath")));

	if (profilePath.isEmpty() || profilePath.contains(QLatin1Char('%')) || QFileInfo(profilePath).isAbsolute() == false)
	{
		return folders;
	}

	folders.m_userName = userName;
	folders.m_securityIdentifier = securityIdentifier;
	folders.m_profileDirectory = QDir::toNativeSeparators(QDir::cleanPath(profilePath));

	return folders;
}



QString SessionUserFolders::processUserName()
{
	wchar_t buffer[512];
	DWORD size = sizeof(buffer) / sizeof(buffer[0]);

	if (GetUserNameW(buffer, &size))
	{
		return QString::fromWCharArray(buffer);
	}

	return {};
}



QString SessionUserFolders::publicVideosDirectory()
{
	const auto publicDirectory = qEnvironmentVariable("PUBLIC");
	if (publicDirectory.isEmpty() || QFileInfo(publicDirectory).isDir() == false)
	{
		return {};
	}

	return QDir::toNativeSeparators(QDir::cleanPath(publicDirectory + QStringLiteral("/Videos")));
}



QString SessionUserFolders::directory(Folder folder) const
{
	if (isValid() == false)
	{
		return {};
	}

	// value in the "User Shell Folders" key of the user and the default location within the profile
	QString valueName;
	QString defaultName;

	switch (folder)
	{
	case Folder::Profile: return m_profileDirectory;
	case Folder::Desktop: valueName = QStringLiteral("Desktop"); defaultName = QStringLiteral("Desktop"); break;
	case Folder::Documents: valueName = QStringLiteral("Personal"); defaultName = QStringLiteral("Documents"); break;
	case Folder::Downloads: valueName = QStringLiteral("{374DE290-123F-4565-9164-39C4925E467B}"); defaultName = QStringLiteral("Downloads"); break;
	case Folder::Pictures: valueName = QStringLiteral("My Pictures"); defaultName = QStringLiteral("Pictures"); break;
	case Folder::Videos: valueName = QStringLiteral("My Video"); defaultName = QStringLiteral("Videos"); break;
	}

	// The settings of a logged-on user are available below HKEY_USERS. The folders can have been
	// moved (e.g. to OneDrive), so do not simply assume the default location.
	auto path = registryString(HKEY_USERS,
							   m_securityIdentifier +
								   QStringLiteral("\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders"),
							   valueName);

	path.replace(QStringLiteral("%USERPROFILE%"), m_profileDirectory, Qt::CaseInsensitive);

	if (path.isEmpty() || path.contains(QLatin1Char('%')) || QFileInfo(path).isAbsolute() == false)
	{
		path = m_profileDirectory + QLatin1Char('/') + defaultName;
	}

	return QDir::toNativeSeparators(QDir::cleanPath(path));
}

#else // Q_OS_WIN

// On other platforms Veyon Master is practically always run by the user who is logged on. The
// environment variables allow testing the logic which builds on this class.

SessionUserFolders SessionUserFolders::query()
{
	const auto profileDirectory = qEnvironmentVariable("VEYON_SCREENRECORDER_TEST_SESSION_PROFILE");
	if (profileDirectory.isEmpty())
	{
		return {};
	}

	SessionUserFolders folders;
	folders.m_userName = qEnvironmentVariable("VEYON_SCREENRECORDER_TEST_SESSION_USER", QStringLiteral("session-user"));
	folders.m_profileDirectory = QDir::toNativeSeparators(QDir::cleanPath(profileDirectory));

	return folders;
}



SessionUserFolders SessionUserFolders::forUser(const QString& userName, const QString& securityIdentifier)
{
	Q_UNUSED(userName)
	Q_UNUSED(securityIdentifier)

	return {};
}



QString SessionUserFolders::processUserName()
{
	return qEnvironmentVariable("USER", qEnvironmentVariable("LOGNAME"));
}



QString SessionUserFolders::publicVideosDirectory()
{
	return qEnvironmentVariable("VEYON_SCREENRECORDER_TEST_PUBLIC_VIDEOS");
}



QString SessionUserFolders::directory(Folder folder) const
{
	if (isValid() == false)
	{
		return {};
	}

	QString name;

	switch (folder)
	{
	case Folder::Profile: return m_profileDirectory;
	case Folder::Desktop: name = QStringLiteral("Desktop"); break;
	case Folder::Documents: name = QStringLiteral("Documents"); break;
	case Folder::Downloads: name = QStringLiteral("Downloads"); break;
	case Folder::Pictures: name = QStringLiteral("Pictures"); break;
	case Folder::Videos: name = QStringLiteral("Videos"); break;
	}

	return QDir::toNativeSeparators(QDir::cleanPath(m_profileDirectory + QLatin1Char('/') + name));
}

#endif // Q_OS_WIN



QString SessionUserFolders::expandVariables(QString path, bool* changed) const
{
	if (changed)
	{
		*changed = false;
	}

	if (isValid() == false)
	{
		return path;
	}

	// the variables Veyon replaces by folders of the user running the program (Filesystem::expandPath())
	const std::pair<QString, Folder> variables[] = {
		{QStringLiteral("%VIDEOS%"), Folder::Videos},
		{QStringLiteral("%DOCUMENTS%"), Folder::Documents},
		{QStringLiteral("%DOWNLOADS%"), Folder::Downloads},
		{QStringLiteral("%PICTURES%"), Folder::Pictures},
		{QStringLiteral("%DESKTOP%"), Folder::Desktop},
		{QStringLiteral("%HOME%"), Folder::Profile},
		{QStringLiteral("$HOME"), Folder::Profile},
		{QStringLiteral("%PROFILE%"), Folder::Profile},
		{QStringLiteral("$PROFILE"), Folder::Profile},
	};

	for (const auto& [variable, folder] : variables)
	{
		if (path.contains(variable))
		{
			path.replace(variable, directory(folder));
			if (changed)
			{
				*changed = true;
			}
		}
	}

	return path;
}
