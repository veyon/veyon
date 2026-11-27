/*
 * OsXInputDeviceFunctions.h - declaration of OsXInputDeviceFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#pragma once

#include "OsXEventTap.h"
#include "PlatformInputDeviceFunctions.h"

#include <sys/types.h>

// Locks the local input devices with an active CGEventTap (session level, head insert).
//
// While disabled, the tap swallows EVERY event it sees (keyboard, modifiers, mouse, scroll, tablet,
// system defined/media keys) except
//   - releases (key up, modifier release, mouse button up, tablet proximity leave), so that nothing
//     stays pressed after unlocking (Windows lets key-ups pass for the same reason), and
//   - events posted by the Veyon server process, i.e. the remote control input of the teacher which
//     macvnc (in veyon-server) injects with CGEventPost/CGPostMouseEvent while a screen lock or demo
//     is shown. Windows lets injected input pass for the same purpose; on X11 Linux blocks everything.
// The poster of an event is identified by kCGEventSourceUnixProcessID which the window server fills in
// with the real pid of the posting process (a poster cannot forge it, setting the field before posting
// has no effect). The pid is trusted only if the canonical path of its executable (proc_pidpath) equals
// the canonical VeyonCore::filesystem().serverFilePath(). Process names are never compared.
class OsXInputDeviceFunctions : public PlatformInputDeviceFunctions
{
public:
	OsXInputDeviceFunctions() = default;

	// for tests only: trust input posted by this executable instead of veyon-server
	explicit OsXInputDeviceFunctions(const QString& trustedInjectorPath) :
		m_trustedInjectorPath(trustedInjectorPath),
		m_trustedInjectorPathOverridden(true)
	{
	}

	void enableInputDevices() override;
	void disableInputDevices() override;
	KeyboardShortcutTrapper* createKeyboardShortcutTrapper(QObject* parent) override;

	bool inputDevicesDisabled() const
	{
		return m_eventTap.isRunning();
	}

	// pid which the window server reports for an active secure event input request, 0 if secure
	// event input is off, -1 if it is on but no pid is reported
	static pid_t secureEventInputProcess();

private:
	QString trustedInjectorPath() const;

	QString m_trustedInjectorPath;
	bool m_trustedInjectorPathOverridden{false};
	OsXEventTap m_eventTap;
};
