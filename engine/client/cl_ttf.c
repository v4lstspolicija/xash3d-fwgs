/*
cl_ttf.c -- the game's HUD text (chat, kill notices, names...) in a TrueType font

The Windows game draws pfnDrawConsoleString text with VGUI2's "EngineFont"
(valve/resource/TrackerScheme.res): Verdana, weight 600 (bold), with a drop
shadow, 13..70 px tall by screen height. The bitmap console font stretched up
looked rough, more so on a Retina screen, and had only 256 characters.

Glyphs are drawn from the font files at the real pixel size (Retina included)
the first time they are needed, into 1024x1024 texture pages. Any Unicode
character is shown: what Verdana lacks comes from Arial Unicode and the CJK
system fonts.

hud_ttf 0 goes back to the console font; hud_ttf_size scales the text
(1 = the Windows size).

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/

#include "common.h"
#include "client.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cl_ttf.h"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../3rdparty/mainui/font/stb_truetype.h"

CVAR_DEFINE_AUTO( hud_ttf, "1", FCVAR_ARCHIVE, "HUD text (chat, kill notices, names) in Verdana Bold like the Windows game; 0 = console font" );
CVAR_DEFINE_AUTO( hud_ttf_size, "1", FCVAR_ARCHIVE, "size of the HUD text, 1 = the Windows size (0.75 to 2)" );

#define TTF_PAGE      1024
#define TTF_PAGES     4
#define TTF_GLYPHS    4096 // hash slots (power of two)

typedef struct
{
	int  code;     // unicode code point, 0 = free slot
	int  px;       // pixel height it was drawn at
	short page;    // -1: nothing to draw (space), but advance is valid
	short x, y, w, h;
	short xoff, yoff;
	float advance; // pixels
	int   face;    // which font it came from (kerning only within one)
} ttf_glyph_t;

typedef struct
{
	byte    *data;
	stbtt_fontinfo info;
	qboolean ok;
} ttf_face_t;

static const char *ttf_files[] =
{
	"/System/Library/Fonts/Supplemental/Verdana Bold.ttf", // EngineFont
	"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", // Cyrillic, Greek, Arabic, most of CJK...
	"/System/Library/Fonts/Hiragino Sans GB.ttc",           // Chinese, Japanese
	"/System/Library/Fonts/AppleSDGothicNeo.ttc",           // Korean
};

static struct
{
	qboolean     tried;
	ttf_face_t   faces[ARRAYSIZE( ttf_files )];
	int          numFaces;
	ttf_glyph_t  glyphs[TTF_GLYPHS];
	int          used;
	byte        *pixels[TTF_PAGES]; // RGBA
	int          tex[TTF_PAGES];
	qboolean     dirty[TTF_PAGES];
	int          pages;
	int          penX, penY, rowH; // shelf packing in the last page
} ttf;

static byte *TTF_ReadFile( const char *path, size_t *len )
{
	FILE *f = fopen( path, "rb" );
	byte *buf;
	long n;

	if( !f )
		return NULL;
	fseek( f, 0, SEEK_END );
	n = ftell( f );
	fseek( f, 0, SEEK_SET );
	if( n <= 0 || n > 64 * 1024 * 1024 )
	{
		fclose( f );
		return NULL;
	}
	buf = malloc( n );
	if( buf && fread( buf, 1, n, f ) != (size_t)n )
	{
		free( buf );
		buf = NULL;
	}
	fclose( f );
	*len = n;
	return buf;
}

static void TTF_Load( void )
{
	ttf.tried = true;
	for( int i = 0; i < ARRAYSIZE( ttf_files ); i++ )
	{
		size_t len = 0;
		ttf_face_t *face = &ttf.faces[ttf.numFaces];

		face->data = TTF_ReadFile( ttf_files[i], &len );
		if( !face->data )
		{
			if( i == 0 )
				return; // no Verdana Bold: keep the console font
			continue;
		}
		if( !stbtt_InitFont( &face->info, face->data, stbtt_GetFontOffsetForIndex( face->data, 0 )))
		{
			free( face->data );
			face->data = NULL;
			if( i == 0 )
				return;
			continue;
		}
		face->ok = true;
		ttf.numFaces++;
	}
	if( ttf.numFaces )
		Con_Reportf( "HUD text: %s (+%d fallback fonts)\n", ttf_files[0], ttf.numFaces - 1 );
}

static void TTF_Reset( void )
{
	memset( ttf.glyphs, 0, sizeof( ttf.glyphs ));
	ttf.used = 0;
	for( int i = 0; i < ttf.pages; i++ )
	{
		memset( ttf.pixels[i], 0, TTF_PAGE * TTF_PAGE * 4 );
		ttf.dirty[i] = true;
	}
	ttf.pages = ttf.pixels[0] ? 1 : 0;
	ttf.penX = ttf.penY = ttf.rowH = 0;
}

// a place for a w x h glyph, in a new page when the last one is full
static qboolean TTF_Alloc( int w, int h, int *page, int *x, int *y )
{
	if( w > TTF_PAGE - 2 || h > TTF_PAGE - 2 )
		return false;
	if( !ttf.pages || ttf.penX + w + 1 > TTF_PAGE )
	{
		ttf.penX = 0;
		ttf.penY += ttf.rowH + 1;
		ttf.rowH = 0;
	}
	if( !ttf.pages || ttf.penY + h + 1 > TTF_PAGE )
	{
		if( ttf.pages >= TTF_PAGES )
			return false;
		if( !ttf.pixels[ttf.pages] )
			ttf.pixels[ttf.pages] = calloc( 1, TTF_PAGE * TTF_PAGE * 4 );
		if( !ttf.pixels[ttf.pages] )
			return false;
		ttf.dirty[ttf.pages] = true;
		ttf.pages++;
		ttf.penX = ttf.penY = ttf.rowH = 0;
	}
	*page = ttf.pages - 1;
	*x = ttf.penX + 1;
	*y = ttf.penY + 1;
	ttf.penX += w + 1;
	ttf.rowH = Q_max( ttf.rowH, h );
	return true;
}

static float TTF_Scale( int face, int px )
{
	return stbtt_ScaleForPixelHeight( &ttf.faces[face].info, px );
}

static ttf_glyph_t *TTF_Glyph( int code, int px )
{
	uint h = ((uint)code * 2654435761u ) ^ ((uint)px * 40503u );
	ttf_glyph_t *g = NULL;
	int face = 0, index = 0;

	for( int i = 0; i < TTF_GLYPHS; i++ )
	{
		ttf_glyph_t *slot = &ttf.glyphs[( h + i ) & ( TTF_GLYPHS - 1 )];
		if( slot->code == code && slot->px == px )
			return slot;
		if( !slot->code )
		{
			g = slot;
			break;
		}
	}

	// the cache or the pages are full: start over (a resolution change, many languages)
	if( !g || ttf.used > TTF_GLYPHS * 3 / 4 )
	{
		TTF_Reset();
		return TTF_Glyph( code, px );
	}

	// the first font that has this character
	for( face = 0; face < ttf.numFaces; face++ )
	{
		index = stbtt_FindGlyphIndex( &ttf.faces[face].info, code );
		if( index )
			break;
	}
	if( face == ttf.numFaces )
	{
		// no font has it (emoji, flags like the "🇺🇦" in server names): nothing, not "?"
		g->code = code;
		g->px = px;
		g->face = 0;
		g->advance = 0.0f;
		g->page = -1;
		g->w = g->h = g->xoff = g->yoff = 0;
		ttf.used++;
		return g;
	}

	{
		const stbtt_fontinfo *info = &ttf.faces[face].info;
		float scale = TTF_Scale( face, px );
		int adv, lsb, x0, y0, x1, y1;

		stbtt_GetGlyphHMetrics( info, index, &adv, &lsb );
		stbtt_GetGlyphBitmapBox( info, index, scale, scale, &x0, &y0, &x1, &y1 );

		g->code = code;
		g->px = px;
		g->face = face;
		g->advance = adv * scale;
		g->page = -1;
		g->xoff = x0;
		g->yoff = y0;
		g->w = x1 - x0;
		g->h = y1 - y0;
		ttf.used++;

		if( g->w > 0 && g->h > 0 )
		{
			int page, x, y;
			byte *alpha = malloc( g->w * g->h );

			qboolean fits = alpha && TTF_Alloc( g->w, g->h, &page, &x, &y );
			if( alpha && !fits && g->w < TTF_PAGE / 2 && g->h < TTF_PAGE / 2 && ttf.used > 1 )
			{
				// the pages are full: start over with this one
				free( alpha );
				TTF_Reset();
				return TTF_Glyph( code, px );
			}
			if( fits )
			{
				stbtt_MakeGlyphBitmap( info, alpha, g->w, g->h, g->w, scale, scale, index );
				for( int row = 0; row < g->h; row++ )
				{
					byte *dst = ttf.pixels[page] + (( y + row ) * TTF_PAGE + x ) * 4;
					for( int col = 0; col < g->w; col++, dst += 4 )
					{
						dst[0] = dst[1] = dst[2] = 255;
						dst[3] = alpha[row * g->w + col];
					}
				}
				g->page = page;
				g->x = x;
				g->y = y;
				ttf.dirty[page] = true;
			}
			free( alpha );
		}
	}
	return g;
}

static void TTF_Upload( int page )
{
	rgbdata_t pic = { 0 };
	string name;

	if( !ttf.dirty[page] )
		return;
	ttf.dirty[page] = false;

	pic.width = pic.height = TTF_PAGE;
	pic.depth = 1;
	pic.type = PF_RGBA_32;
	pic.flags = IMAGE_HAS_ALPHA|IMAGE_HAS_COLOR;
	pic.numMips = 1;
	pic.buffer = ttf.pixels[page];
	pic.size = TTF_PAGE * TTF_PAGE * 4;

	Q_snprintf( name, sizeof( name ), "*hudttf%d", page );
	// update when it exists (asking for an update of a missing texture is a Host_Error)
	ttf.tex[page] = ref.dllFuncs.GL_LoadTextureFromBuffer( name, &pic, TF_IMAGE, ref.dllFuncs.GL_FindTexture( name ) != 0 );
}

// Windows' EngineFont height for this screen height (TrackerScheme.res)
static int TTF_WindowsTall( int yres )
{
	if( yres < 600 ) return 13;
	if( yres < 768 ) return 15;
	if( yres < 1024 ) return 16;
	if( yres < 1300 ) return 21;
	if( yres < 1700 ) return 28;
	if( yres < 1900 ) return 35;
	if( yres < 2500 ) return 42;
	if( yres < 3000 ) return 56;
	return 70;
}

// screen pixels per HUD unit (the HUD can be scaled: hud_scale, Retina)
static void TTF_ScreenScale( float *xs, float *ys )
{
	*xs = clgame.scrInfo.iWidth > 0 ? refState.width / (float)clgame.scrInfo.iWidth : 1.0f;
	*ys = clgame.scrInfo.iHeight > 0 ? refState.height / (float)clgame.scrInfo.iHeight : 1.0f;
}

static int TTF_PixelHeight( void )
{
	float xs, ys;
	int yres = clgame.scrInfo.iHeight > 0 ? clgame.scrInfo.iHeight : refState.height;
	float size = bound( 0.75f, hud_ttf_size.value, 2.0f );

	TTF_ScreenScale( &xs, &ys );
	return Q_max( 6, Q_rint( TTF_WindowsTall( yres ) * size * ys ));
}

qboolean TTF_Active( void )
{
	if( !hud_ttf.value )
		return false;
	if( !ttf.tried )
		TTF_Load();
	return ttf.numFaces > 0;
}

// next character: UTF-8, or (a byte that isn't UTF-8) Windows-1251 like the console font
static int TTF_NextChar( const char **ps )
{
	const byte *s = (const byte *)*ps;
	int c = s[0], n = 0, code;

	if( c < 0x80 )
	{
		*ps += 1;
		return c;
	}
	if(( c & 0xE0 ) == 0xC0 ) { n = 1; code = c & 0x1F; }
	else if(( c & 0xF0 ) == 0xE0 ) { n = 2; code = c & 0x0F; }
	else if(( c & 0xF8 ) == 0xF0 ) { n = 3; code = c & 0x07; }
	else n = -1;

	for( int i = 1; n > 0 && i <= n; i++ )
	{
		if(( s[i] & 0xC0 ) != 0x80 )
		{
			n = -1;
			break;
		}
		code = ( code << 6 ) | ( s[i] & 0x3F );
	}
	if( n > 0 )
	{
		*ps += n + 1;
		return code;
	}

	*ps += 1;
	if( c >= 0xC0 ) return 0x410 + ( c - 0xC0 ); // А..я
	if( c == 0xA8 ) return 0x401;              // Ё
	if( c == 0xB8 ) return 0x451;              // ё
	return c;                                  // Latin-1
}

static float TTF_Kern( const ttf_glyph_t *a, const ttf_glyph_t *b, int px )
{
	if( !a || !b || a->face != b->face )
		return 0.0f;
	return stbtt_GetCodepointKernAdvance( &ttf.faces[a->face].info, a->code, b->code ) * TTF_Scale( a->face, px );
}

static void TTF_LineMetrics( int px, int *ascent, int *lineH )
{
	int asc, desc, gap;
	float scale = TTF_Scale( 0, px );

	stbtt_GetFontVMetrics( &ttf.faces[0].info, &asc, &desc, &gap );
	*ascent = Q_rint( asc * scale );
	*lineH = Q_rint(( asc - desc ) * scale );
}

static void TTF_Quad( const ttf_glyph_t *g, float x, float y )
{
	float s1 = g->x / (float)TTF_PAGE, t1 = g->y / (float)TTF_PAGE;
	float s2 = ( g->x + g->w ) / (float)TTF_PAGE, t2 = ( g->y + g->h ) / (float)TTF_PAGE;

	ref.dllFuncs.R_DrawStretchPic( x, y, g->w, g->h, s1, t1, s2, t2, ttf.tex[g->page] );
}

// draws like CL_DrawString (colour codes, new lines); x, y and the result in HUD units
int TTF_DrawString( float x, float y, const char *s, const rgba_t color, int flags )
{
	float xs, ys, pen = 0.0f, longest = 0.0f;
	int px, ascent, lineH, line = 0;
	int shadow;
	rgba_t cur;
	const ttf_glyph_t *prev = NULL;
	const char *p;

	if( !s || !*s )
		return 0;

	px = TTF_PixelHeight();
	TTF_ScreenScale( &xs, &ys );
	TTF_LineMetrics( px, &ascent, &lineH );
	shadow = Q_max( 1, Q_rint( ys ));

	// all glyphs first, so each page is uploaded once
	for( p = s; *p; )
	{
		if( IsColorString( p )) { p += 2; continue; }
		{
			int c = TTF_NextChar( &p );
			if( c >= 32 )
				TTF_Glyph( c, px );
		}
	}
	for( int i = 0; i < ttf.pages; i++ )
		TTF_Upload( i );

	ref.dllFuncs.GL_SetRenderMode( kRenderTransTexture );
	Vector4Copy( color, cur );

	// two passes: VGUI's drop shadow (black, one HUD pixel down and right), then the text
	for( int pass = 0; pass < 2; pass++ )
	{
		float bx = Q_rint( x * xs ), by = Q_rint( y * ys );

		pen = 0.0f;
		line = 0;
		prev = NULL;
		Vector4Copy( color, cur );
		if( pass == 0 )
			ref.dllFuncs.Color4ub( 0, 0, 0, color[3] );
		else
			ref.dllFuncs.Color4ub( color[0], color[1], color[2], color[3] );

		for( p = s; *p; )
		{
			int c;
			const ttf_glyph_t *g;

			if( *p == '\n' )
			{
				p++;
				if( !*p )
					break;
				if( !FBitSet( flags, FONT_DRAW_NOLF ))
				{
					longest = Q_max( longest, pen );
					pen = 0.0f;
					prev = NULL;
					line++;
				}
				if( pass == 1 && FBitSet( flags, FONT_DRAW_RESETCOLORONLF ))
					ref.dllFuncs.Color4ub( color[0], color[1], color[2], color[3] );
				continue;
			}
			if( IsColorString( p ))
			{
				if( pass == 1 && !FBitSet( flags, FONT_DRAW_FORCECOL ))
				{
					const byte *cc = g_color_table[ColorIndex( p[1] )];
					ref.dllFuncs.Color4ub( cc[0], cc[1], cc[2], color[3] );
				}
				p += 2;
				continue;
			}

			c = TTF_NextChar( &p );
			if( c < 32 )
				continue;
			g = TTF_Glyph( c, px );
			pen += TTF_Kern( prev, g, px );
			if( g->page >= 0 && ttf.tex[g->page] )
			{
				float gx = bx + Q_rint( pen ) + g->xoff + ( pass == 0 ? shadow : 0 );
				float gy = by + line * lineH + ascent + g->yoff + ( pass == 0 ? shadow : 0 );
				TTF_Quad( g, gx, gy );
			}
			pen += g->advance;
			prev = g;
		}
	}

	return (int)ceil( pen / xs ); // the last line, like CL_DrawString
}

void TTF_DrawStringLen( const char *s, int *width, int *height, int flags )
{
	float xs, ys, pen = 0.0f, longest = 0.0f;
	int px, ascent, lineH, lines = 1;
	const ttf_glyph_t *prev = NULL;

	px = TTF_PixelHeight();
	TTF_ScreenScale( &xs, &ys );
	TTF_LineMetrics( px, &ascent, &lineH );

	while( s && *s )
	{
		const ttf_glyph_t *g;
		int c;

		if( *s == '\n' )
		{
			s++;
			if( !*s )
				break;
			if( !FBitSet( flags, FONT_DRAW_NOLF ))
			{
				longest = Q_max( longest, pen );
				pen = 0.0f;
				prev = NULL;
				lines++;
			}
			continue;
		}
		if( IsColorString( s ))
		{
			s += 2;
			continue;
		}
		c = TTF_NextChar( &s );
		if( c < 32 )
			continue;
		g = TTF_Glyph( c, px );
		pen += TTF_Kern( prev, g, px ) + g->advance;
		prev = g;
	}
	longest = Q_max( longest, pen );

	if( width ) *width = (int)ceil( longest / xs );
	if( height ) *height = (int)ceil(( lineH * lines ) / ys );
}

// Windows-1251 byte (the console charset) to Unicode
static int TTF_FromCP1251( int c )
{
	static const unsigned short hi[64] = // 0x80..0xBF
	{
		0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
		0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x0020,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
		0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
		0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
	};
	c &= 255;
	if( c < 0x80 ) return c;
	if( c >= 0xC0 ) return 0x410 + ( c - 0xC0 );
	return hi[c - 0x80];
}

// the client lays HUD text out with SCREENINFO charWidths / iCharHeight: give it this font's sizes
void TTF_ScreenInfo( SCREENINFO *info )
{
	float xs, ys;
	int px, ascent, lineH;

	if( !TTF_Active( ))
		return;
	px = TTF_PixelHeight();
	TTF_ScreenScale( &xs, &ys );
	TTF_LineMetrics( px, &ascent, &lineH );
	info->iCharHeight = Q_max( 1, Q_rint( lineH / ys ));
	for( int i = 0; i < 256; i++ )
	{
		int code = TTF_FromCP1251( i );
		info->charWidths[i] = code < 32 ? 0 : Q_max( 0, Q_rint( TTF_Glyph( code, px )->advance / xs ));
	}
}

static void TTF_GlyphAt( const ttf_glyph_t *g, float px_x, float px_y, int shadow, const rgba_t color )
{
	if( g->page < 0 || !ttf.tex[g->page] )
		return;
	ref.dllFuncs.Color4ub( 0, 0, 0, color[3] );
	TTF_Quad( g, px_x + g->xoff + shadow, px_y + g->yoff + shadow );
	ref.dllFuncs.Color4ub( color[0], color[1], color[2], color[3] );
	TTF_Quad( g, px_x + g->xoff, px_y + g->yoff );
}

// one HUD character (pfnDrawCharacter, the scoreboard, HUD messages...): a UTF-8 byte (utf8) or a
// Windows-1251 one; returns the width in HUD units. Text drawn character by character keeps the
// exact pen position between calls, so the spacing is as even as a whole string
int TTF_DrawChar( float x, float y, int byte, const rgba_t color, qboolean utf8 )
{
	static int u_code, u_left;            // UTF-8 being decoded
	static float pen_end;                 // where the last character ended (screen pixels)
	static int pen_x, pen_y = -99999;     // ... and that point in HUD units
	float xs, ys, start;
	int px, ascent, lineH, code, end;
	const ttf_glyph_t *g;

	byte &= 255;
	if( utf8 )
	{
		if( byte < 0x80 ) { u_left = 0; code = byte; }
		else if(( byte & 0xC0 ) == 0x80 )
		{
			if( !u_left ) return 0;
			u_code = ( u_code << 6 ) | ( byte & 0x3F );
			if( --u_left ) return 0;
			code = u_code;
		}
		else if(( byte & 0xE0 ) == 0xC0 ) { u_code = byte & 0x1F; u_left = 1; return 0; }
		else if(( byte & 0xF0 ) == 0xE0 ) { u_code = byte & 0x0F; u_left = 2; return 0; }
		else if(( byte & 0xF8 ) == 0xF0 ) { u_code = byte & 0x07; u_left = 3; return 0; }
		else { u_left = 0; code = TTF_FromCP1251( byte ); }
	}
	else code = TTF_FromCP1251( byte );

	if( code < 32 )
		return 0;

	px = TTF_PixelHeight();
	TTF_ScreenScale( &xs, &ys );
	TTF_LineMetrics( px, &ascent, &lineH );
	g = TTF_Glyph( code, px );
	for( int i = 0; i < ttf.pages; i++ )
		TTF_Upload( i );

	start = ( (int)x == pen_x && (int)y == pen_y ) ? pen_end : Q_rint( x * xs );
	if( code != ' ' )
	{
		ref.dllFuncs.GL_SetRenderMode( kRenderTransTexture );
		TTF_GlyphAt( g, Q_rint( start ), Q_rint( y * ys ) + ascent, Q_max( 1, Q_rint( ys )), color );
		ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
	}

	pen_end = start + g->advance;
	end = Q_rint( pen_end / xs );
	pen_x = end;
	pen_y = (int)y;
	return Q_max( 0, end - (int)x );
}

void TTF_Init( void )
{
	Cvar_RegisterVariable( &hud_ttf );
	Cvar_RegisterVariable( &hud_ttf_size );
}

// textures are gone after a renderer restart: draw the pages again
void TTF_VidInit( void )
{
	for( int i = 0; i < ttf.pages; i++ )
	{
		ttf.tex[i] = 0;
		ttf.dirty[i] = true;
	}
}
