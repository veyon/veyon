// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "ObjectDirectory.h"

class BuiltinDirectoryConfiguration;

class BuiltinDirectory : public ObjectDirectory
{
	Q_OBJECT
public:
	BuiltinDirectory(BuiltinDirectoryConfiguration& configuration, QObject* parent);

	void update() override;

private:
	void updateLocation(const DirectoryObject& locationObject, const QJsonArray& directoryObjects);

	BuiltinDirectoryConfiguration& m_configuration;
};
