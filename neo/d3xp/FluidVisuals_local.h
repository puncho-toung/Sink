/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

===========================================================================
*/

#ifndef __FLUID_VISUALS_LOCAL_H__
#define __FLUID_VISUALS_LOCAL_H__

#include "Game_local.h"
#include "FluidVisuals.h"
#include "FluidReactions.h"

inline constexpr float	kFluidMacroTileU		= 128.0f;	// 8 * SJ_FLUID_CELL_SIZE (1.0 UV = 128u world scale)
inline constexpr float	kFluidCellUvStep		= 0.125f;	// 1 / 8 per 16u cell
inline constexpr int	kFluidSubDiv			= 4;		// 4x4 sub-cells per 16u cell -> 4u fine height-field pitch
inline constexpr int	kFluidSubDim			= SJ_FLUID_TILE_DIM * kFluidSubDiv; // 64 sub-cells per 256u tile
inline constexpr float	kFluidSubPitchU			= SJ_FLUID_CELL_SIZE / float( kFluidSubDiv ); // 4.0f
inline constexpr float	kFluidSubUvStep			= kFluidCellUvStep / float( kFluidSubDiv );   // 0.03125f
inline constexpr float	kFluidFineSubdivDistU	= 1024.0f;	// 4u 3D displaced height-field within 1024u of camera
inline constexpr float	kFluidWaveSimDistU		= 1280.0f;	// 60 Hz 2D damped wave solver radius

struct tileWaveState_t
{
	float		curr[kFluidSubDim + 4][kFluidSubDim + 4]{};	// [2..65] interior, [0..1] & [66..67] 2-sample cross-tile halo
	float		prev[kFluidSubDim + 4][kFluidSubDim + 4]{};
	float		next[kFluidSubDim + 4][kFluidSubDim + 4]{};
	uint8_t		openMask[kFluidSubDim + 4][kFluidSubDim + 4]{};
	bool		active			= false;
	int			lastStepMs		= 0;
};

struct tileVisualEntry_t
{
	int				tileX				= 0;
	int				tileY				= 0;
	idRenderModel*	model				= NULL;
	renderEntity_t	re					= {};
	qhandle_t		defHandle			= -1;
	uint32_t		builtStamp			= 0u;
	uint64_t		builtDisplacerHash	= 0ull;
	uint32_t		builtLodEpoch		= 0u;
	tileWaveState_t* wave				= NULL;
	bool			seen				= false;
	bool			hasBuiltOnce		= false;
	bool			hasLava				= false;
	bool			builtFineSubdiv		= false;
	bool			waveDirty			= false;
};

extern const idMaterial* g_fvFluidMaterials[SJ_NUM_LIQUID_ELEMS];

static ID_INLINE int FV_TileHashKey( int tx, int ty )
{
	const uint32_t h = ( static_cast<uint32_t>( tx ) * 73856093u ) ^ ( static_cast<uint32_t>( ty ) * 19349663u );
	return static_cast<int>( h & 0x7FFFFFFFu );
}

static ID_INLINE float FV_FluidSmoothStep( float edge0, float edge1, float x )
{
	if( edge1 <= edge0 )
	{
		return ( x >= edge1 ) ? 1.0f : 0.0f;
	}
	const float t = idMath::ClampFloat( 0.0f, 1.0f, ( x - edge0 ) / ( edge1 - edge0 ) );
	return t * t * ( 3.0f - 2.0f * t );
}

static ID_INLINE float FV_TileClosestDistSqXY( int tileX, int tileY, const idVec3& p )
{
	const float tileSpan = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float x0 = float( tileX ) * tileSpan;
	const float y0 = float( tileY ) * tileSpan;
	const float cx = idMath::ClampFloat( x0, x0 + tileSpan, p.x );
	const float cy = idMath::ClampFloat( y0, y0 + tileSpan, p.y );
	const float dx = cx - p.x;
	const float dy = cy - p.y;
	return dx * dx + dy * dy;
}

static ID_INLINE float FV_TileFurthestDistSqXY( int tileX, int tileY, const idVec3& p )
{
	const float tileSpan = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float x0 = float( tileX ) * tileSpan;
	const float y0 = float( tileY ) * tileSpan;
	const float dx = Max( idMath::Fabs( p.x - x0 ), idMath::Fabs( p.x - ( x0 + tileSpan ) ) );
	const float dy = Max( idMath::Fabs( p.y - y0 ), idMath::Fabs( p.y - ( y0 + tileSpan ) ) );
	return dx * dx + dy * dy;
}

static ID_INLINE uint64_t FV_HashMixU64( uint64_t h, uint64_t v )
{
	h ^= v;
	h *= 1099511628211ull;
	return h;
}

// Signed 2D horizontal distance to a displacer hull at water plane z = surfZ.
// Actors use a rounded horizontal capsule/cylinder (r = 0.48 * Min(hx, hy));
// rigid bodies use a rounded 2D OBB (cornerRadius = Min(2.5, 0.25 * Min(hx, hy))).
static ID_INLINE float FV_EvalDisplacerHullSdf(
	const sjFluidDisplacer_t& disp,
	float wx,
	float wy,
	float surfZ,
	idVec2& outWorld )
{
	const idVec3 delta( wx - disp.origin.x, wy - disp.origin.y, surfZ - disp.origin.z );

	if( disp.isActor )
	{
		const float lx = delta * disp.axis[0];
		const float ly = delta * disp.axis[1];
		const float hx = Max( 1.0f, disp.halfExtents.x );
		const float hy = Max( 1.0f, disp.halfExtents.y );
		const float r = Max( 2.0f, 0.48f * Min( hx, hy ) );
		const float capX = Max( 0.0f, 0.48f * hx - r );
		const float capY = Max( 0.0f, 0.48f * hy - r );
		const float cx = idMath::ClampFloat( -capX, capX, lx );
		const float cy = idMath::ClampFloat( -capY, capY, ly );
		const float rx = lx - cx;
		const float ry = ly - cy;
		const float dist = idMath::Sqrt( rx * rx + ry * ry );

		idVec2 outLocal( 1.0f, 0.0f );
		if( dist > 1.0e-4f )
		{
			outLocal.Set( rx / dist, ry / dist );
		}
		else if( idMath::Fabs( lx ) > 1.0e-4f || idMath::Fabs( ly ) > 1.0e-4f )
		{
			outLocal.Set( lx, ly );
			outLocal.Normalize();
		}
		const idVec3 out3 = disp.axis[0] * outLocal.x + disp.axis[1] * outLocal.y;
		outWorld.Set( out3.x, out3.y );
		if( outWorld.Normalize() <= 1.0e-4f )
		{
			outWorld.Set( 1.0f, 0.0f );
		}
		return dist - r;
	}

	// Pick the two most horizontal local axes (normally axis[0] and axis[1] for upright/tilted bodies;
	// handles crates rolled 90 deg onto their side cleanly without degenerate projection).
	const float az0 = idMath::Fabs( disp.axis[0].z );
	const float az1 = idMath::Fabs( disp.axis[1].z );
	const float az2 = idMath::Fabs( disp.axis[2].z );
	int ax0 = 0;
	int ax1 = 1;
	if( az0 > az2 && az0 >= az1 )
	{
		ax0 = 1;
		ax1 = 2;
	}
	else if( az1 > az2 && az1 > az0 )
	{
		ax0 = 0;
		ax1 = 2;
	}

	const float lx = delta * disp.axis[ax0];
	const float ly = delta * disp.axis[ax1];
	const float hx = Max( 1.0f, disp.halfExtents[ax0] );
	const float hy = Max( 1.0f, disp.halfExtents[ax1] );
	const float cr = Min( 2.5f, 0.25f * Min( hx, hy ) );
	const float ix = Max( 0.0f, hx - cr );
	const float iy = Max( 0.0f, hy - cr );

	const float qx = idMath::Fabs( lx ) - ix;
	const float qy = idMath::Fabs( ly ) - iy;
	const float ox = Max( qx, 0.0f );
	const float oy = Max( qy, 0.0f );
	const float outDist = idMath::Sqrt( ox * ox + oy * oy );
	const float inDist = Min( Max( qx, qy ), 0.0f );
	const float dObb = outDist + inDist - cr;

	float gx = 0.0f;
	float gy = 0.0f;
	if( outDist > 1.0e-4f )
	{
		gx = ( lx >= 0.0f ? 1.0f : -1.0f ) * ( ox / outDist );
		gy = ( ly >= 0.0f ? 1.0f : -1.0f ) * ( oy / outDist );
	}
	else if( qx > qy )
	{
		gx = ( lx >= 0.0f ? 1.0f : -1.0f );
	}
	else
	{
		gy = ( ly >= 0.0f ? 1.0f : -1.0f );
	}

	const idVec3 out3 = disp.axis[ax0] * gx + disp.axis[ax1] * gy;
	outWorld.Set( out3.x, out3.y );
	if( outWorld.Normalize() <= 1.0e-4f )
	{
		outWorld.Set( 1.0f, 0.0f );
	}
	return dObb;
}

static ID_INLINE int FV_FindExportedTileIndex( const idList<sjFluidVisualTile_t>& tiles, const idHashIndex& tileHash, int tx, int ty )
{
	const int key = FV_TileHashKey( tx, ty );
	for( int idx = tileHash.First( key ); idx >= 0; idx = tileHash.Next( idx ) )
	{
		if( tiles[idx].tileX == tx && tiles[idx].tileY == ty )
		{
			return idx;
		}
	}
	return -1;
}

static ID_INLINE bool FV_IsCellCeilingPinned( const sjFluidVisualCell_t& c )
{
	return ( c.ceilingZ > c.floorZ && c.currSurfaceZ >= c.ceilingZ - 0.05f );
}

static ID_INLINE float FV_GetCellCeilingCapZ( const sjFluidVisualCell_t& c )
{
	if( c.ceilingZ > c.floorZ )
	{
		return ( ( c.ceilingZ - c.floorZ ) > 0.5f ) ? ( c.ceilingZ - 0.125f ) : c.ceilingZ;
	}
	return 1.0e30f;
}

static ID_INLINE float FV_GetCellSurfaceZ( const sjFluidVisualCell_t& c )
{
	return ( c.ceilingZ > c.floorZ ) ? Min( c.currSurfaceZ, FV_GetCellCeilingCapZ( c ) ) : c.currSurfaceZ;
}

static ID_INLINE bool FV_CellHasLavaBody( const sjFluidVisualCell_t& c )
{
	return ( c.topElement == SJ_ELEM_LAVA && c.liquidDepth > 0.05f ) ||
		( c.hasLavaLayer && ( c.lavaTopZ - c.lavaBottomZ ) > 0.05f );
}

static ID_INLINE float FV_GetCellLavaBottomZ( const sjFluidVisualCell_t& c )
{
	return c.hasLavaLayer ? c.lavaBottomZ : c.floorZ;
}

static ID_INLINE bool FV_IsCellLavaCeilingPinned( const sjFluidVisualCell_t& c )
{
	if( c.topElement == SJ_ELEM_LAVA )
	{
		return FV_IsCellCeilingPinned( c );
	}
	return ( c.ceilingZ > FV_GetCellLavaBottomZ( c ) && c.lavaTopZ >= c.ceilingZ - 0.05f );
}

static ID_INLINE float FV_GetCellLavaTopZ( const sjFluidVisualCell_t& c )
{
	if( c.topElement == SJ_ELEM_LAVA )
	{
		return FV_GetCellSurfaceZ( c );
	}
	float z = ( c.ceilingZ > c.floorZ ) ? Min( c.lavaTopZ, FV_GetCellCeilingCapZ( c ) ) : c.lavaTopZ;
	const float surfZ = FV_GetCellSurfaceZ( c );
	const float botZ = FV_GetCellLavaBottomZ( c );
	if( surfZ > botZ + 0.20f )
	{
		z = Min( z, surfZ - 0.10f );
	}
	return Max( botZ, z );
}

// FluidVisuals_mesh.cpp
void FV_BuildTileRenderModel(
	const idList<sjFluidVisualTile_t>& allTiles,
	const idHashIndex& exportedTileHash,
	const sjFluidVisualTile_t& tile,
	tileVisualEntry_t& entry,
	const idList<sjFluidDisplacer_t>& allDisplacers,
	const idVec3& lodViewOrigin,
	uint64_t tileDisplacerHash,
	uint32_t lodEpoch,
	int timeMs );

// FluidVisuals_fx.cpp
bool FV_HasActiveStreamHandle();
bool FV_HasEntityCoats();
bool FV_HasAnyActiveFxState();
void FV_ClearFxVisuals();
void FV_UpdateStreamVisuals( const idList<sjFluidVisualStream_t>& streams );
void FV_UpdateUnderwaterMediaVolume( const idVec3& viewOrigin, int timeMs );
void FV_UpdateMediaVolumes( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs, bool hasGasCells );
void FV_UpdateFireAndHeatHaze( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs, bool hasFireOrSteamCells );
void FV_PulseActiveLavaGlowLights( int timeMs );
void FV_UpdateLavaGlowLights( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs );
void FV_UpdateLavaTileShaderParms( int timeMs );
void FV_UpdateEntityCoats( int timeMs );

#endif /* !__FLUID_VISUALS_LOCAL_H__ */
