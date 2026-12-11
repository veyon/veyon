// SPDX-License-Identifier: GPL-2.0-or-later
//
// Prints what SessionUserFolders finds out on this computer. Run it on Windows in the same way
// as Veyon Master is started (e.g. via "Run as administrator") to see which folders the screen
// recorder plugin would use.
//
// Usage: session-user-test [<user name> <security identifier>]

#include <QCoreApplication>
#include <QTextStream>

#include "SessionUserFolders.h"

static void print(QTextStream& out, const SessionUserFolders& folders)
{
	using Folder = SessionUserFolders::Folder;

	out << "  valid:     " << (folders.isValid() ? "yes" : "no") << Qt::endl;
	if (folders.isValid() == false)
	{
		return;
	}

	out << "  user:      " << folders.userName() << Qt::endl;
	out << "  profile:   " << folders.directory(Folder::Profile) << Qt::endl;
	out << "  desktop:   " << folders.directory(Folder::Desktop) << Qt::endl;
	out << "  documents: " << folders.directory(Folder::Documents) << Qt::endl;
	out << "  downloads: " << folders.directory(Folder::Downloads) << Qt::endl;
	out << "  pictures:  " << folders.directory(Folder::Pictures) << Qt::endl;
	out << "  videos:    " << folders.directory(Folder::Videos) << Qt::endl;

	bool changed = false;
	const auto expanded = folders.expandVariables(QStringLiteral("%VIDEOS%\\Veyon"), &changed);
	out << "  %VIDEOS%\\Veyon => " << expanded << (changed ? " (changed)" : " (unchanged)") << Qt::endl;
}

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	QTextStream out(stdout);

	out << "process user:  " << SessionUserFolders::processUserName() << Qt::endl;
	out << "public videos: " << SessionUserFolders::publicVideosDirectory() << Qt::endl;

	out << "logged-on user different from process user:" << Qt::endl;
	print(out, SessionUserFolders::query());

	const auto arguments = app.arguments();
	if (arguments.count() >= 3)
	{
		out << "folders of " << arguments.at(1) << " (" << arguments.at(2) << "):" << Qt::endl;
		print(out, SessionUserFolders::forUser(arguments.at(1), arguments.at(2)));
	}

	return 0;
}
