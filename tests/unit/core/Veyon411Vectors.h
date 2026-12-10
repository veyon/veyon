// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QFile>

// Test data produced with QCA 2.3.12 the way Veyon 4.11 calls it (CryptoCore, AuthKeysManager,
// authentication), see data/qca411/generate-vectors.cpp.txt; embedded by Veyon411Vectors.qrc
namespace Veyon411Vectors {

inline QByteArray read(const char* name)
{
	QFile file(QStringLiteral(":/qca411/") + QLatin1String(name));
	return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray{};
}

} // namespace Veyon411Vectors
