/*
mac_keys.m - Mac keyboard for playing: the fn (Globe) key as a key of its own, no Mac shortcuts while playing
Copyright (C) 2026

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

fn: SDL never reports it, so it comes here from AppKit (flagsChanged, key code 63) and goes to the
engine as K_FN ("FN"): bindable like any key (bind FN +duck: it is where Ctrl is on a Windows keyboard).

While playing (the game has the keyboard: no menu, console or chat, the window in front):
- Cmd + a key is the Mac's, like in other Mac games: Cmd+Tab, Cmd+Space, Cmd+H, Cmd+M... all work
  (Cmd+Q asks first in a game: the engine passes it to the menu's quit question);
- without Cmd the keys are the game's: the Mac's own shortcuts are off (Ctrl+Space switching the
  input language on crouch-jump, Ctrl+arrows, Mission Control...), accessibility ones always work;
- fn is taken off key presses (fn is a game key, often duck), so fn+F full screen, fn+E emoji...
  don't fire: the game gets the plain key;
- mac_fkeys 1: the top row is F1-F12 (Fn+F1 is not needed, F5 is not dictation): the Mac's
  "Use F1, F2, etc. keys as standard function keys" is turned on and put back as it was.
Everything is back as soon as the menu, console or chat opens or another app comes to the front.
*/
#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations" // IOHIDGet/SetParameter: still the way to set it

void Key_Event( int key, int down );
#define K_FN 179

typedef int (*pfnCGSConnection)( void );
typedef int (*pfnCGSSetGlobalHotKeyOperatingMode)( int connection, int mode );

static id s_monitor;
static int s_gameKeys = -1;
static int s_fnDown;
static int s_scrollPrecise;

// the last scroll came from a trackpad (smooth deltas), not a mouse wheel's notches
int Mac_ScrollIsPrecise( void );
int Mac_ScrollIsPrecise( void )
{
	return s_scrollPrecise;
}

// 0 = the Mac's shortcuts on, 2 = off except accessibility ones (VoiceOver, zoom...)
static void Mac_SetHotKeyMode( int mode )
{
	static pfnCGSConnection connection;
	static pfnCGSSetGlobalHotKeyOperatingMode setMode;
	static int tried;

	if( !tried )
	{
		tried = 1;
		connection = (pfnCGSConnection)dlsym( RTLD_DEFAULT, "CGSMainConnectionID" );
		if( !connection )
			connection = (pfnCGSConnection)dlsym( RTLD_DEFAULT, "_CGSDefaultConnection" );
		setMode = (pfnCGSSetGlobalHotKeyOperatingMode)dlsym( RTLD_DEFAULT, "CGSSetGlobalHotKeyOperatingMode" );
	}
	if( connection && setMode )
		setMode( connection(), mode );
}

// the Mac's F-key mode (kIOHIDFKeyModeKey: 0 = media keys, 1 = F1-F12), changed only while playing
static io_connect_t s_hid;
static int s_fkeyRestore = -1; // the player's own mode while ours is on

static int Mac_HID( void )
{
	if( s_hid )
		return 1;
	io_service_t svc = IOServiceGetMatchingService( MACH_PORT_NULL, /* the default port (kIOMainPortDefault: macOS 12+ only) */ IOServiceMatching( kIOHIDSystemClass ));
	if( !svc )
		return 0;
	kern_return_t kr = IOServiceOpen( svc, mach_task_self(), kIOHIDParamConnectType, &s_hid );
	IOObjectRelease( svc );
	if( kr != KERN_SUCCESS )
		s_hid = 0;
	return s_hid != 0;
}

/* the player's F-key mode, kept in a file while ours is on: a crash leaves the top row as F1-F12
   otherwise (brightness / volume keys gone until the next game), and the next start puts it back */
static const char *Mac_FKeyRestorePath( void )
{
	static char path[1024];
	const char *home = getenv( "HOME" );
	snprintf( path, sizeof( path ), "%s/Library/Application Support/Xash3D/fkey_restore.txt", home ? home : "." );
	return path;
}

static void Mac_FKeysRestoreAfterCrash( void )
{
	FILE *f = fopen( Mac_FKeyRestorePath( ), "r" );
	if( !f ) return;
	int old = -1;
	if( fscanf( f, "%d", &old ) != 1 ) old = -1;
	fclose( f );
	if( old >= 0 && Mac_HID( ))
	{
		UInt32 mode = (UInt32)old;
		IOHIDSetParameter( s_hid, CFSTR( kIOHIDFKeyModeKey ), &mode, sizeof( mode ));
	}
	unlink( Mac_FKeyRestorePath( ));
}

static void Mac_GameFKeys( int on )
{
	if( on && s_fkeyRestore < 0 )
	{
		UInt32 mode = 0;
		IOByteCount size = 0;
		if( !Mac_HID() || IOHIDGetParameter( s_hid, CFSTR( kIOHIDFKeyModeKey ), sizeof( mode ), &mode, &size ) != KERN_SUCCESS )
			return;
		s_fkeyRestore = (int)mode;
		if( mode != 1 )
		{
			FILE *f = fopen( Mac_FKeyRestorePath( ), "w" );
			if( f ) { fprintf( f, "%u\n", (unsigned)mode ); fclose( f ); }
			UInt32 fkeys = 1;
			IOHIDSetParameter( s_hid, CFSTR( kIOHIDFKeyModeKey ), &fkeys, sizeof( fkeys ));
		}
	}
	else if( !on && s_fkeyRestore >= 0 )
	{
		UInt32 mode = (UInt32)s_fkeyRestore;
		s_fkeyRestore = -1;
		if( mode != 1 && Mac_HID( ))
			IOHIDSetParameter( s_hid, CFSTR( kIOHIDFKeyModeKey ), &mode, sizeof( mode ));
		unlink( Mac_FKeyRestorePath( ));
	}
}

/* the Globe (fn) key's own action ("Press fn to: Change Input Source / Show Emoji"): macOS does it
   outside the game, so fn as duck switched the keyboard language. While playing it is "Do nothing"
   (AppleFnUsageType 0), and put back as it was; a file keeps the player's value in case the game
   crashes, and the next start puts it back */
static int s_fnUsageSaved; /* 1: ours is on */
static CFPropertyListRef s_fnUsageOld; /* NULL: the setting wasn't there */

static const char *Mac_FnRestorePath( void )
{
	static char path[1024];
	const char *home = getenv( "HOME" );
	snprintf( path, sizeof( path ), "%s/Library/Application Support/Xash3D/fn_key_restore.plist", home ? home : "." );
	return path;
}

static void Mac_FnSet( CFPropertyListRef value )
{
	CFPreferencesSetValue( CFSTR( "AppleFnUsageType" ), value, CFSTR( "com.apple.HIToolbox" ), kCFPreferencesCurrentUser, kCFPreferencesAnyHost );
	CFPreferencesSynchronize( CFSTR( "com.apple.HIToolbox" ), kCFPreferencesCurrentUser, kCFPreferencesAnyHost );
	[[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"com.apple.HIToolbox.AppleFnUsageTypeChanged" object:nil userInfo:nil deliverImmediately:YES];
}

static void Mac_GameFnKey( int on )
{
	if( on && !s_fnUsageSaved )
	{
		s_fnUsageOld = CFPreferencesCopyValue( CFSTR( "AppleFnUsageType" ), CFSTR( "com.apple.HIToolbox" ), kCFPreferencesCurrentUser, kCFPreferencesAnyHost );
		int old = -1;
		if( s_fnUsageOld && CFGetTypeID( s_fnUsageOld ) == CFNumberGetTypeID( ))
			CFNumberGetValue( (CFNumberRef)s_fnUsageOld, kCFNumberIntType, &old );
		if( old == 0 ) { if( s_fnUsageOld ) CFRelease( s_fnUsageOld ); s_fnUsageOld = NULL; return; } /* already "Do nothing" */
		FILE *f = fopen( Mac_FnRestorePath( ), "w" );
		if( f ) { fprintf( f, "%d\n", old ); fclose( f ); }
		int zero = 0;
		CFNumberRef z = CFNumberCreate( NULL, kCFNumberIntType, &zero );
		Mac_FnSet( z );
		CFRelease( z );
		s_fnUsageSaved = 1;
	}
	else if( !on && s_fnUsageSaved )
	{
		Mac_FnSet( s_fnUsageOld ); /* NULL removes it: back to the Mac's default */
		if( s_fnUsageOld ) CFRelease( s_fnUsageOld );
		s_fnUsageOld = NULL;
		s_fnUsageSaved = 0;
		unlink( Mac_FnRestorePath( ));
	}
}

/* the game crashed while playing last time: the player's own setting back */
static void Mac_FnRestoreAfterCrash( void )
{
	FILE *f = fopen( Mac_FnRestorePath( ), "r" );
	if( !f ) return;
	int old = -1;
	if( fscanf( f, "%d", &old ) != 1 ) old = -1;
	fclose( f );
	if( old < 0 ) Mac_FnSet( NULL );
	else
	{
		CFNumberRef n = CFNumberCreate( NULL, kCFNumberIntType, &old );
		Mac_FnSet( n );
		CFRelease( n );
	}
	unlink( Mac_FnRestorePath( ));
}

static void Mac_RestoreHotKeys( void )
{
	Mac_GameFnKey( 0 );
	if( s_gameKeys == 1 )
		Mac_SetHotKeyMode( 0 );
	Mac_GameFKeys( 0 );
}

static void Mac_InstallMonitor( void )
{
	NSEventMask mask = NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskFlagsChanged | NSEventMaskScrollWheel;

	s_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask handler:^NSEvent *( NSEvent *e )
	{
		if( e.type == NSEventTypeScrollWheel )
		{
			s_scrollPrecise = e.hasPreciseScrollingDeltas; // trackpad / Magic Mouse, not wheel notches
			return e;
		}
		if( e.type == NSEventTypeFlagsChanged )
		{
			// Cmd held while playing: the Mac's shortcuts work (Cmd+Tab, Cmd+Space)
			if(( e.keyCode == 55 || e.keyCode == 54 ) && s_gameKeys == 1 )
				Mac_SetHotKeyMode(( e.modifierFlags & NSEventModifierFlagCommand ) ? 0 : 2 );

			if( e.keyCode == 63 ) // kVK_Function
			{
				int down = ( e.modifierFlags & NSEventModifierFlagFunction ) != 0;
				if( down != s_fnDown )
				{
					s_fnDown = down;
					Key_Event( K_FN, down );
				}
			}
			return e;
		}

		if( s_gameKeys != 1 )
			return e;

		NSEventModifierFlags flags = e.modifierFlags;
		if( flags & NSEventModifierFlagCommand )
		{
			// Cmd + key: the Mac's (the app menu: Cmd+Q asks first, Cmd+H, Cmd+M...), not the game's
			// too (Cmd+Q also switched to the knife: Q is lastinv)
			if( e.type == NSEventTypeKeyDown )
				[[NSApp mainMenu] performKeyEquivalent:e];
			return nil;
		}
		NSEventModifierFlags keep = flags & ~NSEventModifierFlagFunction;
		if( keep == flags )
			return e;

		return [NSEvent keyEventWithType:e.type location:e.locationInWindow modifierFlags:keep
			timestamp:e.timestamp windowNumber:e.windowNumber context:nil characters:e.characters
			charactersIgnoringModifiers:e.charactersIgnoringModifiers isARepeat:e.isARepeat keyCode:e.keyCode];
	}];
	[s_monitor retain];
	Mac_FnRestoreAfterCrash( );
	Mac_FKeysRestoreAfterCrash( );
	atexit( Mac_RestoreHotKeys );
}

// every frame, after the window's events: does the game have the keyboard now?
void Mac_KeysFrame( int gameHasKeys, int fkeys );
void Mac_KeysFrame( int gameHasKeys, int fkeys )
{
	if( !s_monitor )
		Mac_InstallMonitor();

	gameHasKeys = gameHasKeys && [NSApp isActive];
	Mac_GameFKeys( gameHasKeys && fkeys );
	Mac_GameFnKey( gameHasKeys );
	if( gameHasKeys == s_gameKeys )
		return;

	s_gameKeys = gameHasKeys;
	Mac_SetHotKeyMode( gameHasKeys && !( [NSEvent modifierFlags] & NSEventModifierFlagCommand ) ? 2 : 0 );
	if( !gameHasKeys && s_fnDown )
	{
		// fn let go in another app: don't keep ducking
		s_fnDown = 0;
		Key_Event( K_FN, 0 );
	}
}

// Cmd really held now? (SDL's own Cmd state stays "down" after Cmd+Tab: the key was let go in the
// other app, SDL never saw it, and the game then dropped every key as a Mac shortcut)
int Mac_CmdHeld( void );
int Mac_CmdHeld( void )
{
	return ( [NSEvent modifierFlags] & NSEventModifierFlagCommand ) != 0;
}
