// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "MacOSPaths.h"


// Resolves all symlinks of the existing part of the path (e.g. /var -> /private/var, /tmp -> /private/tmp)
// as Veyon refuses to log into directories which contain symlinks. The not yet existing remainder is kept.
QString MacOSPaths::canonicalPath(const QString& path)
{
	QString existingPath = QDir::cleanPath(path);
	QStringList missingParts;

	while (existingPath.isEmpty() == false && existingPath != QLatin1String("/") && QFileInfo::exists(existingPath) == false)
	{
		const QFileInfo info(existingPath);
		missingParts.prepend(info.fileName());
		existingPath = info.path();
	}

	const auto canonical = QFileInfo(existingPath).canonicalFilePath();
	if (canonical.isEmpty())
	{
		return QDir::cleanPath(path);
	}

	return missingParts.isEmpty() ? canonical : QDir::cleanPath(canonical + QLatin1Char('/') + missingParts.join(QLatin1Char('/')));
}
