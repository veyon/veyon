// SPDX-License-Identifier: GPL-2.0-or-later
//
// Screen recorder plugin for Veyon - folders of the user logged on to the desktop
//
// Veyon Master can be run by a different user than the one who is logged on to the desktop,
// e.g. via "Run as administrator" with the credentials of an administrator account. Folders
// such as "Videos" then refer to the profile of that other account, which the person sitting
// in front of the computer usually cannot even open. This class finds out who is logged on to
// the desktop session and where the personal folders of that user are located.

#pragma once

#include <QString>

class SessionUserFolders
{
public:
	enum class Folder
	{
		Profile,
		Desktop,
		Documents,
		Downloads,
		Pictures,
		Videos,
	};

	// Queries the user who is logged on to the session this process is running in. The result
	// is only valid if that is not the user running this process (and all required information
	// could be retrieved).
	static SessionUserFolders query();

	// Looks up the folders of the user with the given security identifier (Windows only).
	static SessionUserFolders forUser(const QString& userName, const QString& securityIdentifier);

	// name of the user running this process (for messages)
	static QString processUserName();

	// folder shared by all users of this computer, empty if there's none
	static QString publicVideosDirectory();

	bool isValid() const
	{
		return m_profileDirectory.isEmpty() == false;
	}

	const QString& userName() const
	{
		return m_userName;
	}

	// native path of the given folder, empty if not valid
	QString directory(Folder folder) const;

	// Replaces the variables for personal folders known to Veyon (%VIDEOS%, %HOME% etc.) by the
	// folders of this user. Sets changed to true if anything has been replaced.
	QString expandVariables(QString path, bool* changed = nullptr) const;

private:
	QString m_userName{};
	QString m_securityIdentifier{};
	QString m_profileDirectory{};
};
