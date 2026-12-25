/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#ifndef __FXVOLUME_H__
#define __FXVOLUME_H__

/*
===============================================================================

	WP-SPRITE-FX (Stage 4): Placeable 3D FX volumes with animated 2D sprite
	sheets and a linear-HDR 2-slot FX sandwich (Bottom FX <-> Middle Sprite
	Sheet <-> Top FX) docked in the post-Forward+ distortion pass.

===============================================================================
*/

class idImage;
class idMaterial;

static const int MAX_FX_VOLUME_DEFS		= 256;
static const int MAX_FX_VIEW_VOLUMES	= 64;
static const int MAX_FX_SHADER_PARMS	= 12;

enum fxSpritePlayMode_t : byte
{
	FX_PLAY_LOOP		= 0,
	FX_PLAY_PINGPONG	= 1,
	FX_PLAY_ONCE		= 2,
	FX_PLAY_SHADERVAR	= 3
};

enum fxLayerType_t : byte
{
	FX_LAYER_NONE		= 0,
	FX_LAYER_GRADE		= 1,
	FX_LAYER_HEATHAZE	= 2,
	FX_LAYER_REFRACTION	= 3
};

enum fxChannelFeed_t : byte
{
	FX_FEED_RGBA			= 0,
	FX_FEED_BASECOLOR_RGB	= 1,
	FX_FEED_BASECOLOR_A		= 2,
	FX_FEED_NORMAL			= 3,
	FX_FEED_ROUGHNESS		= 4,
	FX_FEED_METALLIC		= 5,
	FX_FEED_AO				= 6,
	FX_FEED_SLOT_A			= 7,
	FX_FEED_EMISSIVE		= 8
};

enum fxBlendMode_t : byte
{
	FX_BLEND_ADD		= 0,
	FX_BLEND_SUBTRACT	= 1,
	FX_BLEND_OVERLAY	= 2,
	FX_BLEND_ADDSUB		= 3,
	FX_BLEND_ALPHA		= 4
};

struct fxLayerSpec_t
{
	idImage*		image;
	fxLayerType_t	type;
	fxChannelFeed_t	feed;
	idVec2			size;
	idVec2			scroll;
	float			distortStrength;
	float			distortFreq;
	float			exposure;
	float			contrast;
	float			saturation;
	float			hue;
	idVec3			curve;		// lift, gamma, gain
};

struct fxVolumeSpec_t
{
	idImage*			spriteImage;
	int					cols;
	int					rows;
	int					frameCount;
	float				fps;
	float				phase;
	fxSpritePlayMode_t	playMode;
	int					scrubParm;
	bool				crossFade;
	idVec2				spriteSize;
	fxLayerSpec_t		bottom;
	fxLayerSpec_t		top;
	fxBlendMode_t		blendMode;
	float				opacity;
	float				topWarpsBottom;
	float				depthFeather;
	float				edgeFeather;
	bool				billboard;
};

struct renderFxVolume_t
{
	idVec3				origin;
	idMat3				axis;
	idVec3				radius;			// fx_radius OBB half-extents
	const idMaterial*	material;
	float				shaderParms[MAX_FX_SHADER_PARMS];
	idVec2				spriteSizeScale;
	idVec2				bottomSizeScale;
	idVec2				topSizeScale;
	float				opacityScale;
	int					blendOverride;				// -1 = use material
	float				topWarpsBottomOverride;		// < 0 = use material
	float				depthFeatherOverride;		// < 0 = use material
	float				edgeFeatherOverride;		// < 0 = use material
	int					billboardOverride;			// -1 = use material
	bool				hidden;
	bool				hasLiveOverride;
	float				startTimeSec;
	fxVolumeSpec_t		liveOverride;
	char				debugName[64];
};

// Frame-allocated backend snapshot decoupled from game-thread/world defs
struct fxVolumeDraw_t
{
	idVec3			origin;
	idMat3			axis;
	idVec3			radius;
	float			viewDist;
	fxVolumeSpec_t	spec;
	idVec4			entityColor;
	float			scrubValue;
	float			startTimeSec;
	float			emissiveScale;
	qhandle_t		defHandle;
	byte			glowKey;			// WP-SFX4: material glowKey_t (GLOW_KEY_NONE/GLOW/NOGLOW)
};

struct fxVolumeView_t
{
	int				numVolumes;
	fxVolumeDraw_t	volumes[MAX_FX_VIEW_VOLUMES];
};

ID_INLINE void R_InitDefaultFxLayerSpec( fxLayerSpec_t& layer )
{
	layer.image = NULL;
	layer.type = FX_LAYER_NONE;
	layer.feed = FX_FEED_RGBA;
	layer.size.Set( 1.0f, 1.0f );
	layer.scroll.Set( 0.0f, 0.0f );
	layer.distortStrength = 0.0f;
	layer.distortFreq = 1.0f;
	layer.exposure = 0.0f;
	layer.contrast = 1.0f;
	layer.saturation = 1.0f;
	layer.hue = 0.0f;
	layer.curve.Set( 0.0f, 1.0f, 1.0f );
}

ID_INLINE void R_InitDefaultFxVolumeSpec( fxVolumeSpec_t& spec )
{
	spec.spriteImage = NULL;
	spec.cols = 1;
	spec.rows = 1;
	spec.frameCount = 1;
	spec.fps = 0.0f;
	spec.phase = 0.0f;
	spec.playMode = FX_PLAY_LOOP;
	spec.scrubParm = 4;
	spec.crossFade = false;
	spec.spriteSize.Set( 1.0f, 1.0f );
	R_InitDefaultFxLayerSpec( spec.bottom );
	R_InitDefaultFxLayerSpec( spec.top );
	spec.blendMode = FX_BLEND_ADD;
	spec.opacity = 1.0f;
	spec.topWarpsBottom = 0.0f;
	spec.depthFeather = 16.0f;
	spec.edgeFeather = 0.1f;
	spec.billboard = false;
}

ID_INLINE void R_InitDefaultRenderFxVolume( renderFxVolume_t& vol )
{
	vol.origin.Zero();
	vol.axis.Identity();
	vol.radius.Set( 64.0f, 64.0f, 64.0f );
	vol.material = NULL;
	for( int i = 0; i < MAX_FX_SHADER_PARMS; i++ )
	{
		vol.shaderParms[i] = 0.0f;
	}
	vol.shaderParms[0] = 1.0f;
	vol.shaderParms[1] = 1.0f;
	vol.shaderParms[2] = 1.0f;
	vol.shaderParms[3] = 1.0f;
	vol.spriteSizeScale.Set( 1.0f, 1.0f );
	vol.bottomSizeScale.Set( 1.0f, 1.0f );
	vol.topSizeScale.Set( 1.0f, 1.0f );
	vol.opacityScale = 1.0f;
	vol.blendOverride = -1;
	vol.topWarpsBottomOverride = -1.0f;
	vol.depthFeatherOverride = -1.0f;
	vol.edgeFeatherOverride = -1.0f;
	vol.billboardOverride = -1;
	vol.hidden = false;
	vol.hasLiveOverride = false;
	vol.startTimeSec = 0.0f;
	R_InitDefaultFxVolumeSpec( vol.liveOverride );
	vol.debugName[0] = '\0';
}

#endif /* !__FXVOLUME_H__ */
