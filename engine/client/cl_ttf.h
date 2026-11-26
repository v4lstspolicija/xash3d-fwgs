/*
cl_ttf.h -- HUD text in a TrueType font (see cl_ttf.c)
*/
#pragma once
#ifndef CL_TTF_H
#define CL_TTF_H

void TTF_Init( void );
void TTF_VidInit( void );
qboolean TTF_Active( void );
int TTF_DrawString( float x, float y, const char *s, const rgba_t color, int flags );
void TTF_DrawStringLen( const char *s, int *width, int *height, int flags );
int TTF_DrawChar( float x, float y, int byte, const rgba_t color, qboolean utf8 );
void TTF_ScreenInfo( SCREENINFO *info );

#endif // CL_TTF_H
