/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "Material_local.h"

// ---- WP-SLOT & WP-J16 ( Wave 4A ): line-scoped optional float parser & clean remainder drain ----
static void DrainMaterialLine( idLexer& src )
{
	idToken tok;
	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
	}
}

static bool ReadOptionalClampedFloatOnLine( idLexer& src, const char* matName, const char* keyName, const char* parmName, float minVal, float maxVal, float& outVal )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return false;
	}
	float sign = 1.0f;
	if( tok.type == TT_PUNCTUATION && ( tok == "-" || tok == "+" ) )
	{
		const idStr signTok = tok;
		sign = ( tok == "-" ) ? -1.0f : 1.0f;
		if( !src.ReadTokenOnLine( &tok ) )
		{
			common->Warning( "material '%s': trailing '%s' in %s %s", matName, signTok.c_str(), keyName, parmName );
			return false;
		}
		if( tok.type != TT_NUMBER )
		{
			common->Warning( "material '%s': unexpected '%s %s' in %s %s", matName, signTok.c_str(), tok.c_str(), keyName, parmName );
			src.UnreadToken( &tok );
			return false;
		}
	}
	else if( tok.type != TT_NUMBER )
	{
		src.UnreadToken( &tok );
		return false;
	}
	const float val = sign * tok.GetFloatValue();
	float clamped = minVal;
	if( val == val )
	{
		clamped = idMath::ClampFloat( minVal, maxVal, val );
	}
	if( !( val >= minVal && val <= maxVal ) )
	{
		common->Warning( "material '%s': %s %s %g clamped to %g .. %g", matName, keyName, parmName, val, minVal, maxVal );
	}
	outVal = clamped;
	return true;
}
// ---- END WP-SLOT & WP-J16 ----

// ---- WP-BC7-SLOTS ( Stage 2 ): .mtr colours are authored in sRGB ( like a colour picker's 0 .. 1 ) and turned into the
// linear RGB the shaders blend with once, here, at parse time: the exact sRGB EOTF on [0, 1] ----
static float R_MaterialColorSRGBToLinear( float c )
{
	c = idMath::ClampFloat( 0.0f, 1.0f, c );
	return ( c <= 0.04045f ) ? ( c * ( 1.0f / 12.92f ) ) : idMath::Pow( ( c + 0.055f ) * ( 1.0f / 1.055f ), 2.4f );
}

// the mandatory sRGB "r g b" of diffuseSlot tint / wear and specSlot sheen, as linear RGB; false ( nothing written ) when
// one is missing or not a number
static bool ReadMaterialColorSRGBOnLine( idLexer& src, const char* matName, const char* keyName, idVec3& outLinear )
{
	float rgb[3] = { 0.0f, 0.0f, 0.0f };
	const char* names[3] = { "r", "g", "b" };
	for( int k = 0; k < 3; k++ )
	{
		if( !ReadOptionalClampedFloatOnLine( src, matName, keyName, names[k], 0.0f, 1.0f, rgb[k] ) )
		{
			return false;
		}
	}
	outLinear.Set( R_MaterialColorSRGBToLinear( rgb[0] ), R_MaterialColorSRGBToLinear( rgb[1] ), R_MaterialColorSRGBToLinear( rgb[2] ) );
	return true;
}

// a keyword line read in full: anything left on it ( a misspelt parm, a word where a number goes ) is reported and dropped,
// so it never reads as the next keyword
static void DrainMaterialLineWarnTrailing( idLexer& src, const char* matName, const char* keyName )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		return;
	}
	common->Warning( "material '%s': unexpected '%s' after %s; rest of line ignored", matName, tok.c_str(), keyName );
	DrainMaterialLine( src );
}

// 12-bit unsigned quantisation of a 0 .. 1 value, for the exact-in-float pairs of rpDiffuseSlotParms.w / rpSpecGParms.xy
static uint32 R_MaterialSlotQuant12( float v, float maxQ )
{
	return ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, v ) * maxQ + 0.5f );
}
// ---- END WP-BC7-SLOTS ----

// ---- WP-SPRITE-FX ( Stage 4 ): material decl parsing for fxSprite / fxBottom / fxTop / fxBlend ----
static fxVolumeSpec_t* R_EnsureFxVolumeSpec( fxVolumeSpec_t*& spec )
{
	if( spec == NULL )
	{
		spec = ( fxVolumeSpec_t* )Mem_Alloc( sizeof( fxVolumeSpec_t ), TAG_MATERIAL );
		R_InitDefaultFxVolumeSpec( *spec );
	}
	return spec;
}

static bool R_ParseFxSpriteLine( idLexer& src, const char* matName, fxVolumeSpec_t& spec )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': 'fxSprite' missing image path; ignored", matName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': 'fxSprite' missing image path; ignored", matName );
		return false;
	}
	src.UnreadToken( &tok );
	const idStr imgName = R_ParsePastImageProgram( src );
	spec.spriteImage = globalImages->ImageFromFile( imgName.c_str(), TF_DEFAULT, TR_CLAMP, TD_DIFFUSE_SLOT );

	bool hasExplicitFrames = false;
	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "cols" ) )
		{
			float v = ( float )spec.cols;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "cols", 1.0f, 64.0f, v ) )
			{
				spec.cols = idMath::ClampInt( 1, 64, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "rows" ) )
		{
			float v = ( float )spec.rows;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "rows", 1.0f, 64.0f, v ) )
			{
				spec.rows = idMath::ClampInt( 1, 64, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "frames" ) )
		{
			float v = ( float )spec.frameCount;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "frames", 1.0f, 4096.0f, v ) )
			{
				spec.frameCount = Max( 1, idMath::Ftoi( v + 0.5f ) );
				hasExplicitFrames = true;
			}
		}
		else if( !tok.Icmp( "fps" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "fps", -240.0f, 240.0f, spec.fps );
		}
		else if( !tok.Icmp( "phase" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "phase", -4096.0f, 4096.0f, spec.phase );
		}
		else if( !tok.Icmp( "mode" ) )
		{
			idToken modeTok;
			if( !src.ReadTokenOnLine( &modeTok ) )
			{
				common->Warning( "material '%s': fxSprite 'mode' missing argument", matName );
			}
			else if( !modeTok.Icmp( "loop" ) )
			{
				spec.playMode = FX_PLAY_LOOP;
			}
			else if( !modeTok.Icmp( "pingpong" ) )
			{
				spec.playMode = FX_PLAY_PINGPONG;
			}
			else if( !modeTok.Icmp( "once" ) )
			{
				spec.playMode = FX_PLAY_ONCE;
			}
			else if( !modeTok.Icmp( "shaderParm" ) )
			{
				spec.playMode = FX_PLAY_SHADERVAR;
			}
			else
			{
				common->Warning( "material '%s': unknown fxSprite mode '%s'", matName, modeTok.c_str() );
			}
		}
		else if( !tok.Icmp( "parm" ) )
		{
			float v = ( float )spec.scrubParm;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "parm", 0.0f, ( float )( MAX_ENTITY_SHADER_PARMS - 1 ), v ) )
			{
				spec.scrubParm = idMath::ClampInt( 0, MAX_ENTITY_SHADER_PARMS - 1, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "crossfade" ) )
		{
			float v = spec.crossFade ? 1.0f : 0.0f;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "crossfade", 0.0f, 1.0f, v ) )
			{
				spec.crossFade = ( v >= 0.5f );
			}
			else
			{
				spec.crossFade = true;
			}
		}
		else if( !tok.Icmp( "size" ) || !tok.Icmp( "spriteSize" ) )
		{
			float sx = spec.spriteSize.x, sy = spec.spriteSize.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "size x", 0.01f, 64.0f, sx )
					&& ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "size y", 0.01f, 64.0f, sy ) )
			{
				spec.spriteSize.Set( sx, sy );
			}
		}
		else
		{
			common->Warning( "material '%s': unknown fxSprite option '%s'; ignored", matName, tok.c_str() );
		}
	}

	const int maxFrames = spec.cols * spec.rows;
	spec.frameCount = hasExplicitFrames ? idMath::ClampInt( 1, maxFrames, spec.frameCount ) : maxFrames;
	return true;
}

static bool R_ParseFxLayerLine( idLexer& src, const char* matName, const char* keyName, fxLayerSpec_t& layer )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': '%s' missing type (none | grade | heatHaze | refraction); ignored", matName, keyName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': '%s' missing type; ignored", matName, keyName );
		return false;
	}

	fxLayerType_t parsedType = FX_LAYER_NONE;
	if( !tok.Icmp( "none" ) )
	{
		parsedType = FX_LAYER_NONE;
	}
	else if( !tok.Icmp( "grade" ) )
	{
		parsedType = FX_LAYER_GRADE;
	}
	else if( !tok.Icmp( "heatHaze" ) )
	{
		parsedType = FX_LAYER_HEATHAZE;
	}
	else if( !tok.Icmp( "refraction" ) )
	{
		parsedType = FX_LAYER_REFRACTION;
	}
	else
	{
		common->Warning( "material '%s': unknown %s type '%s'; ignored", matName, keyName, tok.c_str() );
		DrainMaterialLine( src );
		return false;
	}

	R_InitDefaultFxLayerSpec( layer );
	layer.type = parsedType;
	idStr mapName;

	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "map" ) )
		{
			idToken pathTok;
			if( !src.ReadTokenOnLine( &pathTok ) || pathTok == "{" || pathTok == "}" )
			{
				if( pathTok == "{" || pathTok == "}" )
				{
					src.UnreadToken( &pathTok );
				}
				common->Warning( "material '%s': %s 'map' missing image path", matName, keyName );
			}
			else
			{
				src.UnreadToken( &pathTok );
				mapName = R_ParsePastImageProgram( src );
			}
		}
		else if( !tok.Icmp( "feed" ) )
		{
			idToken feedTok;
			if( !src.ReadTokenOnLine( &feedTok ) )
			{
				common->Warning( "material '%s': %s 'feed' missing channel", matName, keyName );
			}
			else if( !feedTok.Icmp( "rgba" ) )
			{
				layer.feed = FX_FEED_RGBA;
			}
			else if( !feedTok.Icmp( "basecolor" ) || !feedTok.Icmp( "basecolor_rgb" ) )
			{
				layer.feed = FX_FEED_BASECOLOR_RGB;
			}
			else if( !feedTok.Icmp( "basecolor_a" ) )
			{
				layer.feed = FX_FEED_BASECOLOR_A;
			}
			else if( !feedTok.Icmp( "normal" ) )
			{
				layer.feed = FX_FEED_NORMAL;
			}
			else if( !feedTok.Icmp( "roughness" ) )
			{
				layer.feed = FX_FEED_ROUGHNESS;
			}
			else if( !feedTok.Icmp( "metallic" ) )
			{
				layer.feed = FX_FEED_METALLIC;
			}
			else if( !feedTok.Icmp( "ao" ) )
			{
				layer.feed = FX_FEED_AO;
			}
			else if( !feedTok.Icmp( "slot_a" ) )
			{
				layer.feed = FX_FEED_SLOT_A;
			}
			else if( !feedTok.Icmp( "emissive" ) )
			{
				layer.feed = FX_FEED_EMISSIVE;
			}
			else
			{
				common->Warning( "material '%s': unknown %s feed '%s'", matName, keyName, feedTok.c_str() );
			}
		}
		else if( !tok.Icmp( "size" ) || !tok.Icmp( "spriteSize" ) )
		{
			float sx = layer.size.x, sy = layer.size.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "size x", 0.01f, 64.0f, sx )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "size y", 0.01f, 64.0f, sy ) )
			{
				layer.size.Set( sx, sy );
			}
		}
		else if( !tok.Icmp( "scroll" ) )
		{
			float su = layer.scroll.x, sv = layer.scroll.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "scroll u", -64.0f, 64.0f, su )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "scroll v", -64.0f, 64.0f, sv ) )
			{
				layer.scroll.Set( su, sv );
			}
		}
		else if( !tok.Icmp( "distort" ) )
		{
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "distort strength", -16.0f, 16.0f, layer.distortStrength ) )
			{
				ReadOptionalClampedFloatOnLine( src, matName, keyName, "distort freq", 0.01f, 64.0f, layer.distortFreq );
			}
		}
		else if( !tok.Icmp( "exposure" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "exposure", -8.0f, 8.0f, layer.exposure );
		}
		else if( !tok.Icmp( "contrast" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "contrast", 0.0f, 4.0f, layer.contrast );
		}
		else if( !tok.Icmp( "saturation" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "saturation", 0.0f, 4.0f, layer.saturation );
		}
		else if( !tok.Icmp( "hue" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "hue", -360.0f, 360.0f, layer.hue );
		}
		else if( !tok.Icmp( "curves" ) )
		{
			float lift = layer.curve.x, gamma = layer.curve.y, gain = layer.curve.z;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves lift", -1.0f, 1.0f, lift )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves gamma", 0.1f, 4.0f, gamma )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves gain", 0.0f, 4.0f, gain ) )
			{
				layer.curve.Set( lift, gamma, gain );
			}
		}
		else
		{
			common->Warning( "material '%s': unknown %s option '%s'; ignored", matName, keyName, tok.c_str() );
		}
	}

	if( !mapName.IsEmpty() )
	{
		textureUsage_t usage = TD_DIFFUSE_SLOT;
		switch( layer.feed )
		{
			case FX_FEED_NORMAL:
				usage = TD_BUMP;
				break;
			case FX_FEED_ROUGHNESS:
			case FX_FEED_METALLIC:
			case FX_FEED_AO:
				usage = TD_SPECULAR_PBR_RMAO;
				break;
			case FX_FEED_SLOT_A:
				usage = TD_SPECULAR_PBR_RMAOD;
				break;
			case FX_FEED_BASECOLOR_RGB:
				usage = TD_DIFFUSE;
				break;
			case FX_FEED_BASECOLOR_A:
			case FX_FEED_RGBA:
			case FX_FEED_EMISSIVE:
			default:
				usage = TD_DIFFUSE_SLOT;
				break;
		}
		layer.image = globalImages->ImageFromFile( mapName.c_str(), TF_DEFAULT, TR_REPEAT, usage );
	}
	return true;
}

static bool R_ParseFxBlendLine( idLexer& src, const char* matName, fxVolumeSpec_t& spec, bool& outExplicitEdgeFeather )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': 'fxBlend' missing mode (add | subtract | overlay | addsub | alpha); ignored", matName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': 'fxBlend' missing mode; ignored", matName );
		return false;
	}
	if( !tok.Icmp( "add" ) )
	{
		spec.blendMode = FX_BLEND_ADD;
	}
	else if( !tok.Icmp( "subtract" ) )
	{
		spec.blendMode = FX_BLEND_SUBTRACT;
	}
	else if( !tok.Icmp( "overlay" ) )
	{
		spec.blendMode = FX_BLEND_OVERLAY;
	}
	else if( !tok.Icmp( "addsub" ) )
	{
		spec.blendMode = FX_BLEND_ADDSUB;
	}
	else if( !tok.Icmp( "alpha" ) )
	{
		spec.blendMode = FX_BLEND_ALPHA;
	}
	else
	{
		common->Warning( "material '%s': unknown fxBlend mode '%s'; ignored", matName, tok.c_str() );
		DrainMaterialLine( src );
		return false;
	}

	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "opacity" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "opacity", 0.0f, 1.0f, spec.opacity );
		}
		else if( !tok.Icmp( "topWarpsBottom" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "topWarpsBottom", 0.0f, 2.0f, spec.topWarpsBottom );
		}
		else if( !tok.Icmp( "depthFeather" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "depthFeather", 0.0f, 1024.0f, spec.depthFeather );
		}
		else if( !tok.Icmp( "edgeFeather" ) )
		{
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "edgeFeather", 0.0f, 0.5f, spec.edgeFeather ) )
			{
				outExplicitEdgeFeather = true;
			}
		}
		else if( !tok.Icmp( "billboard" ) )
		{
			float v = spec.billboard ? 1.0f : 0.0f;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "billboard", 0.0f, 1.0f, v ) )
			{
				spec.billboard = ( v >= 0.5f );
			}
			else
			{
				spec.billboard = true;
			}
		}
		else
		{
			common->Warning( "material '%s': unknown fxBlend option '%s'; ignored", matName, tok.c_str() );
		}
	}
	return true;
}

// ---- WP-SFX1: spriteSheet <cols> <rows> [frameCount] [fps] [crossFade] [loop|once|pingpong|scrub <parm>] ----
static bool R_ParseSpriteSheetLine( idLexer& src, const char* matName, spriteSheetSpec_t*& outSpec )
{
	float colsF = 1.0f;
	float rowsF = 1.0f;
	if( !ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "cols", 1.0f, 64.0f, colsF )
			|| !ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "rows", 1.0f, 64.0f, rowsF ) )
	{
		common->Warning( "material '%s': 'spriteSheet' expects <cols> <rows> [frameCount] [fps] [crossFade] [loop|once|pingpong|scrub <parm>]; ignored", matName );
		DrainMaterialLine( src );
		return false;
	}

	if( outSpec == NULL )
	{
		outSpec = ( spriteSheetSpec_t* )Mem_Alloc( sizeof( spriteSheetSpec_t ), TAG_MATERIAL );
	}
	spriteSheetSpec_t& spec = *outSpec;
	spec.cols = ( uint16 )idMath::ClampInt( 1, 64, idMath::Ftoi( colsF + 0.5f ) );
	spec.rows = ( uint16 )idMath::ClampInt( 1, 64, idMath::Ftoi( rowsF + 0.5f ) );
	const int maxFrames = ( int )spec.cols * ( int )spec.rows;
	spec.frameCount = ( uint16 )maxFrames;
	spec.playMode = SPRITE_PLAY_LOOP;
	spec.crossFade = 0;
	spec.fps = 0.0f;
	spec.phase = 0.0f;
	spec.scrubParm = 0;

	int positionalIdx = 0;
	idToken tok;
	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "crossFade" ) )
		{
			idToken nextTok;
			if( src.ReadTokenOnLine( &nextTok ) )
			{
				if( nextTok.type == TT_NUMBER )
				{
					spec.crossFade = ( nextTok.GetFloatValue() >= 0.5f ) ? 1 : 0;
				}
				else
				{
					src.UnreadToken( &nextTok );
					spec.crossFade = 1;
				}
			}
			else
			{
				spec.crossFade = 1;
			}
		}
		else if( !tok.Icmp( "loop" ) )
		{
			spec.playMode = SPRITE_PLAY_LOOP;
		}
		else if( !tok.Icmp( "once" ) || !tok.Icmp( "clamp" ) )
		{
			spec.playMode = SPRITE_PLAY_ONCE;
		}
		else if( !tok.Icmp( "pingpong" ) )
		{
			spec.playMode = SPRITE_PLAY_PINGPONG;
		}
		else if( !tok.Icmp( "scrub" ) )
		{
			spec.playMode = SPRITE_PLAY_SCRUB;
			float parmF = 0.0f;
			if( ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "scrub parm", 0.0f, ( float )( MAX_ENTITY_SHADER_PARMS - 1 ), parmF ) )
			{
				spec.scrubParm = ( uint8 )idMath::ClampInt( 0, MAX_ENTITY_SHADER_PARMS - 1, idMath::Ftoi( parmF + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "phase" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "phase", -4096.0f, 4096.0f, spec.phase );
		}
		else if( !tok.Icmp( "fps" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "fps", -240.0f, 240.0f, spec.fps );
			positionalIdx = Max( positionalIdx, 2 );
		}
		else if( !tok.Icmp( "frames" ) || !tok.Icmp( "frameCount" ) )
		{
			float fcF = ( float )maxFrames;
			if( ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "frameCount", 1.0f, ( float )maxFrames, fcF ) )
			{
				spec.frameCount = ( uint16 )idMath::ClampInt( 1, maxFrames, idMath::Ftoi( fcF + 0.5f ) );
			}
			positionalIdx = Max( positionalIdx, 1 );
		}
		else if( tok.type == TT_NUMBER || ( tok.type == TT_PUNCTUATION && ( tok == "-" || tok == "+" ) ) )
		{
			src.UnreadToken( &tok );
			if( positionalIdx == 0 )
			{
				float fcF = ( float )maxFrames;
				if( ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "frameCount", 1.0f, ( float )maxFrames, fcF ) )
				{
					spec.frameCount = ( uint16 )idMath::ClampInt( 1, maxFrames, idMath::Ftoi( fcF + 0.5f ) );
				}
				positionalIdx = 1;
			}
			else if( positionalIdx == 1 )
			{
				ReadOptionalClampedFloatOnLine( src, matName, "spriteSheet", "fps", -240.0f, 240.0f, spec.fps );
				positionalIdx = 2;
			}
			else
			{
				src.ReadTokenOnLine( &tok );
				common->Warning( "material '%s': unexpected spriteSheet number '%s'; ignored", matName, tok.c_str() );
			}
		}
		else
		{
			common->Warning( "material '%s': unknown spriteSheet option '%s'; ignored", matName, tok.c_str() );
		}
	}
	spec.frameCount = ( uint16 )idMath::ClampInt( 1, maxFrames, ( int )spec.frameCount );
	return true;
}
// ---- END WP-SFX1 ----

// ---- GX6: GPU procedural fractal material declaration parser ----
static bool R_ReadStrictLiteralFloatOnLine( idLexer& src, float& outVal )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		return false;
	}
	float sign = 1.0f;
	if( tok.type == TT_PUNCTUATION && ( tok == "-" || tok == "+" ) )
	{
		sign = ( tok == "-" ) ? -1.0f : 1.0f;
		if( !src.ReadTokenOnLine( &tok ) )
		{
			return false;
		}
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			return false;
		}
	}
	if( tok.type != TT_NUMBER )
	{
		return false;
	}
	const float v = sign * tok.GetFloatValue();
	if( !( v == v ) || v > 1e9f || v < -1e9f )
	{
		return false;
	}
	outVal = v;
	return true;
}

static bool R_ReadStrictLiteralIntOnLine( idLexer& src, int& outVal )
{
	float f = 0.0f;
	if( !R_ReadStrictLiteralFloatOnLine( src, f ) )
	{
		return false;
	}
	const float r = floorf( f + 0.5f );
	if( fabsf( f - r ) > 1e-5f )
	{
		return false;
	}
	outVal = ( int )r;
	return true;
}

static int R_QuantizeQ12RoundEven( double v )
{
	const double scaled = v * 4096.0;
	const double f = floor( scaled );
	const double frac = scaled - f;
	int64 q = ( int64 )f;
	if( frac > 0.5 || ( frac == 0.5 && ( q & 1LL ) != 0 ) )
	{
		q++;
	}
	if( q < -32768LL )
	{
		q = -32768LL;
	}
	if( q > 32767LL )
	{
		q = 32767LL;
	}
	return ( int )q;
}

static void R_ParseFractalMapLine( idLexer& src, const char* matName, fractalDecl_t*& decl )
{
	if( decl != NULL )
	{
		if( decl->zero == 0 )
		{
			common->Warning( "material '%s': duplicate 'fractalMap' ignored", matName );
			decl->zero = 1;
		}
		DrainMaterialLine( src );
		return;
	}

	auto rejectLine = [&]( const char* reason )
	{
		common->Warning( "material '%s': invalid 'fractalMap' (%s); ignored", matName, reason );
		DrainMaterialLine( src );
		decl = ( fractalDecl_t* )Mem_Alloc( sizeof( fractalDecl_t ), TAG_MATERIAL );
		memset( decl, 0, sizeof( fractalDecl_t ) );
		decl->stageIndex = 0xFFFF;
		decl->zero = 1;
	};

	idToken modeTok;
	if( !src.ReadTokenOnLine( &modeTok ) || modeTok == "{" || modeTok == "}" )
	{
		if( modeTok == "{" || modeTok == "}" )
		{
			src.UnreadToken( &modeTok );
		}
		rejectLine( "missing mode (julia | mandelbrot)" );
		return;
	}

	fractalDecl_t parsed = {};
	parsed.stageIndex = 0xFFFF;
	parsed.zero = 0;

	if( !modeTok.Icmp( "julia" ) )
	{
		parsed.mode = FRACTAL_MODE_JULIA;
		float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
		int periodMs = 0;
		if( !R_ReadStrictLiteralFloatOnLine( src, ax ) ||
				!R_ReadStrictLiteralFloatOnLine( src, ay ) ||
				!R_ReadStrictLiteralFloatOnLine( src, bx ) ||
				!R_ReadStrictLiteralFloatOnLine( src, by ) ||
				!R_ReadStrictLiteralIntOnLine( src, periodMs ) )
		{
			rejectLine( "expected: julia Ax Ay Bx By periodMs iterations palette [centerX centerY halfSpan]" );
			return;
		}
		const int qax = R_QuantizeQ12RoundEven( ( double )ax );
		const int qay = R_QuantizeQ12RoundEven( ( double )ay );
		const int qbx = R_QuantizeQ12RoundEven( ( double )bx );
		const int qby = R_QuantizeQ12RoundEven( ( double )by );
		if( qax < -4096 || qax > 4096 || qay < -4096 || qay > 4096 ||
				qbx < -4096 || qbx > 4096 || qby < -4096 || qby > 4096 )
		{
			rejectLine( "Julia endpoints must be in [-1, 1]" );
			return;
		}
		if( periodMs != 0 && ( periodMs < 200 || periodMs > 60000 || ( periodMs % 200 ) != 0 ) )
		{
			rejectLine( "periodMs must be 0 or a multiple of 200 in [200, 60000]" );
			return;
		}
		parsed.a[0] = ( int16 )qax;
		parsed.a[1] = ( int16 )qay;
		if( periodMs == 0 )
		{
			parsed.b[0] = parsed.a[0];
			parsed.b[1] = parsed.a[1];
			parsed.periodMs = 0;
		}
		else if( qbx == qax && qby == qay )
		{
			parsed.b[0] = parsed.a[0];
			parsed.b[1] = parsed.a[1];
			parsed.periodMs = 0;
		}
		else
		{
			parsed.b[0] = ( int16 )qbx;
			parsed.b[1] = ( int16 )qby;
			parsed.periodMs = ( uint16 )periodMs;
		}
	}
	else if( !modeTok.Icmp( "mandelbrot" ) )
	{
		parsed.mode = FRACTAL_MODE_MANDELBROT;
		parsed.a[0] = 0;
		parsed.a[1] = 0;
		parsed.b[0] = 0;
		parsed.b[1] = 0;
		parsed.periodMs = 0;
	}
	else
	{
		rejectLine( "unknown mode (expected julia or mandelbrot)" );
		return;
	}

	int iterations = 0;
	if( !R_ReadStrictLiteralIntOnLine( src, iterations ) || iterations < 1 || iterations > 32 )
	{
		rejectLine( "iterations must be an integer in [1, 32]" );
		return;
	}
	parsed.iterations = ( byte )iterations;

	idToken palTok;
	if( !src.ReadTokenOnLine( &palTok ) || palTok == "{" || palTok == "}" )
	{
		if( palTok == "{" || palTok == "}" )
		{
			src.UnreadToken( &palTok );
		}
		rejectLine( "missing palette (ember | mono)" );
		return;
	}
	if( !palTok.Icmp( "ember" ) )
	{
		parsed.palette = FRACTAL_PALETTE_EMBER;
	}
	else if( !palTok.Icmp( "mono" ) )
	{
		parsed.palette = FRACTAL_PALETTE_MONO;
	}
	else
	{
		rejectLine( "unknown palette (expected ember or mono)" );
		return;
	}

	// Default complex viewport
	int qcx = ( parsed.mode == FRACTAL_MODE_MANDELBROT ) ? -2048 : 0;
	int qcy = 0;
	int qhs = 6144; // 1.5 in Q12

	idToken optTok;
	if( src.ReadTokenOnLine( &optTok ) )
	{
		if( optTok == "{" || optTok == "}" )
		{
			src.UnreadToken( &optTok );
		}
		else
		{
			src.UnreadToken( &optTok );
			float cx = 0.0f, cy = 0.0f, hs = 0.0f;
			if( !R_ReadStrictLiteralFloatOnLine( src, cx ) ||
					!R_ReadStrictLiteralFloatOnLine( src, cy ) ||
					!R_ReadStrictLiteralFloatOnLine( src, hs ) )
			{
				rejectLine( "optional view triple requires centerX centerY halfSpan" );
				return;
			}
			qcx = R_QuantizeQ12RoundEven( ( double )cx );
			qcy = R_QuantizeQ12RoundEven( ( double )cy );
			qhs = R_QuantizeQ12RoundEven( ( double )hs );
			if( qcx < -8192 || qcx > 8192 || qcy < -8192 || qcy > 8192 )
			{
				rejectLine( "center components must be in [-2, 2]" );
				return;
			}
			if( qhs < 16 || qhs > 8192 )
			{
				rejectLine( "halfSpan must quantize to [16, 8192] Q12 ([1/256, 2.0])" );
				return;
			}
		}
	}

	// Reject trailing tokens on the same line
	idToken extraTok;
	if( src.ReadTokenOnLine( &extraTok ) )
	{
		if( extraTok == "{" || extraTok == "}" )
		{
			src.UnreadToken( &extraTok );
		}
		else
		{
			rejectLine( "unexpected trailing token" );
			return;
		}
	}

	parsed.center[0] = ( int16 )qcx;
	parsed.center[1] = ( int16 )qcy;
	parsed.halfSpan = ( uint16 )qhs;

	decl = ( fractalDecl_t* )Mem_Alloc( sizeof( fractalDecl_t ), TAG_MATERIAL );
	*decl = parsed;
}
// ---- END GX6 ----
// ---- END WP-SPRITE-FX ----

/*
=================
idMaterial::ParseMaterial

The current text pointer is at the explicit text definition of the
Parse it into the global material variable. Later functions will optimize it.

If there is any error during parsing, defaultShader will be set.
=================
*/
void idMaterial::ParseMaterial( idLexer& src )
{
	idToken		token;
	int			s;
	char		buffer[1024];
	const char*	str;
	idLexer		newSrc;
	int			i;

	s = 0;

	numOps = 0;
	numRegisters = EXP_REG_NUM_PREDEFINED;	// leave space for the parms to be copied in
	for( i = 0 ; i < numRegisters ; i++ )
	{
		pd->registerIsTemporary[i] = true;		// they aren't constants that can be folded
	}

	numStages = 0;
	pd->registersAreConstant = true;			// until shown otherwise
	textureRepeat_t	trpDefault = TR_REPEAT;		// allow a global setting for repeat
	bool			warnedForeignKeyword = false;	// qer_* / q3map_* skips warn once per material
	bool			hasExplicitFxEdgeFeather = false; // WP-SFX4: fxSprite defaults edgeFeather to 0 unless explicitly set in fxBlend

	while( 1 )
	{
		if( TestMaterialFlag( MF_DEFAULTED ) )  	// we have a parse error
		{
			return;
		}
		if( !src.ExpectAnyToken( &token ) )
		{
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}

		// end of material definition
		if( token == "}" )
		{
			break;
		}
		else if( !token.Icmp( "qer_editorimage" ) )
		{
			src.ReadTokenOnLine( &token );
			editorImageName = token.c_str();
			src.SkipRestOfLine();
			continue;
		}
		// description
		else if( !token.Icmp( "description" ) )
		{
			src.ReadTokenOnLine( &token );
			desc = token.c_str();
			continue;
		}
		// check for the surface / content bit flags
		else if( CheckSurfaceParm( &token ) )
		{
			continue;
		}

		// polygonOffset
		else if( !token.Icmp( "polygonOffset" ) )
		{
			SetMaterialFlag( MF_POLYGONOFFSET );
			if( !src.ReadTokenOnLine( &token ) )
			{
				polygonOffset = 1;
				continue;
			}
			// explict larger (or negative) offset
			polygonOffset = token.GetFloatValue();
			continue;
		}
		// noshadow
		else if( !token.Icmp( "noShadows" ) )
		{
			SetMaterialFlag( MF_NOSHADOWS );
			continue;
		}
		// ---- TRACK K ( WP-K4 ): the opt-in to screen-space reflections, a word on its own ( plan row 322 ) ----
		else if( !token.Icmp( "ssr" ) )
		{
			SetMaterialFlag( MF_SSR );
			continue;
		}
		// ---- TRACK K end ----
		// ---- WP-PPR0 ( Wave 3C ): the opt-in to pixel-projected planar reflections ----
		else if( !token.Icmp( "ppr" ) )
		{
			SetMaterialFlag( MF_PPR );
			continue;
		}
		// ---- END WP-PPR0 ----
		// ---- GTAO ( 2026-12-03 ): a material's surfaces left out of GTAO, as receivers or as occluders; words on their own ----
		else if( !token.Icmp( "aoNoReceive" ) )
		{
			SetMaterialFlag( MF_AO_NORECEIVE );
			continue;
		}
		else if( !token.Icmp( "aoNoCast" ) )
		{
			SetMaterialFlag( MF_AO_NOCAST );
			continue;
		}
		// ---- GTAO end ----
		else if( !token.Icmp( "suppressInSubview" ) )
		{
			suppressInSubview = true;
			continue;
		}
		else if( !token.Icmp( "portalSky" ) )
		{
			portalSky = true;
			continue;
		}
		// ---- WP-J21: the bloom's gate, a material word: "glow" opens every ambient stage the rule does not shut for
		// good, "noGlow" shuts them all ( it wins over any "glow" ) ----
		else if( !token.Icmp( "glow" ) )
		{
			if( glowKey != GLOW_KEY_NOGLOW )
			{
				glowKey = GLOW_KEY_GLOW;
			}
			continue;
		}
		else if( !token.Icmp( "noGlow" ) )
		{
			glowKey = GLOW_KEY_NOGLOW;
			continue;
		}
		// ---- END WP-J21 ----
		// ---- TRACK T ( WP-T2 ) ----
		else if( !token.Icmp( "noSoftParticle" ) )
		{
			noSoftParticle = true;
			continue;
		}
		else if( !token.Icmp( "softParticle" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_NUMBER )
				{
					const float d = token.GetFloatValue();
					if( d > 0.0f )
					{
						// at least 1, the cvar's own minimum: the shader divides by the distance, so a tiny one
						// would make 1 / D overflow
						softParticleDistance = Max( d, 1.0f );
					}
					else
					{
						src.Warning( "softParticle expects a positive distance" );
					}
				}
				else if( token.type == TT_PUNCTUATION && token == "-" )
				{
					// the lexer hands the sign back as punctuation: read the number after it and drop it too, so
					// the outer loop does not warn twice more, once for the "-" and once for the digits
					src.ReadTokenOnLine( &token );
					src.Warning( "softParticle expects a positive distance" );
				}
				else
				{
					src.UnreadToken( &token );
					src.Warning( "softParticle expects a positive distance" );
				}
			}
			else
			{
				src.Warning( "softParticle expects a positive distance" );
			}
			continue;
		}
		// ---- END TRACK T ----
		// noSelfShadow
		else if( !token.Icmp( "noSelfShadow" ) )
		{
			SetMaterialFlag( MF_NOSELFSHADOW );
			continue;
		}
		// noPortalFog
		else if( !token.Icmp( "noPortalFog" ) )
		{
			SetMaterialFlag( MF_NOPORTALFOG );
			continue;
		}
		// forceShadows allows nodraw surfaces to cast shadows
		else if( !token.Icmp( "forceShadows" ) )
		{
			SetMaterialFlag( MF_FORCESHADOWS );
			continue;
		}
		// overlay / decal suppression
		else if( !token.Icmp( "noOverlays" ) )
		{
			allowOverlays = false;
			continue;
		}
		// moster blood overlay forcing for alpha tested or translucent surfaces
		else if( !token.Icmp( "forceOverlays" ) )
		{
			pd->forceOverlays = true;
			continue;
		}
		// translucent
		else if( !token.Icmp( "translucent" ) )
		{
			coverage = MC_TRANSLUCENT;
			continue;
		}
		// global zero clamp
		else if( !token.Icmp( "zeroclamp" ) )
		{
			trpDefault = TR_CLAMP_TO_ZERO;
			continue;
		}
		// global clamp
		else if( !token.Icmp( "clamp" ) )
		{
			trpDefault = TR_CLAMP;
			continue;
		}
		// global clamp
		else if( !token.Icmp( "alphazeroclamp" ) )
		{
			trpDefault = TR_CLAMP_TO_ZERO;
			continue;
		}
		// forceOpaque is used for skies-behind-windows
		else if( !token.Icmp( "forceOpaque" ) )
		{
			coverage = MC_OPAQUE;
			continue;
		}
		// twoSided
		else if( !token.Icmp( "twoSided" ) )
		{
			cullType = CT_TWO_SIDED;
		}
		// backSided
		else if( !token.Icmp( "backSided" ) )
		{
			cullType = CT_BACK_SIDED;
			// the shadow code doesn't handle this, so just disable shadows.
			// We could fix this in the future if there was a need.
			SetMaterialFlag( MF_NOSHADOWS );
		}
		// foglight
		else if( !token.Icmp( "fogLight" ) )
		{
			fogLight = true;
			continue;
		}
		// blendlight
		else if( !token.Icmp( "blendLight" ) )
		{
			blendLight = true;
			continue;
		}
		// ambientLight
		else if( !token.Icmp( "ambientLight" ) )
		{
			ambientLight = true;
			continue;
		}
		// mirror
		else if( !token.Icmp( "mirror" ) )
		{
			sort = SS_SUBVIEW;
			coverage = MC_OPAQUE;
			subViewType = SUBVIEW_MIRROR;
			continue;
		}
		// direct portal
		else if( !token.Icmp( "directPortal" ) )
		{
			sort = SS_SUBVIEW;
			coverage = MC_OPAQUE;
			subViewType = SUBVIEW_DIRECT_PORTAL;
			continue;
		}
		// noFog
		else if( !token.Icmp( "noFog" ) )
		{
			noFog = true;
			continue;
		}
		// unsmoothedTangents
		else if( !token.Icmp( "unsmoothedTangents" ) )
		{
			unsmoothedTangents = true;
			continue;
		}
		else if( !token.Icmp( "origin" ) )
		{
			SetMaterialFlag( MF_ORIGIN );
			contentFlags = CONTENTS_ORIGIN;
			continue;
		}
		// RB: mikktspace
		else if( !token.Icmp( "mikktspace" ) )
		{
			mikktspace = true;
			continue;
		}
		else if( !token.Icmp( "unlit" ) )
		{
			SetMaterialFlag( MF_UNLIT );
			continue;
		}
		// forward
		else if( !token.Icmp( "forward" ) )
		{
			SetMaterialFlag( MF_FORWARD );
			// forward [ n ]: the optional tag on the same line routes the surface by hand. The parse stores the number
			// and gives it no meaning ( this file is also in rbdmap ): the light lists' switch reads it, and counts and
			// warns about a value it does not know, so a new tag value never touches this file
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_NUMBER )
				{
					forwardTag = ( byte )idMath::ClampInt( 0, 255, token.GetIntValue() );	// a value past a byte must not wrap onto a tag that exists
				}
				else
				{
					src.UnreadToken( &token );
				}
			}
			continue;
		}
		// ---- MS ( A2 ) ----
		else if( !token.Icmp( "anisotropy" ) )
		{
			float sign = 1.0f;
			bool haveNumber = false;
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( src.ReadTokenOnLine( &token ) )
					{
						if( token.type == TT_NUMBER )
						{
							haveNumber = true;
						}
						else
						{
							src.UnreadToken( &token );
						}
					}
				}
				else if( token.type == TT_NUMBER )
				{
					haveNumber = true;
				}
				else
				{
					src.UnreadToken( &token );
				}
			}
			if( !haveNumber )
			{
				common->Warning( "material '%s': anisotropy expects a number in -1 .. 1", GetName() );
			}
			else
			{
				const float val = sign * token.GetFloatValue();
				float clamped = 0.0f;
				if( val == val )
				{
					clamped = idMath::ClampFloat( -1.0f, 1.0f, val );
				}
				if( !( val >= -1.0f && val <= 1.0f ) )
				{
					common->Warning( "material '%s': anisotropy %g clamped to -1 .. 1", GetName(), val );
				}
				anisotropy = clamped;
			}
			continue;
		}
		// ---- END MS ----
		// ---- WP-RETRO ( Wave 1A ): "retroreflective [weight] [falloff] [dispersion]" ( Portsmouth et al.,
		// JCGT 2026 ): the minimal retroreflective microfacet lobe, drawn when r_retroreflective is on. The three
		// parms are optional and 0 .. 1 ( the lexer splits a leading sign from its number, as for anisotropy ) ----
		else if( !token.Icmp( "retroreflective" ) )
		{
			SetMaterialFlag( MF_RETROREFLECTIVE );
			retroWeight = 1.0f;
			retroFalloff = 1.0f;
			retroDispersion = 0.0f;
			float* parms[3] = { &retroWeight, &retroFalloff, &retroDispersion };
			const char* names[3] = { "weight", "falloff", "dispersion" };
			for( int k = 0; k < 3; k++ )
			{
				if( !src.ReadTokenOnLine( &token ) )
				{
					break;
				}
				float sign = 1.0f;
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					const idStr signTok = token;
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &token ) )
					{
						common->Warning( "material '%s': trailing '%s' in retroreflective %s", GetName(), signTok.c_str(), names[k] );
						break;
					}
					if( token.type != TT_NUMBER )
					{
						common->Warning( "material '%s': unexpected '%s %s' in retroreflective %s", GetName(), signTok.c_str(), token.c_str(), names[k] );
						src.UnreadToken( &token );
						break;
					}
				}
				if( token.type != TT_NUMBER )
				{
					src.UnreadToken( &token );
					break;
				}
				const float val = sign * token.GetFloatValue();
				float clamped = 0.0f;
				if( val == val )
				{
					clamped = idMath::ClampFloat( 0.0f, 1.0f, val );
				}
				if( !( val >= 0.0f && val <= 1.0f ) )
				{
					common->Warning( "material '%s': retroreflective %s %g clamped to 0 .. 1", GetName(), names[k], val );
				}
				*parms[k] = clamped;
			}
			continue;
		}
		// ---- WP-SLOT ( Wave 4A ): mutually exclusive _rmaod alpha slot usage ----
		else if( !token.Icmp( "slot" ) )
		{
			if( pd->hasSlot )
			{
				common->Warning( "material '%s': duplicate 'slot' declaration; ignored", GetName() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
				continue;
			}
			pd->hasSlot = true;
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'slot' missing sub-mode", GetName() );
				continue;
			}
			if( !token.Icmp( "offset" ) )
			{
				float depth = 0.03f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "slot offset", "depth", 0.0f, 0.25f, depth );
				slotMode = SLOT_OFFSET;
				slotParms.Set( depth, 0.0f, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "pom" ) )
			{
				float depth = 0.04f;
				float minSteps = 8.0f;
				float maxSteps = 16.0f;
				float shadowStrength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "depth", 0.0f, 0.25f, depth ) )
				{
					if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "minSteps", 4.0f, 32.0f, minSteps ) )
					{
						maxSteps = Max( minSteps, maxSteps );
						if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "maxSteps", minSteps, 32.0f, maxSteps ) )
						{
							ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "shadowStrength", 0.0f, 1.0f, shadowStrength );
						}
					}
				}
				slotMode = SLOT_POM;
				slotParms.Set( depth, minSteps, maxSteps, shadowStrength );
			}
			else if( !token.Icmp( "curvature" ) )
			{
				float concave = 1.0f;
				float convex = 0.5f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot curvature", "concave", 0.0f, 4.0f, concave ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "slot curvature", "convex", 0.0f, 4.0f, convex );
				}
				slotMode = SLOT_CURVATURE;
				slotParms.Set( concave, convex, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "caustics" ) )
			{
				float strength = 1.0f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "slot caustics", "strength", 0.0f, 1.0f, strength );
				slotMode = SLOT_CAUSTICS;
				slotParms.Set( strength, 0.0f, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "sss" ) )
			{
				float strength = 1.0f;
				float bleed = 0.3f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot sss", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "slot sss", "bleed", 0.0f, 1.0f, bleed );
				}
				slotMode = SLOT_SSS;
				slotParms.Set( strength, bleed, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "blend" ) )
			{
				common->Warning( "material '%s': 'slot blend' is superseded by 'dualHeightBlend'; ignored", GetName() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
			}
			else
			{
				common->Warning( "material '%s': unknown slot mode '%s'; ignored", GetName(), token.c_str() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
			}
			continue;
		}
		// ---- END WP-SLOT ----
		// ---- WP-BC7-SLOTS ( Stage 2 ): blanket metallic, BaseColor.a diffuseSlot & RMAO.g specSlot ( Material.h has the
		// 3-slot channel block ). Colours r g b are sRGB 0 .. 1 ( as a colour picker shows them ) and stored linear;
		// every float is clamped with a warning; a missing mandatory parm warns and ignores the whole line.
		//   metallic <0..1>
		//     Blanket scalar metalness; required when using specSlot sheen|sss|clearcoat on metallic surfaces ( car paint,
		//     dusty cast iron, lacquered brass ). Also overrides .g if used with specSlot metallic.
		//   diffuseSlot <none | tint r g b [str] | wear r g b [roughShift] [str] | retroreflective>
		//     Requires BC7 source diffuse ( !YCoCg ); tint / wear modify albedo ( and wear raw roughness ) before the
		//     metallic F0 split and Specular AA. diffuseSlot retroreflective requires retroreflective on the material.
		//     Defaults: tint str 1.0; wear roughShift +0.35 ( -1 .. 1 ), str 1.0. Rejected on alphaTest materials.
		//   specSlot <metallic | sheen r g b [rough] [str] | sss [str] [bleed] | clearcoat [str] [rough]>
		//     specSlot sss allows combining SSS on .g with POM/offset on .a; conflicts with slot sss ( warn and keep
		//     slot sss, likewise subsurface / body transmission ). Defaults: sheen rough 0.5 ( 0.05 .. 1 ), str 1.0;
		//     sss str 1.0, bleed 0.3; clearcoat str 1.0, rough 0.08 ( 0.045 .. 1 ).
		//     A sheen / sss / clearcoat strength of 0 stays that mode: spec.g is still not metalness.
		// Parse re-checks all three against the final material ( translucent, unlit, dual-layer, decal normals, refract,
		// no diffuse / specular stage ) ----
		else if( !token.Icmp( "metallic" ) )
		{
			float metal = 0.0f;
			if( !ReadOptionalClampedFloatOnLine( src, GetName(), "metallic", "value", 0.0f, 1.0f, metal ) )
			{
				common->Warning( "material '%s': 'metallic' expects a number in 0 .. 1; ignored", GetName() );
				DrainMaterialLine( src );
				continue;
			}
			metallicOverride = metal;
			DrainMaterialLineWarnTrailing( src, GetName(), "metallic" );
			continue;
		}
		else if( !token.Icmp( "diffuseSlot" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'diffuseSlot' missing mode ( none | tint | wear | retroreflective ); ignored", GetName() );
				continue;
			}
			if( !token.Icmp( "none" ) )
			{
				diffuseSlotMode = DIFFUSE_SLOT_NONE;
				diffuseSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot none" );
			}
			else if( !token.Icmp( "tint" ) )
			{
				idVec3 tintLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "diffuseSlot tint", tintLinear ) )
				{
					common->Warning( "material '%s': 'diffuseSlot tint' expects r g b ( sRGB 0 .. 1 ) [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float strength = 1.0f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot tint", "strength", 0.0f, 1.0f, strength );
				diffuseSlotMode = DIFFUSE_SLOT_TINT;
				diffuseSlotParms.Set( tintLinear.x, tintLinear.y, tintLinear.z, strength );
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot tint" );
			}
			else if( !token.Icmp( "wear" ) )
			{
				idVec3 wearLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "diffuseSlot wear", wearLinear ) )
				{
					common->Warning( "material '%s': 'diffuseSlot wear' expects r g b ( sRGB 0 .. 1 ) [roughShift] [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float roughShift = 0.35f;
				float strength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot wear", "roughShift", -1.0f, 1.0f, roughShift ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot wear", "strength", 0.0f, 1.0f, strength );
				}
				// w = float( ( strQ << 12 ) | shiftQ ), exact in float ( < 2^24 ). shiftQ maps -1 .. 1 onto 0 .. 4094 so a
				// shift of 0.0 lands on 2047 exactly ( 4095 would put 0.0 between two codes )
				const uint32 strQ = R_MaterialSlotQuant12( strength, 4095.0f );
				const uint32 shiftQ = R_MaterialSlotQuant12( roughShift * 0.5f + 0.5f, 4094.0f );
				diffuseSlotMode = DIFFUSE_SLOT_WEAR;
				diffuseSlotParms.Set( wearLinear.x, wearLinear.y, wearLinear.z, ( float )( ( strQ << 12u ) | shiftQ ) );
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot wear" );
			}
			else if( !token.Icmp( "retroreflective" ) )
			{
				// weight / falloff / dispersion come from the material's own `retroreflective` line
				diffuseSlotMode = DIFFUSE_SLOT_RETRO;
				diffuseSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot retroreflective" );
			}
			else
			{
				common->Warning( "material '%s': unknown diffuseSlot mode '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
			}
			continue;
		}
		else if( !token.Icmp( "specSlot" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'specSlot' missing mode ( metallic | sheen | sss | clearcoat ); ignored", GetName() );
				continue;
			}
			if( !token.Icmp( "metallic" ) )
			{
				specGSlotMode = SPEC_G_SLOT_METALLIC;
				specGSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot metallic" );
			}
			else if( !token.Icmp( "sheen" ) )
			{
				idVec3 sheenLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "specSlot sheen", sheenLinear ) )
				{
					common->Warning( "material '%s': 'specSlot sheen' expects r g b ( sRGB 0 .. 1 ) [roughness] [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float rough = 0.5f;
				float strength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sheen", "roughness", 0.05f, 1.0f, rough ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sheen", "strength", 0.0f, 1.0f, strength );
				}
				// x = float( ( rQ << 12 ) | gQ ), y = float( ( bQ << 12 ) | roughQ ), z = strength, w = scalar metal ( Parse )
				const uint32 rQ = R_MaterialSlotQuant12( sheenLinear.x, 4095.0f );
				const uint32 gQ = R_MaterialSlotQuant12( sheenLinear.y, 4095.0f );
				const uint32 bQ = R_MaterialSlotQuant12( sheenLinear.z, 4095.0f );
				const uint32 roughQ = R_MaterialSlotQuant12( idMath::ClampFloat( 0.05f, 1.0f, rough ), 4095.0f );
				specGSlotMode = SPEC_G_SLOT_SHEEN;
				specGSlotParms.Set( ( float )( ( rQ << 12u ) | gQ ), ( float )( ( bQ << 12u ) | roughQ ), strength, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot sheen" );
			}
			else if( !token.Icmp( "sss" ) )
			{
				float strength = 1.0f;
				float bleed = 0.3f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sss", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sss", "bleed", 0.0f, 1.0f, bleed );
				}
				specGSlotMode = SPEC_G_SLOT_SSS;
				specGSlotParms.Set( strength, bleed, 0.0f, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot sss" );
			}
			else if( !token.Icmp( "clearcoat" ) )
			{
				float strength = 1.0f;
				float rough = 0.08f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot clearcoat", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot clearcoat", "roughness", 0.045f, 1.0f, rough );
				}
				specGSlotMode = SPEC_G_SLOT_CLEARCOAT;
				specGSlotParms.Set( strength, idMath::ClampFloat( 0.045f, 1.0f, rough ), 0.0f, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot clearcoat" );
			}
			else
			{
				common->Warning( "material '%s': unknown specSlot mode '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
			}
			continue;
		}
		// ---- END WP-BC7-SLOTS ----
		// ---- WP-SPRITE-FX ( Stage 4 ) + WP-SFX1 / WP-SFX4: 2-slot FX sandwich & animated 2D sprite sheet ----
		else if( !token.Icmp( "spriteSheet" ) )
		{
			if( R_ParseSpriteSheetLine( src, GetName(), spriteSheetSpec ) )
			{
				pd->registersAreConstant = false;
			}
			continue;
		}
		else if( !token.Icmp( "fxSprite" ) )
		{
			R_ParseFxSpriteLine( src, GetName(), *R_EnsureFxVolumeSpec( fxVolumeSpec ) );
			continue;
		}
		else if( !token.Icmp( "fxBottom" ) )
		{
			R_ParseFxLayerLine( src, GetName(), "fxBottom", R_EnsureFxVolumeSpec( fxVolumeSpec )->bottom );
			continue;
		}
		else if( !token.Icmp( "fxTop" ) )
		{
			R_ParseFxLayerLine( src, GetName(), "fxTop", R_EnsureFxVolumeSpec( fxVolumeSpec )->top );
			continue;
		}
		else if( !token.Icmp( "fxBlend" ) )
		{
			R_ParseFxBlendLine( src, GetName(), *R_EnsureFxVolumeSpec( fxVolumeSpec ), hasExplicitFxEdgeFeather );
			continue;
		}
		// ---- END WP-SPRITE-FX ----
		// ---- GX6: GPU procedural fractal material directive ----
		else if( !token.Icmp( "fractalMap" ) )
		{
			R_ParseFractalMapLine( src, GetName(), fractalDecl );
			continue;
		}
		// ---- END GX6 ----
		// ---- WP-J16 ( Wave 4A ): top-level water/transmitter surface "caustics [amp]" ----
		else if( !token.Icmp( "caustics" ) )
		{
			float amp = 1.0f;
			ReadOptionalClampedFloatOnLine( src, GetName(), "caustics", "amp", 0.0f, 4.0f, amp );
			if( amp > 0.0f )
			{
				causticSurfaceAmp = amp;
				SetMaterialFlag( MF_CAUSTICS );
				SetMaterialFlag( MF_NOSHADOWS );
			}
			else
			{
				causticSurfaceAmp = 0.0f;
			}
			continue;
		}
		// ---- END WP-J16 ----
		// ---- WP-SSS0 ( Wave 4B ): Kulla-Conty subsurface profile "subsurface <Cr> <Cg> <Cb> <mfp> [g]" ----
		else if( !token.Icmp( "subsurface" ) )
		{
			float cr = 0.5f, cg = 0.5f, cb = 0.5f, mfp = 1.0f, g = 0.0f;
			const bool ok = ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cr", 0.001f, 0.999f, cr )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cg", 0.001f, 0.999f, cg )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cb", 0.001f, 0.999f, cb )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "mfp", 0.01f, 64.0f, mfp );
			if( !ok )
			{
				common->Warning( "material '%s': 'subsurface' expects <Cr> <Cg> <Cb> <mfp> [g]; ignored", GetName() );
				DrainMaterialLine( src );
				continue;
			}
			ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "g", -0.85f, 0.85f, g );
			DrainMaterialLine( src );

			const float C[3] = { cr, cg, cb };
			idVec3 alphaVec, sigmaTrVec, slabAVec;
			const float sigmaT = 1.0f / Max( mfp, 0.01f );
			for( int c = 0; c < 3; c++ )
			{
				const float cc = C[c];
				const float S = 4.09712f + 4.20863f * cc - idMath::Sqrt( 9.59217f + 41.6808f * cc + 17.7126f * cc * cc );
				const float s2 = S * S;
				const float alpha = idMath::ClampFloat( 0.0f, 0.999f, ( 1.0f - s2 ) / Max( 1.0f - g * s2, 1e-4f ) );
				const float effExt = idMath::Sqrt( Max( 3.0f * ( 1.0f - alpha ) * ( 1.0f - g * alpha ), 1e-4f ) );
				const float sq = idMath::Sqrt( Max( 1.0f - alpha, 0.0f ) );
				alphaVec[c] = alpha;
				sigmaTrVec[c] = sigmaT * effExt;
				slabAVec[c] = ( 1.0f - sq ) / ( 1.554f * sq + 1.0f );
			}
			sssProfile.sigmaTr_g.Set( sigmaTrVec.x, sigmaTrVec.y, sigmaTrVec.z, g );
			sssProfile.alpha_sigmaT.Set( alphaVec.x, alphaVec.y, alphaVec.z, sigmaT );
			sssProfile.slabA_dMin.Set( slabAVec.x, slabAVec.y, slabAVec.z, 0.08f );
			sssProfile.color_mode.Set( cr, cg, cb, 1.0f );
			hasSubsurface = true;
			continue;
		}
		// ---- END WP-SSS0 ----
		// ---- WP-J14 ( Wave 4B ): four-class thin transmission "transmission <skin|leaf|thin|glass> [strength] [thickness]" ----
		else if( !token.Icmp( "transmission" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'transmission' missing class (skin|leaf|thin|glass); ignored", GetName() );
				continue;
			}
			materialTransClass_t cls = TRANS_NONE;
			if( !token.Icmp( "skin" ) )
			{
				cls = TRANS_SKIN;
			}
			else if( !token.Icmp( "leaf" ) )
			{
				cls = TRANS_LEAF;
			}
			else if( !token.Icmp( "thin" ) )
			{
				cls = TRANS_THIN;
			}
			else if( !token.Icmp( "glass" ) )
			{
				cls = TRANS_GLASS;
			}
			else
			{
				common->Warning( "material '%s': unknown transmission class '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
				continue;
			}

			float strength = 0.75f;
			float thickness = ( cls == TRANS_GLASS ) ? 0.0f : ( ( cls == TRANS_SKIN ) ? 0.6f : 0.25f );
			if( ReadOptionalClampedFloatOnLine( src, GetName(), "transmission", "strength", 0.0f, 1.0f, strength ) && cls != TRANS_GLASS )
			{
				ReadOptionalClampedFloatOnLine( src, GetName(), "transmission", "thickness", 0.05f, 16.0f, thickness );
			}
			DrainMaterialLine( src );
			if( strength <= 0.0f )
			{
				transClass = TRANS_NONE;
				transStrength = 0.0f;
				transThickness = 0.0f;
			}
			else
			{
				transClass = cls;
				transStrength = strength;
				transThickness = ( cls == TRANS_GLASS ) ? 0.0f : thickness;
			}
			continue;
		}
		// ---- END WP-J14 ----
		// ---- WP-DEC1 ( Wave 3A / H5 ): "decalNormals [roughness]" - this material is a decal that stamps the
		// G-buffer's _currentNormals before GTAO and SSR run. The optional roughness is 0 .. 1: with it, the stamp
		// also writes the roughness channel of the normal buffer ( a read-modify-write of the surface's own value ),
		// without it the stamp is normal-only and keeps the surface's roughness ( the lexer splits a leading sign
		// from its number, as for retroreflective ) ----
		else if( !token.Icmp( "decalNormals" ) )
		{
			SetMaterialFlag( MF_DECAL_NORMALS );
			decalRoughness = -1.0f;		// normal-only unless a roughness follows on this line
			if( !src.ReadTokenOnLine( &token ) )
			{
				continue;
			}
			float sign = 1.0f;
			if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
			{
				const idStr signTok = token;
				sign = ( token == "-" ) ? -1.0f : 1.0f;
				if( !src.ReadTokenOnLine( &token ) )
				{
					common->Warning( "material '%s': trailing '%s' in decalNormals roughness", GetName(), signTok.c_str() );
					continue;
				}
				if( token.type != TT_NUMBER )
				{
					common->Warning( "material '%s': unexpected '%s %s' in decalNormals roughness", GetName(), signTok.c_str(), token.c_str() );
					src.UnreadToken( &token );
					continue;
				}
			}
			if( token.type != TT_NUMBER )
			{
				src.UnreadToken( &token );
				continue;
			}
			const float val = sign * token.GetFloatValue();
			float clamped = 0.0f;
			if( val == val )
			{
				clamped = idMath::ClampFloat( 0.0f, 1.0f, val );
			}
			if( !( val >= 0.0f && val <= 1.0f ) )
			{
				common->Warning( "material '%s': decalNormals roughness %g clamped to 0 .. 1", GetName(), val );
			}
			decalRoughness = clamped;
			continue;
		}
		// ---- END WP-DEC1 ----
		// ---- WP-E1 ( Wave 2C ): "emissive <expression>" - how much light this surface gives off when it is baked.
		// The expression is evaluated per-surface like any other. The finalization in Parse() multiplies it by
		// ( 1 + parm6 ) for the draw and ( 1 + parm10 ) for the bake, so a func_emissive panel can dial a lamp without
		// touching the material ----
		else if( !token.Icmp( "emissive" ) )
		{
			pd->hasEmissive = true;
			pd->emissiveExprReg = ParseExpression( src );
			continue;
		}
		// WP-EMISSIVE-LIGHTS: opt-out of Tier-1 shadow-casting emissive proxy lights (0 MF_* bits)
		else if( !token.Icmp( "noEmissiveLight" ) )
		{
			noEmissiveLight = true;
			continue;
		}
		// "emissiveMask <none|gloss|rough|spec> [strength]": which channel of the material's own specular map to modulate
		// the emission by, and how hard. The map is read at the glow stage's coordinates, and its meaning is resolved at
		// draw and bake time ( idMaterial::ResolveEmissiveMask ), because a _s map can be upgraded to RMAO on load ----
		else if( !token.Icmp( "emissiveMask" ) )
		{
			idStr modeName;
			if( src.ReadTokenOnLine( &token ) )
			{
				modeName = token.c_str();
			}
			int mode = EMISSIVE_MASK_AUTO;
			if( !modeName.Icmp( "none" ) )
			{
				mode = EMISSIVE_MASK_NONE;
			}
			else if( !modeName.Icmp( "gloss" ) )
			{
				mode = EMISSIVE_MASK_GLOSS;
			}
			else if( !modeName.Icmp( "rough" ) )
			{
				mode = EMISSIVE_MASK_ROUGH;
			}
			else if( !modeName.Icmp( "spec" ) )
			{
				mode = EMISSIVE_MASK_SPEC;
			}
			if( mode == EMISSIVE_MASK_AUTO )
			{
				common->Warning( "material '%s': unknown emissiveMask mode '%s'", GetName(), modeName.c_str() );
				src.SkipRestOfLine();
				continue;
			}
			// the optional strength is 0 .. 1 ( the lexer splits a leading sign from its number, as for retroreflective )
			float strength = ( mode == EMISSIVE_MASK_NONE ) ? 0.0f : 1.0f;
			if( src.ReadTokenOnLine( &token ) )
			{
				do
				{
					float sign = 1.0f;
					if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
					{
						const idStr signTok = token;
						sign = ( token == "-" ) ? -1.0f : 1.0f;
						if( !src.ReadTokenOnLine( &token ) )
						{
							common->Warning( "material '%s': trailing '%s' in emissiveMask strength", GetName(), signTok.c_str() );
							break;
						}
						if( token.type != TT_NUMBER )
						{
							common->Warning( "material '%s': unexpected '%s %s' in emissiveMask strength", GetName(), signTok.c_str(), token.c_str() );
							src.UnreadToken( &token );
							break;
						}
					}
					if( token.type != TT_NUMBER )
					{
						src.UnreadToken( &token );
						break;
					}
					const float val = sign * token.GetFloatValue();
					if( !( val >= 0.0f && val <= 1.0f ) )
					{
						common->Warning( "material '%s': emissiveMask strength %g clamped to 0 .. 1", GetName(), val );
					}
					strength = ( val == val ) ? idMath::ClampFloat( 0.0f, 1.0f, val ) : 0.0f;
				}
				while( false );
			}
			pd->hasEmissiveMask = true;
			pd->emissiveMaskMode = ( byte )mode;
			pd->emissiveMaskStrength = strength;
			continue;
		}
		// ---- END WP-E1 ----
		// lightFallofImage <imageprogram>
		// specifies the image to use for the third axis of projected
		// light volumes
		else if( !token.Icmp( "lightFalloffImage" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr	copy;

			copy = str;	// so other things don't step on it
			lightFalloffImage = globalImages->ImageFromFile( copy, TF_DEFAULT, TR_CLAMP /* TR_CLAMP_TO_ZERO */, TD_DEFAULT );
			continue;
		}
		// guisurf <guifile> | guisurf entity
		// an entity guisurf must have an idUserInterface
		// specified in the renderEntity
		else if( !token.Icmp( "guisurf" ) )
		{
			src.ReadTokenOnLine( &token );
			if( !token.Icmp( "entity" ) )
			{
				entityGui = 1;
			}
			else if( !token.Icmp( "entity2" ) )
			{
				entityGui = 2;
			}
			else if( !token.Icmp( "entity3" ) )
			{
				entityGui = 3;
			}
			else
			{
#if !defined( DMAP )
				gui = uiManager->FindGui( token.c_str(), true );
#endif
			}
			continue;
		}
		// sort
		else if( !token.Icmp( "sort" ) )
		{
			ParseSort( src );
			continue;
		}
		else if( !token.Icmp( "stereoeye" ) )
		{
			ParseStereoEye( src );
			continue;
		}
		// spectrum <integer>
		else if( !token.Icmp( "spectrum" ) )
		{
			src.ReadTokenOnLine( &token );
			spectrum = atoi( token.c_str() );
			continue;
		}
		// deform < sprite | tube | flare >
		else if( !token.Icmp( "deform" ) )
		{
			ParseDeform( src );
			continue;
		}
		// decalInfo <staySeconds> <fadeSeconds> ( <start rgb> ) ( <end rgb> )
		else if( !token.Icmp( "decalInfo" ) )
		{
			pd->hasDecalInfo = true;
			ParseDecalInfo( src );
			continue;
		}
		// renderbump <args...>
		else if( !token.Icmp( "renderbump" ) )
		{
			src.ParseRestOfLine( renderBump );
			continue;
		}
		// diffusemap for stage shortcut
		else if( !token.Icmp( "diffusemap" ) || !token.Icmp( "basecolormap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend diffusemap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "diffusemap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// specularmap for stage shortcut
		else if( !token.Icmp( "specularmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend specularmap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "specularmap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// RB: rmaomap for stage shortcut
		else if( !token.Icmp( "rmaomap" ) || !token.Icmp( "reflectionmap" )  || !token.Icmp( "pbrmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend rmaomap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "rmaomap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// normalmap for stage shortcut
		else if( !token.Icmp( "bumpmap" ) || !token.Icmp( "normalmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend bumpmap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "bumpmap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// ---- WP-E1 ( Wave 2C ): emissivemap for stage shortcut: the additive ambient stage `emissive' scales ----
		else if( !token.Icmp( "emissivemap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend add\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "emissivemap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// ---- END WP-E1 ----
		// ---- WP-DL0 ( Wave 3D ): One-pass Forward+ Dual-Layer Form (c) keywords ----
		// (WP-RR10 keywords placed immediately before WP-DL0 for clarity)
		else if( !token.Icmp( "flowMap" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			// Linear uncompressed RGBA8 so neutral (0.5, 0.5) never drifts under block compression
			flowMapImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_LOOKUP_TABLE_RGBA );
			SetMaterialFlag( MF_FLOWMAP );
			continue;
		}
		else if( !token.Icmp( "flowNoise" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			flowNoiseImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_SPECULAR_PBR_RMAO );
			continue;
		}
		else if( !token.Icmp( "sludgeMap" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			// TD_DIFFUSE_SLOT keeps sRGB albedo RGB + linear alpha depth/density channel
			sludgeMapImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_DIFFUSE_SLOT );
			SetMaterialFlag( MF_SLUDGE );
			continue;
		}
		else if( !token.Icmp( "flowParams" ) )
		{
			float speed = 0.15f;
			float interval = 1.0f;
			float uvScale = 1.0f;
			float bumpScale = 1.0f;
			if( ReadOptionalClampedFloatOnLine( src, GetName(), "flowParams", "speed", -16.0f, 16.0f, speed ) )
			{
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "flowParams", "interval", 0.05f, 64.0f, interval ) )
				{
					if( ReadOptionalClampedFloatOnLine( src, GetName(), "flowParams", "uvScale", 0.01f, 64.0f, uvScale ) )
					{
						ReadOptionalClampedFloatOnLine( src, GetName(), "flowParams", "bumpScale", 0.0f, 8.0f, bumpScale );
					}
				}
			}
			flowParams.Set( speed, Max( interval, 0.05f ), uvScale, bumpScale );
			DrainMaterialLineWarnTrailing( src, GetName(), "flowParams" );
			continue;
		}
		else if( !token.Icmp( "sludgeParams" ) )
		{
			float scale = 1.0f;
			float parallax = 0.05f;
			float flowMult = 0.5f;
			float roughness = 0.45f;
			if( ReadOptionalClampedFloatOnLine( src, GetName(), "sludgeParams", "scale", 0.01f, 64.0f, scale ) )
			{
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "sludgeParams", "parallax", 0.0f, 0.5f, parallax ) )
				{
					if( ReadOptionalClampedFloatOnLine( src, GetName(), "sludgeParams", "flowMult", -8.0f, 8.0f, flowMult ) )
					{
						ReadOptionalClampedFloatOnLine( src, GetName(), "sludgeParams", "roughness", 0.04f, 1.0f, roughness );
					}
				}
			}
			sludgeParams.Set( scale, parallax, flowMult, roughness );
			DrainMaterialLineWarnTrailing( src, GetName(), "sludgeParams" );
			continue;
		}
		else if( !token.Icmp( "retroEyeGlow" ) )
		{
			float strength = 2.5f;
			ReadOptionalClampedFloatOnLine( src, GetName(), "retroEyeGlow", "strength", 0.0f, 16.0f, strength );
			retroEyeGlow = strength;
			if( strength > 0.0f )
			{
				SetMaterialFlag( MF_RETRO_EYE_GLOW );
			}
			else
			{
				ClearMaterialFlag( MF_RETRO_EYE_GLOW );
			}
			DrainMaterialLineWarnTrailing( src, GetName(), "retroEyeGlow" );
			continue;
		}
		// ---- END WP-RR10 ----
		else if( !token.Icmp( "bumpmap2" ) || !token.Icmp( "normalmap2" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			dualLayer.bumpImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_BUMP );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "diffusemap2" ) || !token.Icmp( "basecolormap2" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			dualLayer.diffuseImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_DIFFUSE );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "specularmap2" ) || !token.Icmp( "rmaomap2" ) || !token.Icmp( "pbrmap2" ) )
		{
			const bool isRmaoKeyword = ( !token.Icmp( "rmaomap2" ) || !token.Icmp( "pbrmap2" ) );
			const idStr imgName = R_ParsePastImageProgram( src );
			textureUsage_t td2 = TD_SPECULAR;
			if( idStr::FindText( imgName, "_rmaod", false ) != -1 )
			{
				td2 = TD_SPECULAR_PBR_RMAOD;
				dualLayer.hasRmaodB = true;
			}
			else if( isRmaoKeyword || idStr::FindText( imgName, "_rmao", false ) != -1 )
			{
				td2 = TD_SPECULAR_PBR_RMAO;
				dualLayer.hasRmaodB = false;
			}
			else
			{
				dualLayer.hasRmaodB = false;
			}
			dualLayer.specularImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, td2 );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "dualHeightBlend" ) )
		{
			SetMaterialFlag( MF_DUAL_LAYER );
			int numParsed = 0;
			while( src.ReadTokenOnLine( &token ) )
			{
				if( !token.Icmp( "red" ) )
				{
					dualLayer.blendFromRed = true;
					continue;
				}
				if( !token.Icmp( "alpha" ) )
				{
					dualLayer.blendFromRed = false;
					continue;
				}
				float sign = 1.0f;
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &token ) || token.type != TT_NUMBER )
					{
						break;
					}
				}
				if( token.type != TT_NUMBER )
				{
					src.UnreadToken( &token );
					break;
				}
				const float val = sign * token.GetFloatValue();
				if( numParsed == 0 )
				{
					dualLayer.heightSharpness = ( val == val ) ? idMath::ClampFloat( 0.01f, 0.45f, val ) : 0.15f;
				}
				else if( numParsed == 1 )
				{
					dualLayer.heightBias = ( val == val ) ? idMath::ClampFloat( -1.0f, 1.0f, val ) : 0.0f;
				}
				numParsed++;
			}
			continue;
		}
		else if( !token.Icmp( "dualLayerScale" ) )
		{
			auto readFloatOnLine = [&]( float defaultVal, bool& ok ) -> float
			{
				ok = false;
				idToken t;
				if( !src.ReadTokenOnLine( &t ) )
				{
					return defaultVal;
				}
				float sign = 1.0f;
				if( t.type == TT_PUNCTUATION && ( t == "-" || t == "+" ) )
				{
					idToken signTok = t;
					sign = ( t == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &t ) )
					{
						src.Warning( "dualLayerScale: expected number after '%s'", signTok.c_str() );
						return defaultVal;
					}
					if( t.type != TT_NUMBER )
					{
						src.Warning( "dualLayerScale: expected number after '%s'", signTok.c_str() );
						src.UnreadToken( &t );
						return defaultVal;
					}
				}
				if( t.type != TT_NUMBER )
				{
					src.UnreadToken( &t );
					return defaultVal;
				}
				const float v = sign * t.GetFloatValue();
				ok = true;
				return ( v == v && v <= 1e6f && v >= -1e6f ) ? v : defaultVal;
			};
			bool okS = false, okT = false;
			const float sx = readFloatOnLine( 1.0f, okS );
			const float sy = okS ? readFloatOnLine( sx, okT ) : 1.0f;
			if( okS )
			{
				dualLayer.bumpMatrix[0].Set( sx, 0.0f, 0.0f, 0.0f );
				dualLayer.bumpMatrix[1].Set( 0.0f, sy, 0.0f, 0.0f );
				dualLayer.diffuseMatrix[0].Set( sx, 0.0f, 0.0f, 0.0f );
				dualLayer.diffuseMatrix[1].Set( 0.0f, sy, 0.0f, 0.0f );
			}
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "dualLayerDiffuseColor" ) || !token.Icmp( "dualLayerSpecularColor" ) )
		{
			const bool isSpec = ( token.Icmp( "dualLayerSpecularColor" ) == 0 );
			idVec3 col( 1.0f, 1.0f, 1.0f );
			for( int c = 0; c < 3; c++ )
			{
				if( !src.ReadTokenOnLine( &token ) )
				{
					break;
				}
				if( token.type == TT_NUMBER )
				{
					const float v = token.GetFloatValue();
					col[c] = ( v == v && v <= 1e6f && v >= -1e6f ) ? Max( 0.0f, v ) : 1.0f;
				}
				else
				{
					src.UnreadToken( &token );
					break;
				}
			}
			if( isSpec )
			{
				dualLayer.specularColor = col;
			}
			else
			{
				dualLayer.diffuseColor = col;
			}
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		// ---- END WP-DL0 ----
		// DECAL_MACRO for backwards compatibility with the preprocessor macros
		else if( !token.Icmp( "DECAL_MACRO" ) )
		{
			// polygonOffset
			SetMaterialFlag( MF_POLYGONOFFSET );
			polygonOffset = 1;

			// discrete
			surfaceFlags |= SURF_DISCRETE;
			contentFlags &= ~CONTENTS_SOLID;

			// sort decal
			sort = SS_DECAL;

			// noShadows
			SetMaterialFlag( MF_NOSHADOWS );
			continue;
		}

		// motorsep 11-23-2014; material LOD keys that define what LOD iteration the surface falls into
		else if( !token.Icmp( "lod1" ) )
		{
			SetMaterialFlag( MF_LOD1 );
			continue;
		}
		else if( !token.Icmp( "lod2" ) )
		{
			SetMaterialFlag( MF_LOD2 );
			continue;
		}
		else if( !token.Icmp( "lod3" ) )
		{
			SetMaterialFlag( MF_LOD3 );
			continue;
		}
		else if( !token.Icmp( "lod4" ) )
		{
			SetMaterialFlag( MF_LOD4 );
			continue;
		}
		else if( !token.Icmp( "persistentLOD" ) )
		{
			SetMaterialFlag( MF_LOD_PERSISTENT );
			continue;
		}
		else if( token == "{" )
		{
			// create the new stage
			ParseStage( src, trpDefault );
			continue;
		}
		// dmap_<keyword> <args...>: compile-only, dmap parses the arguments, the material keeps the text.
		// These two branches must stay after every explicit keyword, so qer_editorimage and the
		// qer_nocarve infoParm above still win over the prefix skips
		else if( !token.Icmpn( "dmap_", 5 ) )
		{
			dmapKeyword_t& dmapKeyword = dmapArgs.Alloc();
			dmapKeyword.keyword = token;
			src.ParseRestOfLine( dmapKeyword.args );
			continue;
		}
		// editor and Quake 3 compiler keywords from foreign material sources: skipping them instead of
		// defaulting keeps the rest of the material
		else if( !token.Icmpn( "qer_", 4 ) || !token.Icmpn( "q3map_", 6 ) )
		{
			if( !warnedForeignKeyword )
			{
				common->Warning( "material '%s': skipping foreign keyword '%s'", GetName(), token.c_str() );
				warnedForeignKeyword = true;
			}
			src.SkipRestOfLine();
			continue;
		}
		// ---- WP-RR9: GPU procedural wind sway keywords ----
		else if( !token.Icmp( "windSway" ) )
		{
			auto readWindFloat = [&]( float defaultVal ) -> float
			{
				idToken t;
				if( !src.ReadTokenOnLine( &t ) )
				{
					return defaultVal;
				}
				float sign = 1.0f;
				if( t.type == TT_PUNCTUATION && ( t == "-" || t == "+" ) )
				{
					sign = ( t == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &t ) )
					{
						return defaultVal;
					}
				}
				if( t.type != TT_NUMBER )
				{
					src.UnreadToken( &t );
					return defaultVal;
				}
				const float v = sign * t.GetFloatValue();
				return ( v == v ) ? v : defaultVal;
			};
			const float trunkAmp = Max( 0.0f, readWindFloat( 4.0f ) );
			const float branchAmp = Max( 0.0f, readWindFloat( 1.5f ) );
			const float flutterAmp = Max( 0.0f, readWindFloat( 0.4f ) );
			const float heightScale = Max( 1.0f, readWindFloat( 128.0f ) );
			windSwayMode = 1;
			windSwayParms.Set( trunkAmp, branchAmp, flutterAmp, heightScale );
			SetMaterialFlag( MF_WIND_SWAY );
			src.SkipRestOfLine();
			continue;
		}
		else if( !token.Icmp( "windTarp" ) )
		{
			auto readWindFloat = [&]( float defaultVal ) -> float
			{
				idToken t;
				if( !src.ReadTokenOnLine( &t ) )
				{
					return defaultVal;
				}
				float sign = 1.0f;
				if( t.type == TT_PUNCTUATION && ( t == "-" || t == "+" ) )
				{
					sign = ( t == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &t ) )
					{
						return defaultVal;
					}
				}
				if( t.type != TT_NUMBER )
				{
					src.UnreadToken( &t );
					return defaultVal;
				}
				const float v = sign * t.GetFloatValue();
				return ( v == v ) ? v : defaultVal;
			};
			const float amp = Max( 0.0f, readWindFloat( 3.0f ) );
			const float freq = Max( 0.01f, readWindFloat( 2.5f ) );
			windSwayMode = 2;
			windSwayParms.Set( amp, freq, 0.0f, 0.0f );
			SetMaterialFlag( MF_WIND_SWAY );
			src.SkipRestOfLine();
			continue;
		}
		// ---- END WP-RR9 ----
		// ---- SJ4-B (FL7-G): Dry surface fuel material classification (`fuel <kind>`) ----
		else if( !token.Icmp( "fuel" ) )
		{
			idToken kindTok;
			if( !src.ReadTokenOnLine( &kindTok ) )
			{
				surfaceFuelKind = SURF_FUEL_OIL;
			}
			else if( !kindTok.Icmp( "none" ) || !kindTok.Icmp( "0" ) )
			{
				surfaceFuelKind = SURF_FUEL_NONE;
			}
			else if( !kindTok.Icmp( "oil" ) || !kindTok.Icmp( "grease" ) || !kindTok.Icmp( "petrol" ) || !kindTok.Icmp( "gasoline" ) )
			{
				surfaceFuelKind = SURF_FUEL_OIL;
			}
			else if( !kindTok.Icmp( "chemical" ) || !kindTok.Icmp( "slime" ) || !kindTok.Icmp( "solvent" ) || !kindTok.Icmp( "alcohol" ) )
			{
				surfaceFuelKind = SURF_FUEL_CHEMICAL;
			}
			else if( !kindTok.Icmp( "tar" ) || !kindTok.Icmp( "pitch" ) || !kindTok.Icmp( "asphalt" ) )
			{
				surfaceFuelKind = SURF_FUEL_TAR;
			}
			else if( !kindTok.Icmp( "wood" ) || !kindTok.Icmp( "paper" ) || !kindTok.Icmp( "cloth" ) )
			{
				surfaceFuelKind = SURF_FUEL_WOOD;
			}
			else
			{
				common->Warning( "unknown fuel kind '%s' in material '%s', defaulting to oil", kindTok.c_str(), GetName() );
				surfaceFuelKind = SURF_FUEL_OIL;
			}
			DrainMaterialLineWarnTrailing( src, GetName(), "fuel" );
			continue;
		}
		// ---- END SJ4-B ----
		else
		{
			common->Warning( "unknown general material parameter '%s' in '%s'", token.c_str(), GetName() );
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}
	}

	// add _flat or _white stages if needed
	AddImplicitStages();

	// order the diffuse / bump / specular stages properly
	SortInteractionStages();

	// if we need to do anything with normals (lighting or environment mapping)
	// and two sided lighting was asked for, flag
	// shouldCreateBackSides() and change culling back to single sided,
	// so we get proper tangent vectors on both sides

	// we can't just call ReceivesLighting(), because the stages are still
	// in temporary form
	if( cullType == CT_TWO_SIDED )
	{
		for( i = 0 ; i < numStages ; i++ )
		{
			if( pd->parseStages[i].lighting != SL_AMBIENT || pd->parseStages[i].texture.texgen != TG_EXPLICIT || pd->parseStages[i].newStage != NULL )
			{
				if( cullType == CT_TWO_SIDED )
				{
					cullType = CT_FRONT_SIDED;
					shouldCreateBackSides = true;
				}
				break;
			}
		}
	}

	// currently a surface can only have one unique texgen for all the stages on old hardware
	texgen_t firstGen = TG_EXPLICIT;
	for( i = 0; i < numStages; i++ )
	{
		if( pd->parseStages[i].texture.texgen != TG_EXPLICIT )
		{
			if( firstGen == TG_EXPLICIT )
			{
				firstGen = pd->parseStages[i].texture.texgen;
			}
			else if( firstGen != pd->parseStages[i].texture.texgen )
			{
				common->Warning( "material '%s' has multiple stages with a texgen", GetName() );
				break;
			}
		}
	}

	// WP-SFX4 (R2 P2-7): default edgeFeather = 0.0f ONLY for pure-sprite fxSprite volumes (no bottom/top sandwich layers)
	if( fxVolumeSpec != NULL && !hasExplicitFxEdgeFeather && fxVolumeSpec->spriteImage != NULL
			&& fxVolumeSpec->bottom.type == FX_LAYER_NONE && fxVolumeSpec->top.type == FX_LAYER_NONE )
	{
		fxVolumeSpec->edgeFeather = 0.0f;
	}
}
