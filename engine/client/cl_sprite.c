/*
cl_sprite.c - sprite loading
Copyright (C) 2010 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "common.h"
#include "client.h"
#include "sprite.h"
#include "ref_common.h"

static char  sprite_name[MAX_QPATH];
static char  group_suffix[8];
static uint  r_texFlags = 0;
static int   sprite_version;

/*
================
R_GetSpriteFrame

assume pModel is valid
================
*/
mspriteframe_t *R_GetSpriteFrame( const model_t *pModel, int frame, float yaw )
{
	msprite_t      *psprite;
	mspriteframe_t *pspriteframe = NULL;

	if( !pModel )
		return NULL;

	psprite = pModel->cache.data;

	if( frame < 0 )
	{
		frame = 0;
	}
	else if( frame >= psprite->numframes )
	{
		if( frame > psprite->numframes )
			Con_Printf( S_WARN "%s: no such frame %d (%s)\n", __func__, frame, pModel->name );
		frame = psprite->numframes - 1;
	}

	if( psprite->frames[frame].type == SPR_SINGLE )
	{
		pspriteframe = psprite->frames[frame].frameptr;
	}
	else if( psprite->frames[frame].type == SPR_GROUP )
	{
		mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		float          *pintervals = pspritegroup->intervals;
		int             numframes = pspritegroup->numframes;
		float           fullinterval = pintervals[numframes - 1];

		// when loading in Mod_LoadSpriteGroup, we guaranteed all interval values
		// are positive, so we don't have to worry about division by zero
		float targettime = cl.time - ((int)( cl.time / fullinterval )) * fullinterval;
		int i;

		for( i = 0; i < ( numframes - 1 ); i++ )
		{
			if( pintervals[i] > targettime )
				break;
		}
		pspriteframe = pspritegroup->frames[i];
	}
	else if( psprite->frames[frame].type == FRAME_ANGLED )
	{
		int angleframe = (int)( Q_rint(( refState.viewangles[1] - yaw + 45.0f ) / 360 * 8 ) - 4 ) & 7;

		// e.g. doom-style sprite monsters
		mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		pspriteframe = pspritegroup->frames[angleframe];
	}

	return pspriteframe;
}

void R_GetSpriteParms( int *frameWidth, int *frameHeight, int *numFrames, int currentFrame, const model_t *pSprite )
{
	mspriteframe_t *pFrame;

	if( !pSprite || pSprite->type != mod_sprite )
		return;

	pFrame = R_GetSpriteFrame( pSprite, currentFrame, 0.0f );

	if( frameWidth )
		*frameWidth = pFrame->width;
	if( frameHeight )
		*frameHeight = pFrame->height;
	if( numFrames )
		*numFrames = pSprite->numframes;
}

int R_GetSpriteTexture( const model_t *m_pSpriteModel, int frame )
{
	if( !m_pSpriteModel || m_pSpriteModel->type != mod_sprite || !m_pSpriteModel->cache.data )
		return 0;

	return R_GetSpriteFrame( m_pSpriteModel, frame, 0.0f )->gl_texturenum;
}

static void Mod_SpriteTextureReplacementReport( const char *modelname, int gl_texturenum, const char *foundpath )
{
	if( host_allow_materials.value != 2.0f )
		return;

	if( gl_texturenum > 0 )
		Con_Printf( "Looking for %s tex replacement..." S_GREEN "OK (%s)\n", modelname, foundpath );
	else if( gl_texturenum < 0 )
		Con_Printf( "Looking for %s tex replacement..." S_YELLOW "MISS (%s)\n", modelname, foundpath );
	else
		Con_Printf( "Looking for %s tex replacement..." S_RED "FAIL (%s)\n", modelname, foundpath );
}

static qboolean Mod_SpriteSearchForTextureReplacement( char *out, size_t size, const char *modelname, const char *fmt, ... )
{
	va_list ap;
	int ret;

	va_start( ap, fmt );
	ret = Q_vsnprintf( out, size, fmt, ap );
	va_end( ap );

	if( ret < 0 )
	{
		Mod_SpriteTextureReplacementReport( modelname, -1, "overflow" );
		return false;
	}

	if( FS_FileExists( out, false ))
		return true;

	Mod_SpriteTextureReplacementReport( modelname, -1, out );
	return false;
}

// HUD sprites are 640-pixel art drawn 2x or more on big (Retina) screens: the GPU's bilinear stretch
// makes them soft, so they are made bigger once here with a sharper bicubic filter (alpha-premultiplied)
// and drawn 1:1. hud_sprite_upscale 0 turns it off (for sprites loaded after that)
CVAR_DEFINE_AUTO( hud_sprite_upscale, "1", FCVAR_ARCHIVE, "make HUD sprites sharper on big screens (sharper bicubic upscale)" );

static void SPR_CubicWeights( float t, float w[4] )
{
	const float a = -0.6f; // Catmull-Rom is -0.5: a little crisper
	float x;
	x = 1.0f + t; w[0] = (( a * x - 5.0f * a ) * x + 8.0f * a ) * x - 4.0f * a;
	x = t;        w[1] = (( a + 2.0f ) * x - ( a + 3.0f )) * x * x + 1.0f;
	x = 1.0f - t; w[2] = (( a + 2.0f ) * x - ( a + 3.0f )) * x * x + 1.0f;
	x = 2.0f - t; w[3] = (( a * x - 5.0f * a ) * x + 8.0f * a ) * x - 4.0f * a;
}

static qboolean SPR_UpscaleRGBA( rgbdata_t *pic, int k )
{
	int w = pic->width, h = pic->height, W = w * k, H = h * k;
	float *pm, *tmp;
	byte *dst;

	if( pic->type != PF_RGBA_32 || W > 4096 || H > 4096 || w < 2 || h < 2 )
		return false;

	pm = Mem_Malloc( host.imagepool, sizeof( float ) * 4 * w * h );
	tmp = Mem_Malloc( host.imagepool, sizeof( float ) * 4 * W * h );
	dst = Mem_Malloc( host.imagepool, W * H * 4 );

	for( int i = 0; i < w * h; i++ )
	{
		float a = pic->buffer[i * 4 + 3] / 255.0f;
		pm[i * 4 + 0] = pic->buffer[i * 4 + 0] * a;
		pm[i * 4 + 1] = pic->buffer[i * 4 + 1] * a;
		pm[i * 4 + 2] = pic->buffer[i * 4 + 2] * a;
		pm[i * 4 + 3] = pic->buffer[i * 4 + 3];
	}

	// across
	for( int X = 0; X < W; X++ )
	{
		float sx = ( X + 0.5f ) / k - 0.5f, wx[4];
		int x0 = (int)floorf( sx );
		SPR_CubicWeights( sx - x0, wx );
		for( int y = 0; y < h; y++ )
		{
			float acc[4] = { 0 };
			for( int i = 0; i < 4; i++ )
			{
				const float *p = pm + ( y * w + bound( 0, x0 - 1 + i, w - 1 )) * 4;
				acc[0] += p[0] * wx[i]; acc[1] += p[1] * wx[i]; acc[2] += p[2] * wx[i]; acc[3] += p[3] * wx[i];
			}
			memcpy( tmp + ( y * W + X ) * 4, acc, sizeof( acc ));
		}
	}

	// down
	for( int Y = 0; Y < H; Y++ )
	{
		float sy = ( Y + 0.5f ) / k - 0.5f, wy[4];
		int y0 = (int)floorf( sy );
		SPR_CubicWeights( sy - y0, wy );
		for( int X = 0; X < W; X++ )
		{
			float acc[4] = { 0 };
			for( int j = 0; j < 4; j++ )
			{
				const float *p = tmp + ( bound( 0, y0 - 1 + j, h - 1 ) * W + X ) * 4;
				acc[0] += p[0] * wy[j]; acc[1] += p[1] * wy[j]; acc[2] += p[2] * wy[j]; acc[3] += p[3] * wy[j];
			}
			float a = bound( 0.0f, acc[3], 255.0f );
			byte *o = dst + ( Y * W + X ) * 4;
			if( a < 0.5f )
			{
				o[0] = o[1] = o[2] = o[3] = 0;
				continue;
			}
			float inv = 255.0f / a;
			o[0] = (byte)bound( 0.0f, acc[0] * inv + 0.5f, 255.0f );
			o[1] = (byte)bound( 0.0f, acc[1] * inv + 0.5f, 255.0f );
			o[2] = (byte)bound( 0.0f, acc[2] * inv + 0.5f, 255.0f );
			o[3] = (byte)( a + 0.5f );
		}
	}

	Mem_Free( pm );
	Mem_Free( tmp );
	Mem_Free( pic->buffer );
	pic->buffer = dst;
	pic->width = W;
	pic->height = H;
	pic->size = W * H * 4;
	return true;
}

// how many times bigger the HUD is drawn than its sprites (1: no upscale)
static int SPR_HudUpscale( void )
{
	float s;
	if( !hud_sprite_upscale.value )
		return 1;
	s = clgame.scrInfo.iWidth > 0 ? refState.width / (float)clgame.scrInfo.iWidth : 1.0f;
	return bound( 1, (int)( s + 0.75f ), 4 );
}

static int SPR_LoadHudTexture( const char *texname, const void *pin, size_t size, uint flags )
{
	int k = SPR_HudUpscale();
	rgbdata_t *pic;
	int tex;

	if( k <= 1 )
		return ref.dllFuncs.GL_LoadTexture( texname, pin, size, flags );

	pic = FS_LoadImage( texname, pin, size );
	if( !pic )
		return ref.dllFuncs.GL_LoadTexture( texname, pin, size, flags );

	Image_Process( &pic, 0, 0, IMAGE_FORCE_RGBA, 0.0f );
	if( !SPR_UpscaleRGBA( pic, k ))
	{
		FS_FreeImage( pic );
		return ref.dllFuncs.GL_LoadTexture( texname, pin, size, flags );
	}
	tex = ref.dllFuncs.GL_LoadTextureFromBuffer( texname, pic, flags, false );
	FS_FreeImage( pic );
	return tex;
}

static const byte *Mod_SpriteLoadFrame( model_t *mod, const void *pin, mspriteframe_t **ppframe, int num )
{
	dspriteframe_t pinframe;
	mspriteframe_t *pspriteframe;
	int gl_texturenum = 0;
	char texname[128];
	int bytes = 1;

	memcpy( &pinframe, pin, sizeof( dspriteframe_t ));

	if( sprite_version == SPRITE_VERSION_32 )
		bytes = 4;

	// build unique frame name
	if( FBitSet( mod->flags, MODEL_CLIENT )) // it's a HUD sprite
	{
		Q_snprintf( texname, sizeof( texname ), "#HUD/%s(%s:%i%i).spr", sprite_name, group_suffix, num / 10, num % 10 );
		gl_texturenum = SPR_LoadHudTexture( texname, pin, pinframe.width * pinframe.height * bytes, r_texFlags );
	}
	else
	{
		// partial HD-textures support
		if( Mod_AllowMaterials( ))
		{
			if( Mod_SpriteSearchForTextureReplacement( texname, sizeof( texname ), sprite_name, "materials/%s/%s%i%i.tga", sprite_name, group_suffix, num / 10, num % 10 ))
			{
				gl_texturenum = ref.dllFuncs.GL_LoadTexture( texname, NULL, 0, r_texFlags );
				Mod_SpriteTextureReplacementReport( sprite_name, gl_texturenum, texname );
			}
		}

		if( gl_texturenum == 0 )
		{
			Q_snprintf( texname, sizeof( texname ), "#%s(%s:%i%i).spr", sprite_name, group_suffix, num / 10, num % 10 );
			gl_texturenum = ref.dllFuncs.GL_LoadTexture( texname, pin, pinframe.width * pinframe.height * bytes, r_texFlags );
		}
	}

	// setup frame description
	pspriteframe = Mem_Malloc( mod->mempool, sizeof( mspriteframe_t ));
	pspriteframe->width = pinframe.width;
	pspriteframe->height = pinframe.height;
	pspriteframe->up = pinframe.origin[1];
	pspriteframe->left = pinframe.origin[0];
	pspriteframe->down = pinframe.origin[1] - pinframe.height;
	pspriteframe->right = pinframe.width + pinframe.origin[0];
	pspriteframe->gl_texturenum = gl_texturenum;
	*ppframe = pspriteframe;

	return (const byte *)pin + sizeof( dspriteframe_t ) + pinframe.width * pinframe.height * bytes;
}

static const byte *Mod_SpriteLoadGroup( model_t *mod, const void *pin, mspriteframe_t **ppframe, int framenum )
{
	const dspritegroup_t    *pingroup = (const dspritegroup_t *)pin;
	mspritegroup_t          *pspritegroup;
	const dspriteinterval_t *pin_intervals;
	float      *poutintervals;
	int         groupsize, numframes = pingroup->numframes;
	const void *ptemp;

	groupsize = sizeof( mspritegroup_t ) + ( numframes - 1 ) * sizeof( pspritegroup->frames[0] );
	pspritegroup = Mem_Calloc( mod->mempool, groupsize );
	pspritegroup->numframes = numframes;

	*ppframe = (mspriteframe_t *)pspritegroup;
	pin_intervals = (const dspriteinterval_t *)( pingroup + 1 );
	poutintervals = Mem_Calloc( mod->mempool, numframes * sizeof( float ));
	pspritegroup->intervals = poutintervals;

	for( int i = 0; i < numframes; i++ )
	{
		*poutintervals = pin_intervals->interval;
		if( *poutintervals <= 0.0f )
			*poutintervals = 1.0f; // set error value
		poutintervals++;
		pin_intervals++;
	}

	ptemp = (const void *)pin_intervals;
	for( int i = 0; i < numframes; i++ )
	{
		ptemp = Mod_SpriteLoadFrame( mod, ptemp, &pspritegroup->frames[i], framenum * 10 + i );
	}

	return ptemp;
}

void Mod_SpriteLoadTextures( model_t *mod, const void *buffer )
{
	const dsprite_t *pin = buffer;
	const short     *numi = NULL;
	const byte      *pframetype;
	msprite_t       *psprite = mod->cache.data;
	int i;

	if( pin->version == SPRITE_VERSION_Q1 || pin->version == SPRITE_VERSION_32 )
		numi = NULL;
	else if( pin->version == SPRITE_VERSION_HL )
		numi = (const short *)((const byte *)buffer + sizeof( dsprite_hl_t ));

	r_texFlags = mod->numtexinfo;
	sprite_version = pin->version;
	Q_strncpy( sprite_name, mod->name, sizeof( sprite_name ));
	COM_StripExtension( sprite_name );

	if( numi == NULL )
	{
		rgbdata_t *pal;

		pal = FS_LoadImage( "#id.pal", (byte *)&i, 768 );
		pframetype = (const byte *)buffer + sizeof( dsprite_q1_t );
		FS_FreeImage( pal );
	}
	else if( *numi <= 256 )
	{
		const byte *src = (const byte *)( numi + 1 );
		rgbdata_t  *pal;
		size_t      pal_bytes = *numi * 3;

		// install palette
		switch( psprite->texFormat )
		{
		case SPR_INDEXALPHA:
			pal = FS_LoadImage( "#gradient.pal", src, pal_bytes );
			break;
		case SPR_ALPHTEST:
			pal = FS_LoadImage( "#masked.pal", src, pal_bytes );
			break;
		default:
			pal = FS_LoadImage( "#texgamma.pal", src, pal_bytes );
			break;
		}

		pframetype = (const byte *)( src + pal_bytes );
		FS_FreeImage( pal );
	}
	else
	{
		Con_DPrintf( S_ERROR "%s has wrong number of palette colors %i (should be less or equal than 256)\n", mod->name, *numi );
		return;
	}

	if( mod->numframes < 1 )
		return;

	for( i = 0; i < mod->numframes; i++ )
	{
		frametype_t  frametype;
		dframetype_t dframetype;

		memcpy( &dframetype, pframetype, sizeof( dframetype ));
		frametype = dframetype.type;
		psprite->frames[i].type = (spriteframetype_t)frametype;

		switch( frametype )
		{
		case FRAME_SINGLE:
			Q_strncpy( group_suffix, "frame", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadFrame( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		case FRAME_GROUP:
			Q_strncpy( group_suffix, "group", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadGroup( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		case FRAME_ANGLED:
			Q_strncpy( group_suffix, "angle", sizeof( group_suffix ));
			pframetype = Mod_SpriteLoadGroup( mod, pframetype + sizeof( dframetype_t ), &psprite->frames[i].frameptr, i );
			break;
		}
		if( pframetype == NULL )
			break;
	}
}

void Mod_SpriteUnloadTextures( void *data )
{
	msprite_t *psprite = data;

	if( !data )
		return;

	// release all textures
	for( int i = 0; i < psprite->numframes; i++ )
	{
		if( !psprite->frames[i].frameptr )
			continue;

		if( psprite->frames[i].type == SPR_SINGLE )
		{
			ref.dllFuncs.GL_FreeTexture( psprite->frames[i].frameptr->gl_texturenum );
		}
		else
		{
			mspritegroup_t *pspritegroup = (mspritegroup_t *)psprite->frames[i].frameptr;

			for( int j = 0; j < pspritegroup->numframes; j++ )
			{
				if( pspritegroup->frames[j] )
					ref.dllFuncs.GL_FreeTexture( pspritegroup->frames[j]->gl_texturenum );
			}
		}
	}
}
