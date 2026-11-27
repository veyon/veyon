// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VeyonCore.h"

class VeyonConfiguration;

// clazy:excludeall=ctor-missing-parent-argument

class VEYON_CORE_EXPORT ConfigurationManager : public QObject
{
	Q_OBJECT
public:
	explicit ConfigurationManager(QObject* parent = nullptr);

	bool clearConfiguration();
	bool applyConfiguration();
	bool saveConfiguration();

	const QString& errorString() const
	{
		return m_errorString;
	}

private:
	VeyonConfiguration& m_configuration;
	QString m_errorString;
#ifdef Q_OS_MACOS
	// set by saveConfiguration() if the configuration has been saved and applied by the elevated command line tool
	bool m_appliedByElevatedSave{false};
#endif
};
