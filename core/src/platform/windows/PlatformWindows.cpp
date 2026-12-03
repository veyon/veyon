// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QGuiApplication>
#include <QWindow>

#include "Platform.h"

namespace Veyon::Platform {

class PlatformPrivate
{
public:
	PlatformPrivate()
	{
		if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
		{
			// create invisible dummy window to make the Qt Windows platform plugin receive
			// WM_DISPLAYCHANGE events and update the screens returned by QGuiApplication::screens()
			// even if the current Veyon component such as the Veyon Server does not create a window
			dummyWindow = std::make_unique<QWindow>();
			dummyWindow->create();
		}
	}

	std::unique_ptr<QWindow> dummyWindow;
};



Platform::Platform() :
	d(std::make_unique<PlatformPrivate>())
{
}



Platform::~Platform() = default;

} // namespace Veyon::Platform
