// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostInfo>

#include "SessionFunctions.h"

namespace Veyon::Platform {

QString SessionFunctions::currentSessionHostName() const
{
	return QHostInfo::localHostName();
}

} // namespace Veyon::Platform
