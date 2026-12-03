// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h> // kVK_* key codes

#include <unistd.h>

#include "OsXKeyboardShortcutTrapper.h"


OsXKeyboardShortcutTrapper::OsXKeyboardShortcutTrapper( QObject* parent ) :
	KeyboardShortcutTrapper( parent )
{
}



OsXKeyboardShortcutTrapper::~OsXKeyboardShortcutTrapper()
{
	// stops the tap thread, so no more events are queued afterwards
	m_eventTap.stop();
}



void OsXKeyboardShortcutTrapper::setEnabled( bool on )
{
	if( on )
	{
		if( m_eventTap.isRunning() == false )
		{
			m_swallowedKeyCodes.clear();
			m_eventTap.start( CGEventMaskBit( kCGEventKeyDown ) | CGEventMaskBit( kCGEventKeyUp ),
							  [this]( CGEventType type, CGEventRef event ) { return handleEvent( type, event ); } );
		}
	}
	else
	{
		m_eventTap.stop();
	}
}



bool OsXKeyboardShortcutTrapper::isApplicationFrontmost()
{
	@autoreleasepool
	{
		return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == getpid();
	}
}



OsXKeyboardShortcutTrapper::Action OsXKeyboardShortcutTrapper::actionFor( int keyCode, QChar character,
																		   CGEventFlags flags )
{
	const auto ctrl = ( flags & kCGEventFlagMaskControl ) != 0;
	const auto alt = ( flags & kCGEventFlagMaskAlternate ) != 0;
	const auto cmd = ( flags & kCGEventFlagMaskCommand ) != 0;

	switch( keyCode )
	{
	case kVK_Tab:
		if( cmd )
		{
			return { true, AltTab };
		}
		return {};
	case kVK_Space:
		if( cmd && ctrl == false )
		{
			return { true, AltSpace };
		}
		return {};
	case kVK_Escape:
		if( cmd && alt )
		{
			return { true, AltEsc };
		}
		return {};
	case kVK_LeftArrow:
	case kVK_RightArrow:
	case kVK_UpArrow:
	case kVK_DownArrow:
		if( ctrl && cmd == false )
		{
			return { true, NoShortcut };
		}
		return {};
	default:
		break;
	}

	if( cmd && ( character == QLatin1Char( '`' ) || character == QLatin1Char( 'q' ) ||
				 character == QLatin1Char( 'h' ) ) )
	{
		return { true, NoShortcut };
	}

	return {};
}



bool OsXKeyboardShortcutTrapper::handleEvent( CGEventType type, CGEventRef event )
{
	const auto keyCode = static_cast<int>( CGEventGetIntegerValueField( event, kCGKeyboardEventKeycode ) );

	if( type == kCGEventKeyUp )
	{
		// swallow the release of a swallowed key press
		return m_swallowedKeyCodes.remove( keyCode );
	}

	if( m_requireFrontmost && isApplicationFrontmost() == false )
	{
		return false;
	}

	UniChar characters[4]{};
	UniCharCount length = 0;
	CGEventKeyboardGetUnicodeString( event, 4, &length, characters );
	const auto character = length > 0 ? QChar( characters[0] ).toLower() : QChar();

	const auto action = actionFor( keyCode, character, CGEventGetFlags( event ) );
	if( action.swallow == false )
	{
		return false;
	}

	m_swallowedKeyCodes.insert( keyCode );

	// auto-repeated presses are swallowed but reported only once
	if( action.shortcut != NoShortcut && CGEventGetIntegerValueField( event, kCGKeyboardEventAutorepeat ) == 0 )
	{
		QMetaObject::invokeMethod( this, [this, shortcut = action.shortcut]() { Q_EMIT shortcutTrapped( shortcut ); },
								   Qt::QueuedConnection );
	}

	return true;
}
