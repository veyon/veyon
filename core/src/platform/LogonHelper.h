// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "SecureBuffer.h"
#include "VeyonCore.h"

namespace Veyon::Platform {

// clazy:exclude=copyable-polymorphic

class VEYON_CORE_EXPORT LogonHelper : public QObject
{
	Q_OBJECT
public:
	using Password = Veyon::Crypto::SecureBuffer;

	LogonHelper(QObject* parent = nullptr);

	bool prepare(const QString& username, const Password& password);

private:
	void checkPendingLogonTasks();
};

} // namespace Veyon::Platform
