// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Configuration/JsonStore.h"
#include "Filesystem.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"


UserConfiguration::UserConfiguration(const QString& storeName) :
	Configuration::Object(Configuration::Store::Backend::JsonFile, Configuration::Store::Scope::User, storeName)
{
	const QString templateFileName = VeyonCore::filesystem().expandPath(VeyonCore::config().configurationTemplatesDirectory()) +
		QDir::separator() + storeName + QStringLiteral(".json");
	if (QFileInfo(templateFileName).isReadable())
	{
		Configuration::JsonStore jsonStore(Configuration::Store::Scope::System, templateFileName);
		*this += UserConfiguration(&jsonStore);
	}
}



UserConfiguration::UserConfiguration(Configuration::Store* store) :
	Configuration::Object(store)
{
}
