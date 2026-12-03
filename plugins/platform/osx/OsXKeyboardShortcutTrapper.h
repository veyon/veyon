/*
 * OsXKeyboardShortcutTrapper.h - KeyboardShortcutTrapper implementation based on a CGEventTap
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

#include <QChar>
#include <QSet>

#include "KeyboardShortcutTrapper.h"
#include "OsXEventTap.h"

// Traps the shortcuts which macOS itself (or AppKit's application menu of Veyon Master) would act on
// while a remote control view is active, so that they neither take effect locally nor get lost. Like
// on Windows only shortcuts the LOCAL system intercepts are trapped, everything else reaches Qt and is
// forwarded by VncView. Key presses are swallowed by an event tap on its own thread, shortcutTrapped()
// is emitted on the thread of the trapper object.
//
// What the remote computer receives: the modifier keys are not trapped, so VncView forwards them
// itself. Qt on macOS reports Cmd as Qt::Key_Control and Ctrl as Qt::Key_Meta, therefore Cmd is held
// remotely as Control_L, Ctrl as Super_L, Option as Alt_L and Shift as Shift_L. For an emitted
// Shortcut VncView::handleShortcut() sends only the bare key (press + release). The remote result thus
// is exactly what the user typed, translated like every other Cmd shortcut (Cmd+C -> Ctrl+C):
//
//   local shortcut (macOS action)            swallowed  emitted    remote key sequence
//   Cmd+Tab (application switcher)           yes        AltTab     Ctrl+Tab
//   Cmd+Shift+Tab (switcher backwards)       yes        AltTab     Ctrl+Shift+Tab
//   Cmd+Space (Spotlight)                    yes        AltSpace   Ctrl+Space
//   Cmd+Option+Space (Finder search)         yes        AltSpace   Ctrl+Alt+Space
//   Cmd+Option+Esc (Force Quit)              yes        AltEsc     Ctrl+Alt+Escape
//   Cmd+` (cycle windows of the app)         yes        -          nothing
//   Cmd+Q (quit Veyon Master), Cmd+Shift+Q   yes        -          nothing
//     (log out), Ctrl+Cmd+Q (lock screen)
//   Cmd+H, Cmd+Option+H (hide, hide others)  yes        -          nothing
//   Ctrl+Left/Right (switch Space),          yes        -          nothing
//     Ctrl+Up (Mission Control), Ctrl+Down (App Exposé)
//
// "nothing": no Shortcut value produces the typed combination (Ctrl+`, Ctrl+Q, Ctrl+H, Super+arrow)
// and sending another one would do something different remotely: AltF4 for Cmd+Q would arrive as
// Ctrl+F4 (close document/tab). These shortcuts are only kept from acting locally (Cmd+Q must not
// quit Veyon Master).
//
// Not trapped because macOS does not intercept them in Veyon Master, so Qt receives them and VncView
// forwards them itself: Option+Tab/Esc/Space/F4 (-> Alt+...), Ctrl+Esc (-> Super+Esc), Cmd+Esc, and
// Cmd+M (Qt's application menu has no Minimize item; it contains only Settings Cmd+,, Hide Cmd+H,
// Hide Others Cmd+Option+H and Quit Cmd+Q). SuperKeyDown/SuperKeyUp are never emitted: the Ctrl key is
// forwarded as Super_L by VncView already. AltF4 and CtrlEsc are never emitted either.
//
// Tab, Space, Esc and the arrow keys are matched by key code, `, Q and H by the character the event
// carries, so the letters are found on every keyboard layout (on AZERTY the Q key has the key code of
// ANSI A).
//
// Frontmost rule: shortcuts are trapped whenever a trapper is enabled AND this application is the
// frontmost one; this is application level, not per window. VncView enables its trapper only while
// it is not view-only, and VncViewWidget switches to view-only on focus out (also sent when the window
// is deactivated) and back on focus in, so in practice only the focused remote control view traps.
// Without the frontmost check Cmd+Q or Cmd+Space would stop working in all other applications as long
// as such a view is enabled.
//
// What an event tap can NOT see: the power button and Touch ID key (kernel/SEP), keys while secure
// event input is active (password fields, Terminal "Secure Keyboard Entry"). Whether the system acts on
// a hardware shortcut before session taps see it (e.g. Ctrl+Cmd+Q, Mission Control) can only be checked
// with a real keyboard: synthetic events of the tests prove swallowing at the tap, not the system side.
class OsXKeyboardShortcutTrapper : public KeyboardShortcutTrapper
{
	Q_OBJECT
public:
	struct Action
	{
		bool swallow{false};
		Shortcut shortcut{NoShortcut};
	};

	explicit OsXKeyboardShortcutTrapper(QObject* parent = nullptr);
	~OsXKeyboardShortcutTrapper() override;

	void setEnabled(bool on) override;

	bool isEnabled() const
	{
		return m_eventTap.isRunning();
	}

	// for tests: trap regardless of which application is frontmost
	void setRequireFrontmostApplication(bool require)
	{
		m_requireFrontmost = require;
	}

	static bool isApplicationFrontmost();

	// what to do with a key press of keyCode carrying character (lower case) with the given flags
	static Action actionFor(int keyCode, QChar character, CGEventFlags flags);

private:
	bool handleEvent(CGEventType type, CGEventRef event);

	OsXEventTap m_eventTap;
	bool m_requireFrontmost = true;
	// only accessed from the tap thread
	QSet<int> m_swallowedKeyCodes;
};
