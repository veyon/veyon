// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>
#include <QStringList>

#include "Logger.h"

class QWidget;

#define OSX_CORE_NATIVE_EXPORT __attribute__((visibility("default")))

// Objective-C++ helpers (AppKit, IOKit, os_log, AppleEvents) used by OsXCoreFunctions
namespace OsXCoreNative {

enum class PowerAction {
	Restart,
	ShutDown,
	LogOut
};

enum class PowerMechanism {
	ShutdownTool,
	LoginWindowEvent
};

// unified logging
OSX_CORE_NATIVE_EXPORT void initLogging(const QString& appName);
OSX_CORE_NATIVE_EXPORT void writeLog(const QString& message, Logger::LogLevel logLevel);

// window management and presentation
OSX_CORE_NATIVE_EXPORT void raiseWindow(QWidget* widget, bool stayOnTop);
// hides Dock and menu bar and disables process switching, force quit and session termination while the
// application is active; idempotent, never throws, logs if AppKit did not apply the options
OSX_CORE_NATIVE_EXPORT bool setSystemUiState(bool enabled);
OSX_CORE_NATIVE_EXPORT quint64 currentPresentationOptions();
OSX_CORE_NATIVE_EXPORT bool setPresentationOptions(quint64 options); // exception-safe setter, false if not applied

// window server number (CGWindowID) and NSWindowCollectionBehavior of the top level window of widget, 0 if it
// has no native window yet; the setter is for tests (false if AppKit rejected the combination)
OSX_CORE_NATIVE_EXPORT qint64 windowNumber(QWidget* widget);
OSX_CORE_NATIVE_EXPORT quint64 windowCollectionBehavior(QWidget* widget);
OSX_CORE_NATIVE_EXPORT bool setWindowCollectionBehavior(QWidget* widget, quint64 behavior);

// power assertions preventing display sleep and screen saver
OSX_CORE_NATIVE_EXPORT bool preventDisplaySleep();
OSX_CORE_NATIVE_EXPORT void allowDisplaySleep();

OSX_CORE_NATIVE_EXPORT QString applicationName(qint64 processId);

// absolute path of the installed application bundle with the given name (e.g. "Calculator" or "Calculator.app")
// found in the standard application directories, empty if there is none
OSX_CORE_NATIVE_EXPORT QString applicationBundlePath(const QString& name);

// restart / shutdown: root uses shutdown(8), everybody else asks loginwindow via Apple event
OSX_CORE_NATIVE_EXPORT PowerMechanism powerMechanism(bool isRoot);
OSX_CORE_NATIVE_EXPORT QStringList shutdownToolArguments(PowerAction action);

// Automation (TCC) permission of this process for the loginwindow event of the given action, determined
// without ever prompting the user: noErr (0), errAEEventWouldRequireUserConsent (-1744),
// errAEEventNotPermitted (-1743) or procNotFound (-600)
OSX_CORE_NATIVE_EXPORT int loginWindowEventPermission(PowerAction action);

// true if loginWindowEventPermission() is noErr, otherwise logs an actionable error and returns false
OSX_CORE_NATIVE_EXPORT bool checkLoginWindowEventPermission(PowerAction action);

// sends kAERestart / kAEShutDown / kAEReallyLogOut ('rlgo', no confirmation dialog) to com.apple.loginwindow
// after checkLoginWindowEventPermission(); returns false if the grant is missing or sending fails.
// dryRun only builds and verifies the event without checking the permission and never sends it.
OSX_CORE_NATIVE_EXPORT bool sendLoginWindowEvent(PowerAction action, bool dryRun = false);

}
