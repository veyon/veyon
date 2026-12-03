// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDebug>
#include <QFileInfo>
#include <QGuiApplication>
#include <QWidget>

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <libproc.h>
#include <os/log.h>

#include "MacOSCoreNative.h"

namespace MacOSCoreNative
{

namespace {

constexpr const char* LogSubsystem = "io.veyon";

os_log_t g_log = nullptr;

IOPMAssertionID g_displayAssertion = kIOPMNullAssertionID;

bool g_systemUiLocked = false;
NSApplicationPresentationOptions g_savedPresentationOptions = NSApplicationPresentationDefault;

constexpr NSApplicationPresentationOptions LockedPresentationOptions =
		NSApplicationPresentationHideDock |
		NSApplicationPresentationHideMenuBar |
		NSApplicationPresentationDisableProcessSwitching |
		NSApplicationPresentationDisableForceQuit |
		NSApplicationPresentationDisableSessionTermination |
		NSApplicationPresentationDisableHideApplication;

// set by AppKit itself while a window of the application is in a full-screen space (Qt's showFullScreen()):
// they must never be passed to the setter - doing so is ignored at best, and afterwards the setter was observed
// to ignore every further change of this process (probe: 1024 -> readback unchanged, later sets ignored)
constexpr NSApplicationPresentationOptions SystemManagedPresentationOptions =
		NSApplicationPresentationFullScreen |
		NSApplicationPresentationAutoHideToolbar;

// options which must not be combined with LockedPresentationOptions: HideDock excludes AutoHideDock and
// HideMenuBar excludes AutoHideMenuBar (NSApplication raises NSInvalidArgumentException "Both
// NSApplicationPresentationHideMenuBar and NSApplicationPresentationAutoHideMenuBar were specified")
constexpr NSApplicationPresentationOptions ConflictingPresentationOptions =
		NSApplicationPresentationAutoHideDock |
		NSApplicationPresentationAutoHideMenuBar |
		SystemManagedPresentationOptions;

bool applyPresentationOptions(NSApplicationPresentationOptions options)
{
	@try
	{
		NSApp.presentationOptions = options;
	}
	@catch (NSException* exception)
	{
		qCritical().nospace() << "MacOSCoreNative: presentation options " << quint64(options) << " rejected: "
							  << QString::fromNSString(exception.reason);
		return false;
	}

	// AppKit ignores changes e.g. while a window is in a full-screen space or the application is not active
	const auto effective = NSApp.presentationOptions;
	if ((effective & ~SystemManagedPresentationOptions) != (options & ~SystemManagedPresentationOptions))
	{
		qWarning().nospace() << "MacOSCoreNative: presentation options " << quint64(options)
							 << " not applied, effective options " << quint64(effective);
		return false;
	}

	return true;
}

constexpr char LoginWindowBundleId[] = "com.apple.loginwindow";

OSType appleEventId(PowerAction action)
{
	switch (action)
	{
	case PowerAction::Restart: return OSType(kAERestart);
	case PowerAction::ShutDown: return OSType(kAEShutDown);
	case PowerAction::LogOut: return OSType(kAEReallyLogOut);
	}
	return 0;
}

const char* actionName(PowerAction action)
{
	switch (action)
	{
	case PowerAction::Restart: return "restart";
	case PowerAction::ShutDown: return "shutdown";
	case PowerAction::LogOut: return "logout";
	}
	return "unknown";
}

bool createLoginWindowTarget(AEDesc* target)
{
	return AECreateDesc(typeApplicationBundleID, LoginWindowBundleId, sizeof(LoginWindowBundleId) - 1, target) == noErr;
}

}



void initLogging(const QString& appName)
{
	// category = application name so that "log show --predicate 'subsystem == "io.veyon"'" can be narrowed down
	g_log = os_log_create(LogSubsystem, appName.toUtf8().constData());
}



void writeLog(const QString& message, Logger::LogLevel logLevel)
{
	if (g_log == nullptr)
	{
		g_log = os_log_create(LogSubsystem, "Veyon");
	}

	os_log_type_t type = OS_LOG_TYPE_DEFAULT;

	switch (logLevel)
	{
	case Logger::LogLevel::Critical: type = OS_LOG_TYPE_FAULT; break;
	case Logger::LogLevel::Error: type = OS_LOG_TYPE_ERROR; break;
	case Logger::LogLevel::Warning: type = OS_LOG_TYPE_DEFAULT; break; // os_log has no warning type
	case Logger::LogLevel::Info: type = OS_LOG_TYPE_INFO; break;
	case Logger::LogLevel::Debug: type = OS_LOG_TYPE_DEBUG; break;
	default: break;
	}

	// the message is dynamic text which has to be marked public, otherwise it is shown as <private>
	os_log_with_type(g_log, type, "%{public}s", message.toUtf8().constData());
}



NSWindow* nativeWindow(QWidget* widget);



void raiseWindow(QWidget* widget, bool stayOnTop)
{
	if (widget == nullptr)
	{
		return;
	}

	widget->activateWindow();
	widget->raise();

	if (widget->window()->isVisible() == false)
	{
		return;
	}

	NSWindow* window = nativeWindow(widget);
	if (window == nil)
	{
		return;
	}

	// AppKit raises NSInternalInconsistencyException for invalid combinations (e.g. CanJoinAllSpaces together
	// with MoveToActiveSpace, which Qt sets for dialogs/message boxes) - a helper must never take the process down
	@try
	{
		if (stayOnTop)
		{
			// above Dock (20) and menu bar (24) but below screen saver and system alerts
			window.level = NSStatusWindowLevel;

			// NSWindow.h: CanJoinAllSpaces excludes MoveToActiveSpace and at most one of FullScreenPrimary/
			// Auxiliary/None may be set; a full-screen capable window (LockWidget) keeps FullScreenPrimary
			auto behavior = (window.collectionBehavior & ~NSWindowCollectionBehaviorMoveToActiveSpace) |
							NSWindowCollectionBehaviorCanJoinAllSpaces;
			if ((behavior & (NSWindowCollectionBehaviorFullScreenPrimary | NSWindowCollectionBehaviorFullScreenNone)) == 0)
			{
				behavior |= NSWindowCollectionBehaviorFullScreenAuxiliary;
			}
			window.collectionBehavior = behavior;
		}

		// -[NSApplication activate] (macOS 14) is a cooperative request which the system may ignore as long as the
		// active application has not yielded the activation (NSApplication.h), so keep using the request which
		// activates regardless of other applications - like Qt does in QCocoaWindow::raise()
		[NSApp activateIgnoringOtherApps:YES];
		[window makeKeyAndOrderFront:nil];
		[window orderFrontRegardless];
	}
	@catch (NSException* exception)
	{
		qCritical().nospace() << "MacOSCoreNative: raising window failed: " << QString::fromNSString(exception.reason)
							  << " (collection behavior " << quint64(window.collectionBehavior) << ")";
	}
}



NSWindow* nativeWindow(QWidget* widget)
{
	// winId() is an NSView only with the cocoa platform (not e.g. with QT_QPA_PLATFORM=offscreen in tests)
	if (widget == nullptr || widget->window()->testAttribute(Qt::WA_WState_Created) == false ||
		QGuiApplication::platformName() != QLatin1String("cocoa"))
	{
		return nil;
	}
	NSView* view = (__bridge NSView*) reinterpret_cast<void*>(widget->window()->winId());
	return view.window;
}



qint64 windowNumber(QWidget* widget)
{
	const auto window = nativeWindow(widget);
	return window ? qint64(window.windowNumber) : 0;
}



quint64 windowCollectionBehavior(QWidget* widget)
{
	const auto window = nativeWindow(widget);
	return window ? quint64(window.collectionBehavior) : 0;
}



bool setWindowCollectionBehavior(QWidget* widget, quint64 behavior)
{
	const auto window = nativeWindow(widget);
	if (window == nil)
	{
		return false;
	}
	@try
	{
		window.collectionBehavior = NSWindowCollectionBehavior(behavior);
	}
	@catch (NSException*)
	{
		return false;
	}
	return true;
}



bool setSystemUiState(bool enabled)
{
	if (NSApp == nil)
	{
		return false;
	}

	// Idempotent: the only caller (LockWidget) disables once in its constructor - before showFullScreen() and
	// raiseWindow() - and enables once in its destructor. Repeated calls never overwrite the saved state.
	if (enabled)
	{
		if (g_systemUiLocked == false)
		{
			return true;
		}
		g_systemUiLocked = false;

		// the auto-hide options of a full-screen window are part of the full-screen state managed by AppKit
		auto restore = g_savedPresentationOptions & ~SystemManagedPresentationOptions;
		if (g_savedPresentationOptions & NSApplicationPresentationFullScreen)
		{
			restore &= ~(NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar);
		}
		applyPresentationOptions(restore);
		return true;
	}

	if (g_systemUiLocked == false)
	{
		g_savedPresentationOptions = NSApp.presentationOptions;
		g_systemUiLocked = true;
	}

	// re-applied on every call so that a lock right after an unlock (or after AppKit dropped the options)
	// takes effect again
	applyPresentationOptions((g_savedPresentationOptions & ~ConflictingPresentationOptions) | LockedPresentationOptions);

	return true;
}



bool setPresentationOptions(quint64 options)
{
	return NSApp != nil && applyPresentationOptions(NSApplicationPresentationOptions(options));
}



quint64 currentPresentationOptions()
{
	return NSApp ? quint64(NSApp.presentationOptions) : 0;
}



bool preventDisplaySleep()
{
	if (g_displayAssertion != kIOPMNullAssertionID)
	{
		return true;
	}

	return IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep,
									   kIOPMAssertionLevelOn,
									   CFSTR("Veyon: screen saver and display sleep disabled"),
									   &g_displayAssertion) == kIOReturnSuccess;
}



void allowDisplaySleep()
{
	if (g_displayAssertion != kIOPMNullAssertionID)
	{
		IOPMAssertionRelease(g_displayAssertion);
		g_displayAssertion = kIOPMNullAssertionID;
	}
}



QString applicationName(qint64 processId)
{
	if (processId <= 0 || processId > INT32_MAX)
	{
		return {};
	}

	// user visible name (e.g. "Pages") for GUI applications; the pool releases the NSRunningApplication
	// right away also on threads without an autorelease pool of their own
	@autoreleasepool
	{
		NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid_t(processId)];
		if (app != nil && app.localizedName != nil)
		{
			return QString::fromNSString(app.localizedName);
		}
	}

	// other processes (command line tools, daemons): executable name
	char pathBuffer[PROC_PIDPATHINFO_MAXSIZE]{};
	if (proc_pidpath(int(processId), pathBuffer, sizeof(pathBuffer)) <= 0)
	{
		return {};
	}

	return QFileInfo(QFile::decodeName(pathBuffer)).fileName();
}



QString applicationBundlePath(const QString& name)
{
	if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.startsWith(QLatin1Char('.')))
	{
		return {};
	}

	const auto bundleName = name.endsWith(QLatin1String(".app"), Qt::CaseInsensitive) ? name : name + QStringLiteral(".app");

	@autoreleasepool
	{
		// fixed order: local (/Applications), system (incl. the cryptexes holding e.g. Safari), network and the
		// user's own ~/Applications last so that a user-installed bundle cannot shadow a system application
		for (const auto domain : { NSLocalDomainMask, NSSystemDomainMask, NSNetworkDomainMask, NSUserDomainMask })
		{
			for (NSString* directory in NSSearchPathForDirectoriesInDomains(NSAllApplicationsDirectory, domain, YES))
			{
				const auto path = QString::fromNSString(directory) + QLatin1Char('/') + bundleName;
				if (QFileInfo(path).isDir())
				{
					return path;
				}
			}
		}
	}

	return {};
}



PowerMechanism powerMechanism(bool isRoot)
{
	return isRoot ? PowerMechanism::ShutdownTool : PowerMechanism::LoginWindowEvent;
}



QStringList shutdownToolArguments(PowerAction action)
{
	return { action == PowerAction::Restart ? QStringLiteral("-r") : QStringLiteral("-h"), QStringLiteral("now") };
}



int loginWindowEventPermission(PowerAction action)
{
	AEDesc target{};
	if (createLoginWindowTarget(&target) == false)
	{
		return paramErr;
	}

	// askUserIfNeeded = false: never show a consent dialog (would block a server without anyone at the keyboard)
	const auto status = AEDeterminePermissionToAutomateTarget(&target, kCoreEventClass, appleEventId(action), false);
	AEDisposeDesc(&target);

	return int(status);
}



bool checkLoginWindowEventPermission(PowerAction action)
{
	const auto permission = loginWindowEventPermission(action);
	if (permission == errAEEventWouldRequireUserConsent || permission == errAEEventNotPermitted)
	{
		qCritical().nospace() << "MacOSCoreNative: cannot request " << actionName(action) << " (error " << permission
							  << "): this program needs Automation permission for loginwindow - grant it via a "
								 "PPPC configuration profile (AppleEvents, receiver com.apple.loginwindow) or in "
								 "System Settings > Privacy & Security > Automation";
		return false;
	}
	if (permission != noErr)
	{
		qCritical().nospace() << "MacOSCoreNative: cannot request " << actionName(action)
							  << ", Automation permission check for loginwindow failed with error " << permission;
		return false;
	}

	return true;
}



bool sendLoginWindowEvent(PowerAction action, bool dryRun)
{
	// a dry run only verifies the event construction, the permission is tested separately
	if (dryRun == false && checkLoginWindowEventPermission(action) == false)
	{
		return false;
	}

	AEDesc target{};
	if (createLoginWindowTarget(&target) == false)
	{
		return false;
	}

	AppleEvent event{};
	const auto createResult = AECreateAppleEvent(kCoreEventClass, appleEventId(action), &target,
												 kAutoGenerateReturnID, kAnyTransactionID, &event);
	AEDisposeDesc(&target);
	if (createResult != noErr)
	{
		return false;
	}

	bool ok = true;

	if (dryRun)
	{
		// verify what would be sent
		DescType type = 0;
		OSType eventClass = 0;
		OSType eventId = 0;
		ok = AEGetAttributePtr(&event, keyEventClassAttr, typeType, &type, &eventClass, sizeof(eventClass), nullptr) == noErr &&
			 AEGetAttributePtr(&event, keyEventIDAttr, typeType, &type, &eventId, sizeof(eventId), nullptr) == noErr &&
			 eventClass == kCoreEventClass && eventId == appleEventId(action);
	}
	else
	{
		const auto sendResult = AESendMessage(&event, nullptr, kAENoReply | kAENeverInteract, kAEDefaultTimeout);
		if (sendResult != noErr)
		{
			qCritical().nospace() << "MacOSCoreNative: sending " << actionName(action)
								  << " event to loginwindow failed with error " << int(sendResult);
		}
		ok = sendResult == noErr;
	}

	AEDisposeDesc(&event);

	return ok;
}

}
