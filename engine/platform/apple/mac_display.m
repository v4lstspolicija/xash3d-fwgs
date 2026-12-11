/*
mac_display.m - full screen at another resolution without taking the screen away from the Mac
Copyright (C) 2026

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

SDL changes the display mode for a full screen window by capturing every display
(CGCaptureAllDisplays): nothing else can come to the front, Cmd+Tab and the other Mac commands
showed nothing (the game at 2560x1600 on a MacBook). Here the mode is changed for this app only
(kCGConfigureForAppOnly: the Mac puts its own mode back when the game quits or crashes), without a
capture; the window then covers the screen like at the screen's own size. While another app is in
front the Mac's own mode is back.
*/
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

void Con_Reportf( const char *szFmt, ... );

static int s_switched; // the display runs at the game's mode now
static int s_wantW, s_wantH;
int Mac_IsOwnSize( int w, int h );

static CGDisplayModeRef Mac_FindMode( CGDirectDisplayID d, int w, int h )
{
	// the Retina "looks like" sizes too (1710x1112, 1280x832...: SDL lists them)
	const void *k[] = { kCGDisplayShowDuplicateLowResolutionModes };
	const void *v[] = { kCFBooleanTrue };
	CFDictionaryRef opts = CFDictionaryCreate( NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks );
	CFArrayRef modes = CGDisplayCopyAllDisplayModes( d, opts );
	CFRelease( opts );
	CGDisplayModeRef best = NULL;
	if( !modes ) return NULL;
	for( CFIndex i = 0; i < CFArrayGetCount( modes ); i++ )
	{
		CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex( modes, i );
		if( (int)CGDisplayModeGetWidth( m ) != w || (int)CGDisplayModeGetHeight( m ) != h || !CGDisplayModeIsUsableForDesktopGUI( m ))
			continue;
		// sharp (Retina: more pixels than points) before blurry, then the fastest refresh of that size
		if( !best )
		{
			best = m;
			continue;
		}
		size_t pm = CGDisplayModeGetPixelWidth( m ), pb = CGDisplayModeGetPixelWidth( best );
		if( pm > pb || ( pm == pb && CGDisplayModeGetRefreshRate( m ) > CGDisplayModeGetRefreshRate( best )))
			best = m;
	}
	if( best ) CGDisplayModeRetain( best );
	CFRelease( modes );
	return best;
}

// 1: the main display is at w x h now (or already was), the window then covers it as a desktop full screen
int Mac_SetDisplaySize( int w, int h );
int Mac_SetDisplaySize( int w, int h )
{
	CGDirectDisplayID d = CGMainDisplayID();
	CGDisplayModeRef cur = CGDisplayCopyDisplayMode( d );
	if( cur )
	{
		int same = (int)CGDisplayModeGetWidth( cur ) == w && (int)CGDisplayModeGetHeight( cur ) == h;
		CGDisplayModeRelease( cur );
		if( same ) { s_wantW = w; s_wantH = h; return 1; }
	}
	CGDisplayModeRef m = Mac_FindMode( d, w, h );
	if( !m ) return 0;
	Mac_IsOwnSize( 0, 0 ); // the Mac's own size, read while it is still on

	CGDisplayConfigRef cfg;
	int ok = 0;
	if( CGBeginDisplayConfiguration( &cfg ) == kCGErrorSuccess )
	{
		CGConfigureDisplayWithDisplayMode( cfg, d, m, NULL );
		ok = CGCompleteDisplayConfiguration( cfg, kCGConfigureForAppOnly ) == kCGErrorSuccess;
	}
	CGDisplayModeRelease( m );
	if( ok )
	{
		s_switched = 1;
		s_wantW = w; s_wantH = h;
	}
	Con_Reportf( "Mac display: %dx%d %s\n", w, h, ok ? "set (for the game only)" : "failed" );
	return ok;
}

// w x h is the Mac's own screen size (the mode the user set in System Settings, not the game's); the
// height may be a bit less: under a MacBook's notch full screen is 1470x923, not 956
static int s_ownW, s_ownH;
int Mac_IsOwnSize( int w, int h )
{
	if( !s_switched || !s_ownW )
	{
		CGDisplayModeRef cur = CGDisplayCopyDisplayMode( CGMainDisplayID());
		if( cur && !s_switched )
		{
			s_ownW = (int)CGDisplayModeGetWidth( cur );
			s_ownH = (int)CGDisplayModeGetHeight( cur );
		}
		if( cur ) CGDisplayModeRelease( cur );
	}
	return w == s_ownW && h <= s_ownH && h >= s_ownH - 64;
}

// the game's own display mode is on (not the Mac's)
int Mac_DisplaySwitched( void );
int Mac_DisplaySwitched( void )
{
	return s_switched;
}

// another app in front of a game at its own display mode: the game hides (like Cmd+H) while the Mac's mode
// is back. Not minimized: Cmd+Tab doesn't bring a minimized window back (only the Dock does), a hidden app
// comes back with it
void Mac_HideGame( void );
void Mac_HideGame( void )
{
	[NSApp hide:nil];
}

// the Mac's own mode again: another app is in front, or the game goes to a window / the screen's size
void Mac_RestoreDisplay( void );
void Mac_RestoreDisplay( void )
{
	if( !s_switched )
		return;
	s_switched = 0;
	CGRestorePermanentDisplayConfiguration();
	Con_Reportf( "Mac display: back to the Mac's own mode\n" );
}

// the game was at its own display mode and the Mac's came back (another app was in front): set it again
int Mac_NeedsDisplayAgain( void );
int Mac_NeedsDisplayAgain( void )
{
	return !s_switched && s_wantW && !Mac_IsOwnSize( s_wantW, s_wantH );
}

/*
Black bars (4:3 like 1024x768 on a wide Mac screen, which has no such display mode): the game's window
covers the middle of the screen in the picked shape (under a MacBook's notch), a black window covers the
rest, the menu bar and Dock are hidden while the game is in front, and the picture is drawn at the
picked size (the OpenGL surface is that size, the Mac scales it to the window, kCGLCPSurfaceBackingSize).
Another app simply comes in front of both windows.
*/
#import <OpenGL/OpenGL.h>
#include <dlfcn.h>

// OpenGL is loaded by SDL when the game starts drawing, not linked: its functions are looked up then
static CGLContextObj (*pCGLGetCurrentContext)( void );
static CGLError (*pCGLSetParameter)( CGLContextObj, CGLContextParameter, const GLint * );
static CGLError (*pCGLEnable)( CGLContextObj, CGLContextEnable );
static CGLError (*pCGLDisable)( CGLContextObj, CGLContextEnable );

static int Mac_CGL( void )
{
	if( !pCGLGetCurrentContext )
	{
		pCGLGetCurrentContext = dlsym( RTLD_DEFAULT, "CGLGetCurrentContext" );
		pCGLSetParameter = dlsym( RTLD_DEFAULT, "CGLSetParameter" );
		pCGLEnable = dlsym( RTLD_DEFAULT, "CGLEnable" );
		pCGLDisable = dlsym( RTLD_DEFAULT, "CGLDisable" );
	}
	return pCGLGetCurrentContext && pCGLSetParameter && pCGLEnable && pCGLDisable;
}

static NSWindow *s_backdrop;
static NSWindow *s_lbWindow;
static NSRect s_lbFrame;
static int s_lbW, s_lbH; // 0: no black bars
static int s_lbNeedSurface; // the OpenGL surface size waits for the context (at the start the window comes first)

// the picture is drawn at the screen's full sharpness inside the 4:3 (or other) area: drawn at the
// picked pixels (1024x768) and stretched 2.4 times by the Mac, text was blurry. The picked size gives the
// shape; the drawing size follows the window once OpenGL is up
static int Mac_LetterboxSurface( void )
{
	CGLContextObj ctx = Mac_CGL() ? pCGLGetCurrentContext() : NULL;
	if( !ctx )
		return 0;
	pCGLDisable( ctx, kCGLCESurfaceBackingSize );
	s_lbNeedSurface = 0;
	return 1;
}

static NSRect Mac_LetterboxRect( NSWindow *win, int w, int h )
{
	NSScreen *scr = win.screen ? win.screen : [NSScreen mainScreen];
	NSRect area = scr.frame;
	if( @available( macOS 12.0, * ))
		area.size.height -= scr.safeAreaInsets.top; // below the notch
	CGFloat a = (CGFloat)w / h;
	CGFloat cw = area.size.width, ch = cw / a;
	if( ch > area.size.height )
	{
		ch = area.size.height;
		cw = ch * a;
	}
	cw = floor( cw );
	ch = floor( ch );
	return NSMakeRect( area.origin.x + floor(( area.size.width - cw ) / 2 ), area.origin.y + floor(( area.size.height - ch ) / 2 ), cw, ch );
}

// 1: the game is drawn at w x h in the middle of the screen with black bars around it
int Mac_Letterbox( void *nswindow, int w, int h );
int Mac_Letterbox( void *nswindow, int w, int h )
{
	NSWindow *win = (NSWindow *)nswindow;
	if( !win || w <= 0 || h <= 0 )
		return 0;

	NSScreen *scr = win.screen ? win.screen : [NSScreen mainScreen];
	if( !s_backdrop )
	{
		s_backdrop = [[NSWindow alloc] initWithContentRect:scr.frame styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
		s_backdrop.backgroundColor = [NSColor blackColor];
		s_backdrop.releasedWhenClosed = NO;
		s_backdrop.hasShadow = NO;
		s_backdrop.opaque = YES;
	}
	[s_backdrop setFrame:scr.frame display:YES];

	[NSApp setPresentationOptions:NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar];
	s_lbWindow = win;
	s_lbFrame = Mac_LetterboxRect( win, w, h );
	[win setFrame:s_lbFrame display:YES];
	[s_backdrop orderWindow:NSWindowBelow relativeTo:win.windowNumber];
	[win makeKeyAndOrderFront:nil];

	s_lbW = w;
	s_lbH = h;
	s_lbNeedSurface = 1;
	Mac_LetterboxSurface(); // now, or on a later frame once OpenGL is up
	Con_Reportf( "Mac display: %dx%d with black bars (window %.0fx%.0f)\n", w, h, s_lbFrame.size.width, s_lbFrame.size.height );
	return 1;
}

// the picked size while there are black bars (the picture is drawn at it)
int Mac_LetterboxSize( int *w, int *h );
int Mac_LetterboxSize( int *w, int *h )
{
	if( !s_lbW )
		return 0;
	*w = s_lbW;
	*h = s_lbH;
	return 1;
}

void Mac_LetterboxOff( void );
void Mac_LetterboxOff( void )
{
	if( !s_lbW )
		return;
	s_lbW = s_lbH = 0;
	s_lbWindow = nil;
	CGLContextObj ctx = Mac_CGL() ? pCGLGetCurrentContext() : NULL;
	if( ctx )
		pCGLDisable( ctx, kCGLCESurfaceBackingSize );
	[s_backdrop orderOut:nil];
	[NSApp setPresentationOptions:NSApplicationPresentationDefault];
	Con_Reportf( "Mac display: black bars off\n" );
}

// every frame: SDL may still move the window after leaving full screen (its animation ends later), so
// it goes back to its place; the black window stays right under it
// returns 1 when the drawing size has just been set (the engine then takes the new sizes)
int Mac_LetterboxFrame( void );
int Mac_LetterboxFrame( void )
{
	if( !s_lbW || !s_lbWindow )
		return 0;
	int changed = s_lbNeedSurface && Mac_LetterboxSurface();
	if( !NSEqualRects( s_lbWindow.frame, s_lbFrame ))
		[s_lbWindow setFrame:s_lbFrame display:YES];
	if( [NSApp isActive] && s_backdrop.isVisible == NO )
		[s_backdrop orderWindow:NSWindowBelow relativeTo:s_lbWindow.windowNumber];
	return changed;
}
