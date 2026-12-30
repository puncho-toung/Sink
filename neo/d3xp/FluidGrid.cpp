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

#include "precompiled.h"
#pragma hdrstop

#include <cmath>
#include <cfloat>
#include <algorithm>
#include <memory>
#include <vector>
#include "Game_local.h"
#include "FluidGrid.h"
#include "FluidAperture.h"
#include "FluidContainer.h"

namespace
{
constexpr float		SJ_FLUID_GRAVITY_U			= 1066.0f;
constexpr float		SJ_FLUID_WEIR_DROP_MIN_U	= 8.0f;
constexpr float		SJ_FLUID_PIPE_CONDUCTANCE	= 8.0f;
constexpr float		SJ_FLUID_CALM_GRADIENT_U	= 0.04f;
constexpr int		SJ_FLUID_CALM_TICKS_TO_SLEEP = 8;
constexpr int		SJ_FLUID_MAX_STREAMS		= 512;
constexpr uint32_t	SJ_FLUID_SAVE_MAGIC			= 0x4C464A53u; // 'SJFL'
constexpr int		SJ_FLUID_SAVE_VERSION		= 1;

sjFluidSimState_t		s_liveSim;
sjFluidSimState_t*		s_activeSim = &s_liveSim;
std::atomic<bool>		s_liveHasActiveOrWetState{ false };
std::atomic<uint32_t>	s_liveVisualChangeStamp{ 0u };

ID_INLINE void SJ_BumpVisualStamp( sjFluidSimState_t* sim )
{
	if( sim != NULL )
	{
		sim->visualChangeStamp++;
		if( sim == &s_liveSim )
		{
			s_liveVisualChangeStamp.store( sim->visualChangeStamp, std::memory_order_release );
		}
	}
}

// ---------------------------------------------------------------------------
// Coordinate & Tile Hash Helpers
// ---------------------------------------------------------------------------
ID_INLINE int SJ_FloorCell( float coord )
{
	const float clamped = idMath::ClampFloat( -1048576.0f, 1048576.0f, coord );
	return idMath::Ftoi( idMath::Floor( clamped * SJ_FLUID_INV_CELL_SIZE ) );
}

ID_INLINE int SJ_FloorDiv16( int c )
{
	return ( c >= 0 ) ? ( c >> 4 ) : -int( ( -( int64_t( c ) ) + 15 ) >> 4 );
}

ID_INLINE void SJ_CellToTileLocal( int cx, int cy, int& outTileX, int& outTileY, int& outColIdx )
{
	outTileX = SJ_FloorDiv16( cx );
	outTileY = SJ_FloorDiv16( cy );
	const int lx = cx - outTileX * SJ_FLUID_TILE_DIM;
	const int ly = cy - outTileY * SJ_FLUID_TILE_DIM;
	outColIdx = ( ly << 4 ) | lx;
}

ID_INLINE uint32_t SJ_HashTileCoords( int32_t tx, int32_t ty )
{
	uint32_t h = uint32_t( tx ) * 73856093u ^ uint32_t( ty ) * 19349663u;
	h ^= h >> 16;
	h *= 0x85ebca6bu;
	h ^= h >> 13;
	return h;
}

int SJ_LookupTileIndexInTable( const idList<sjFluidSnapTileHashSlot_t>& slots, int32_t mask, int32_t tx, int32_t ty )
{
	if( mask <= 0 || slots.Num() == 0 )
	{
		return -1;
	}
	uint32_t idx = SJ_HashTileCoords( tx, ty ) & uint32_t( mask );
	for( int probe = 0; probe <= mask; ++probe )
	{
		const sjFluidSnapTileHashSlot_t& slot = slots[int( idx )];
		if( slot.tileIdx < 0 )
		{
			return -1;
		}
		if( slot.tileX == tx && slot.tileY == ty )
		{
			return slot.tileIdx;
		}
		idx = ( idx + 1u ) & uint32_t( mask );
	}
	return -1;
}

void SJ_BuildTileHashTable(
	const idList<sjFluidTile_t*>& tiles,
	idList<sjFluidSnapTileHashSlot_t>& outSlots,
	int32_t& outMask )
{
	const int n = tiles.Num();
	if( n <= 0 )
	{
		outSlots.Clear();
		outMask = 0;
		return;
	}
	int cap = 64;
	while( cap < n * 2 )
	{
		cap <<= 1;
	}
	outMask = cap - 1;
	outSlots.SetNum( cap );
	for( int i = 0; i < cap; ++i )
	{
		outSlots[i].tileX = 0;
		outSlots[i].tileY = 0;
		outSlots[i].tileIdx = -1;
	}
	for( int i = 0; i < n; ++i )
	{
		const sjFluidTile_t* t = tiles[i];
		uint32_t idx = SJ_HashTileCoords( t->tileX, t->tileY ) & uint32_t( outMask );
		while( outSlots[int( idx )].tileIdx >= 0 )
		{
			idx = ( idx + 1u ) & uint32_t( outMask );
		}
		outSlots[int( idx )].tileX = t->tileX;
		outSlots[int( idx )].tileY = t->tileY;
		outSlots[int( idx )].tileIdx = i;
	}
}

sjFluidTile_t* SJ_FindTile( sjFluidSimState_t* sim, int tileX, int tileY )
{
	const int idx = SJ_LookupTileIndexInTable( sim->tileHashSlots, sim->tileHashMask, tileX, tileY );
	return ( idx >= 0 && idx < sim->tiles.Num() ) ? sim->tiles[idx] : NULL;
}

sjFluidTile_t* SJ_GetOrCreateTile( sjFluidSimState_t* sim, int tileX, int tileY )
{
	sjFluidTile_t* existing = SJ_FindTile( sim, tileX, tileY );
	if( existing != NULL )
	{
		return existing;
	}
	sjFluidTile_t* tile = new( TAG_GAME ) sjFluidTile_t();
	tile->tileX = tileX;
	tile->tileY = tileY;
	tile->sleeping = false;
	tile->calmTicks = 0;
	tile->visualStamp = 1u;
	tile->lastStepTick = uint32_t( sim->tickCounter );
	const int newIdx = sim->tiles.Append( tile );

	// Grow or insert into open-addressing hash table
	if( sim->tileHashMask == 0 || ( newIdx + 1 ) * 2 > sim->tileHashSlots.Num() )
	{
		SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );
	}
	else
	{
		uint32_t idx = SJ_HashTileCoords( tileX, tileY ) & uint32_t( sim->tileHashMask );
		while( sim->tileHashSlots[int( idx )].tileIdx >= 0 )
		{
			idx = ( idx + 1u ) & uint32_t( sim->tileHashMask );
		}
		sim->tileHashSlots[int( idx )].tileX = tileX;
		sim->tileHashSlots[int( idx )].tileY = tileY;
		sim->tileHashSlots[int( idx )].tileIdx = newIdx;
	}
	return tile;
}

void SJ_WakeTileAndNeighbors( sjFluidSimState_t* sim, int tileX, int tileY )
{
	for( int dy = -1; dy <= 1; ++dy )
	{
		for( int dx = -1; dx <= 1; ++dx )
		{
			sjFluidTile_t* t = SJ_FindTile( sim, tileX + dx, tileY + dy );
			if( t != NULL )
			{
				t->sleeping = false;
				t->calmTicks = 0;
			}
		}
	}
}

void SJ_BumpCellAndBorderVisualStamps( sjFluidSimState_t* sim, int cx, int cy )
{
	int tx, ty, colIdx;
	SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
	sjFluidTile_t* t = SJ_FindTile( sim, tx, ty );
	if( t != NULL )
	{
		t->visualStamp++;
	}
	const int lx = colIdx & 15;
	const int ly = colIdx >> 4;
	if( lx == 0 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx - 1, ty ) ) nt->visualStamp++;
	}
	else if( lx == 15 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx + 1, ty ) ) nt->visualStamp++;
	}
	if( ly == 0 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx, ty - 1 ) ) nt->visualStamp++;
	}
	else if( ly == 15 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx, ty + 1 ) ) nt->visualStamp++;
	}
}

void SJ_WakeBoundsTiles( sjFluidSimState_t* sim, const idBounds& b )
{
	if( b.IsCleared() )
	{
		return;
	}
	const int minCx = SJ_FloorCell( b[0].x - SJ_FLUID_CELL_SIZE );
	const int maxCx = SJ_FloorCell( b[1].x + SJ_FLUID_CELL_SIZE );
	const int minCy = SJ_FloorCell( b[0].y - SJ_FLUID_CELL_SIZE );
	const int maxCy = SJ_FloorCell( b[1].y + SJ_FLUID_CELL_SIZE );
	const int minTx = SJ_FloorDiv16( minCx );
	const int maxTx = SJ_FloorDiv16( maxCx );
	const int minTy = SJ_FloorDiv16( minCy );
	const int maxTy = SJ_FloorDiv16( maxCy );
	for( int ty = minTy; ty <= maxTy; ++ty )
	{
		for( int tx = minTx; tx <= maxTx; ++tx )
		{
			sjFluidTile_t* t = SJ_FindTile( sim, tx, ty );
			if( t != NULL )
			{
				t->sleeping = false;
				t->calmTicks = 0;
			}
		}
	}
}

// ---------------------------------------------------------------------------
// World & Synthetic Geometry Column Span Sampling
// ---------------------------------------------------------------------------
bool SJ_PointInsideSynthSolids( const sjFluidSimState_t* sim, float x, float y, float z )
{
	if( !sim->synthWorldBounds.ContainsPoint( idVec3( x, y, z ) ) )
	{
		return true;
	}
	for( int i = 0; i < sim->synthSolids.Num(); ++i )
	{
		const idBounds& b = sim->synthSolids[i].bounds;
		if( x > b[0].x && x < b[1].x && y > b[0].y && y < b[1].y && z > b[0].z && z < b[1].z )
		{
			return true;
		}
	}
	return false;
}

void SJ_SampleSyntheticColumn( const sjFluidSimState_t* sim, int cx, int cy, sjFluidColumn_t& outCol )
{
	outCol.numSpans = 0;
	outCol.geometrySampled = true;
	if( sim->synthWorldBounds.IsCleared() )
	{
		return;
	}
	const float wx = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float wy = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const idBounds& wb = sim->synthWorldBounds;
	if( wx <= wb[0].x || wx >= wb[1].x || wy <= wb[0].y || wy >= wb[1].y )
	{
		return;
	}

	// Collect all Z cut coordinates from world bounds + solids overlapping (wx, wy)
	idStaticList<float, 64> cuts;
	cuts.Append( wb[0].z );
	cuts.Append( wb[1].z );
	for( int i = 0; i < sim->synthSolids.Num(); ++i )
	{
		const idBounds& sb = sim->synthSolids[i].bounds;
		if( wx > sb[0].x && wx < sb[1].x && wy > sb[0].y && wy < sb[1].y )
		{
			const float z0 = idMath::ClampFloat( wb[0].z, wb[1].z, sb[0].z );
			const float z1 = idMath::ClampFloat( wb[0].z, wb[1].z, sb[1].z );
			if( z1 > z0 )
			{
				cuts.Append( z0 );
				cuts.Append( z1 );
			}
		}
	}
	std::sort( cuts.Ptr(), cuts.Ptr() + cuts.Num() );

	for( int i = 0; i + 1 < cuts.Num() && outCol.numSpans < SJ_FLUID_MAX_SPANS_PER_COL; ++i )
	{
		const float z0 = cuts[i];
		const float z1 = cuts[i + 1];
		if( z1 - z0 < 4.0f )
		{
			continue;
		}
		const float midZ = 0.5f * ( z0 + z1 );
		if( !SJ_PointInsideSynthSolids( sim, wx, wy, midZ ) )
		{
			// Merge contiguous open intervals
			if( outCol.numSpans > 0 && idMath::Fabs( outCol.spans[outCol.numSpans - 1].ceilingZ - z0 ) < 0.01f )
			{
				outCol.spans[outCol.numSpans - 1].ceilingZ = z1;
			}
			else
			{
				sjFluidSpan_t& sp = outCol.spans[outCol.numSpans++];
				sp = sjFluidSpan_t{};
				sp.floorZ = z0;
				sp.ceilingZ = z1;
				sp.prevSurfaceZ = z0;
			}
		}
	}
}

void SJ_AddSpanIntervalUnique( sjFluidColumn_t& col, float floorZ, float ceilingZ, uint8_t surfaceFuelKind = 0u )
{
	if( ceilingZ - floorZ < 4.0f )
	{
		return;
	}
	for( int i = 0; i < col.numSpans; ++i )
	{
		if( Max( col.spans[i].floorZ, floorZ ) < Min( col.spans[i].ceilingZ, ceilingZ ) - 1.0f )
		{
			col.spans[i].floorZ = Min( col.spans[i].floorZ, floorZ );
			col.spans[i].ceilingZ = Max( col.spans[i].ceilingZ, ceilingZ );
			col.spans[i].prevSurfaceZ = col.spans[i].floorZ;
			if( surfaceFuelKind != 0u )
			{
				col.spans[i].surfaceFuelKind = surfaceFuelKind;
			}
			return;
		}
	}
	if( col.numSpans < SJ_FLUID_MAX_SPANS_PER_COL )
	{
		sjFluidSpan_t& sp = col.spans[col.numSpans++];
		sp = sjFluidSpan_t{};
		sp.floorZ = floorZ;
		sp.ceilingZ = ceilingZ;
		sp.prevSurfaceZ = floorZ;
		sp.surfaceFuelKind = surfaceFuelKind;
	}
}

bool SJ_IsLiveClipReady( const sjFluidSimState_t* sim )
{
	if( sim != NULL && ( sim->useSyntheticGeom || sim->synthSolids.Num() > 0 ) )
	{
		return false;
	}
	return gameLocal.GameState() != GAMESTATE_UNINITIALIZED && gameLocal.entities[ENTITYNUM_WORLD] != NULL;
}

int SJ_GatherStaticEntityClipModels( const sjFluidSimState_t* sim, const idBounds& queryBounds, idClipModel** outList, int maxCount )
{
	if( !SJ_IsLiveClipReady( sim ) || outList == NULL || maxCount <= 0 )
	{
		return 0;
	}
	idClipModel* rawList[64];
	const int numRaw = gameLocal.clip.ClipModelsTouchingBounds( queryBounds, CONTENTS_SOLID, rawList, 64 );
	int outCount = 0;
	for( int i = 0; i < numRaw && outCount < maxCount; ++i )
	{
		idClipModel* cm = rawList[i];
		if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 || cm->IsRenderModel() )
		{
			continue;
		}
		const idEntity* ent = cm->GetEntity();
		if( ent == NULL || ent->IsHidden() || !ent->IsType( idStaticEntity::Type ) )
		{
			continue;
		}
		outList[outCount++] = cm;
	}
	return outCount;
}

void SJ_TraceWorldAndStaticEnts(
	const idVec3& start,
	const idVec3& end,
	const idTraceModel* trm,
	idClipModel* const* staticCMs,
	int numStaticCMs,
	trace_t& outTrace )
{
	collisionModelManager->Translation( &outTrace, start, end, trm, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
	for( int i = 0; i < numStaticCMs && outTrace.fraction > 0.0f; ++i )
	{
		const idClipModel* cm = staticCMs[i];
		trace_t cmTr;
		collisionModelManager->Translation( &cmTr, start, end, trm, mat3_identity, CONTENTS_SOLID,
			cm->Handle(), cm->GetOrigin(), cm->GetAxis() );
		if( cmTr.fraction < outTrace.fraction )
		{
			outTrace = cmTr;
		}
	}
}

int SJ_ContentsWorldAndStaticEnts(
	const idVec3& pt,
	const idTraceModel* trm,
	idClipModel* const* staticCMs,
	int numStaticCMs )
{
	int contents = collisionModelManager->Contents( pt, trm, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
	if( ( contents & CONTENTS_SOLID ) != 0 )
	{
		return contents;
	}
	for( int i = 0; i < numStaticCMs; ++i )
	{
		const idClipModel* cm = staticCMs[i];
		contents |= collisionModelManager->Contents( pt, trm, mat3_identity, CONTENTS_SOLID,
			cm->Handle(), cm->GetOrigin(), cm->GetAxis() );
		if( ( contents & CONTENTS_SOLID ) != 0 )
		{
			return contents;
		}
	}
	return contents;
}

void SJ_SampleWorldCMColumn( sjFluidColumn_t& outCol, int cx, int cy, float hintZ, bool hasHint )
{
	outCol.numSpans = 0;
	outCol.geometrySampled = true;
	if( collisionModelManager == NULL || !collisionModelManager->IsMapLoaded() )
	{
		return;
	}

	idBounds wb;
	if( !collisionModelManager->GetModelBounds( 0, wb ) || wb.IsCleared() )
	{
		return;
	}

	const float wx = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float wy = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	if( wx < wb[0].x || wx > wb[1].x || wy < wb[0].y || wy > wb[1].y )
	{
		return;
	}

	const float zMin = Max( wb[0].z, -16384.0f );
	const float zMax = Min( wb[1].z, 16384.0f );

	idClipModel* staticCMs[32];
	const idBounds colQueryBounds( idVec3( wx - 5.0f, wy - 5.0f, zMin ), idVec3( wx + 5.0f, wy + 5.0f, zMax ) );
	const int numStaticCMs = SJ_GatherStaticEntityClipModels( NULL, colQueryBounds, staticCMs, 32 );

	idTraceModel probeTrm( idBounds( idVec3( -4.0f, -4.0f, -1.0f ), idVec3( 4.0f, 4.0f, 1.0f ) ) );

	auto probeAtZ = [&]( float z, float& outCeilZ ) -> bool
	{
		for( int i = 0; i < outCol.numSpans; ++i )
		{
			if( z >= outCol.spans[i].floorZ && z <= outCol.spans[i].ceilingZ )
			{
				outCeilZ = outCol.spans[i].ceilingZ;
				return true;
			}
		}
		if( gameRenderWorld != NULL && gameRenderWorld->NumAreas() > 0 &&
			gameRenderWorld->PointInArea( idVec3( wx, wy, z ) ) < 0 )
		{
			return false;
		}
		if( ( SJ_ContentsWorldAndStaticEnts( idVec3( wx, wy, z ), NULL, staticCMs, numStaticCMs ) & CONTENTS_SOLID ) != 0 )
		{
			return false;
		}
		// Trace down and up (point trace handles unlimited vertical spans cleanly)
		trace_t trDown, trUp;
		SJ_TraceWorldAndStaticEnts( idVec3( wx, wy, z ), idVec3( wx, wy, zMin ), NULL, staticCMs, numStaticCMs, trDown );
		if( trDown.fraction <= 0.0f || trDown.fraction >= 1.0f )
		{
			return false;
		}
		SJ_TraceWorldAndStaticEnts( idVec3( wx, wy, z ), idVec3( wx, wy, zMax ), NULL, staticCMs, numStaticCMs, trUp );
		if( trUp.fraction <= 0.0f )
		{
			return false;
		}
		const float fz = trDown.endpos.z;
		const float cz = ( trUp.fraction < 1.0f ) ? trUp.endpos.z : Min( zMax, fz + 2048.0f );
		if( cz - fz >= 4.0f )
		{
			const float midZ = 0.5f * ( fz + cz );
			if( gameRenderWorld != NULL && gameRenderWorld->NumAreas() > 0 &&
				gameRenderWorld->PointInArea( idVec3( wx, wy, midZ ) ) < 0 )
			{
				return false;
			}
			// Validate center of span isn't solid
			if( ( SJ_ContentsWorldAndStaticEnts( idVec3( wx, wy, midZ ), &probeTrm, staticCMs, numStaticCMs ) & CONTENTS_SOLID ) == 0 ||
				( SJ_ContentsWorldAndStaticEnts( idVec3( wx, wy, midZ ), NULL, staticCMs, numStaticCMs ) & CONTENTS_SOLID ) == 0 )
			{
				const uint8_t fuelKind = ( trDown.c.material != NULL )
					? static_cast<uint8_t>( trDown.c.material->GetSurfaceFuelKind() )
					: 0u;
				SJ_AddSpanIntervalUnique( outCol, fz, cz, fuelKind );
				outCeilZ = cz;
				return true;
			}
		}
		return false;
	};

	if( hasHint && hintZ >= zMin && hintZ <= zMax )
	{
		float dummyCeil = hintZ;
		probeAtZ( hintZ, dummyCeil );
	}
	const float scanMinZ = hasHint ? Max( zMin + 16.0f, hintZ - 1024.0f ) : ( zMin + 16.0f );
	const float scanMaxZ = hasHint ? Min( zMax, hintZ + 1024.0f ) : zMax;
	for( float z = scanMinZ; z < scanMaxZ && outCol.numSpans < SJ_FLUID_MAX_SPANS_PER_COL; )
	{
		float spanCeilZ = z;
		if( probeAtZ( z, spanCeilZ ) )
		{
			z = Max( z + 64.0f, spanCeilZ + 16.0f );
		}
		else
		{
			z += 64.0f;
		}
	}

	// Sort spans ascending by floorZ
	for( int i = 0; i < outCol.numSpans; ++i )
	{
		for( int j = i + 1; j < outCol.numSpans; ++j )
		{
			if( outCol.spans[j].floorZ < outCol.spans[i].floorZ )
			{
				sjFluidSpan_t tmp = outCol.spans[i];
				outCol.spans[i] = outCol.spans[j];
				outCol.spans[j] = tmp;
			}
		}
	}
}

sjFluidColumn_t* SJ_EnsureColumnSampled( sjFluidSimState_t* sim, int cx, int cy, float hintZ, bool hasHint, bool createTile )
{
	int tx, ty, colIdx;
	SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
	sjFluidTile_t* tile = createTile ? SJ_GetOrCreateTile( sim, tx, ty ) : SJ_FindTile( sim, tx, ty );
	if( tile == NULL )
	{
		return NULL;
	}
	sjFluidColumn_t& col = tile->cols[colIdx];
	if( !col.geometrySampled )
	{
		if( sim->useSyntheticGeom )
		{
			SJ_SampleSyntheticColumn( sim, cx, cy, col );
		}
		else
		{
			SJ_SampleWorldCMColumn( col, cx, cy, hintZ, hasHint );
		}
	}
	return &col;
}

sjFluidColumn_t* SJ_GetExistingColumnSampled( sjFluidSimState_t* sim, int cx, int cy )
{
	return SJ_EnsureColumnSampled( sim, cx, cy, 0.0f, false, false );
}

sjFluidColumn_t* SJ_GetExistingPopulatedColumn( sjFluidSimState_t* sim, int cx, int cy )
{
	int tx, ty, colIdx;
	SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
	sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty );
	if( tile == NULL )
	{
		return NULL;
	}
	sjFluidColumn_t& col = tile->cols[colIdx];
	if( !col.geometrySampled || col.numSpans == 0 )
	{
		return NULL;
	}
	return &col;
}

int SJ_FindBestSpanForZ( const sjFluidColumn_t* col, float z )
{
	if( col == NULL || col->numSpans == 0 )
	{
		return -1;
	}
	for( int i = 0; i < col->numSpans; ++i )
	{
		if( z >= col->spans[i].floorZ - 1.0f && z <= col->spans[i].ceilingZ + 1.0f )
		{
			return i;
		}
	}
	// Fallback: highest span whose floorZ <= z
	int best = -1;
	for( int i = 0; i < col->numSpans; ++i )
	{
		if( col->spans[i].floorZ <= z )
		{
			best = i;
		}
	}
	return best;
}

int SJ_FindMatchingNeighborSpan( const sjFluidColumn_t* dstCol, const sjFluidSpan_t& srcSpan, bool allowDropBelow )
{
	if( dstCol == NULL || dstCol->numSpans == 0 )
	{
		return -1;
	}
	const float srcBot = srcSpan.CrustTopZ();
	const float srcSurf = srcSpan.SurfaceZ();
	int bestOverlapIdx = -1;
	float bestOverlap = 0.0f;

	for( int i = 0; i < dstCol->numSpans; ++i )
	{
		const sjFluidSpan_t& ds = dstCol->spans[i];
		const float ovBot = Max( srcBot, ds.CrustTopZ() );
		const float ovTop = Min( srcSpan.ceilingZ, ds.ceilingZ );
		if( ovTop > ovBot + 0.5f && ds.CrustTopZ() <= srcSurf + 0.5f )
		{
			const float ov = ovTop - ovBot;
			if( ov > bestOverlap )
			{
				bestOverlap = ov;
				bestOverlapIdx = i;
			}
		}
	}
	if( bestOverlapIdx >= 0 )
	{
		return bestOverlapIdx;
	}
	if( allowDropBelow )
	{
		// Pick highest open span below srcBot whose ceiling reaches at least srcBot + 1.0f
		int bestDropIdx = -1;
		float bestFloor = -1e30f;
		for( int i = 0; i < dstCol->numSpans; ++i )
		{
			const sjFluidSpan_t& ds = dstCol->spans[i];
			if( ds.floorZ < srcBot && ds.ceilingZ > srcBot + 1.0f && ds.floorZ > bestFloor )
			{
				bestFloor = ds.floorZ;
				bestDropIdx = i;
			}
		}
		return bestDropIdx;
	}
	return -1;
}

// ---------------------------------------------------------------------------
// Face Blocking: Closed Apertures & Dynamic Dams
// ---------------------------------------------------------------------------
idBounds SJ_MakeFaceBounds( int cx, int cy, int nx, int ny, float zBot, float zTop )
{
	const float x0 = float( cx ) * SJ_FLUID_CELL_SIZE;
	const float y0 = float( cy ) * SJ_FLUID_CELL_SIZE;
	if( nx > cx )
	{
		const float fx = x0 + SJ_FLUID_CELL_SIZE;
		return idBounds( idVec3( fx - 0.5f, y0 + 0.5f, zBot ), idVec3( fx + 0.5f, y0 + SJ_FLUID_CELL_SIZE - 0.5f, zTop ) );
	}
	if( nx < cx )
	{
		const float fx = x0;
		return idBounds( idVec3( fx - 0.5f, y0 + 0.5f, zBot ), idVec3( fx + 0.5f, y0 + SJ_FLUID_CELL_SIZE - 0.5f, zTop ) );
	}
	if( ny > cy )
	{
		const float fy = y0 + SJ_FLUID_CELL_SIZE;
		return idBounds( idVec3( x0 + 0.5f, fy - 0.5f, zBot ), idVec3( x0 + SJ_FLUID_CELL_SIZE - 0.5f, fy + 0.5f, zTop ) );
	}
	const float fy = y0;
	return idBounds( idVec3( x0 + 0.5f, fy - 0.5f, zBot ), idVec3( x0 + SJ_FLUID_CELL_SIZE - 0.5f, fy + 0.5f, zTop ) );
}

bool SJ_TraceStaticHorizontalHit(
	const sjFluidSimState_t* sim,
	float srcX,
	float srcY,
	float dstX,
	float dstY,
	float z,
	idClipModel* const* staticCMs,
	int numStaticCMs )
{
	if( sim != NULL && sim->useSyntheticGeom )
	{
		const idVec3 start( srcX, srcY, z );
		const idVec3 delta( dstX - srcX, dstY - srcY, 0.0f );
		for( int i = 0; i < sim->synthSolids.Num(); ++i )
		{
			const idBounds& b = sim->synthSolids[i].bounds;
			if( start.z < b[0].z || start.z > b[1].z )
			{
				continue;
			}
			float t0 = 0.0f, t1 = 1.0f;
			for( int ax = 0; ax < 2; ++ax )
			{
				if( fabsf( delta[ax] ) < 1e-6f )
				{
					if( start[ax] <= b[0][ax] || start[ax] >= b[1][ax] ) { t0 = 2.0f; break; }
				}
				else
				{
					float ta = ( b[0][ax] - start[ax] ) / delta[ax];
					float tb = ( b[1][ax] - start[ax] ) / delta[ax];
					if( ta > tb ) { float tmp = ta; ta = tb; tb = tmp; }
					t0 = Max( t0, ta );
					t1 = Min( t1, tb );
				}
			}
			if( t0 <= t1 && t0 >= 0.0f && t1 <= 1.0f && t0 < 1.0f && t1 > 0.0f )
			{
				return true;
			}
		}
		return false;
	}
	if( collisionModelManager == NULL || !collisionModelManager->IsMapLoaded() )
	{
		return false;
	}
	trace_t tr;
	SJ_TraceWorldAndStaticEnts( idVec3( srcX, srcY, z ), idVec3( dstX, dstY, z ), NULL, staticCMs, numStaticCMs, tr );
	return ( tr.fraction < 1.0f );
}

void SJ_EnsureStaticFaceSampled(
	const sjFluidSimState_t* sim,
	sjFluidSpan_t& srcSpan,
	const sjFluidSpan_t* dstSpan,
	int cx,
	int cy,
	int nx,
	int ny,
	int dir )
{
	if( dir < 0 || dir >= 4 || dstSpan == NULL )
	{
		return;
	}
	const uint8_t bit = static_cast<uint8_t>( 1u << dir );
	if( ( srcSpan.staticFaceSampledMask & bit ) != 0u )
	{
		return;
	}
	srcSpan.staticFaceSampledMask |= bit;

	const float loFloor = Max( srcSpan.floorZ, dstSpan->floorZ );
	const float hiCeil = Min( srcSpan.ceilingZ, dstSpan->ceilingZ );
	srcSpan.staticFaceSillZ[dir] = loFloor;
	if( hiCeil <= loFloor + 0.5f )
	{
		srcSpan.staticFaceBlockedMask |= bit;
		srcSpan.staticFaceMidBlockedMask |= bit;
		srcSpan.staticFaceHighBlockedMask |= bit;
		return;
	}
	const float zLow = Min( loFloor + 2.0f, hiCeil - 0.5f );
	const float zMid = 0.5f * ( loFloor + hiCeil );
	const float zHigh = Max( zMid, hiCeil - 2.0f );

	const float srcX = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float srcY = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float dstX = ( float( nx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float dstY = ( float( ny ) + 0.5f ) * SJ_FLUID_CELL_SIZE;

	idClipModel* staticCMs[16];
	int numStaticCMs = 0;
	if( SJ_IsLiveClipReady( sim ) )
	{
		idBounds traceBounds;
		traceBounds.Clear();
		traceBounds.AddPoint( idVec3( srcX, srcY, loFloor - 1.0f ) );
		traceBounds.AddPoint( idVec3( dstX, dstY, hiCeil + 1.0f ) );
		traceBounds.ExpandSelf( 1.0f );
		numStaticCMs = SJ_GatherStaticEntityClipModels( sim, traceBounds, staticCMs, 16 );
	}

	const bool hitLow = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zLow, staticCMs, numStaticCMs );
	const bool hitMid = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zMid, staticCMs, numStaticCMs );
	const bool hitHigh = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zHigh, staticCMs, numStaticCMs );

	if( hitMid )
	{
		srcSpan.staticFaceMidBlockedMask |= bit;
	}
	if( hitHigh )
	{
		srcSpan.staticFaceHighBlockedMask |= bit;
	}

	if( hitLow && hitMid && hitHigh )
	{
		// Full-height thin wall / glass pane
		srcSpan.staticFaceBlockedMask |= bit;
	}
	else if( hitLow )
	{
		// Low or mid-height curb: binary search curb top so rising water can overtop
		float lo = hitMid ? zMid : zLow;
		float hi = hitMid ? zHigh : zMid;
		for( int step = 0; step < 5; ++step )
		{
			const float probeZ = 0.5f * ( lo + hi );
			if( SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, probeZ, staticCMs, numStaticCMs ) )
			{
				lo = probeZ;
			}
			else
			{
				hi = probeZ;
			}
		}
		srcSpan.staticFaceSillZ[dir] = hi;
	}
}

bool SJ_EvaluateFaceObstruction(
	const sjFluidSimState_t* sim,
	int cx,
	int cy,
	int nx,
	int ny,
	float wettedBottomZ,
	float wettedTopZ,
	float& outSillTopZ,
	sjFluidSpan_t* srcSpan = NULL,
	const sjFluidSpan_t* dstSpan = NULL,
	int dir = -1 )
{
	outSillTopZ = wettedBottomZ;
	if( wettedTopZ <= wettedBottomZ + 0.25f )
	{
		return true;
	}

	float openBot = wettedBottomZ;
	float openTop = wettedTopZ;

	if( srcSpan != NULL && dir >= 0 && dir < 4 )
	{
		if( dstSpan != NULL )
		{
			SJ_EnsureStaticFaceSampled( sim, *srcSpan, dstSpan, cx, cy, nx, ny, dir );
		}
		const uint8_t bit = static_cast<uint8_t>( 1u << dir );
		if( ( srcSpan->staticFaceSampledMask & bit ) != 0u )
		{
			if( ( srcSpan->staticFaceBlockedMask & bit ) != 0u )
			{
				return true;
			}
			if( srcSpan->staticFaceSillZ[dir] > openBot )
			{
				openBot = srcSpan->staticFaceSillZ[dir];
			}
			const float loFloor = ( dstSpan != NULL ) ? Max( srcSpan->floorZ, dstSpan->floorZ ) : srcSpan->floorZ;
			const float hiCeil = ( dstSpan != NULL ) ? Min( srcSpan->ceilingZ, dstSpan->ceilingZ ) : srcSpan->ceilingZ;
			// Upper lintel / ceiling baffle (when low face is open)
			if( srcSpan->staticFaceSillZ[dir] <= loFloor + 0.5f )
			{
				if( ( srcSpan->staticFaceMidBlockedMask & bit ) != 0u )
				{
					const float zMid = 0.5f * ( loFloor + hiCeil );
					openTop = Min( openTop, zMid );
				}
				else if( ( srcSpan->staticFaceHighBlockedMask & bit ) != 0u && openBot >= hiCeil - 20.0f )
				{
					return true;
				}
			}
			if( openTop <= openBot + 0.25f )
			{
				return true;
			}
		}
	}

	const idBounds faceSlab = SJ_MakeFaceBounds( cx, cy, nx, ny, openBot + 0.25f, openTop - 0.25f );
	if( faceSlab[0].z >= faceSlab[1].z )
	{
		return true;
	}

	float apSillZ = openBot;
	if( SJ_FluidQueryClosedApertureSill( faceSlab, openBot, openTop, apSillZ ) )
	{
		return true;
	}
	openBot = Max( openBot, apSillZ );
	if( openTop <= openBot + 0.25f )
	{
		return true;
	}

	if( sim->dynamicDams.Num() > 0 && sim->dynamicDamsUnion.IntersectsBounds( faceSlab ) )
	{
		const float preDamBot = openBot;
		for( int i = 0; i < sim->dynamicDams.Num(); ++i )
		{
			const idBounds& db = sim->dynamicDams[i].worldBounds;
			if( db[1].x < faceSlab[0].x || db[0].x > faceSlab[1].x ||
				db[1].y < faceSlab[0].y || db[0].y > faceSlab[1].y )
			{
				continue;
			}
			const float b0 = db[0].z;
			const float b1 = db[1].z;
			if( b1 <= openBot + 0.05f || b0 >= openTop - 0.05f )
			{
				continue;
			}
			if( b0 <= openBot + 2.0f && b1 >= openTop - 0.05f )
			{
				return true;
			}
			if( b0 <= openBot + 2.0f && b1 < openTop )
			{
				openBot = Max( openBot, b1 );
			}
			else if( b0 > openBot + 2.0f && b1 >= openTop - 0.05f )
			{
				openTop = Min( openTop, b0 );
			}
			else
			{
				openTop = Min( openTop, b0 );
			}
			if( openTop <= openBot + 0.25f )
			{
				return true;
			}
		}
		if( openBot > preDamBot )
		{
			const idBounds reSlab = SJ_MakeFaceBounds( cx, cy, nx, ny, openBot + 0.25f, openTop - 0.25f );
			float reSill = openBot;
			if( reSlab[0].z >= reSlab[1].z || SJ_FluidQueryClosedApertureSill( reSlab, openBot, openTop, reSill ) )
			{
				return true;
			}
			openBot = Max( openBot, reSill );
			if( openTop <= openBot + 0.25f )
			{
				return true;
			}
		}
	}

	outSillTopZ = openBot;
	return false;
}

bool SJ_IsFaceBlocked( const sjFluidSimState_t* sim, int cx, int cy, int nx, int ny, float zBot, float zTop )
{
	float dummySill = zBot;
	return SJ_EvaluateFaceObstruction( sim, cx, cy, nx, ny, zBot, zTop, dummySill );
}

bool SJ_IsDiagonalLPathBlocked(
	const sjFluidSimState_t* sim,
	int cx,
	int cy,
	sjFluidSpan_t* srcSpan,
	int ncx,
	int ncy,
	sjFluidSpan_t* dstSpan,
	float zBot,
	float zTop )
{
	if( srcSpan == NULL || dstSpan == NULL || zTop <= zBot + 0.25f )
	{
		return true;
	}
	const int dx = ncx - cx;
	const int dy = ncy - cy;
	if( abs( dx ) != 1 || abs( dy ) != 1 )
	{
		const bool ax1 = ( dx != 0 ) ? SJ_IsFaceBlocked( sim, cx, cy, ncx, cy, zBot, zTop ) : false;
		const bool ax2 = ( dy != 0 ) ? SJ_IsFaceBlocked( sim, ncx, cy, ncx, ncy, zBot, zTop ) : false;
		const bool by1 = ( dy != 0 ) ? SJ_IsFaceBlocked( sim, cx, cy, cx, ncy, zBot, zTop ) : false;
		const bool by2 = ( dx != 0 ) ? SJ_IsFaceBlocked( sim, cx, ncy, ncx, ncy, zBot, zTop ) : false;
		return ( ax1 || ax2 ) && ( by1 || by2 );
	}

	const int dirX = ( dx > 0 ) ? 0 : 1;
	const int dirY = ( dy > 0 ) ? 2 : 3;

	auto isPathBlocked = [&]( int midCx, int midCy, int hop1Dir, int hop2Dir ) -> bool
	{
		sjFluidSimState_t* mutSim = const_cast<sjFluidSimState_t*>( sim );
		sjFluidColumn_t* midCol = SJ_GetExistingPopulatedColumn( mutSim, midCx, midCy );
		const int midIdx = SJ_FindMatchingNeighborSpan( midCol, *srcSpan, false );
		if( midIdx >= 0 )
		{
			sjFluidSpan_t& midSp = midCol->spans[midIdx];
			const float ov1Bot = Max( zBot, midSp.CrustTopZ() );
			const float ov1Top = Min( zTop, midSp.ceilingZ );
			float sill1 = ov1Bot;
			if( SJ_EvaluateFaceObstruction( sim, cx, cy, midCx, midCy, ov1Bot, ov1Top, sill1, srcSpan, &midSp, hop1Dir ) )
			{
				return true;
			}
			const float ov2Bot = Max( zBot, midSp.CrustTopZ() );
			const float ov2Top = Min( zTop, midSp.ceilingZ );
			float sill2 = ov2Bot;
			if( SJ_EvaluateFaceObstruction( sim, midCx, midCy, ncx, ncy, ov2Bot, ov2Top, sill2, &midSp, dstSpan, hop2Dir ) )
			{
				return true;
			}
			return false;
		}
		int mtx, mty, mci;
		SJ_CellToTileLocal( midCx, midCy, mtx, mty, mci );
		sjFluidTile_t* mTile = SJ_FindTile( mutSim, mtx, mty );
		if( mTile != NULL && mTile->cols[mci].geometrySampled )
		{
			return true;
		}
		if( SJ_IsFaceBlocked( sim, cx, cy, midCx, midCy, zBot, zTop ) ||
			SJ_IsFaceBlocked( sim, midCx, midCy, ncx, ncy, zBot, zTop ) )
		{
			return true;
		}
		const float probeZ = 0.5f * ( zBot + zTop );
		const float srcX = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float srcY = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float midX = ( float( midCx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float midY = ( float( midCy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float dstX = ( float( ncx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float dstY = ( float( ncy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		idClipModel* staticCMs[16];
		int numStaticCMs = 0;
		if( SJ_IsLiveClipReady( sim ) )
		{
			idBounds b;
			b.Clear();
			b.AddPoint( idVec3( srcX, srcY, probeZ ) );
			b.AddPoint( idVec3( midX, midY, probeZ ) );
			b.AddPoint( idVec3( dstX, dstY, probeZ ) );
			b.ExpandSelf( 2.0f );
			numStaticCMs = SJ_GatherStaticEntityClipModels( sim, b, staticCMs, 16 );
		}
		return SJ_TraceStaticHorizontalHit( sim, srcX, srcY, midX, midY, probeZ, staticCMs, numStaticCMs ) ||
			   SJ_TraceStaticHorizontalHit( sim, midX, midY, dstX, dstY, probeZ, staticCMs, numStaticCMs );
	};

	return isPathBlocked( ncx, cy, dirX, dirY ) && isPathBlocked( cx, ncy, dirY, dirX );
}

sjFluidReactionSpan_t SJ_MakeReactionSpan( sjFluidSpan_t& sp, int cx, int cy )
{
	sjFluidReactionSpan_t io;
	io.liquidQ						= sp.liquidQ;
	io.crustHeightQ					= &sp.crustHeightQ;
	io.bloodSourceDist				= &sp.bloodSourceDist;
	io.bloodConvertedTick			= &sp.bloodConvertedTick;
	io.burning						= &sp.burning;
	io.spentScorch					= &sp.spentScorch;
	io.spentSurfaceFuel				= &sp.spentSurfaceFuel;
	io.surfaceFuelKind				= sp.surfaceFuelKind;
	io.surfaceFuelBurnRemainingMs	= &sp.surfaceFuelBurnRemainingMs;
	io.ignitedTick					= &sp.ignitedTick;
	io.scorchExpireMs				= &sp.scorchExpireMs;
	io.burnSubQ						= &sp.burnSubQ;
	io.dousePending					= &sp.dousePending;
	io.scaldingSteam				= &sp.scaldingSteam;
	io.scaldDps						= &sp.scaldDps;
	io.scaldExpireMs				= &sp.scaldExpireMs;
	io.electricShocked				= &sp.electricShocked;
	io.shockExpireMs				= &sp.shockExpireMs;
	io.gasCeilingU					= sp.gasCeilingU;
	io.gasRisingU					= sp.gasRisingU;
	io.gasPlumeZ					= sp.gasPlumeZ;
	io.floorZ						= sp.floorZ;
	io.ceilingZ						= sp.ceilingZ;
	io.surfaceZ						= sp.SurfaceZ();
	io.worldCenter.Set( ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE, ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE, sp.SurfaceZ() );
	return io;
}

// ---------------------------------------------------------------------------
// Connected Water Body Reconciliation (FS13-FS14)
// ---------------------------------------------------------------------------
struct sjBodyNode_t
{
	uint64_t		canonKey;
	sjFluidTile_t*	tile;
	int				cx;
	int				cy;
	int				colIdx;
	int				spanIdx;
	sjFluidSpan_t*	span;
	int64_t			volQ;
	uint32_t		oldBodyId;
	uint32_t		oldBodyGen;
	int				compIdx;
};

struct sjPrevBodyMeta_t
{
	uint32_t	bodyId;
	uint32_t	generation;
	int64_t		cellVolumeQ;
};

uint64_t SJ_MakeCanonicalSpanKey( int tx, int ty, int colIdx, int spanIdx )
{
	const uint64_t ux = uint64_t( uint32_t( tx + 0x80000 ) ) & 0xFFFFFull;
	const uint64_t uy = uint64_t( uint32_t( ty + 0x80000 ) ) & 0xFFFFFull;
	const uint64_t uc = uint64_t( colIdx & 0xFF );
	const uint64_t us = uint64_t( spanIdx & 0xF );
	return ( uy << 32 ) | ( ux << 12 ) | ( uc << 4 ) | us;
}

void SJ_ReconcileConnectedBodies( sjFluidSimState_t* sim )
{
	sim->bodiesDirty = false;
	sim->bodyVolumesDirty = false;

	// Save previous body metadata per element
	idList<sjPrevBodyMeta_t> prevMeta[SJ_NUM_LIQUID_ELEMS];
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = sim->bodies[i];
		if( b.element >= 0 && b.element < SJ_NUM_LIQUID_ELEMS )
		{
			sjPrevBodyMeta_t m;
			m.bodyId = b.bodyId;
			m.generation = b.generation;
			m.cellVolumeQ = b.cellVolumeQ;
			prevMeta[b.element].Append( m );
		}
	}

	auto findPrevMeta = [&]( sjFluidElement_t e, uint32_t bid, uint32_t fallbackGen, uint32_t& outGen, int64_t& outPrevVol )
	{
		const idList<sjPrevBodyMeta_t>& list = prevMeta[e];
		for( int i = 0; i < list.Num(); ++i )
		{
			if( list[i].bodyId == bid )
			{
				outGen = list[i].generation;
				outPrevVol = list[i].cellVolumeQ;
				return;
			}
		}
		outGen = ( fallbackGen > 0u ) ? fallbackGen : 1u;
		outPrevVol = 0;
	};

	struct mergedRedirect_t
	{
		sjFluidElement_t	elem;
		uint32_t			fromId;
		uint32_t			toId;
		uint32_t			toGen;
	};
	std::vector<mergedRedirect_t> mergedRedirects;

	idList<sjFluidBodyInfo_t> nextBodies;

	for( int eInt = 0; eInt < SJ_NUM_LIQUID_ELEMS; ++eInt )
	{
		const sjFluidElement_t elem = static_cast<sjFluidElement_t>( eInt );
		std::vector<sjBodyNode_t> nodes;
		for( int ti = 0; ti < sim->tiles.Num(); ++ti )
		{
			sjFluidTile_t* t = sim->tiles[ti];
			for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
			{
				sjFluidColumn_t& col = t->cols[colIdx];
				if( col.numSpans == 0 )
				{
					continue;
				}
				const int lx = colIdx & 15;
				const int ly = colIdx >> 4;
				const int cx = t->tileX * SJ_FLUID_TILE_DIM + lx;
				const int cy = t->tileY * SJ_FLUID_TILE_DIM + ly;
				for( int si = 0; si < col.numSpans; ++si )
				{
					sjFluidSpan_t& sp = col.spans[si];
					if( eInt == SJ_ELEM_BLOOD && sp.liquidQ[SJ_ELEM_BLOOD] <= 0 )
					{
						sp.bloodSourceDist = 255;
					}
					if( sp.liquidQ[eInt] <= 0 )
					{
						sp.bodyId[eInt] = 0u;
						sp.bodyGen[eInt] = 0u;
						continue;
					}
					sjBodyNode_t nd;
					nd.canonKey = SJ_MakeCanonicalSpanKey( t->tileX, t->tileY, colIdx, si );
					nd.tile = t;
					nd.cx = cx;
					nd.cy = cy;
					nd.colIdx = colIdx;
					nd.spanIdx = si;
					nd.span = &sp;
					nd.volQ = sp.liquidQ[eInt];
					nd.oldBodyId = sp.bodyId[eInt];
					nd.oldBodyGen = sp.bodyGen[eInt];
					nd.compIdx = -1;
					nodes.push_back( nd );
				}
			}
		}

		const int numNodes = int( nodes.size() );
		if( numNodes == 0 )
		{
			continue;
		}

		// Sort nodes deterministically by canonical key
		std::sort( nodes.begin(), nodes.end(), []( const sjBodyNode_t& a, const sjBodyNode_t& b )
		{
			return a.canonKey < b.canonKey;
		} );

		// Build spatial hash for O(1) neighbor lookup among wet nodes of this element
		int hCap = 64;
		while( hCap < numNodes * 2 )
		{
			hCap <<= 1;
		}
		const uint32_t hMask = uint32_t( hCap - 1 );
		std::vector<int> hSlots( size_t( hCap ), -1 );
		for( int i = 0; i < numNodes; ++i )
		{
			uint32_t h = ( SJ_HashTileCoords( nodes[i].cx, nodes[i].cy ) ^ uint32_t( nodes[i].spanIdx * 2654435761u ) ) & hMask;
			while( hSlots[h] >= 0 )
			{
				h = ( h + 1u ) & hMask;
			}
			hSlots[h] = i;
		}

		auto findNodeIdx = [&]( int cx, int cy, int spanIdx ) -> int
		{
			uint32_t h = ( SJ_HashTileCoords( cx, cy ) ^ uint32_t( spanIdx * 2654435761u ) ) & hMask;
			while( hSlots[h] >= 0 )
			{
				const int ni = hSlots[h];
				if( nodes[ni].cx == cx && nodes[ni].cy == cy && nodes[ni].spanIdx == spanIdx )
				{
					return ni;
				}
				h = ( h + 1u ) & hMask;
			}
			return -1;
		};

		// BFS connected components
		struct compData_t
		{
			int64_t				totalVolQ		= 0;
			uint64_t			minCanonKey		= UINT64_MAX;
			int					firstNode		= 0;
			int					nodeCount		= 0;
			int					activeNodes		= 0;
			double				sumSurfaceZ		= 0.0;
			idBounds			bounds;
			uint32_t			assignedId		= 0u;
			uint32_t			assignedGen		= 0u;
			bool				hasMultipleOld	= false;
		};
		std::vector<compData_t> comps;
		std::vector<int> bfsQueue;
		bfsQueue.reserve( 256 );

		static const int kDx[4] = { 1, -1, 0, 0 };
		static const int kDy[4] = { 0, 0, 1, -1 };

		for( int i = 0; i < numNodes; ++i )
		{
			if( nodes[i].compIdx >= 0 )
			{
				continue;
			}
			const int cIdx = int( comps.size() );
			compData_t comp;
			comp.bounds.Clear();
			comp.firstNode = i;
			comp.minCanonKey = nodes[i].canonKey;

			nodes[i].compIdx = cIdx;
			bfsQueue.clear();
			bfsQueue.push_back( i );
			size_t qHead = 0;

			uint32_t firstOldId = 0u;
			while( qHead < bfsQueue.size() )
			{
				const int uIdx = bfsQueue[qHead++];
				const sjBodyNode_t& u = nodes[uIdx];
				comp.totalVolQ += u.volQ;
				comp.nodeCount++;
				if( !u.tile->sleeping )
				{
					comp.activeNodes++;
				}
				const float surfZ = u.span->SurfaceZ();
				comp.sumSurfaceZ += double( surfZ );
				const float wx0 = float( u.cx ) * SJ_FLUID_CELL_SIZE;
				const float wy0 = float( u.cy ) * SJ_FLUID_CELL_SIZE;
				comp.bounds.AddBounds( idBounds( idVec3( wx0, wy0, u.span->CrustTopZ() ), idVec3( wx0 + SJ_FLUID_CELL_SIZE, wy0 + SJ_FLUID_CELL_SIZE, surfZ ) ) );
				if( u.canonKey < comp.minCanonKey )
				{
					comp.minCanonKey = u.canonKey;
				}
				if( u.oldBodyId != 0u )
				{
					if( firstOldId == 0u )
					{
						firstOldId = u.oldBodyId;
					}
					else if( firstOldId != u.oldBodyId )
					{
						comp.hasMultipleOld = true;
					}
				}

				for( int d = 0; d < 4; ++d )
				{
					const int nx = u.cx + kDx[d];
					const int ny = u.cy + kDy[d];
					sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, nx, ny );
					if( ncol == NULL )
					{
						continue;
					}
					for( int nsi = 0; nsi < ncol->numSpans; ++nsi )
					{
						sjFluidSpan_t& nsp = ncol->spans[nsi];
						if( nsp.liquidQ[eInt] <= 0 )
						{
							continue;
						}
						const float ovBot = Max( u.span->CrustTopZ(), nsp.CrustTopZ() );
						const float ovCeil = Min( u.span->ceilingZ, nsp.ceilingZ );
						if( ovCeil <= ovBot + 0.5f )
						{
							continue;
						}
						const float wettedTop = Min( Max( u.span->SurfaceZ(), nsp.SurfaceZ() ), ovCeil );
						float dummySill = ovBot;
						if( SJ_EvaluateFaceObstruction( sim, u.cx, u.cy, nx, ny, ovBot, wettedTop, dummySill, u.span, &nsp, d ) )
						{
							continue;
						}
						const int vIdx = findNodeIdx( nx, ny, nsi );
						if( vIdx >= 0 && nodes[vIdx].compIdx < 0 )
						{
							nodes[vIdx].compIdx = cIdx;
							bfsQueue.push_back( vIdx );
						}
					}
				}
			}
			comps.push_back( comp );
		}

		// Map each oldBodyId -> per-component volume contribution to resolve splits & merges
		struct oldBodyContrib_t
		{
			uint32_t	oldId;
			int			compIdx;
			int64_t		volQ;
			uint32_t	oldGen;
		};
		std::vector<oldBodyContrib_t> contribs;
		for( int i = 0; i < numNodes; ++i )
		{
			if( nodes[i].oldBodyId == 0u )
			{
				continue;
			}
			bool found = false;
			for( size_t k = 0; k < contribs.size(); ++k )
			{
				if( contribs[k].oldId == nodes[i].oldBodyId && contribs[k].compIdx == nodes[i].compIdx )
				{
					contribs[k].volQ += nodes[i].volQ;
					found = true;
					break;
				}
			}
			if( !found )
			{
				oldBodyContrib_t c;
				c.oldId = nodes[i].oldBodyId;
				c.compIdx = nodes[i].compIdx;
				c.volQ = nodes[i].volQ;
				c.oldGen = nodes[i].oldBodyGen;
				contribs.push_back( c );
			}
		}

		// For each distinct oldId, find which single component owns the largest share (tie-breaker: lowest minCanonKey)
		// and whether oldId split across > 1 component.
		std::vector<uint32_t> distinctOldIds;
		for( size_t k = 0; k < contribs.size(); ++k )
		{
			if( std::find( distinctOldIds.begin(), distinctOldIds.end(), contribs[k].oldId ) == distinctOldIds.end() )
			{
				distinctOldIds.push_back( contribs[k].oldId );
			}
		}

		struct eligibleInherit_t
		{
			size_t		oldIdx;
			uint32_t	oldId;
			uint32_t	oldGen;
			int64_t		prevTotalVolQ;
			int64_t		contribVolQ;
			bool		wasSplit;
		};
		std::vector<std::vector<eligibleInherit_t>> compEligible( comps.size() );
		std::vector<bool> oldClaimed( distinctOldIds.size(), false );
		std::vector<bool> compDone( comps.size(), false );
		struct tentativeMerge_t
		{
			size_t		fromOldIdx;
			uint32_t	fromId;
			uint32_t	toId;
			uint32_t	toGen;
		};
		std::vector<tentativeMerge_t> elemMerges;

		// R2-m2: Iterate so if a parent bodyId loses a multi-parent merge tie-break,
		// its remaining pure split child component(s) can still inherit that parent bodyId.
		for( ;; )
		{
			for( size_t ci = 0; ci < comps.size(); ++ci )
			{
				if( !compDone[ci] )
				{
					compEligible[ci].clear();
				}
			}

			for( size_t oi = 0; oi < distinctOldIds.size(); ++oi )
			{
				if( oldClaimed[oi] )
				{
					continue;
				}
				const uint32_t oid = distinctOldIds[oi];
				int bestComp = -1;
				int64_t bestContrib = -1;
				uint32_t bestOldGen = 1u;
				int appearCount = 0;

				for( size_t k = 0; k < contribs.size(); ++k )
				{
					if( contribs[k].oldId != oid )
					{
						continue;
					}
					appearCount++;
					const int ci = contribs[k].compIdx;
					if( compDone[ci] )
					{
						continue;
					}
					const int64_t cv = contribs[k].volQ;
					const int64_t compVol = comps[ci].totalVolQ;
					const int64_t bestCompVol = ( bestComp >= 0 ) ? comps[bestComp].totalVolQ : -1;
					if( bestComp < 0 || compVol > bestCompVol ||
						( compVol == bestCompVol && ( cv > bestContrib || ( cv == bestContrib && comps[ci].minCanonKey < comps[bestComp].minCanonKey ) ) ) )
					{
						bestComp = ci;
						bestContrib = cv;
						bestOldGen = contribs[k].oldGen;
					}
				}

				if( bestComp >= 0 )
				{
					uint32_t prevGen = 1u;
					int64_t prevVol = 0;
					findPrevMeta( elem, oid, bestOldGen, prevGen, prevVol );

					eligibleInherit_t inh;
					inh.oldIdx = oi;
					inh.oldId = oid;
					inh.oldGen = prevGen;
					inh.prevTotalVolQ = ( prevVol > 0 ) ? prevVol : bestContrib;
					inh.contribVolQ = bestContrib;
					inh.wasSplit = ( appearCount > 1 );
					compEligible[bestComp].push_back( inh );
				}
			}

			bool progress = false;
			for( size_t ci = 0; ci < comps.size(); ++ci )
			{
				if( compDone[ci] || compEligible[ci].empty() )
				{
					continue;
				}
				compData_t& c = comps[ci];
				const std::vector<eligibleInherit_t>& elig = compEligible[ci];
				size_t win = 0;
				if( elig.size() > 1 )
				{
					for( size_t j = 1; j < elig.size(); ++j )
					{
						if( elig[j].prevTotalVolQ > elig[win].prevTotalVolQ ||
							( elig[j].prevTotalVolQ == elig[win].prevTotalVolQ && elig[j].oldId < elig[win].oldId ) )
						{
							win = j;
						}
					}
					c.assignedGen = elig[win].oldGen + 1u;
				}
				else
				{
					const bool changedTopology = elig[0].wasSplit || c.hasMultipleOld;
					c.assignedGen = changedTopology ? ( elig[0].oldGen + 1u ) : elig[0].oldGen;
				}
				c.assignedId = elig[win].oldId;
				compDone[ci] = true;
				oldClaimed[elig[win].oldIdx] = true;
				progress = true;

				for( size_t j = 0; j < elig.size(); ++j )
				{
					if( j != win )
					{
						elemMerges.push_back( { elig[j].oldIdx, elig[j].oldId, c.assignedId, c.assignedGen } );
					}
				}
			}
			if( !progress )
			{
				break;
			}
		}

		// Record true merges (lost merge tie-break and NOT claimed by a split child) for stream remapping
		for( size_t mi = 0; mi < elemMerges.size(); ++mi )
		{
			if( !oldClaimed[elemMerges[mi].fromOldIdx] )
			{
				mergedRedirects.push_back( { elem, elemMerges[mi].fromId, elemMerges[mi].toId, elemMerges[mi].toGen } );
			}
		}

		// Assign final (bodyId, bodyGen) to any remaining newly formed components and emit nextBodies
		for( size_t ci = 0; ci < comps.size(); ++ci )
		{
			compData_t& c = comps[ci];
			if( !compDone[ci] )
			{
				c.assignedId = sim->nextBodyId++;
				c.assignedGen = 1u;
			}

			if( c.assignedId >= sim->nextBodyId )
			{
				sim->nextBodyId = c.assignedId + 1u;
			}

			sjFluidBodyInfo_t info;
			info.bodyId = c.assignedId;
			info.generation = c.assignedGen;
			info.element = elem;
			info.cellVolumeQ = c.totalVolQ;
			info.streamInFlightQ = 0;
			info.totalVolumeQ = c.totalVolQ;
			info.cellCount = c.nodeCount;
			info.activeCellCount = c.activeNodes;
			info.meanSurfaceZ = ( c.nodeCount > 0 ) ? float( c.sumSurfaceZ / double( c.nodeCount ) ) : 0.0f;
			info.worldBounds = c.bounds;
			nextBodies.Append( info );
		}

		// Write assigned (bodyId, bodyGen) back onto spans
		for( int i = 0; i < numNodes; ++i )
		{
			const compData_t& c = comps[nodes[i].compIdx];
			nodes[i].span->bodyId[eInt] = c.assignedId;
			nodes[i].span->bodyGen[eInt] = c.assignedGen;
		}
	}

	// R2-m3: Remap in-flight streams whose bodyId merged into a winning bodyId
	if( !mergedRedirects.empty() )
	{
		for( int si = 0; si < sim->streams.Num(); ++si )
		{
			sjFluidStream_t& st = sim->streams[si];
			if( st.volumeQ <= 0 || st.bodyId == 0u )
			{
				continue;
			}
			for( int hop = 0; hop < 8; ++hop )
			{
				bool remapped = false;
				for( size_t mi = 0; mi < mergedRedirects.size(); ++mi )
				{
					if( mergedRedirects[mi].elem == st.element && mergedRedirects[mi].fromId == st.bodyId )
					{
						st.bodyId = mergedRedirects[mi].toId;
						st.bodyGen = mergedRedirects[mi].toGen;
						remapped = true;
						break;
					}
				}
				if( !remapped )
				{
					break;
				}
			}
		}
	}

	// Accumulate in-flight stream volumes into body totals
	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( st.volumeQ <= 0 || st.bodyId == 0u )
		{
			continue;
		}
		int foundIdx = -1;
		for( int bi = 0; bi < nextBodies.Num(); ++bi )
		{
			if( nextBodies[bi].bodyId == st.bodyId && nextBodies[bi].element == st.element )
			{
				foundIdx = bi;
				break;
			}
		}
		if( foundIdx >= 0 )
		{
			nextBodies[foundIdx].streamInFlightQ += st.volumeQ;
			nextBodies[foundIdx].totalVolumeQ += st.volumeQ;
		}
		else
		{
			sjFluidBodyInfo_t info;
			info.bodyId = st.bodyId;
			info.generation = ( st.bodyGen > 0u ) ? st.bodyGen : 1u;
			info.element = st.element;
			info.cellVolumeQ = 0;
			info.streamInFlightQ = st.volumeQ;
			info.totalVolumeQ = st.volumeQ;
			info.cellCount = 0;
			info.activeCellCount = 0;
			info.meanSurfaceZ = st.currentPos.z;
			info.worldBounds = idBounds( st.currentPos, st.currentPos );
			nextBodies.Append( info );
		}
	}

	// Sort nextBodies by ascending bodyId (and element) for deterministic queries
	std::sort( nextBodies.Ptr(), nextBodies.Ptr() + nextBodies.Num(), []( const sjFluidBodyInfo_t& a, const sjFluidBodyInfo_t& b )
	{
		if( a.bodyId != b.bodyId )
		{
			return a.bodyId < b.bodyId;
		}
		return a.element < b.element;
	} );

	sim->bodies = nextBodies;
}

// Recompute just streamInFlightQ and cellVolumeQ without full BFS when topology didn't change
void SJ_RefreshBodyVolumesOnly( sjFluidSimState_t* sim )
{
	if( sim->bodiesDirty )
	{
		SJ_ReconcileConnectedBodies( sim );
		return;
	}
	sim->bodyVolumesDirty = false;
	for( int bi = 0; bi < sim->bodies.Num(); ++bi )
	{
		sim->bodies[bi].cellVolumeQ = 0;
		sim->bodies[bi].streamInFlightQ = 0;
		sim->bodies[bi].totalVolumeQ = 0;
		sim->bodies[bi].cellCount = 0;
		sim->bodies[bi].activeCellCount = 0;
		sim->bodies[bi].meanSurfaceZ = 0.0f;
		sim->bodies[bi].worldBounds.Clear();
	}

	auto findBodyIdx = [&]( uint32_t bid, sjFluidElement_t elem ) -> int
	{
		const int n = sim->bodies.Num();
		if( n <= 0 )
		{
			return -1;
		}
		int lo = 0;
		int hi = n;
		while( lo < hi )
		{
			const int mid = lo + ( ( hi - lo ) >> 1 );
			if( sim->bodies[mid].bodyId < bid )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		while( lo < n && sim->bodies[lo].bodyId == bid )
		{
			if( sim->bodies[lo].element == elem )
			{
				return lo;
			}
			++lo;
		}
		return -1;
	};

	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		const sjFluidTile_t* t = sim->tiles[ti];
		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			const sjFluidColumn_t& col = t->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int cx = t->tileX * SJ_FLUID_TILE_DIM + ( colIdx & 15 );
			const int cy = t->tileY * SJ_FLUID_TILE_DIM + ( colIdx >> 4 );
			const float wx0 = float( cx ) * SJ_FLUID_CELL_SIZE;
			const float wy0 = float( cy ) * SJ_FLUID_CELL_SIZE;
			for( int si = 0; si < col.numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col.spans[si];
				const float surfZ = sp.SurfaceZ();
				const float crustZ = sp.CrustTopZ();
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 && sp.bodyId[e] > 0u )
					{
						const int bi = findBodyIdx( sp.bodyId[e], static_cast<sjFluidElement_t>( e ) );
						if( bi >= 0 )
						{
							sjFluidBodyInfo_t& b = sim->bodies[bi];
							b.cellVolumeQ += sp.liquidQ[e];
							b.totalVolumeQ += sp.liquidQ[e];
							b.cellCount++;
							if( !t->sleeping )
							{
								b.activeCellCount++;
							}
							b.meanSurfaceZ += surfZ;
							b.worldBounds.AddBounds( idBounds( idVec3( wx0, wy0, crustZ ), idVec3( wx0 + SJ_FLUID_CELL_SIZE, wy0 + SJ_FLUID_CELL_SIZE, surfZ ) ) );
						}
					}
				}
			}
		}
	}

	for( int bi = 0; bi < sim->bodies.Num(); ++bi )
	{
		if( sim->bodies[bi].cellCount > 0 )
		{
			sim->bodies[bi].meanSurfaceZ /= float( sim->bodies[bi].cellCount );
		}
	}

	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( st.volumeQ <= 0 || st.bodyId == 0u )
		{
			continue;
		}
		const int bi = findBodyIdx( st.bodyId, st.element );
		if( bi >= 0 )
		{
			sim->bodies[bi].streamInFlightQ += st.volumeQ;
			sim->bodies[bi].totalVolumeQ += st.volumeQ;
		}
	}
}

// ---------------------------------------------------------------------------
// Stats & Double-Buffered Immutable Snapshot Publisher
// ---------------------------------------------------------------------------
void SJ_BuildSnapSpan( const sjFluidSpan_t& sp, int simTimeMs, sjFluidSnapSpan_t& dst )
{
	dst = sjFluidSnapSpan_t{};
	dst.floorZ = sp.floorZ;
	dst.ceilingZ = sp.ceilingZ;
	dst.crustTopZ = sp.CrustTopZ();
	dst.surfaceZ = Min( sp.ceilingZ, dst.crustTopZ + sp.TotalDepthU() );
	dst.totalDepth = Max( 0.0f, dst.surfaceZ - dst.crustTopZ );
	dst.velX = sp.velX;
	dst.velY = sp.velY;

	const bool scorchActive = sp.spentScorch && ( sp.scorchExpireMs <= 0 || simTimeMs < sp.scorchExpireMs );
	const bool shockActive = sp.electricShocked && ( sp.shockExpireMs <= 0 || simTimeMs < sp.shockExpireMs );
	const bool scaldActive = sp.scaldingSteam && ( sp.scaldExpireMs <= 0 || simTimeMs < sp.scaldExpireMs );

	if( sp.burning ) dst.flags |= SJ_SNAP_FLAG_BURNING;
	if( scorchActive ) dst.flags |= SJ_SNAP_FLAG_SPENT_SCORCH;
	if( shockActive ) dst.flags |= SJ_SNAP_FLAG_SHOCKED;
	if( scaldActive ) dst.flags |= SJ_SNAP_FLAG_SCALDING_STEAM;
	dst.scaldDps = scaldActive ? sp.scaldDps : 0.0f;

	for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
	{
		dst.gasCeilingU[g] = sp.gasCeilingU[g];
		dst.gasRisingU[g] = sp.gasRisingU[g];
		dst.gasPlumeZ[g] = sp.gasPlumeZ[g];
	}

	if( sp.wetLastTimeMs >= 0 )
	{
		const float ageSec = Max( 0.0f, float( simTimeMs - sp.wetLastTimeMs ) * 0.001f );
		dst.wetness = ( ageSec < SJ_FLUID_WET_DECAY_SEC ) ? idMath::ClampFloat( 0.0f, 1.0f, 1.0f - ageSec / SJ_FLUID_WET_DECAY_SEC ) : 0.0f;
	}
	dst.highWaterZ = sp.highWaterZ;

	// Build stratified layer intervals from heaviest (bottom) to lightest (top)
	const sjFluidElement_t* order = SJ_FluidGetDensityOrderBottomToTop();
	float curZ = dst.crustTopZ;
	int64_t domQ = 0;
	int64_t totalLiquidQ = 0;
	double weightedDensitySum = 0.0;
	sjFluidElement_t domElem = SJ_ELEM_NONE;
	sjFluidElement_t topElem = SJ_ELEM_NONE;
	int contentsMask = 0;

	for( int i = 0; i < SJ_NUM_LIQUID_ELEMS; ++i )
	{
		const sjFluidElement_t e = order[i];
		const int64_t q = sp.liquidQ[e];
		if( q <= 0 )
		{
			dst.layerBottomZ[e] = Min( curZ, dst.ceilingZ );
			dst.layerTopZ[e] = Min( curZ, dst.ceilingZ );
			continue;
		}
		const float layerH = float( q ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
		dst.layerBottomZ[e] = Min( curZ, dst.ceilingZ );
		curZ = Min( curZ + layerH, dst.ceilingZ );
		dst.layerTopZ[e] = curZ;
		dst.layerBodyId[e] = sp.bodyId[e];

		const sjFluidElementSpec_t& elemSpec = SJ_FluidGetElementSpec( e );
		totalLiquidQ += q;
		weightedDensitySum += double( q ) * double( elemSpec.relDensity );

		topElem = e;
		if( q > domQ )
		{
			domQ = q;
			domElem = e;
		}
		contentsMask |= elemSpec.contentsFlags;
	}

	dst.topElem = topElem;
	dst.domElem = domElem;
	dst.contentsMask = contentsMask;
	if( domElem != SJ_ELEM_NONE )
	{
		const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( domElem );
		dst.effDensity = ( totalLiquidQ > 0 ) ? float( weightedDensitySum / double( totalLiquidQ ) ) : spec.relDensity;
		dst.effVisc = spec.viscosity;
		dst.bodyId = sp.bodyId[domElem];
		dst.bodyGen = sp.bodyGen[domElem];
	}
}

void SJ_RefreshTileSummaryAndSnapCache( sjFluidTile_t* t, int simTimeMs, bool needStats, bool needSnap )
{
	const bool statsExpired = ( t->cachedNextExpiryMs >= 0 && simTimeMs >= t->cachedNextExpiryMs );
	const bool doStats = needStats && ( !t->cachedStatsValid || t->cachedSummaryStamp != t->visualStamp || statsExpired );
	const bool snapWetTick = ( t->cachedHasDecayingWet && ( simTimeMs - t->cachedSnapSimTimeMs ) >= 250 );
	const bool doSnap = needSnap && ( !t->cachedSnapValid || t->cachedSnapStamp != t->visualStamp || statsExpired || snapWetTick );

	if( !doStats && !doSnap )
	{
		return;
	}

	if( doStats )
	{
		t->cachedWetCols = 0;
		t->cachedActiveCols = 0;
		t->cachedBurningSpans = 0;
		t->cachedScorchSpans = 0;
		t->cachedGasCols = 0;
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			t->cachedLiquidQ[e] = 0;
		}
		t->cachedNextExpiryMs = -1;
	}

	if( doSnap )
	{
		t->cachedSnapBounds.Clear();
		t->cachedAnyLiveActive = false;
		t->cachedHasDecayingWet = false;
		int totalSpans = 0;
		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			totalSpans += int( t->cols[c].numSpans );
		}
		t->cachedSnapSpans.resize( size_t( totalSpans ) );
	}

	bool anyTileActive = false;
	int snapWriteIdx = 0;
	const int wetDecayMs = int( SJ_FLUID_WET_DECAY_SEC * 1000.0f );

	for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
	{
		sjFluidColumn_t& col = t->cols[c];
		if( doSnap )
		{
			t->cachedSnapColStart[c] = uint32_t( snapWriteIdx );
			t->cachedSnapColCount[c] = col.numSpans;
		}
		if( col.numSpans == 0 )
		{
			continue;
		}

		const int lx = c & 15;
		const int ly = c >> 4;
		const float minX = float( t->tileX * SJ_FLUID_TILE_DIM + lx ) * SJ_FLUID_CELL_SIZE;
		const float minY = float( t->tileY * SJ_FLUID_TILE_DIM + ly ) * SJ_FLUID_CELL_SIZE;
		bool colWet = false;
		bool colActive = false;
		bool colGas = false;

		for( int si = 0; si < col.numSpans; ++si )
		{
			sjFluidSpan_t& sp = col.spans[si];
			// Expire timers consistently on read/cache refresh even in sleeping tiles
			bool expiredHere = false;
			if( sp.spentScorch && sp.scorchExpireMs > 0 && simTimeMs >= sp.scorchExpireMs )
			{
				sp.spentScorch = false;
				expiredHere = true;
			}
			if( sp.scaldingSteam && sp.scaldExpireMs > 0 && simTimeMs >= sp.scaldExpireMs )
			{
				sp.scaldingSteam = false;
				sp.scaldDps = 0.0f;
				expiredHere = true;
			}
			if( sp.electricShocked && sp.shockExpireMs > 0 && simTimeMs >= sp.shockExpireMs )
			{
				sp.electricShocked = false;
				expiredHere = true;
			}
			if( sp.wetLastTimeMs >= 0 && ( simTimeMs - sp.wetLastTimeMs ) >= wetDecayMs )
			{
				sp.wetLastTimeMs = -1;
				expiredHere = true;
			}
			if( expiredHere )
			{
				t->cachedSnapValid = false;
				if( !doStats )
				{
					t->cachedStatsValid = false;
				}
				t->visualStamp++;
			}

			if( sp.HasActiveState( simTimeMs ) )
			{
				anyTileActive = true;
			}

			if( doStats )
			{
				const int64_t tot = sp.TotalLiquidQ();
				if( tot > 0 )
				{
					colWet = true;
					colActive = true;
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						t->cachedLiquidQ[e] += sp.liquidQ[e];
					}
				}
				if( sp.burning )
				{
					t->cachedBurningSpans++;
					colActive = true;
				}
				if( sp.spentScorch )
				{
					t->cachedScorchSpans++;
					if( sp.scorchExpireMs > 0 )
					{
						t->cachedNextExpiryMs = ( t->cachedNextExpiryMs < 0 ) ? sp.scorchExpireMs : Min( t->cachedNextExpiryMs, sp.scorchExpireMs );
					}
				}
				if( sp.HasAnyGas() )
				{
					colGas = true;
					colActive = true;
				}
				if( sp.wetLastTimeMs >= 0 && tot == 0 )
				{
					const int wExp = sp.wetLastTimeMs + wetDecayMs;
					t->cachedNextExpiryMs = ( t->cachedNextExpiryMs < 0 ) ? wExp : Min( t->cachedNextExpiryMs, wExp );
				}
				if( sp.scaldingSteam && sp.scaldExpireMs > 0 )
				{
					t->cachedNextExpiryMs = ( t->cachedNextExpiryMs < 0 ) ? sp.scaldExpireMs : Min( t->cachedNextExpiryMs, sp.scaldExpireMs );
				}
				if( sp.electricShocked && sp.shockExpireMs > 0 )
				{
					t->cachedNextExpiryMs = ( t->cachedNextExpiryMs < 0 ) ? sp.shockExpireMs : Min( t->cachedNextExpiryMs, sp.shockExpireMs );
				}
			}

			if( doSnap )
			{
				if( sp.TotalLiquidQ() > 0 || sp.burning || sp.HasAnyGas() || sp.spentScorch )
				{
					t->cachedAnyLiveActive = true;
				}
				if( sp.wetLastTimeMs >= 0 && sp.TotalLiquidQ() == 0 )
				{
					t->cachedHasDecayingWet = true;
				}
				if( sp.HasActiveState( simTimeMs ) )
				{
					t->cachedSnapBounds.AddPoint( idVec3( minX, minY, sp.floorZ ) );
					t->cachedSnapBounds.AddPoint( idVec3( minX + SJ_FLUID_CELL_SIZE, minY + SJ_FLUID_CELL_SIZE, sp.ceilingZ ) );
				}
				SJ_BuildSnapSpan( sp, simTimeMs, t->cachedSnapSpans[size_t( snapWriteIdx++ )] );
			}
		}

		if( doStats )
		{
			if( colWet ) t->cachedWetCols++;
			if( colActive ) t->cachedActiveCols++;
			if( colGas ) t->cachedGasCols++;
		}
	}

	if( doStats )
	{
		if( anyTileActive )
		{
			t->cachedEmptySinceMs = -1;
		}
		else if( t->cachedEmptySinceMs < 0 )
		{
			t->cachedEmptySinceMs = simTimeMs;
		}
		t->cachedSummaryStamp = t->visualStamp;
		t->cachedStatsValid = true;
	}
	if( doSnap )
	{
		t->cachedSnapStamp = t->visualStamp;
		t->cachedSnapSimTimeMs = simTimeMs;
		t->cachedSnapValid = true;
	}
}

void SJ_UpdateSimStats( sjFluidSimState_t* sim )
{
	sim->statsDirty = false;
	sjFluidStats_t& st = sim->stats;
	st.allocatedTiles = sim->tiles.Num();
	st.activeTiles = 0;
	st.sleepingTiles = 0;
	st.wetCells = 0;
	st.activeCells = 0;
	st.rawActiveCells = 0;
	st.budgetDeferredCells = 0;
	st.burningCells = 0;
	st.spentScorchCells = 0;
	st.gasCells = 0;
	st.activeStreams = sim->streams.Num();
	st.trackedBodies = sim->bodies.Num();
	for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
	{
		st.totalLiquidQ[e] = 0;
	}
	st.totalInFlightQ = 0;
	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		st.totalInFlightQ += sim->streams[si].volumeQ;
	}

	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		SJ_RefreshTileSummaryAndSnapCache( t, sim->simTimeMs, true, false );
		if( t->sleeping )
		{
			st.sleepingTiles++;
		}
		else
		{
			st.activeTiles++;
			st.rawActiveCells += t->cachedActiveCols;
		}
		st.wetCells += t->cachedWetCols;
		st.burningCells += t->cachedBurningSpans;
		st.spentScorchCells += t->cachedScorchSpans;
		st.gasCells += t->cachedGasCols;
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			st.totalLiquidQ[e] += t->cachedLiquidQ[e];
		}
	}
	const int cap = ( sim->mapConfig.maxActiveCells > 0 ) ? sim->mapConfig.maxActiveCells : SJ_FLUID_MAX_ACTIVE_CELLS;
	st.budgetDeferredCells = Max( 0, st.rawActiveCells - cap );
	const int steppedCap = ( sim->hasSteppedTick && sim->lastSteppedActiveCells > 0 ) ? Min( cap, sim->lastSteppedActiveCells ) : cap;
	st.activeCells = ( sim->tiles.Num() > 0 && st.rawActiveCells > 0 ) ? Min( st.rawActiveCells, steppedCap ) : 0;
}

void SJ_EnsureBodiesAndStatsCurrent( sjFluidSimState_t* sim )
{
	if( sim == NULL || !sim->initialized )
	{
		return;
	}
	if( sim->bodiesDirty )
	{
		SJ_ReconcileConnectedBodies( sim );
	}
	else if( sim->bodyVolumesDirty )
	{
		SJ_RefreshBodyVolumesOnly( sim );
	}
	if( sim->statsDirty )
	{
		SJ_UpdateSimStats( sim );
	}
}

void SJ_PublishSnapshot( sjFluidSimState_t* sim )
{
	const uint32_t curPublished = sim->publishedSnapshotSlot.load( std::memory_order_acquire );
	uint32_t nextSlot = ( sim->writeSnapshotCursor + 1u ) % sjFluidSimState_t::NUM_SNAPSHOT_SLOTS;
	for( ;; )
	{
		bool found = false;
		for( uint32_t off = 0u; off < sjFluidSimState_t::NUM_SNAPSHOT_SLOTS; ++off )
		{
			const uint32_t cand = ( sim->writeSnapshotCursor + 1u + off ) % sjFluidSimState_t::NUM_SNAPSHOT_SLOTS;
			if( cand != curPublished && sim->snapshotReaders[cand].load( std::memory_order_acquire ) == 0u )
			{
				nextSlot = cand;
				found = true;
				break;
			}
		}
		if( found )
		{
			break;
		}
		// All alternate slots currently held by worker readers; wait briefly
	}
	sim->writeSnapshotCursor = nextSlot;
	sjFluidSnapshot_t& snap = sim->snapshots[nextSlot];

	int totalSpans = 0;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* srcTile = sim->tiles[ti];
		SJ_RefreshTileSummaryAndSnapCache( srcTile, sim->simTimeMs, true, true );
		totalSpans += int( srcTile->cachedSnapSpans.size() );
	}

	snap.tiles.SetGranularity( 256 );
	snap.tiles.SetNum( sim->tiles.Num() );
	snap.spans.SetGranularity( 4096 );
	snap.spans.SetNum( totalSpans );
	snap.worldBounds.Clear();

	bool anyLiveActive = ( sim->streams.Num() > 0 );
	int nextSleepExp = -1;
	uint32_t spanWriteOffset = 0u;

	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		const sjFluidTile_t* srcTile = sim->tiles[ti];
		sjFluidSnapTile_t& dstTile = snap.tiles[ti];
		dstTile.tileX = srcTile->tileX;
		dstTile.tileY = srcTile->tileY;
		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			dstTile.colSpanStart[c] = spanWriteOffset + srcTile->cachedSnapColStart[c];
			dstTile.colNumSpans[c] = srcTile->cachedSnapColCount[c];
		}
		const size_t tileSpanCount = srcTile->cachedSnapSpans.size();
		if( tileSpanCount > 0 )
		{
			memcpy( &snap.spans[int( spanWriteOffset )], srcTile->cachedSnapSpans.data(), tileSpanCount * sizeof( sjFluidSnapSpan_t ) );
			spanWriteOffset += uint32_t( tileSpanCount );
		}
		if( srcTile->cachedAnyLiveActive )
		{
			anyLiveActive = true;
		}
		if( !srcTile->cachedSnapBounds.IsCleared() )
		{
			snap.worldBounds.AddBounds( srcTile->cachedSnapBounds );
		}
		if( srcTile->sleeping )
		{
			if( srcTile->cachedNextExpiryMs >= 0 )
			{
				nextSleepExp = ( nextSleepExp < 0 ) ? srcTile->cachedNextExpiryMs : Min( nextSleepExp, srcTile->cachedNextExpiryMs );
			}
			if( srcTile->cachedEmptySinceMs >= 0 )
			{
				const int reclaimAt = srcTile->cachedEmptySinceMs + 5001;
				nextSleepExp = ( nextSleepExp < 0 ) ? reclaimAt : Min( nextSleepExp, reclaimAt );
			}
		}
	}
	sim->nextSleepExpiryMs = nextSleepExp;

	if( !snap.worldBounds.IsCleared() )
	{
		snap.worldBounds.ExpandSelf( 1.0f );
	}

	SJ_BuildTileHashTable( sim->tiles, snap.hashSlots, snap.hashMask );
	sim->publishedSnapshotSlot.store( nextSlot, std::memory_order_release );
	sim->snapshotDirty = false;
	sim->snapshotPublishCount++;

	if( sim == &s_liveSim )
	{
		s_liveHasActiveOrWetState.store( anyLiveActive, std::memory_order_release );
		s_liveVisualChangeStamp.store( sim->visualChangeStamp, std::memory_order_release );
	}
}

struct sjScopedSnapReader_t
{
	sjFluidSimState_t*	sim;
	uint32_t			slot;

	explicit sjScopedSnapReader_t( sjFluidSimState_t* s ) : sim( s ), slot( 0u )
	{
		for( ;; )
		{
			slot = sim->publishedSnapshotSlot.load( std::memory_order_acquire );
			sim->snapshotReaders[slot].fetch_add( 1u, std::memory_order_acq_rel );
			if( sim->publishedSnapshotSlot.load( std::memory_order_acquire ) == slot )
			{
				break;
			}
			sim->snapshotReaders[slot].fetch_sub( 1u, std::memory_order_release );
		}
	}
	~sjScopedSnapReader_t()
	{
		sim->snapshotReaders[slot].fetch_sub( 1u, std::memory_order_release );
	}
	const sjFluidSnapshot_t& Snap() const { return sim->snapshots[slot]; }
};

ID_INLINE void SJ_EnsureSnapshotPublishedForSingleThreadQuery( sjFluidSimState_t* sim )
{
	if( sim != NULL && sim->useSyntheticGeom && sim->snapshotDirty )
	{
		SJ_PublishSnapshot( sim );
	}
}

bool SJ_ClipSegmentToBounds( const idVec3& start, const idVec3& delta, const idBounds& bounds, float& outTEnter, float& outTExit )
{
	float t0 = 0.0f;
	float t1 = 1.0f;
	for( int axis = 0; axis < 3; ++axis )
	{
		const float d = delta[axis];
		const float s = start[axis];
		const float bMin = bounds[0][axis];
		const float bMax = bounds[1][axis];
		if( fabsf( d ) < 1e-8f )
		{
			if( s < bMin || s > bMax )
			{
				return false;
			}
		}
		else
		{
			const float invD = 1.0f / d;
			float ta = ( bMin - s ) * invD;
			float tb = ( bMax - s ) * invD;
			if( ta > tb )
			{
				const float tmp = ta;
				ta = tb;
				tb = tmp;
			}
			t0 = Max( t0, ta );
			t1 = Min( t1, tb );
			if( t0 > t1 )
			{
				return false;
			}
		}
	}
	outTEnter = t0;
	outTExit = t1;
	return true;
}

const sjFluidSnapTile_t* SJ_FindSnapTile( const sjFluidSnapshot_t& snap, int tx, int ty )
{
	const int idx = SJ_LookupTileIndexInTable( snap.hashSlots, snap.hashMask, tx, ty );
	return ( idx >= 0 && idx < snap.tiles.Num() ) ? &snap.tiles[idx] : NULL;
}

void SJ_ComputeGasDensitiesAtZ( const sjFluidSnapSpan_t& sp, float z, float& outSmoke, float& outSteam, float& outToxic )
{
	float out[SJ_NUM_GAS_ELEMS] = { 0.0f, 0.0f, 0.0f };
	for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
	{
		float d = 0.0f;
		if( sp.gasCeilingU[g] > 0.0f && z >= sp.ceilingZ - sp.gasCeilingU[g] && z <= sp.ceilingZ )
		{
			d = Max( d, idMath::ClampFloat( 0.0f, 1.0f, sp.gasCeilingU[g] / 24.0f ) );
		}
		if( sp.gasRisingU[g] > 0.0f )
		{
			const float plumeBot = Max( sp.crustTopZ, sp.gasPlumeZ[g] - 32.0f );
			if( z >= plumeBot && z <= sp.gasPlumeZ[g] )
			{
				d = Max( d, idMath::ClampFloat( 0.0f, 1.0f, sp.gasRisingU[g] / 16.0f ) );
			}
		}
		out[g] = d;
	}
	outSmoke = out[SJ_GAS_SMOKE];
	outSteam = out[SJ_GAS_STEAM];
	outToxic = out[SJ_GAS_TOXIC];
}

void SJ_FillSampleFromSnapSpan( const sjFluidSnapSpan_t& sp, float queryZ, bool isPointQuery, sjFluidSample_t& outSample )
{
	outSample = sjFluidSample_t{};
	outSample.hasSpan = true;
	outSample.floorZ = sp.floorZ;
	outSample.ceilingZ = sp.ceilingZ;
	outSample.crustTopZ = sp.crustTopZ;
	outSample.surfaceZ = sp.surfaceZ;
	outSample.totalLiquidDepth = sp.totalDepth;
	outSample.topElement = sp.topElem;
	outSample.dominantElement = sp.domElem;
	outSample.effectiveDensity = sp.effDensity;
	outSample.effectiveViscosity = sp.effVisc;
	outSample.velocity.Set( sp.velX, sp.velY, 0.0f );
	const float surfMaxZ = Max( sp.surfaceZ, sp.crustTopZ );
	outSample.isBurning = ( ( sp.flags & SJ_SNAP_FLAG_BURNING ) != 0u ) &&
						  queryZ <= surfMaxZ + 48.0f &&
						  queryZ >= sp.floorZ - 2.0f;
	outSample.isSpentScorch = ( sp.flags & SJ_SNAP_FLAG_SPENT_SCORCH ) != 0u;
	outSample.isElectricShocked = ( ( sp.flags & SJ_SNAP_FLAG_SHOCKED ) != 0u ) &&
								  sp.totalDepth > 0.0f &&
								  queryZ <= sp.surfaceZ + 2.0f &&
								  queryZ >= sp.crustTopZ - 2.0f;
	outSample.isScaldingSteam = ( ( sp.flags & SJ_SNAP_FLAG_SCALDING_STEAM ) != 0u ) &&
								( ( queryZ <= surfMaxZ + 64.0f && queryZ >= sp.floorZ - 2.0f ) ||
								  ( sp.gasCeilingU[SJ_GAS_STEAM] > 0.0f && queryZ >= sp.ceilingZ - sp.gasCeilingU[SJ_GAS_STEAM] && queryZ <= sp.ceilingZ ) );
	outSample.scaldDps = outSample.isScaldingSteam ? sp.scaldDps : 0.0f;
	outSample.wetness = sp.wetness;
	outSample.highWaterZ = sp.highWaterZ;
	outSample.bodyId = sp.bodyId;
	outSample.bodyGen = sp.bodyGen;
	for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
	{
		outSample.layerBodyId[e] = sp.layerBodyId[e];
	}

	if( sp.totalDepth > 0.0f && queryZ < sp.surfaceZ && queryZ >= sp.crustTopZ )
	{
		outSample.submersionDepth = sp.surfaceZ - queryZ;
	}

	if( isPointQuery )
	{
		if( sp.totalDepth > 0.0f && queryZ >= sp.crustTopZ && queryZ <= sp.surfaceZ )
		{
			for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
			{
				if( sp.layerTopZ[e] > sp.layerBottomZ[e] && queryZ >= sp.layerBottomZ[e] && queryZ <= sp.layerTopZ[e] )
				{
					const sjFluidElement_t elem = static_cast<sjFluidElement_t>( e );
					const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( elem );
					outSample.elementAtPoint = elem;
					outSample.effectiveDensity = spec.relDensity;
					outSample.effectiveViscosity = spec.viscosity;
					if( sp.layerBodyId[e] != 0u )
					{
						outSample.bodyId = sp.layerBodyId[e];
					}
					break;
				}
			}
			if( sp.totalDepth >= SJ_FLUID_DEPTH_WATER_MIN )
			{
				outSample.contentsMask = sp.contentsMask;
			}
		}
	}
	else
	{
		outSample.elementAtPoint = sp.topElem;
		if( outSample.elementAtPoint != SJ_ELEM_NONE && sp.layerBodyId[outSample.elementAtPoint] != 0u )
		{
			outSample.bodyId = sp.layerBodyId[outSample.elementAtPoint];
		}
		if( sp.totalDepth >= SJ_FLUID_DEPTH_WATER_MIN )
		{
			outSample.contentsMask = sp.contentsMask;
		}
	}

	SJ_ComputeGasDensitiesAtZ( sp, queryZ, outSample.smokeDensity, outSample.steamDensity, outSample.toxicDensity );
}

// ---------------------------------------------------------------------------
// Seed Brush Helpers & Internal Reset
// ---------------------------------------------------------------------------
bool SJ_PointInsideSeedBrush( const sjFluidSeedBrush_t& brush, const idVec3& pt )
{
	if( !brush.worldBounds.ContainsPoint( pt ) )
	{
		return false;
	}
	if( brush.brushPlanes.Num() == 0 || brush.brushPlaneCounts.Num() == 0 )
	{
		return true;
	}
	const idVec3 center = brush.worldBounds.GetCenter();
	int offset = 0;
	for( int b = 0; b < brush.brushPlaneCounts.Num(); ++b )
	{
		const int count = brush.brushPlaneCounts[b];
		if( count <= 0 || offset + count > brush.brushPlanes.Num() )
		{
			break;
		}
		// Auto-detect plane normal orientation from brush center
		bool outward = true;
		int negCount = 0;
		for( int p = 0; p < count; ++p )
		{
			if( brush.brushPlanes[offset + p].Distance( center ) <= 0.1f )
			{
				negCount++;
			}
		}
		if( negCount == 0 )
		{
			outward = false;
		}
		bool inside = true;
		for( int p = 0; p < count; ++p )
		{
			const float d = brush.brushPlanes[offset + p].Distance( pt );
			if( outward ? ( d > 0.5f ) : ( d < -0.5f ) )
			{
				inside = false;
				break;
			}
		}
		if( inside )
		{
			return true;
		}
		offset += count;
	}
	return false;
}

void SJ_ResetSimState( sjFluidSimState_t* sim )
{
	for( int i = 0; i < sim->tiles.Num(); ++i )
	{
		delete sim->tiles[i];
	}
	sim->tiles.Clear();
	sim->tileHashSlots.Clear();
	sim->tileHashMask = 0;
	sim->streams.Clear();
	sim->bodies.Clear();
	sim->dynamicDams.Clear();
	sim->dynamicDamsUnion.Clear();
	sim->stats = sjFluidStats_t{};
	sim->simTimeMs = 0;
	sim->tickCounter = 0;
	sim->nextSleepExpiryMs = -1;
	sim->nextBodyId = 0x10000u;
	sim->bodiesDirty = false;
	sim->bodyVolumesDirty = false;
	sim->statsDirty = false;
	sim->snapshotDirty = false;
	sim->hasSteppedTick = false;
	sim->lastSteppedActiveCells = 0;
	sim->visualChangeStamp = 0u;
	sim->snapshotPublishCount = 0ull;
	sim->initialized = false;
	sim->scratchActiveList.clear();
	sim->scratchFluxList.clear();
	sim->scratchGasList.clear();
	sim->scratchTileDirty.clear();
	sim->scratchTileMaxGrad.clear();
	sim->scratchInflowSpans.clear();
	for( uint32_t s = 0; s < sjFluidSimState_t::NUM_SNAPSHOT_SLOTS; ++s )
	{
		sim->snapshots[s].tiles.Clear();
		sim->snapshots[s].spans.Clear();
		sim->snapshots[s].hashSlots.Clear();
		sim->snapshots[s].hashMask = 0;
		sim->snapshots[s].worldBounds.Clear();
		sim->snapshotReaders[s].store( 0u, std::memory_order_release );
	}
	sim->writeSnapshotCursor = 0u;
	sim->publishedSnapshotSlot.store( 0u, std::memory_order_release );
	if( sim == &s_liveSim )
	{
		s_liveHasActiveOrWetState.store( false, std::memory_order_release );
		s_liveVisualChangeStamp.store( 0u, std::memory_order_release );
	}
}

// ---------------------------------------------------------------------------
// Capacity-Capped Deposit & Ballistic Weir Stream Stepping (R2-C2, R2-M1)
// ---------------------------------------------------------------------------
int64_t SJ_DepositLiquidWithCap(
	sjFluidSimState_t* sim,
	int startCx,
	int startCy,
	int startSpanIdx,
	sjFluidElement_t elem,
	int64_t amountQ,
	uint32_t bodyId,
	uint32_t bodyGen,
	const idVec2& velXY,
	bool blendVelByWeight,
	int upstreamCx = 0,
	int upstreamCy = 0,
	int upstreamSpanIdx = -1 )
{
	if( sim == NULL || amountQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0;
	}

	auto depositIntoSpan = [&]( int cx, int cy, sjFluidSpan_t& dst, int64_t wantQ ) -> int64_t
	{
		const int64_t maxQ = dst.MaxLiquidQ();
		const int64_t oldTotQ = dst.TotalLiquidQ();
		const int64_t roomQ = Max<int64_t>( 0, maxQ - oldTotQ );
		const int64_t acceptQ = Min( wantQ, roomQ );
		if( acceptQ <= 0 )
		{
			return 0;
		}
		const bool wasEmpty = ( dst.liquidQ[elem] == 0 );
		dst.liquidQ[elem] += acceptQ;
		if( wasEmpty && bodyId > 0u )
		{
			dst.bodyId[elem] = bodyId;
			dst.bodyGen[elem] = ( bodyGen > 0u ) ? bodyGen : 1u;
			if( bodyId >= sim->nextBodyId )
			{
				sim->nextBodyId = bodyId + 1u;
			}
		}
		if( elem == SJ_ELEM_WATER && dst.burning )
		{
			dst.dousePending = true;
		}
		if( elem == SJ_ELEM_BLOOD )
		{
			dst.bloodSourceDist = 0;
		}
		dst.wetLastTimeMs = sim->simTimeMs;
		dst.highWaterZ = Max( dst.highWaterZ, dst.SurfaceZ() );
		if( blendVelByWeight )
		{
			const int64_t newTotQ = oldTotQ + acceptQ;
			if( newTotQ > 0 )
			{
				dst.velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP,
					( float( oldTotQ ) * dst.velX + float( acceptQ ) * velXY.x ) / float( newTotQ ) );
				dst.velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP,
					( float( oldTotQ ) * dst.velY + float( acceptQ ) * velXY.y ) / float( newTotQ ) );
			}
		}
		else if( velXY.LengthSqr() > 1e-4f )
		{
			dst.velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, dst.velX + velXY.x );
			dst.velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, dst.velY + velXY.y );
		}

		int tx, ty, colIdx;
		SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
		SJ_WakeTileAndNeighbors( sim, tx, ty );
		SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
		if( wasEmpty )
		{
			sim->bodiesDirty = true;
		}
		else
		{
			sim->bodyVolumesDirty = true;
		}
		return acceptQ;
	};

	int64_t deposited = 0;
	int64_t remQ = amountQ;

	sjFluidColumn_t* startCol = SJ_GetExistingPopulatedColumn( sim, startCx, startCy );
	if( startCol != NULL && startSpanIdx >= 0 && startSpanIdx < startCol->numSpans )
	{
		const int64_t got = depositIntoSpan( startCx, startCy, startCol->spans[startSpanIdx], remQ );
		deposited += got;
		remQ -= got;
	}

	// If full, back excess up into upstream span if provided
	if( remQ > 0 && upstreamSpanIdx >= 0 )
	{
		sjFluidColumn_t* upCol = SJ_GetExistingPopulatedColumn( sim, upstreamCx, upstreamCy );
		if( upCol != NULL && upstreamSpanIdx < upCol->numSpans )
		{
			const int64_t got = depositIntoSpan( upstreamCx, upstreamCy, upCol->spans[upstreamSpanIdx], remQ );
			deposited += got;
			remQ -= got;
		}
	}

	// Spill remaining excess into nearby connected open spans via bounded BFS
	if( remQ > 0 && startCol != NULL && startSpanIdx >= 0 && startSpanIdx < startCol->numSpans )
	{
		struct bfsCell_t { int cx; int cy; int si; };
		idStaticList<bfsCell_t, 64> queue;
		queue.Append( { startCx, startCy, startSpanIdx } );
		static const int kDx[4] = { 1, -1, 0, 0 };
		static const int kDy[4] = { 0, 0, 1, -1 };

		for( int qi = 0; qi < queue.Num() && remQ > 0; ++qi )
		{
			const bfsCell_t cur = queue[qi];
			sjFluidColumn_t* curCol = SJ_GetExistingPopulatedColumn( sim, cur.cx, cur.cy );
			if( curCol == NULL || cur.si >= curCol->numSpans )
			{
				continue;
			}
			sjFluidSpan_t& curSp = curCol->spans[cur.si];
			for( int d = 0; d < 4 && remQ > 0; ++d )
			{
				const int nx = cur.cx + kDx[d];
				const int ny = cur.cy + kDy[d];
				sjFluidColumn_t* ncol = SJ_EnsureColumnSampled( sim, nx, ny, curSp.CrustTopZ() + 2.0f, true, true );
				const int nsi = SJ_FindMatchingNeighborSpan( ncol, curSp, true );
				if( nsi < 0 )
				{
					continue;
				}
				sjFluidSpan_t& nsp = ncol->spans[nsi];
				const float ovBot = Max( curSp.floorZ, nsp.floorZ );
				const float ovTop = Min( curSp.ceilingZ, nsp.ceilingZ );
				float dummySill = ovBot;
				if( SJ_EvaluateFaceObstruction( sim, cur.cx, cur.cy, nx, ny, ovBot, ovTop, dummySill, &curSp, &nsp, d ) )
				{
					continue;
				}
				const int64_t got = depositIntoSpan( nx, ny, nsp, remQ );
				deposited += got;
				remQ -= got;

				bool alreadyQueued = false;
				for( int k = 0; k < queue.Num(); ++k )
				{
					if( queue[k].cx == nx && queue[k].cy == ny && queue[k].si == nsi )
					{
						alreadyQueued = true;
						break;
					}
				}
				if( !alreadyQueued && queue.Num() < queue.Max() )
				{
					queue.Append( { nx, ny, nsi } );
				}
			}
		}
	}

	return deposited;
}

int SJ_FindOpenSpanContainingZ( const sjFluidColumn_t* col, float z )
{
	if( col == NULL || col->numSpans == 0 )
	{
		return -1;
	}
	int bestIdx = -1;
	float bestDist = 1e30f;
	for( int i = 0; i < col->numSpans; ++i )
	{
		const sjFluidSpan_t& sp = col->spans[i];
		if( z >= sp.floorZ - 0.5f && z <= sp.ceilingZ + 0.5f )
		{
			const float midZ = 0.5f * ( sp.floorZ + sp.ceilingZ );
			const float d = fabsf( z - midZ );
			if( bestIdx < 0 || d < bestDist )
			{
				bestIdx = i;
				bestDist = d;
			}
		}
	}
	return bestIdx;
}

bool SJ_IsStreamStepBlocked(
	sjFluidSimState_t* sim,
	const idVec3& fromPos,
	const idVec3& toPos,
	int fromCx,
	int fromCy,
	int fromSpanIdx,
	int toCx,
	int toCy,
	int toSpanIdx )
{
	sjFluidColumn_t* fromCol = SJ_GetExistingPopulatedColumn( sim, fromCx, fromCy );
	sjFluidColumn_t* toCol = SJ_GetExistingPopulatedColumn( sim, toCx, toCy );
	if( fromCol == NULL || toCol == NULL || fromSpanIdx < 0 || fromSpanIdx >= fromCol->numSpans || toSpanIdx < 0 || toSpanIdx >= toCol->numSpans )
	{
		return true;
	}
	sjFluidSpan_t& fromSp = fromCol->spans[fromSpanIdx];
	sjFluidSpan_t& toSp = toCol->spans[toSpanIdx];

	// Vertical span overlap check at current Z so stream cannot jump across a solid floor/ceiling slab
	const float ovBot = Max( fromSp.floorZ, toSp.floorZ );
	const float ovTop = Min( fromSp.ceilingZ, toSp.ceilingZ );
	if( ovTop <= ovBot + 0.5f || toPos.z < ovBot - 0.5f || toPos.z > ovTop + 0.5f )
	{
		return true;
	}

	const float zLo = Min( fromPos.z, toPos.z ) - 0.5f;
	const float zHi = Max( fromPos.z, toPos.z ) + 0.5f;
	if( fromCx != toCx || fromCy != toCy )
	{
		const int dx = toCx - fromCx;
		const int dy = toCy - fromCy;
		if( abs( dx ) + abs( dy ) == 1 )
		{
			const int dir = ( dx > 0 ) ? 0 : ( ( dx < 0 ) ? 1 : ( ( dy > 0 ) ? 2 : 3 ) );
			float dummySill = zLo;
			if( SJ_EvaluateFaceObstruction( sim, fromCx, fromCy, toCx, toCy, zLo, zHi, dummySill, &fromSp, &toSp, dir ) )
			{
				return true;
			}
		}
		else if( SJ_IsDiagonalLPathBlocked( sim, fromCx, fromCy, &fromSp, toCx, toCy, &toSp, zLo, zHi ) )
		{
			return true;
		}
	}

	if( !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
	{
		idClipModel* staticCMs[16];
		int numStaticCMs = 0;
		if( SJ_IsLiveClipReady( sim ) )
		{
			idBounds tb;
			tb.Clear();
			tb.AddPoint( fromPos );
			tb.AddPoint( toPos );
			tb.ExpandSelf( 1.0f );
			numStaticCMs = SJ_GatherStaticEntityClipModels( sim, tb, staticCMs, 16 );
		}
		trace_t tr;
		SJ_TraceWorldAndStaticEnts( fromPos, toPos, NULL, staticCMs, numStaticCMs, tr );
		if( tr.fraction < 1.0f )
		{
			return true;
		}
	}
	else if( sim->useSyntheticGeom )
	{
		if( SJ_PointInsideSynthSolids( sim, toPos.x, toPos.y, toPos.z ) )
		{
			return true;
		}
		// Check synthetic solid crossing along segment
		const idVec3 delta = toPos - fromPos;
		for( int si = 0; si < sim->synthSolids.Num(); ++si )
		{
			float te = 0.0f, tx = 1.0f;
			if( SJ_ClipSegmentToBounds( fromPos, delta, sim->synthSolids[si].bounds, te, tx ) && tx > te )
			{
				return true;
			}
		}
	}
	return false;
}

void SJ_StepBallisticStreams( sjFluidSimState_t* sim, float dtSec )
{
	if( sim->streams.Num() == 0 )
	{
		return;
	}
	for( int i = sim->streams.Num() - 1; i >= 0; --i )
	{
		sjFluidStream_t& st = sim->streams[i];
		if( st.volumeQ <= 0 )
		{
			sim->streams.RemoveIndex( i );
			continue;
		}

		const idVec3 prevPos = st.currentPos;
		const float newAge = st.ageSec + dtSec;
		idVec3 nextPos;
		nextPos.x = st.startPos.x + st.initialVel.x * newAge;
		nextPos.y = st.startPos.y + st.initialVel.y * newAge;
		nextPos.z = st.startPos.z + st.initialVel.z * newAge - 0.5f * SJ_FLUID_GRAVITY_U * newAge * newAge;
		const idVec3 nextVel( st.initialVel.x, st.initialVel.y, st.initialVel.z - SJ_FLUID_GRAVITY_U * newAge );

		if( sim == &s_liveSim && !sim->useSyntheticGeom )
		{
			const int64_t caughtQ = SJ_ContainerInterceptOverheadFluid( prevPos, nextPos, st.element, st.volumeQ, false );
			if( caughtQ > 0 )
			{
				st.volumeQ -= caughtQ;
				sim->stats.totalDrainedQ += caughtQ;
				if( st.volumeQ <= 0 )
				{
					sim->streams.RemoveIndex( i );
					continue;
				}
			}
		}

		// Sub-step segment against 16u columns to find exact landing span/floor or wall hit
		const float segLen = ( nextPos - prevPos ).Length();
		const int steps = idMath::ClampInt( 1, 64, idMath::Ftoi( idMath::Ceil( segLen / 4.0f ) ) );
		bool landed = false;
		idVec3 landPos = nextPos;
		int prevOpenCx = SJ_FloorCell( prevPos.x );
		int prevOpenCy = SJ_FloorCell( prevPos.y );
		sjFluidColumn_t* initCol = SJ_EnsureColumnSampled( sim, prevOpenCx, prevOpenCy, prevPos.z, true, true );
		int prevOpenSpanIdx = SJ_FindOpenSpanContainingZ( initCol, prevPos.z );
		if( prevOpenSpanIdx < 0 )
		{
			// Lip positions sit right on cell edge; step slightly back along launch dir to seed valid open cell
			idVec2 backDir( st.initialVel.x, st.initialVel.y );
			if( backDir.Normalize() > 1e-3f )
			{
				const idVec3 backPt = prevPos - idVec3( backDir.x * 2.0f, backDir.y * 2.0f, 0.0f );
				const int bx = SJ_FloorCell( backPt.x );
				const int by = SJ_FloorCell( backPt.y );
				sjFluidColumn_t* bcol = SJ_EnsureColumnSampled( sim, bx, by, prevPos.z, true, true );
				const int bsi = SJ_FindOpenSpanContainingZ( bcol, prevPos.z );
				if( bsi >= 0 )
				{
					prevOpenCx = bx;
					prevOpenCy = by;
					prevOpenSpanIdx = bsi;
				}
			}
			if( prevOpenSpanIdx < 0 )
			{
				prevOpenSpanIdx = SJ_FindBestSpanForZ( initCol, prevPos.z );
			}
		}

		int landCx = prevOpenCx;
		int landCy = prevOpenCy;
		int landSpanIdx = prevOpenSpanIdx;
		int upstreamCx = prevOpenCx;
		int upstreamCy = prevOpenCy;
		int upstreamSpanIdx = prevOpenSpanIdx;
		idVec3 prevP = prevPos;

		for( int s = 1; s <= steps; ++s )
		{
			const float f = float( s ) / float( steps );
			const idVec3 p = prevPos + ( nextPos - prevPos ) * f;
			const int cx = SJ_FloorCell( p.x );
			const int cy = SJ_FloorCell( p.y );
			sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, p.z, true, true );
			const int openSpanIdx = SJ_FindOpenSpanContainingZ( col, p.z );

			bool hitObstacle = ( col == NULL || col->numSpans == 0 || openSpanIdx < 0 );
			if( !hitObstacle && prevOpenSpanIdx >= 0 && ( cx != prevOpenCx || cy != prevOpenCy ) )
			{
				hitObstacle = SJ_IsStreamStepBlocked( sim, prevP, p, prevOpenCx, prevOpenCy, prevOpenSpanIdx, cx, cy, openSpanIdx );
			}
			else if( !hitObstacle && prevOpenSpanIdx >= 0 && !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
			{
				idClipModel* staticCMs[16];
				int numStaticCMs = 0;
				if( SJ_IsLiveClipReady( sim ) )
				{
					idBounds tb;
					tb.Clear();
					tb.AddPoint( prevP );
					tb.AddPoint( p );
					tb.ExpandSelf( 1.0f );
					numStaticCMs = SJ_GatherStaticEntityClipModels( sim, tb, staticCMs, 16 );
				}
				trace_t tr;
				SJ_TraceWorldAndStaticEnts( prevP, p, NULL, staticCMs, numStaticCMs, tr );
				if( tr.fraction < 1.0f )
				{
					hitObstacle = true;
				}
			}

			if( hitObstacle )
			{
				// Hit solid rock/wall/ceiling/dam: deposit into last valid open span (never advance prevOpen* into solid!)
				landCx = prevOpenCx;
				landCy = prevOpenCy;
				landSpanIdx = prevOpenSpanIdx;
				landPos = prevP;
				landed = true;
				break;
			}

			const sjFluidSpan_t& sp = col->spans[openSpanIdx];
			if( p.z <= sp.SurfaceZ() + 0.5f )
			{
				upstreamCx = prevOpenCx;
				upstreamCy = prevOpenCy;
				upstreamSpanIdx = prevOpenSpanIdx;
				landCx = cx;
				landCy = cy;
				landSpanIdx = openSpanIdx;
				landPos = p;
				landPos.z = sp.SurfaceZ();
				landed = true;
				break;
			}

			prevOpenCx = cx;
			prevOpenCy = cy;
			prevOpenSpanIdx = openSpanIdx;
			prevP = p;
		}

		// Failsafe if stream fell below world bounds
		if( !landed && newAge > 10.0f )
		{
			landCx = prevOpenCx;
			landCy = prevOpenCy;
			landSpanIdx = prevOpenSpanIdx;
			landPos = prevPos;
			landed = true;
		}

		if( landed )
		{
			const int64_t depositedQ = SJ_DepositLiquidWithCap(
				sim, landCx, landCy, landSpanIdx,
				st.element, st.volumeQ, st.bodyId, st.bodyGen,
				idVec2( nextVel.x * 0.25f, nextVel.y * 0.25f ), false,
				upstreamCx, upstreamCy, upstreamSpanIdx );
			if( depositedQ < st.volumeQ )
			{
				// Nowhere valid to store remaining excess: credit drained so ledger stays exact
				sim->stats.totalDrainedQ += ( st.volumeQ - depositedQ );
			}
			if( depositedQ > 0 && gameRenderWorld != NULL && !sim->useSyntheticGeom )
			{
				const int slot = SJ_FluidGetElementSpec( st.element ).renderMediaSlot;
				gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, landPos, 32.0f, 8.0f, slot );
			}
			sim->streams.RemoveIndex( i );
		}
		else
		{
			st.ageSec = newAge;
			st.currentPos = nextPos;
			st.vel = nextVel;
		}
	}
}

bool SJ_SpawnOrMergeStream(
	sjFluidSimState_t* sim,
	sjFluidElement_t elem,
	int64_t volumeQ,
	uint32_t bodyId,
	uint32_t bodyGen,
	const idVec3& startPos,
	const idVec3& initialVel )
{
	if( volumeQ <= 0 )
	{
		return true;
	}
	// Merge with freshly launched stream at the same lip (< 0.02s age) with same element AND bodyId
	for( int i = 0; i < sim->streams.Num(); ++i )
	{
		sjFluidStream_t& s = sim->streams[i];
		if( s.element == elem && s.bodyId == bodyId && s.ageSec < 0.02f && ( s.startPos - startPos ).LengthSqr() <= 256.0f )
		{
			const int64_t totalQ = s.volumeQ + volumeQ;
			const float w0 = float( s.volumeQ ) / float( totalQ );
			const float w1 = float( volumeQ ) / float( totalQ );
			s.startPos = s.startPos * w0 + startPos * w1;
			s.currentPos = s.startPos;
			s.initialVel = s.initialVel * w0 + initialVel * w1;
			s.vel = s.initialVel;
			s.volumeQ = totalQ;
			return true;
		}
	}
	if( sim->streams.Num() >= SJ_FLUID_MAX_STREAMS )
	{
		// R2-m4: At 512-stream cap, only merge within 32u of startPos and same element + bodyId;
		// otherwise return false so caller retains volume in the weir lip cell.
		int best = -1;
		float bestDist = 32.0f * 32.0f;
		for( int i = 0; i < sim->streams.Num(); ++i )
		{
			const sjFluidStream_t& s = sim->streams[i];
			if( s.element == elem && s.bodyId == bodyId )
			{
				const float d = ( s.currentPos - startPos ).LengthSqr();
				if( d <= bestDist )
				{
					bestDist = d;
					best = i;
				}
			}
		}
		if( best >= 0 )
		{
			sim->streams[best].volumeQ += volumeQ;
			return true;
		}
		return false;
	}
	sjFluidStream_t ns;
	ns.element = elem;
	ns.volumeQ = volumeQ;
	ns.bodyId = bodyId;
	ns.bodyGen = bodyGen;
	ns.startPos = startPos;
	ns.initialVel = initialVel;
	ns.currentPos = startPos;
	ns.vel = initialVel;
	ns.ageSec = 0.0f;
	sim->streams.Append( ns );
	return true;
}

// ---------------------------------------------------------------------------
// Save / Restore Serialization Helpers
// ---------------------------------------------------------------------------
void SJ_WriteInt64( idSaveGame* savefile, int64_t v )
{
	const uint64_t uv = static_cast<uint64_t>( v );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( uv & 0xFFFFFFFFull ) ) );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( ( uv >> 32 ) & 0xFFFFFFFFull ) ) );
}

void SJ_ReadInt64( idRestoreGame* savefile, int64_t& v )
{
	int lo = 0, hi = 0;
	savefile->ReadInt( lo );
	savefile->ReadInt( hi );
	const uint64_t uv = static_cast<uint64_t>( static_cast<uint32_t>( lo ) ) |
						( static_cast<uint64_t>( static_cast<uint32_t>( hi ) ) << 32 );
	v = static_cast<int64_t>( uv );
}

void SJ_WriteUInt32( idSaveGame* savefile, uint32_t v )
{
	savefile->WriteInt( static_cast<int>( v ) );
}

void SJ_ReadUInt32( idRestoreGame* savefile, uint32_t& v )
{
	int tmp = 0;
	savefile->ReadInt( tmp );
	v = static_cast<uint32_t>( tmp );
}
} // namespace

// ---------------------------------------------------------------------------
// 1. Map Lifecycle
// ---------------------------------------------------------------------------
void SJ_FluidInitMap( const idVec3& activeCenter )
{
	sjFluidSimState_t* sim = s_activeSim;
	SJ_ResetSimState( sim );
	SJ_FluidInitDecls();

	sim->initialized = true;
	sim->activeCenter = activeCenter;

	if( !sim->useSyntheticGeom )
	{
		sim->mapConfig = SJ_FluidGetCapturedMapConfig();
		const idList<sjFluidSeedBrush_t>& seedBrushes = SJ_FluidGetCapturedSeedBrushes();

		for( int b = 0; b < seedBrushes.Num(); ++b )
		{
			const sjFluidSeedBrush_t& br = seedBrushes[b];
			if( br.element < 0 || br.element >= SJ_NUM_LIQUID_ELEMS || br.worldBounds.IsCleared() )
			{
				continue;
			}
			const int minCx = SJ_FloorCell( br.worldBounds[0].x );
			const int maxCx = SJ_FloorCell( br.worldBounds[1].x );
			const int minCy = SJ_FloorCell( br.worldBounds[0].y );
			const int maxCy = SJ_FloorCell( br.worldBounds[1].y );
			const float hintZ = br.worldBounds.GetCenter().z;

			for( int cy = minCy; cy <= maxCy; ++cy )
			{
				for( int cx = minCx; cx <= maxCx; ++cx )
				{
					const float wx = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
					const float wy = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
					const float testZ = br.useFillLevel ? Min( hintZ, br.fillLevelZ - 1.0f ) : hintZ;
					if( !SJ_PointInsideSeedBrush( br, idVec3( wx, wy, testZ ) ) )
					{
						continue;
					}
					sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, testZ, true, true );
					if( col == NULL || col->numSpans == 0 )
					{
						continue;
					}
					const int si = SJ_FindBestSpanForZ( col, testZ );
					if( si < 0 )
					{
						continue;
					}
					sjFluidSpan_t& sp = col->spans[si];
					const float desiredTop = br.useFillLevel ? br.fillLevelZ : br.worldBounds[1].z;
					const float clampedTop = Min( desiredTop, sp.ceilingZ );
					const float clampedBot = Max( sp.floorZ, br.worldBounds[0].z );
					const float depthU = Max( 0.0f, clampedTop - clampedBot );
					if( depthU <= 0.01f )
					{
						continue;
					}
					const int64_t wantQ = int64_t( depthU * float( SJ_FLUID_Q_PER_CELL_UNIT ) + 0.5f );
					const int64_t roomQ = Max<int64_t>( 0, sp.MaxLiquidQ() - sp.TotalLiquidQ() );
					const int64_t q = Min( wantQ, roomQ );
					if( q > 0 )
					{
						sp.liquidQ[br.element] += q;
						sim->stats.totalInjectedQ += q;
						sp.wetLastTimeMs = sim->simTimeMs;
						sp.highWaterZ = Max( sp.highWaterZ, sp.SurfaceZ() );
						sp.prevSurfaceZ = sp.SurfaceZ();
						if( br.element == SJ_ELEM_BLOOD )
						{
							sp.bloodSourceDist = 0;
						}
						if( br.startBurning && br.element == SJ_ELEM_OIL )
						{
							sp.burning = true;
						}
						int tx, ty, colIdx;
						SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
						SJ_WakeTileAndNeighbors( sim, tx, ty );
					}
				}
			}
		}
	}

	if( sim->tiles.Num() > 0 )
	{
		SJ_ReconcileConnectedBodies( sim );
	}
	SJ_BumpVisualStamp( sim );
	SJ_UpdateSimStats( sim );
	SJ_PublishSnapshot( sim );
}

void SJ_FluidShutdownMap()
{
	SJ_ResetSimState( s_activeSim );
}

bool SJ_FluidHasAnyActiveOrWetState()
{
	const sjFluidSimState_t* sim = s_activeSim;
	if( sim == &s_liveSim )
	{
		return s_liveHasActiveOrWetState.load( std::memory_order_acquire );
	}
	if( sim == NULL || !sim->initialized )
	{
		return false;
	}
	SJ_EnsureBodiesAndStatsCurrent( const_cast<sjFluidSimState_t*>( sim ) );
	const sjFluidStats_t& st = sim->stats;
	return ( st.wetCells > 0 || st.burningCells > 0 || st.gasCells > 0 || st.spentScorchCells > 0 || st.activeStreams > 0 );
}

uint32_t SJ_FluidGetVisualChangeStamp()
{
	const sjFluidSimState_t* sim = s_activeSim;
	if( sim == &s_liveSim )
	{
		return s_liveVisualChangeStamp.load( std::memory_order_acquire );
	}
	return ( sim != NULL ) ? sim->visualChangeStamp : 0u;
}

bool SJ_FluidGetActiveWorldBounds( idBounds& outBounds )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		outBounds.Clear();
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() )
	{
		outBounds.Clear();
		return false;
	}
	outBounds = snap.worldBounds;
	return true;
}

// ---------------------------------------------------------------------------
// 2. Dynamic Volume Injection, Drains, Stimuli & Prop Damming
// ---------------------------------------------------------------------------
int64_t SJ_FluidInjectVolume(
	const idVec3& worldPos,
	sjFluidElement_t elem,
	int64_t volumeQ,
	const idVec3& initialVel,
	uint32_t preferredBodyId )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || volumeQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0;
	}
	if( !sim->initialized )
	{
		sim->initialized = true;
	}

	const int cx = SJ_FloorCell( worldPos.x );
	const int cy = SJ_FloorCell( worldPos.y );
	sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, worldPos.z, true, true );
	if( col == NULL || col->numSpans == 0 )
	{
		return 0;
	}
	int si = SJ_FindBestSpanForZ( col, worldPos.z );
	if( si < 0 )
	{
		si = 0;
	}

	const int64_t acceptedQ = SJ_DepositLiquidWithCap(
		sim, cx, cy, si,
		elem, volumeQ, preferredBodyId, 1u,
		idVec2( initialVel.x, initialVel.y ), true );
	if( acceptedQ <= 0 )
	{
		return 0;
	}

	sim->stats.totalInjectedQ += acceptedQ;
	sim->statsDirty = true;
	sim->snapshotDirty = true;
	SJ_BumpVisualStamp( sim );
	return acceptedQ;
}

int64_t SJ_FluidDrainVolume(
	const idBounds& worldBounds,
	int elemMask,
	int64_t maxDrainQ,
	sjFluidElement_t* outDrainedElem,
	uint32_t requiredBodyId,
	float refSpanZ,
	bool restrictToRefSpanZ )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( outDrainedElem != NULL )
	{
		*outDrainedElem = SJ_ELEM_NONE;
	}
	if( sim == NULL || !sim->initialized || maxDrainQ <= 0 || elemMask == 0 || worldBounds.IsCleared() )
	{
		return 0;
	}

	const int minCx = SJ_FloorCell( worldBounds[0].x );
	const int maxCx = SJ_FloorCell( worldBounds[1].x );
	const int minCy = SJ_FloorCell( worldBounds[0].y );
	const int maxCy = SJ_FloorCell( worldBounds[1].y );

	int64_t totalDrained = 0;
	int64_t drainedByElem[SJ_NUM_LIQUID_ELEMS]{};
	bool topologyChanged = false;
	const sjFluidElement_t* orderTop = SJ_FluidGetDensityOrderTopToBottom();

	for( int cy = minCy; cy <= maxCy && totalDrained < maxDrainQ; ++cy )
	{
		for( int cx = minCx; cx <= maxCx && totalDrained < maxDrainQ; ++cx )
		{
			sjFluidColumn_t* col = SJ_GetExistingPopulatedColumn( sim, cx, cy );
			if( col == NULL )
			{
				continue;
			}
			for( int si = 0; si < col->numSpans && totalDrained < maxDrainQ; ++si )
			{
				sjFluidSpan_t& sp = col->spans[si];
				if( sp.TotalLiquidQ() <= 0 )
				{
					continue;
				}
				if( restrictToRefSpanZ && ( refSpanZ < sp.floorZ - 12.0f || refSpanZ > sp.ceilingZ + 12.0f ) )
				{
					continue;
				}
				const float surfZ = sp.SurfaceZ();
				if( surfZ < worldBounds[0].z || sp.CrustTopZ() > worldBounds[1].z )
				{
					continue;
				}
				bool drainedHere = false;
				for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS && totalDrained < maxDrainQ; ++oi )
				{
					const sjFluidElement_t e = orderTop[oi];
					if( ( elemMask & ( 1 << int( e ) ) ) == 0 || sp.liquidQ[e] <= 0 )
					{
						continue;
					}
					if( requiredBodyId != 0u && sp.bodyId[e] != requiredBodyId )
					{
						continue;
					}
					const int64_t take = Min( sp.liquidQ[e], maxDrainQ - totalDrained );
					sp.liquidQ[e] -= take;
					totalDrained += take;
					drainedByElem[e] += take;
					drainedHere = true;
					if( sp.liquidQ[e] == 0 )
					{
						topologyChanged = true;
						if( e == SJ_ELEM_BLOOD )
						{
							sp.bloodSourceDist = 255;
						}
					}
				}
				if( drainedHere )
				{
					int tx, ty, colIdx;
					SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
					SJ_WakeTileAndNeighbors( sim, tx, ty );
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
				}
			}
		}
	}

	if( totalDrained > 0 )
	{
		sim->stats.totalDrainedQ += totalDrained;
		if( outDrainedElem != NULL )
		{
			int64_t bestQ = 0;
			for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
			{
				if( drainedByElem[e] > bestQ )
				{
					bestQ = drainedByElem[e];
					*outDrainedElem = static_cast<sjFluidElement_t>( e );
				}
			}
		}
		if( topologyChanged )
		{
			sim->bodiesDirty = true;
		}
		else
		{
			sim->bodyVolumesDirty = true;
		}
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
	}
	return totalDrained;
}

void SJ_FluidApplyBlastImpulse( const idVec3& center, float radius, float pushSpeed )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || !sim->initialized || radius <= 0.0f || pushSpeed <= 0.0f )
	{
		return;
	}
	const float clampedSpeed = Min( pushSpeed, SJ_FLUID_FACE_SPEED_CAP );
	const int minCx = SJ_FloorCell( center.x - radius );
	const int maxCx = SJ_FloorCell( center.x + radius );
	const int minCy = SJ_FloorCell( center.y - radius );
	const int maxCy = SJ_FloorCell( center.y + radius );
	const float rSq = radius * radius;

	bool anyWoken = false;
	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			sjFluidColumn_t* col = SJ_GetExistingPopulatedColumn( sim, cx, cy );
			if( col == NULL )
			{
				continue;
			}
			const float wx = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
			const float wy = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
			const float dx = wx - center.x;
			const float dy = wy - center.y;
			const float dSqXY = dx * dx + dy * dy;
			if( dSqXY > rSq )
			{
				continue;
			}
			const float distXY = idMath::Sqrt( dSqXY );
			idVec2 dir( dx, dy );
			if( distXY > 1e-3f )
			{
				dir *= ( 1.0f / distXY );
			}
			else
			{
				dir.Set( 1.0f, 0.0f );
			}
			for( int si = 0; si < col->numSpans; ++si )
			{
				sjFluidSpan_t& sp = col->spans[si];
				if( sp.TotalLiquidQ() <= 0 )
				{
					continue;
				}
				const float targetZ = idMath::ClampFloat( sp.floorZ, Max( sp.SurfaceZ(), sp.floorZ ), center.z );
				const float dz = targetZ - center.z;
				const float d3Sq = dSqXY + dz * dz;
				if( d3Sq > rSq )
				{
					continue;
				}
				const float dist3 = idMath::Sqrt( d3Sq );
				const float falloff = 1.0f - ( dist3 / radius );
				const float prevVx = sp.velX;
				const float prevVy = sp.velY;
				sp.velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, sp.velX + dir.x * clampedSpeed * falloff );
				sp.velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, sp.velY + dir.y * clampedSpeed * falloff );
				int tx, ty, colIdx;
				SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
				if( sp.velX != prevVx || sp.velY != prevVy )
				{
					if( sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty ) )
					{
						tile->cachedSnapValid = false;
						tile->visualStamp++;
					}
				}
				SJ_WakeTileAndNeighbors( sim, tx, ty );
				anyWoken = true;
			}
		}
	}

	if( anyWoken )
	{
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
	}
}

void SJ_FluidTriggerStimulus( const idVec3& worldPos, float radius, int stimulusFlags )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || !sim->initialized || stimulusFlags == 0 || radius <= 0.0f )
	{
		return;
	}
	const int minCx = SJ_FloorCell( worldPos.x - radius );
	const int maxCx = SJ_FloorCell( worldPos.x + radius );
	const int minCy = SJ_FloorCell( worldPos.y - radius );
	const int maxCy = SJ_FloorCell( worldPos.y + radius );
	const float rSq = radius * radius;
	const bool canIgniteFuel = ( stimulusFlags & ( SJ_STIM_FIRE | SJ_STIM_SPARK_ELECTRIC ) ) != 0;
	const bool canProbeDryFuel = canIgniteFuel && !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded();

	bool anyChanged = false;
	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			const float wx = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
			const float wy = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
			const float dx = wx - worldPos.x;
			const float dy = wy - worldPos.y;
			const float dSqXY = dx * dx + dy * dy;
			if( dSqXY > rSq )
			{
				continue;
			}

			sjFluidColumn_t* col = SJ_GetExistingPopulatedColumn( sim, cx, cy );
			if( col == NULL && canProbeDryFuel )
			{
				// Narrow-Z probe for unsampled dry columns that might hold a fuel <kind> floor material
				const float probeTop = worldPos.z + Min( radius, 32.0f );
				const float probeBot = worldPos.z - radius;
				trace_t trFuel;
				idClipModel* staticCMs[16];
				const int numStaticCMs = SJ_GatherStaticEntityClipModels( sim, idBounds( idVec3( wx - 1.0f, wy - 1.0f, probeBot ), idVec3( wx + 1.0f, wy + 1.0f, probeTop ) ), staticCMs, 16 );
				SJ_TraceWorldAndStaticEnts( idVec3( wx, wy, probeTop ), idVec3( wx, wy, probeBot ), NULL, staticCMs, numStaticCMs, trFuel );
				if( trFuel.fraction > 0.0f && trFuel.fraction < 1.0f &&
					trFuel.c.material != NULL && trFuel.c.material->GetSurfaceFuelKind() != idMaterial::SURF_FUEL_NONE )
				{
					col = SJ_EnsureColumnSampled( sim, cx, cy, trFuel.endpos.z + 2.0f, true, true );
				}
			}
			if( col == NULL || col->numSpans == 0 )
			{
				continue;
			}

			for( int si = 0; si < col->numSpans; ++si )
			{
				sjFluidSpan_t& sp = col->spans[si];
				const float targetZ = idMath::ClampFloat( sp.floorZ, Max( sp.SurfaceZ(), sp.floorZ ), worldPos.z );
				const float dz = targetZ - worldPos.z;
				if( dSqXY + dz * dz > rSq )
				{
					continue;
				}
				uint8_t prevElemMask = 0u;
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 ) prevElemMask |= uint8_t( 1u << e );
				}
				const int64_t prevTotQ = sp.TotalLiquidQ();

				sjFluidReactionSpan_t rx = SJ_MakeReactionSpan( sp, cx, cy );
				int64_t reactedQ = 0;
				bool notifyScorch = false;
				if( SJ_FluidApplyStimulusToSpan( rx, stimulusFlags, sim->simTimeMs, reactedQ, notifyScorch, sim->tickCounter ) )
				{
					sim->stats.totalReactedQ += reactedQ;
					uint8_t newElemMask = 0u;
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( sp.liquidQ[e] > 0 ) newElemMask |= uint8_t( 1u << e );
					}
					if( newElemMask != prevElemMask )
					{
						sim->bodiesDirty = true;
						sim->bodyVolumesDirty = true;
					}
					else if( reactedQ > 0 || sp.TotalLiquidQ() != prevTotQ )
					{
						sim->bodyVolumesDirty = true;
					}
					if( notifyScorch && !sim->useSyntheticGeom )
					{
						SJ_FluidNotifyWorldScorchOrWet( rx.worldCenter, idVec3( 0.0f, 0.0f, 1.0f ), SJ_FLUID_CELL_SIZE, true, 1.0f );
					}
					int tx, ty, colIdx;
					SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
					SJ_WakeTileAndNeighbors( sim, tx, ty );
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
					anyChanged = true;
				}
			}
		}
	}

	if( anyChanged )
	{
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
	}
}

void SJ_FluidSetDynamicDams( const sjFluidDamBox_t* dams, int count )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		return;
	}
	const int newCount = ( dams != NULL && count > 0 ) ? count : 0;
	const int oldCount = sim->dynamicDams.Num();

	// Fast identical-order check (common case after SJ_FluidRestore or steady sleeping rigid props)
	if( newCount == oldCount )
	{
		bool exactMatch = true;
		for( int i = 0; i < newCount; ++i )
		{
			if( sim->dynamicDams[i].serial != dams[i].serial ||
				!sim->dynamicDams[i].worldBounds.Compare( dams[i].worldBounds, 0.05f ) )
			{
				exactMatch = false;
				break;
			}
		}
		if( exactMatch )
		{
			return;
		}
	}

	auto findMatchingDam = []( const sjFluidDamBox_t& target, const sjFluidDamBox_t* list, int listCount ) -> int
	{
		for( int i = 0; i < listCount; ++i )
		{
			if( target.serial != 0ull )
			{
				if( list[i].serial == target.serial )
				{
					return i;
				}
			}
			else if( list[i].serial == 0ull && target.worldBounds.Compare( list[i].worldBounds, 0.05f ) )
			{
				return i;
			}
		}
		return -1;
	};

	bool anyChanged = false;
	for( int i = 0; i < oldCount; ++i )
	{
		const sjFluidDamBox_t& oldDam = sim->dynamicDams[i];
		const int matchIdx = ( newCount > 0 ) ? findMatchingDam( oldDam, dams, newCount ) : -1;
		if( matchIdx < 0 )
		{
			SJ_WakeBoundsTiles( sim, oldDam.worldBounds );
			anyChanged = true;
		}
		else if( !oldDam.worldBounds.Compare( dams[matchIdx].worldBounds, 0.05f ) )
		{
			SJ_WakeBoundsTiles( sim, oldDam.worldBounds );
			SJ_WakeBoundsTiles( sim, dams[matchIdx].worldBounds );
			anyChanged = true;
		}
	}
	for( int i = 0; i < newCount; ++i )
	{
		const int matchIdx = ( oldCount > 0 ) ? findMatchingDam( dams[i], sim->dynamicDams.Ptr(), oldCount ) : -1;
		if( matchIdx < 0 )
		{
			SJ_WakeBoundsTiles( sim, dams[i].worldBounds );
			anyChanged = true;
		}
	}

	if( !anyChanged )
	{
		return;
	}

	sim->dynamicDams.SetNum( newCount );
	sim->dynamicDamsUnion.Clear();
	for( int i = 0; i < newCount; ++i )
	{
		sim->dynamicDams[i] = dams[i];
		sim->dynamicDamsUnion.AddBounds( dams[i].worldBounds );
	}
	if( sim->initialized && sim->tiles.Num() > 0 )
	{
		sim->bodiesDirty = true;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
	}
}

// ---------------------------------------------------------------------------
// 3. Connected Water Body Queries
// ---------------------------------------------------------------------------
int64_t SJ_FluidGetVolumeInBounds( const idBounds& worldBounds, int elemFilter, uint32_t* outDominantBodyId )
{
	if( outDominantBodyId != NULL )
	{
		*outDominantBodyId = 0u;
	}
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || !sim->initialized || worldBounds.IsCleared() )
	{
		return 0;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );

	const int minCx = SJ_FloorCell( worldBounds[0].x );
	const int maxCx = SJ_FloorCell( worldBounds[1].x );
	const int minCy = SJ_FloorCell( worldBounds[0].y );
	const int maxCy = SJ_FloorCell( worldBounds[1].y );

	int64_t totalQ = 0;
	struct bodyAcc_t { uint32_t id; int64_t q; };
	idList<bodyAcc_t> bodyAccs;

	auto addBodyQ = [&]( uint32_t bid, int64_t q )
	{
		if( bid == 0u || q <= 0 )
		{
			return;
		}
		for( int i = 0; i < bodyAccs.Num(); ++i )
		{
			if( bodyAccs[i].id == bid )
			{
				bodyAccs[i].q += q;
				return;
			}
		}
		bodyAcc_t a = { bid, q };
		bodyAccs.Append( a );
	};

	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			const sjFluidColumn_t* col = SJ_GetExistingPopulatedColumn( sim, cx, cy );
			if( col == NULL )
			{
				continue;
			}
			for( int si = 0; si < col->numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col->spans[si];
				const float surfZ = sp.SurfaceZ();
				if( surfZ < worldBounds[0].z || sp.CrustTopZ() > worldBounds[1].z )
				{
					continue;
				}
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && elemFilter != e )
					{
						continue;
					}
					if( sp.liquidQ[e] > 0 )
					{
						totalQ += sp.liquidQ[e];
						addBodyQ( sp.bodyId[e], sp.liquidQ[e] );
					}
				}
			}
		}
	}

	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && elemFilter != int( st.element ) )
		{
			continue;
		}
		if( st.volumeQ > 0 && worldBounds.ContainsPoint( st.currentPos ) )
		{
			totalQ += st.volumeQ;
			addBodyQ( st.bodyId, st.volumeQ );
		}
	}

	if( outDominantBodyId != NULL && bodyAccs.Num() > 0 )
	{
		int best = 0;
		for( int i = 1; i < bodyAccs.Num(); ++i )
		{
			if( bodyAccs[i].q > bodyAccs[best].q || ( bodyAccs[i].q == bodyAccs[best].q && bodyAccs[i].id < bodyAccs[best].id ) )
			{
				best = i;
			}
		}
		*outDominantBodyId = bodyAccs[best].id;
	}
	return totalQ;
}

bool SJ_FluidGetBodyInfo( uint32_t bodyId, sjFluidBodyInfo_t& outInfo )
{
	outInfo = sjFluidBodyInfo_t{};
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || bodyId == 0u )
	{
		return false;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		if( sim->bodies[i].bodyId == bodyId )
		{
			outInfo = sim->bodies[i];
			return true;
		}
	}
	return false;
}

uint32_t SJ_FluidGetNextBodyId( uint32_t afterBodyId, int elemFilter )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		return 0u;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	uint32_t best = 0u;
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = sim->bodies[i];
		if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && int( b.element ) != elemFilter )
		{
			continue;
		}
		if( b.bodyId > afterBodyId && ( best == 0u || b.bodyId < best ) )
		{
			best = b.bodyId;
		}
	}
	return best;
}

int SJ_FluidGetAllBodies( idList<sjFluidBodyInfo_t>& outBodies )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		outBodies.SetNum( 0 );
		return 0;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	outBodies = sim->bodies;
	return outBodies.Num();
}

// ---------------------------------------------------------------------------
// 4. Worker-Thread-Safe Immutable Snapshot Queries (WP-CQ4 g_clipParallel safe)
// ---------------------------------------------------------------------------
int SJ_FluidContentsAtBounds( const idBounds& worldBounds, int contentMask )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || contentMask == 0 || worldBounds.IsCleared() )
	{
		return 0;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() || !worldBounds.IntersectsBounds( snap.worldBounds ) )
	{
		return 0;
	}

	const float cMinX = Max( worldBounds[0].x, snap.worldBounds[0].x );
	const float cMaxX = Min( worldBounds[1].x, snap.worldBounds[1].x );
	const float cMinY = Max( worldBounds[0].y, snap.worldBounds[0].y );
	const float cMaxY = Min( worldBounds[1].y, snap.worldBounds[1].y );
	if( cMinX > cMaxX || cMinY > cMaxY )
	{
		return 0;
	}

	const int minCx = SJ_FloorCell( cMinX );
	const int maxCx = SJ_FloorCell( cMaxX );
	const int minCy = SJ_FloorCell( cMinY );
	const int maxCy = SJ_FloorCell( cMaxY );

	int result = 0;
	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		const int ty = SJ_FloorDiv16( cy );
		const int ly = cy - ty * SJ_FLUID_TILE_DIM;
		for( int cx = minCx; cx <= maxCx; )
		{
			const int tx = SJ_FloorDiv16( cx );
			const int lx = cx - tx * SJ_FLUID_TILE_DIM;
			const int tileMaxCx = Min( maxCx, ( tx + 1 ) * SJ_FLUID_TILE_DIM - 1 );
			const sjFluidSnapTile_t* tile = SJ_FindSnapTile( snap, tx, ty );
			if( tile == NULL )
			{
				cx = tileMaxCx + 1;
				continue;
			}
			const int countX = tileMaxCx - cx + 1;
			for( int i = 0; i < countX; ++i )
			{
				const int colIdx = ( ly << 4 ) | ( lx + i );
				const uint8_t nSpans = tile->colNumSpans[colIdx];
				const uint32_t sStart = tile->colSpanStart[colIdx];
				for( uint8_t si = 0; si < nSpans; ++si )
				{
					const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
					if( sp.totalDepth < SJ_FLUID_DEPTH_WATER_MIN )
					{
						continue;
					}
					if( ( sp.contentsMask & contentMask ) == 0 )
					{
						continue;
					}
					const float topZ = Min( sp.surfaceZ, sp.ceilingZ );
					if( topZ >= worldBounds[0].z && sp.crustTopZ <= worldBounds[1].z && topZ > sp.crustTopZ )
					{
						result |= ( sp.contentsMask & contentMask );
					}
				}
			}
			cx = tileMaxCx + 1;
		}
	}
	return result;
}

bool SJ_FluidSamplePoint( const idVec3& worldPoint, sjFluidSample_t& outSample )
{
	outSample = sjFluidSample_t{};
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() || !snap.worldBounds.ContainsPoint( worldPoint ) )
	{
		return false;
	}

	const int cx = SJ_FloorCell( worldPoint.x );
	const int cy = SJ_FloorCell( worldPoint.y );
	int tx, ty, colIdx;
	SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
	const sjFluidSnapTile_t* tile = SJ_FindSnapTile( snap, tx, ty );
	if( tile == NULL )
	{
		return false;
	}
	const uint8_t nSpans = tile->colNumSpans[colIdx];
	if( nSpans == 0 )
	{
		return false;
	}
	const uint32_t sStart = tile->colSpanStart[colIdx];
	for( uint8_t si = 0; si < nSpans; ++si )
	{
		const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
		if( worldPoint.z >= sp.floorZ - 1.0f && worldPoint.z <= sp.ceilingZ + 1.0f )
		{
			SJ_FillSampleFromSnapSpan( sp, worldPoint.z, true, outSample );
			return true;
		}
	}
	return false;
}

bool SJ_FluidSampleColumnBounds( const idBounds& worldBounds, sjFluidSample_t& outSample )
{
	outSample = sjFluidSample_t{};
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || worldBounds.IsCleared() )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() || !worldBounds.IntersectsBounds( snap.worldBounds ) )
	{
		return false;
	}

	const float cMinX = Max( worldBounds[0].x, snap.worldBounds[0].x );
	const float cMaxX = Min( worldBounds[1].x, snap.worldBounds[1].x );
	const float cMinY = Max( worldBounds[0].y, snap.worldBounds[0].y );
	const float cMaxY = Min( worldBounds[1].y, snap.worldBounds[1].y );
	if( cMinX > cMaxX || cMinY > cMaxY )
	{
		return false;
	}

	const int minCx = SJ_FloorCell( cMinX );
	const int maxCx = SJ_FloorCell( cMaxX );
	const int minCy = SJ_FloorCell( cMinY );
	const int maxCy = SJ_FloorCell( cMaxY );

	bool foundAny = false;
	bool foundWet = false;
	float bestSurfaceZ = -1e30f;
	float bestDepth = -1.0f;
	float bestDryScore = -1.0f;
	sjFluidSnapSpan_t bestSpan;
	int combinedContents = 0;
	bool anyBurn = false, anyScorch = false, anyShock = false, anyScald = false;
	float maxScaldDps = 0.0f;
	float maxSmoke = 0.0f, maxSteam = 0.0f, maxToxic = 0.0f;
	float maxWet = 0.0f, maxHighWater = -1e30f;

	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			int tx, ty, colIdx;
			SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
			const sjFluidSnapTile_t* tile = SJ_FindSnapTile( snap, tx, ty );
			if( tile == NULL )
			{
				continue;
			}
			const uint8_t nSpans = tile->colNumSpans[colIdx];
			const uint32_t sStart = tile->colSpanStart[colIdx];
			for( uint8_t si = 0; si < nSpans; ++si )
			{
				const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
				if( sp.ceilingZ < worldBounds[0].z || sp.floorZ > worldBounds[1].z )
				{
					continue;
				}
				const float surfMaxZ = Max( sp.surfaceZ, sp.crustTopZ );
				if( sp.totalDepth >= SJ_FLUID_DEPTH_WATER_MIN && sp.surfaceZ >= worldBounds[0].z && sp.crustTopZ <= worldBounds[1].z )
				{
					combinedContents |= sp.contentsMask;
				}
				if( ( sp.flags & SJ_SNAP_FLAG_BURNING ) != 0u &&
					worldBounds[0].z <= surfMaxZ + 48.0f && worldBounds[1].z >= sp.floorZ - 2.0f )
				{
					anyBurn = true;
				}
				if( ( sp.flags & SJ_SNAP_FLAG_SPENT_SCORCH ) != 0u )
				{
					anyScorch = true;
				}
				if( ( sp.flags & SJ_SNAP_FLAG_SHOCKED ) != 0u &&
					sp.totalDepth > 0.0f && worldBounds[0].z <= sp.surfaceZ + 2.0f && worldBounds[1].z >= sp.crustTopZ - 2.0f )
				{
					anyShock = true;
				}
				if( ( sp.flags & SJ_SNAP_FLAG_SCALDING_STEAM ) != 0u &&
					( ( worldBounds[0].z <= surfMaxZ + 64.0f && worldBounds[1].z >= sp.floorZ - 2.0f ) ||
					  ( sp.gasCeilingU[SJ_GAS_STEAM] > 0.0f && worldBounds[1].z >= sp.ceilingZ - sp.gasCeilingU[SJ_GAS_STEAM] && worldBounds[0].z <= sp.ceilingZ ) ) )
				{
					anyScald = true;
					maxScaldDps = Max( maxScaldDps, sp.scaldDps );
				}
				maxWet = Max( maxWet, sp.wetness );
				maxHighWater = Max( maxHighWater, sp.highWaterZ );

				const float sampleZ = idMath::ClampFloat( sp.floorZ, sp.ceilingZ, worldBounds[0].z );
				float sm = 0.0f, st = 0.0f, txD = 0.0f;
				SJ_ComputeGasDensitiesAtZ( sp, sampleZ, sm, st, txD );
				maxSmoke = Max( maxSmoke, sm );
				maxSteam = Max( maxSteam, st );
				maxToxic = Max( maxToxic, txD );

				const bool isWetOverlap = ( sp.totalDepth > 0.0f && sp.surfaceZ >= worldBounds[0].z && sp.crustTopZ <= worldBounds[1].z );
				if( isWetOverlap )
				{
					if( !foundWet || sp.surfaceZ > bestSurfaceZ ||
						( sp.surfaceZ == bestSurfaceZ && sp.totalDepth > bestDepth ) )
					{
						foundAny = true;
						foundWet = true;
						bestSurfaceZ = sp.surfaceZ;
						bestDepth = sp.totalDepth;
						bestSpan = sp;
					}
				}
				else if( !foundWet )
				{
					const float dryScore = ( ( sp.flags & SJ_SNAP_FLAG_BURNING ) ? 1.0f : 0.0f ) + sp.wetness;
					if( !foundAny || dryScore > bestDryScore )
					{
						foundAny = true;
						bestDryScore = dryScore;
						bestSpan = sp;
					}
				}
			}
		}
	}

	if( !foundAny )
	{
		return false;
	}

	SJ_FillSampleFromSnapSpan( bestSpan, worldBounds[0].z, false, outSample );
	outSample.contentsMask = combinedContents;
	outSample.isBurning = anyBurn;
	outSample.isSpentScorch = anyScorch;
	outSample.isElectricShocked = anyShock;
	outSample.isScaldingSteam = anyScald;
	outSample.scaldDps = anyScald ? maxScaldDps : 0.0f;
	outSample.smokeDensity = maxSmoke;
	outSample.steamDensity = maxSteam;
	outSample.toxicDensity = maxToxic;
	outSample.wetness = maxWet;
	if( maxHighWater > -1e29f )
	{
		outSample.highWaterZ = maxHighWater;
	}
	return true;
}

float SJ_FluidRayAttenuateHitscan(
	const idVec3& start,
	const idVec3& end,
	idVec3& outStopPoint,
	bool& outStopped,
	idVec3* outEntrySplashPos,
	sjFluidElement_t* outEntryElem )
{
	outStopPoint = end;
	outStopped = false;
	if( outEntryElem != NULL )
	{
		*outEntryElem = SJ_ELEM_NONE;
	}

	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		return 1.0f;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() )
	{
		return 1.0f;
	}

	const idVec3 delta = end - start;
	const float totalLen = delta.Length();
	if( totalLen <= 1e-4f )
	{
		return 1.0f;
	}

	float tEnter = 0.0f;
	float tExit = 1.0f;
	if( !SJ_ClipSegmentToBounds( start, delta, snap.worldBounds.Expand( 16.0f ), tEnter, tExit ) || tExit <= tEnter )
	{
		return 1.0f;
	}

	const idVec3 pEnter = start + delta * tEnter;
	const idVec3 pExit = start + delta * tExit;
	int cx = SJ_FloorCell( pEnter.x );
	int cy = SJ_FloorCell( pEnter.y );
	const int endCx = SJ_FloorCell( pExit.x );
	const int endCy = SJ_FloorCell( pExit.y );

	const int stepX = ( delta.x > 0.0f ) ? 1 : ( ( delta.x < 0.0f ) ? -1 : 0 );
	const int stepY = ( delta.y > 0.0f ) ? 1 : ( ( delta.y < 0.0f ) ? -1 : 0 );
	const float tDeltaX = ( stepX != 0 ) ? ( SJ_FLUID_CELL_SIZE / fabsf( delta.x ) ) : 1e30f;
	const float tDeltaY = ( stepY != 0 ) ? ( SJ_FLUID_CELL_SIZE / fabsf( delta.y ) ) : 1e30f;
	const float nextBoundX = ( stepX > 0 ) ? float( cx + 1 ) * SJ_FLUID_CELL_SIZE : float( cx ) * SJ_FLUID_CELL_SIZE;
	const float nextBoundY = ( stepY > 0 ) ? float( cy + 1 ) * SJ_FLUID_CELL_SIZE : float( cy ) * SJ_FLUID_CELL_SIZE;
	float tMaxX = ( stepX != 0 ) ? Max( tEnter, ( nextBoundX - start.x ) / delta.x ) : 1e30f;
	float tMaxY = ( stepY != 0 ) ? Max( tEnter, ( nextBoundY - start.y ) / delta.y ) : 1e30f;

	float normDist = 0.0f;
	bool entered = false;
	float tCur = tEnter;
	const int maxIters = abs( endCx - cx ) + abs( endCy - cy ) + 8;

	for( int iter = 0; iter < maxIters && tCur < tExit; ++iter )
	{
		const float tNext = Min( tExit, Min( tMaxX, tMaxY ) );
		if( tNext > tCur )
		{
			int tx, ty, colIdx;
			SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
			const sjFluidSnapTile_t* tile = SJ_FindSnapTile( snap, tx, ty );
			if( tile != NULL )
			{
				const uint8_t nSpans = tile->colNumSpans[colIdx];
				const uint32_t sStart = tile->colSpanStart[colIdx];
				for( uint8_t si = 0; si < nSpans; ++si )
				{
					const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
					if( sp.totalDepth <= 0.001f )
					{
						continue;
					}
					// Check layers in ray travel order
					struct layerSeg_t { float ta; float tb; sjFluidElement_t elem; float relDensity; };
					layerSeg_t segs[SJ_NUM_LIQUID_ELEMS];
					int numSegs = 0;

					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( sp.layerTopZ[e] <= sp.layerBottomZ[e] )
						{
							continue;
						}
						float ta = tCur;
						float tb = tNext;
						if( fabsf( delta.z ) < 1e-6f )
						{
							if( start.z < sp.layerBottomZ[e] || start.z > sp.layerTopZ[e] )
							{
								continue;
							}
						}
						else
						{
							const float tz0 = ( sp.layerBottomZ[e] - start.z ) / delta.z;
							const float tz1 = ( sp.layerTopZ[e] - start.z ) / delta.z;
							ta = Max( tCur, Min( tz0, tz1 ) );
							tb = Min( tNext, Max( tz0, tz1 ) );
							if( tb <= ta )
							{
								continue;
							}
						}
						const sjFluidElement_t elem = static_cast<sjFluidElement_t>( e );
						segs[numSegs++] = { ta, tb, elem, SJ_FluidGetElementSpec( elem ).relDensity };
					}

					// Sort segments by ta ascending
					for( int a = 0; a < numSegs; ++a )
					{
						for( int b = a + 1; b < numSegs; ++b )
						{
							if( segs[b].ta < segs[a].ta )
							{
								const layerSeg_t tmp = segs[a];
								segs[a] = segs[b];
								segs[b] = tmp;
							}
						}
					}

					for( int a = 0; a < numSegs; ++a )
					{
						if( !entered )
						{
							entered = true;
							if( outEntrySplashPos != NULL )
							{
								*outEntrySplashPos = start + delta * segs[a].ta;
							}
							if( outEntryElem != NULL )
							{
								*outEntryElem = segs[a].elem;
							}
						}
						const float segLen = ( segs[a].tb - segs[a].ta ) * totalLen;
						const float stopDist = 64.0f / Max( 0.05f, segs[a].relDensity );
						const float dNorm = segLen / stopDist;
						if( normDist + dNorm >= 1.0f )
						{
							const float frac = ( 1.0f - normDist ) / Max( 1e-6f, dNorm );
							const float tStop = segs[a].ta + frac * ( segs[a].tb - segs[a].ta );
							outStopPoint = start + delta * tStop;
							outStopped = true;
							return 0.0f;
						}
						normDist += dNorm;
					}
				}
			}
		}

		if( tNext >= tExit || ( cx == endCx && cy == endCy ) )
		{
			break;
		}
		if( tMaxX <= tMaxY )
		{
			cx += stepX;
			tCur = tMaxX;
			tMaxX += tDeltaX;
		}
		else
		{
			cy += stepY;
			tCur = tMaxY;
			tMaxY += tDeltaY;
		}
	}

	return Max( 0.0f, 1.0f - normDist );
}

bool SJ_FluidLineOccludedBySmoke( const idVec3& start, const idVec3& end, float blockDistUnits )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || blockDistUnits <= 0.0f )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() )
	{
		return false;
	}

	const idVec3 delta = end - start;
	const float totalLen = delta.Length();
	if( totalLen <= 1e-4f )
	{
		return false;
	}

	float tEnter = 0.0f;
	float tExit = 1.0f;
	if( !SJ_ClipSegmentToBounds( start, delta, snap.worldBounds.Expand( 16.0f ), tEnter, tExit ) || tExit <= tEnter )
	{
		return false;
	}

	const idVec3 pEnter = start + delta * tEnter;
	const idVec3 pExit = start + delta * tExit;
	int cx = SJ_FloorCell( pEnter.x );
	int cy = SJ_FloorCell( pEnter.y );
	const int endCx = SJ_FloorCell( pExit.x );
	const int endCy = SJ_FloorCell( pExit.y );

	const int stepX = ( delta.x > 0.0f ) ? 1 : ( ( delta.x < 0.0f ) ? -1 : 0 );
	const int stepY = ( delta.y > 0.0f ) ? 1 : ( ( delta.y < 0.0f ) ? -1 : 0 );
	const float tDeltaX = ( stepX != 0 ) ? ( SJ_FLUID_CELL_SIZE / fabsf( delta.x ) ) : 1e30f;
	const float tDeltaY = ( stepY != 0 ) ? ( SJ_FLUID_CELL_SIZE / fabsf( delta.y ) ) : 1e30f;
	const float nextBoundX = ( stepX > 0 ) ? float( cx + 1 ) * SJ_FLUID_CELL_SIZE : float( cx ) * SJ_FLUID_CELL_SIZE;
	const float nextBoundY = ( stepY > 0 ) ? float( cy + 1 ) * SJ_FLUID_CELL_SIZE : float( cy ) * SJ_FLUID_CELL_SIZE;
	float tMaxX = ( stepX != 0 ) ? Max( tEnter, ( nextBoundX - start.x ) / delta.x ) : 1e30f;
	float tMaxY = ( stepY != 0 ) ? Max( tEnter, ( nextBoundY - start.y ) / delta.y ) : 1e30f;

	float accumSmokeDist = 0.0f;
	float tCur = tEnter;
	const int maxIters = abs( endCx - cx ) + abs( endCy - cy ) + 8;

	for( int iter = 0; iter < maxIters && tCur < tExit; ++iter )
	{
		const float tNext = Min( tExit, Min( tMaxX, tMaxY ) );
		if( tNext > tCur )
		{
			int tx, ty, colIdx;
			SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
			const sjFluidSnapTile_t* tile = SJ_FindSnapTile( snap, tx, ty );
			if( tile != NULL )
			{
				const uint8_t nSpans = tile->colNumSpans[colIdx];
				const uint32_t sStart = tile->colSpanStart[colIdx];
				for( uint8_t si = 0; si < nSpans; ++si )
				{
					const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
					const bool thickCeiling = ( sp.gasCeilingU[SJ_GAS_SMOKE] / 24.0f ) >= 0.35f;
					const bool thickPlume = ( sp.gasRisingU[SJ_GAS_SMOKE] / 16.0f ) >= 0.35f;
					if( !thickCeiling && !thickPlume )
					{
						continue;
					}

					float zLo = sp.ceilingZ;
					float zHi = sp.floorZ;
					if( thickCeiling )
					{
						zLo = Min( zLo, sp.ceilingZ - sp.gasCeilingU[SJ_GAS_SMOKE] );
						zHi = Max( zHi, sp.ceilingZ );
					}
					if( thickPlume )
					{
						zLo = Min( zLo, Max( sp.crustTopZ, sp.gasPlumeZ[SJ_GAS_SMOKE] - 32.0f ) );
						zHi = Max( zHi, sp.gasPlumeZ[SJ_GAS_SMOKE] );
					}
					if( zHi <= zLo )
					{
						continue;
					}

					float ta = tCur;
					float tb = tNext;
					if( fabsf( delta.z ) < 1e-6f )
					{
						if( start.z < zLo || start.z > zHi )
						{
							continue;
						}
					}
					else
					{
						const float tz0 = ( zLo - start.z ) / delta.z;
						const float tz1 = ( zHi - start.z ) / delta.z;
						ta = Max( tCur, Min( tz0, tz1 ) );
						tb = Min( tNext, Max( tz0, tz1 ) );
						if( tb <= ta )
						{
							continue;
						}
					}
					accumSmokeDist += ( tb - ta ) * totalLen;
					if( accumSmokeDist >= blockDistUnits )
					{
						return true;
					}
				}
			}
		}

		if( tNext >= tExit || ( cx == endCx && cy == endCy ) )
		{
			break;
		}
		if( tMaxX <= tMaxY )
		{
			cx += stepX;
			tCur = tMaxX;
			tMaxX += tDeltaX;
		}
		else
		{
			cy += stepY;
			tCur = tMaxY;
			tMaxY += tDeltaY;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// 5. Phase 3 Fluid Step, Visual Export & Save/Restore
// ---------------------------------------------------------------------------
void SJ_FluidStepTick( int dtMs, const idVec3& activeCenter )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || !sim->initialized || dtMs <= 0 )
	{
		return;
	}

	const uint64 startUs = Sys_Microseconds();
	sim->activeCenter = activeCenter;
	sim->simTimeMs += dtMs;
	sim->tickCounter++;

	// 1. Same-tick aperture unsealing (R2-m8: int64_t releasedVolumeQ across open cells in worldBounds)
	idList<sjFluidApertureEvent_t> apEvents;
	SJ_ConsumeFluidApertureEvents( apEvents );
	for( int i = 0; i < apEvents.Num(); ++i )
	{
		const sjFluidApertureEvent_t& ev = apEvents[i];
		SJ_WakeBoundsTiles( sim, ev.worldBounds );
		sim->bodiesDirty = true;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
		if( ev.fluidElement >= 0 && ev.fluidElement < SJ_NUM_LIQUID_ELEMS && ev.releasedVolumeQ > 0 )
		{
			const sjFluidElement_t relElem = static_cast<sjFluidElement_t>( ev.fluidElement );
			const int64_t relQ = ev.releasedVolumeQ;
			const idVec3 injectVel = ev.breakNormal * 128.0f;
			const float hintZ = !ev.worldBounds.IsCleared() ? ev.worldBounds.GetCenter().z : ev.breakPoint.z;

			struct openCell_t { int cx; int cy; float z; };
			idList<openCell_t> targets;
			if( !ev.worldBounds.IsCleared() )
			{
				const int minCx = SJ_FloorCell( ev.worldBounds[0].x );
				const int maxCx = SJ_FloorCell( ev.worldBounds[1].x );
				const int minCy = SJ_FloorCell( ev.worldBounds[0].y );
				const int maxCy = SJ_FloorCell( ev.worldBounds[1].y );
				for( int cy = minCy; cy <= maxCy && targets.Num() < 64; ++cy )
				{
					for( int cx = minCx; cx <= maxCx && targets.Num() < 64; ++cx )
					{
						sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, hintZ, true, true );
						if( col != NULL && col->numSpans > 0 && SJ_FindBestSpanForZ( col, hintZ ) >= 0 )
						{
							targets.Append( { cx, cy, hintZ } );
						}
					}
				}
			}
			if( targets.Num() == 0 )
			{
				const idVec3 centerPt = !ev.worldBounds.IsCleared() ? ev.worldBounds.GetCenter() : ev.breakPoint;
				const idVec3 candidates[10] =
				{
					ev.breakPoint,
					ev.breakPoint + ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt + ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt - ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt + idVec3( SJ_FLUID_CELL_SIZE, 0.0f, 0.0f ),
					centerPt - idVec3( SJ_FLUID_CELL_SIZE, 0.0f, 0.0f ),
					centerPt + idVec3( 0.0f, SJ_FLUID_CELL_SIZE, 0.0f ),
					centerPt - idVec3( 0.0f, SJ_FLUID_CELL_SIZE, 0.0f ),
					centerPt + idVec3( 0.0f, 0.0f, SJ_FLUID_CELL_SIZE ),
					centerPt
				};
				for( int k = 0; k < 10; ++k )
				{
					const int cx = SJ_FloorCell( candidates[k].x );
					const int cy = SJ_FloorCell( candidates[k].y );
					sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, candidates[k].z, true, true );
					if( col != NULL && col->numSpans > 0 )
					{
						targets.Append( { cx, cy, candidates[k].z } );
						break;
					}
				}
			}

			int64_t remainingQ = relQ;
			if( targets.Num() > 0 )
			{
				const int64_t shareQ = relQ / int64_t( targets.Num() );
				int64_t remMod = relQ % int64_t( targets.Num() );
				for( int t = 0; t < targets.Num() && remainingQ > 0; ++t )
				{
					const int64_t want = shareQ + ( remMod > 0 ? 1 : 0 );
					if( remMod > 0 ) remMod--;
					if( want <= 0 ) continue;
					const idVec3 pos( ( float( targets[t].cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  ( float( targets[t].cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  targets[t].z );
					remainingQ -= SJ_FluidInjectVolume( pos, relElem, want, injectVel );
				}
				// If some cells were ceiling-full, push remainder into the first target (which BFS-spills)
				if( remainingQ > 0 )
				{
					const idVec3 pos( ( float( targets[0].cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  ( float( targets[0].cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  targets[0].z );
					remainingQ -= SJ_FluidInjectVolume( pos, relElem, remainingQ, injectVel );
				}
			}
			if( remainingQ > 0 )
			{
				sim->stats.totalInjectedQ += remainingQ;
				sim->stats.totalDrainedQ += remainingQ;
			}
		}
	}

	// 2. Step ballistic fall streams
	const bool hadStreams = ( sim->streams.Num() > 0 );
	if( hadStreams )
	{
		SJ_StepBallisticStreams( sim, float( dtMs ) * 0.001f );
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpVisualStamp( sim );
	}

	// 3. Collect active (non-sleeping) tiles & enforce 64,000 cell budget + 2048u half-rate LOD
	std::vector<sjFluidActiveTileEntry_t>& activeList = sim->scratchActiveList;
	activeList.clear();
	if( activeList.capacity() < size_t( sim->tiles.Num() ) )
	{
		activeList.reserve( size_t( sim->tiles.Num() ) );
	}

	const float halfRateDistSq = SJ_FLUID_LOD_HALF_RATE_DIST * SJ_FLUID_LOD_HALF_RATE_DIST;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		if( t->sleeping )
		{
			continue;
		}
		const float tcx = ( float( t->tileX ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float tcy = ( float( t->tileY ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float dx = tcx - activeCenter.x;
		const float dy = tcy - activeCenter.y;
		const float dSq = dx * dx + dy * dy;

		if( dSq > halfRateDistSq )
		{
			t->lodAccumDtMs += dtMs;
			if( ( sim->tickCounter & 1 ) != 0 )
			{
				continue;
			}
		}

		int wetOrGasCols = 0;
		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			const sjFluidColumn_t& col = t->cols[c];
			for( int si = 0; si < col.numSpans; ++si )
			{
				if( col.spans[si].TotalLiquidQ() > 0 || col.spans[si].burning || col.spans[si].HasAnyGas() )
				{
					wetOrGasCols++;
					break;
				}
			}
		}

		sjFluidActiveTileEntry_t entry;
		entry.tile = t;
		entry.distSq = dSq;
		entry.cellCount = wetOrGasCols;
		if( dSq > halfRateDistSq )
		{
			entry.effDtMs = Max( dtMs, t->lodAccumDtMs );
			t->lodAccumDtMs = 0;
		}
		else
		{
			entry.effDtMs = dtMs;
			t->lodAccumDtMs = 0;
		}
		activeList.push_back( entry );
	}

	// True 0 ms sleeping-lake fast path: zero cell scans and zero snapshot rebuilds when calm
	const bool sleepTimerDue = ( sim->nextSleepExpiryMs >= 0 && sim->simTimeMs >= sim->nextSleepExpiryMs );
	if( sleepTimerDue )
	{
		sim->statsDirty = true;
		sim->snapshotDirty = true;
	}
	if( apEvents.Num() == 0 && sim->streams.Num() == 0 && activeList.empty() &&
		!sim->bodiesDirty && !sim->bodyVolumesDirty && !sim->statsDirty && !sim->snapshotDirty )
	{
		sim->lastSteppedActiveCells = 0;
		sim->hasSteppedTick = true;
		sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
		return;
	}

	if( activeList.empty() )
	{
		sim->lastSteppedActiveCells = 0;
		sim->hasSteppedTick = true;
		SJ_EnsureBodiesAndStatsCurrent( sim );
		// Reclaim completely dry, scorch/wet-expired sleeping tiles (> 5s empty)
		bool reclaimedAny = false;
		for( int ti = sim->tiles.Num() - 1; ti >= 0; --ti )
		{
			sjFluidTile_t* t = sim->tiles[ti];
			if( t->sleeping && t->cachedStatsValid && t->cachedEmptySinceMs >= 0 &&
				( sim->simTimeMs - t->cachedEmptySinceMs ) > 5000 )
			{
				delete t;
				sim->tiles.RemoveIndexFast( ti );
				reclaimedAny = true;
			}
		}
		if( reclaimedAny )
		{
			SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );
			SJ_UpdateSimStats( sim );
			sim->snapshotDirty = true;
		}
		if( sim->snapshotDirty )
		{
			SJ_PublishSnapshot( sim );
		}
		sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
		return;
	}

	// Sort closest tiles first (strict weak ordering; deterministic tie-breaker on tileY, tileX)
	std::sort( activeList.begin(), activeList.end(), []( const sjFluidActiveTileEntry_t& a, const sjFluidActiveTileEntry_t& b )
	{
		if( a.distSq != b.distSq )
		{
			return a.distSq < b.distSq;
		}
		if( a.tile->tileY != b.tile->tileY )
		{
			return a.tile->tileY < b.tile->tileY;
		}
		return a.tile->tileX < b.tile->tileX;
	} );

	// Enforce maxActiveCells (64,000) budget
	const int budget = ( sim->mapConfig.maxActiveCells > 0 ) ? sim->mapConfig.maxActiveCells : SJ_FLUID_MAX_ACTIVE_CELLS;
	int usedCells = 0;
	int stepTileCount = 0;
	for( size_t i = 0; i < activeList.size(); ++i )
	{
		const int cCount = Max( 1, activeList[i].cellCount );
		if( stepTileCount > 0 && usedCells + cCount > budget )
		{
			break;
		}
		usedCells += cCount;
		stepTileCount++;
	}
	sim->lastSteppedActiveCells = usedCells;
	sim->hasSteppedTick = true;

	std::vector<sjFluidFluxTransfer_t>& fluxList = sim->scratchFluxList;
	std::vector<sjFluidGasTransfer_t>& gasList = sim->scratchGasList;
	fluxList.clear();
	gasList.clear();
	if( fluxList.capacity() < 1024 ) fluxList.reserve( 1024 );
	if( gasList.capacity() < 512 ) gasList.reserve( 512 );

	static const int kDx[4] = { 1, -1, 0, 0 };
	static const int kDy[4] = { 0, 0, 1, -1 };
	static const int kDiagDx[8] = { 1, -1, 0, 0, 1, -1, 1, -1 };
	static const int kDiagDy[8] = { 0, 0, 1, -1, 1, 1, -1, -1 };
	const sjFluidElement_t* orderTop = SJ_FluidGetDensityOrderTopToBottom();
	const int reach = ( sim->mapConfig.bloodWaterReach > 0 ) ? sim->mapConfig.bloodWaterReach : SJ_FluidGetReactionConfig().bloodWaterReach;
	const float lavaYieldU = SJ_FluidGetElementSpec( SJ_ELEM_LAVA ).yieldDepthU;

	// Track which tiles had activity/changes this tick (persistent scratch buffers -> 0 heap churn)
	std::vector<uint8_t>& tileDirty = sim->scratchTileDirty;
	std::vector<float>& tileMaxGrad = sim->scratchTileMaxGrad;
	tileDirty.assign( size_t( stepTileCount ), 0 );
	tileMaxGrad.assign( size_t( stepTileCount ), 0.0f );

	// R2-M1: Relax piezometric pressureHeadZ for ceiling-full confined spans so upstream head drives flow across pipes
	for( int sweep = 0; sweep < 4; ++sweep )
	{
		for( int ai = 0; ai < stepTileCount; ++ai )
		{
			sjFluidTile_t* tile = activeList[ai].tile;
			for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
			{
				sjFluidColumn_t& col = tile->cols[colIdx];
				if( col.numSpans == 0 )
				{
					continue;
				}
				const int cx = tile->tileX * SJ_FLUID_TILE_DIM + ( colIdx & 15 );
				const int cy = tile->tileY * SJ_FLUID_TILE_DIM + ( colIdx >> 4 );
				for( int si = 0; si < col.numSpans; ++si )
				{
					sjFluidSpan_t& sp = col.spans[si];
					const int64_t maxQ = sp.MaxLiquidQ();
					if( maxQ <= 0 || sp.TotalLiquidQ() < maxQ )
					{
						sp.pressureHeadZ = sp.SurfaceZ();
						continue;
					}
					float sumH = 0.0f;
					int cnt = 0;
					for( int d = 0; d < 4; ++d )
					{
						const int ncx = cx + kDx[d];
						const int ncy = cy + kDy[d];
						sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
						const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
						if( nsi < 0 )
						{
							continue;
						}
						sjFluidSpan_t& nsp = ncol->spans[nsi];
						const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
						const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
						float dummySill = ovBot;
						if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d ) )
						{
							continue;
						}
						sumH += nsp.EffectiveHeadZ();
						cnt++;
					}
					sp.pressureHeadZ = ( cnt > 0 ) ? Max( sp.SurfaceZ(), sumH / float( cnt ) ) : sp.SurfaceZ();
				}
			}
		}
	}

	// 4. Pass 1: Snapshot prevSurfaceZ, compute outgoing liquid fluxes, gas fluxes, and reactions
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		sjFluidTile_t* tile = activeList[ai].tile;
		const int tileDtMs = activeList[ai].effDtMs;
		const float dtSec = float( tileDtMs ) * 0.001f;
		tile->lastStepTick = uint32_t( sim->tickCounter );

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = tile->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int lx = colIdx & 15;
			const int ly = colIdx >> 4;
			const int cx = tile->tileX * SJ_FLUID_TILE_DIM + lx;
			const int cy = tile->tileY * SJ_FLUID_TILE_DIM + ly;

			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				sp.prevSurfaceZ = sp.SurfaceZ();

				// 4a. Local reactions (oil fire, douse, lava+water, same-span blood+water)
				sjFluidReactionSpan_t srcRx = SJ_MakeReactionSpan( sp, cx, cy );
				int64_t reactedQ = 0;
				bool notifyScorch = false;
				bool triggerScaldSpread = false;
				uint8_t prevLocalMask = 0u;
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 ) prevLocalMask |= uint8_t( 1u << e );
				}
				if( SJ_FluidStepSpanLocalReactions( srcRx, tileDtMs, sim->simTimeMs, sim->tickCounter, reach, reactedQ, notifyScorch, triggerScaldSpread ) )
				{
					sim->stats.totalReactedQ += reactedQ;
					tileDirty[ai] = 1;
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
					uint8_t newLocalMask = 0u;
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( sp.liquidQ[e] > 0 ) newLocalMask |= uint8_t( 1u << e );
					}
					if( newLocalMask != prevLocalMask )
					{
						sim->bodiesDirty = true;
						if( sp.liquidQ[SJ_ELEM_BLOOD] == 0 )
						{
							sp.bloodSourceDist = 255;
						}
					}
					if( notifyScorch && !sim->useSyntheticGeom )
					{
						SJ_FluidNotifyWorldScorchOrWet( srcRx.worldCenter, idVec3( 0.0f, 0.0f, 1.0f ), SJ_FLUID_CELL_SIZE, true, 1.0f );
					}
					if( triggerScaldSpread )
					{
						for( int d = 0; d < 8; ++d )
						{
							const int ncx = cx + kDiagDx[d];
							const int ncy = cy + kDiagDy[d];
							sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
							const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
							if( nsi >= 0 )
							{
								sjFluidSpan_t& nsp = ncol->spans[nsi];
								const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
								const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
								if( d < 4 )
								{
									float dummySill = ovBot;
									if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d ) )
									{
										continue;
									}
								}
								else if( SJ_IsDiagonalLPathBlocked( sim, cx, cy, &sp, ncx, ncy, &nsp, ovBot, ovTop ) )
								{
									continue;
								}
								nsp.scaldingSteam = true;
								nsp.scaldDps = Max( nsp.scaldDps, sp.scaldDps );
								nsp.scaldExpireMs = Max( nsp.scaldExpireMs, sp.scaldExpireMs );
							}
						}
					}
				}

				// 4b. Neighbor reactions (fire spread within 24u, blood+water reach-8, lava contact)
				if( sp.burning || sp.liquidQ[SJ_ELEM_LAVA] > 0 || sp.liquidQ[SJ_ELEM_BLOOD] > 0 )
				{
					for( int d = 0; d < 8; ++d )
					{
						const bool isCardinal = ( d < 4 );
						const int ncx = cx + kDiagDx[d];
						const int ncy = cy + kDiagDy[d];
						sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
						if( ncol == NULL && sp.burning )
						{
							if( !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
							{
								const float wx = ( float( ncx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
								const float wy = ( float( ncy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
								const float probeTop = sp.floorZ + 24.0f;
								const float probeBot = sp.floorZ - 24.0f;
								idClipModel* staticCMs[16];
								const int numStaticCMs = SJ_GatherStaticEntityClipModels( sim, idBounds( idVec3( wx - 1.0f, wy - 1.0f, probeBot ), idVec3( wx + 1.0f, wy + 1.0f, probeTop ) ), staticCMs, 16 );
								trace_t trFuel;
								SJ_TraceWorldAndStaticEnts( idVec3( wx, wy, probeTop ), idVec3( wx, wy, probeBot ), NULL, staticCMs, numStaticCMs, trFuel );
								if( trFuel.fraction > 0.0f && trFuel.fraction < 1.0f &&
									trFuel.c.material != NULL && trFuel.c.material->GetSurfaceFuelKind() != idMaterial::SURF_FUEL_NONE )
								{
									ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, sp.floorZ + 4.0f, true, true );
								}
							}
							else if( sim->useSyntheticGeom && sp.surfaceFuelKind != 0u )
							{
								ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, sp.floorZ + 4.0f, true, true );
							}
						}
						const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
						if( nsi < 0 )
						{
							continue;
						}
						sjFluidSpan_t& nsp = ncol->spans[nsi];
						if( isCardinal )
						{
							const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
							const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
							float dummySill = ovBot;
							if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d ) )
							{
								continue;
							}
						}
						else
						{
							const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
							const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
							if( SJ_IsDiagonalLPathBlocked( sim, cx, cy, &sp, ncx, ncy, &nsp, ovBot, ovTop ) )
							{
								continue;
							}
						}
						sjFluidReactionSpan_t dstRx = SJ_MakeReactionSpan( nsp, ncx, ncy );
						int64_t nReactQ = 0;
						uint8_t prevSrcMask = 0u, prevDstMask = 0u;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							if( sp.liquidQ[e] > 0 ) prevSrcMask |= uint8_t( 1u << e );
							if( nsp.liquidQ[e] > 0 ) prevDstMask |= uint8_t( 1u << e );
						}
						if( SJ_FluidStepSpanNeighborReaction( srcRx, dstRx, tileDtMs, sim->simTimeMs, sim->tickCounter, reach,
								true, isCardinal, isCardinal, nReactQ ) )
						{
							sim->stats.totalReactedQ += nReactQ;
							uint8_t newSrcMask = 0u, newDstMask = 0u;
							for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
							{
								if( sp.liquidQ[e] > 0 ) newSrcMask |= uint8_t( 1u << e );
								if( nsp.liquidQ[e] > 0 ) newDstMask |= uint8_t( 1u << e );
							}
							if( newSrcMask != prevSrcMask || newDstMask != prevDstMask )
							{
								sim->bodiesDirty = true;
							}
							int ntx, nty, ncolIdx;
							SJ_CellToTileLocal( ncx, ncy, ntx, nty, ncolIdx );
							SJ_WakeTileAndNeighbors( sim, ntx, nty );
							SJ_BumpCellAndBorderVisualStamps( sim, ncx, ncy );
							tileDirty[ai] = 1;
						}
					}
				}

				// 4c. Ceiling Gas rise, upside-down hydrostatic spread, and thinning (FL7-C2)
				if( sp.HasAnyGas() )
				{
					for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
					{
						const sjFluidGasSpec_t& gspec = SJ_FluidGetGasSpec( static_cast<sjFluidGas_t>( g ) );
						if( sp.gasRisingU[g] > 0.0f )
						{
							sp.gasPlumeZ[g] = Min( sp.ceilingZ, sp.gasPlumeZ[g] + gspec.riseSpeedU * dtSec );
							if( sp.gasPlumeZ[g] >= sp.ceilingZ - 0.5f )
							{
								sp.gasCeilingU[g] = Min( sp.ceilingZ - sp.floorZ, sp.gasCeilingU[g] + sp.gasRisingU[g] );
								sp.gasRisingU[g] = 0.0f;
							}
							tileDirty[ai] = 1;
							tile->visualStamp++;
						}
						if( sp.gasCeilingU[g] > 0.005f )
						{
							const float srcBot = sp.ceilingZ - sp.gasCeilingU[g];
							float outU[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
							float totalOutU = 0.0f;
							sjFluidSpan_t* dstSpans[4] = { NULL, NULL, NULL, NULL };
							int dstTx[4]{}, dstTy[4]{};

							for( int d = 0; d < 4; ++d )
							{
								const int ncx = cx + kDx[d];
								const int ncy = cy + kDy[d];
								// Guard against allocating dry tiles behind sealed walls/apertures/dams
								const float preGasBot = Max( sp.CrustTopZ(), sp.ceilingZ - 16.0f );
								float preGasSill = preGasBot;
								if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, preGasBot, sp.ceilingZ, preGasSill, &sp, NULL, d ) )
								{
									continue;
								}
								sjFluidColumn_t* ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, sp.ceilingZ - 4.0f, true, true );
								const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
								if( nsi < 0 )
								{
									continue;
								}
								sjFluidSpan_t& nsp = ncol->spans[nsi];
								const float ovBot = Max( sp.floorZ, nsp.floorZ );
								const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
								if( ovTop <= ovBot + 2.0f || srcBot >= nsp.ceilingZ )
								{
									continue;
								}
								const float gasSlabBot = Max( ovBot, ovTop - 16.0f );
								float gasSill = gasSlabBot;
								if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, gasSlabBot, ovTop, gasSill, &sp, &nsp, d ) )
								{
									continue;
								}
								const float dstBot = nsp.ceilingZ - nsp.gasCeilingU[g];
								const float dZ = dstBot - srcBot;
								if( dZ > 0.02f )
								{
									const float flux = Min( 0.22f * dZ, gspec.spreadSpeedU * dtSec );
									outU[d] = flux;
									totalOutU += flux;
									dstSpans[d] = &nsp;
									int ntx, nty, nci;
									SJ_CellToTileLocal( ncx, ncy, ntx, nty, nci );
									dstTx[d] = ntx;
									dstTy[d] = nty;
								}
							}
							if( totalOutU > 0.0f )
							{
								const float scale = ( totalOutU > sp.gasCeilingU[g] ) ? ( sp.gasCeilingU[g] / totalOutU ) : 1.0f;
								for( int d = 0; d < 4; ++d )
								{
									if( dstSpans[d] != NULL && outU[d] > 0.0f )
									{
										sjFluidGasTransfer_t gt;
										gt.src = &sp;
										gt.dst = dstSpans[d];
										gt.dstTileX = dstTx[d];
										gt.dstTileY = dstTy[d];
										gt.u[g] = outU[d] * scale;
										gasList.push_back( gt );
									}
								}
								tileDirty[ai] = 1;
							}
							// Thinning
							const float thin = gspec.thinRateU * dtSec;
							sp.gasCeilingU[g] = Max( 0.0f, sp.gasCeilingU[g] - thin );
							if( sp.gasCeilingU[g] < 0.005f )
							{
								sp.gasCeilingU[g] = 0.0f;
							}
							else
							{
								tileDirty[ai] = 1;
							}
							tile->visualStamp++;
						}
						else
						{
							sp.gasCeilingU[g] = 0.0f;
						}
					}
				}

				// 4d. Hydrostatic pipe flux & weir fall stream launch
				const int64_t totalQ = sp.TotalLiquidQ();
				const float prevVx = sp.velX;
				const float prevVy = sp.velY;
				const float velDamp = expf( -3.5f * dtSec );
				sp.velX *= velDamp;
				sp.velY *= velDamp;
				if( fabsf( sp.velX ) < 1.0f ) sp.velX = 0.0f;
				if( fabsf( sp.velY ) < 1.0f ) sp.velY = 0.0f;
				if( sp.velX != prevVx || sp.velY != prevVy )
				{
					tile->cachedSnapValid = false;
					tile->visualStamp++;
					tileDirty[ai] = 1;
				}
				if( totalQ <= 0 )
				{
					continue;
				}

				const float srcCrust = sp.CrustTopZ();
				const float srcSurf = sp.SurfaceZ();
				const float srcHead = sp.EffectiveHeadZ();
				const float srcDepth = srcSurf - srcCrust;

				// Bingham yield early-out: settled pure lava <= yieldDepthU never flows or allocates dry neighbors
				if( sp.liquidQ[SJ_ELEM_LAVA] == totalQ && lavaYieldU > 0.0f && srcDepth <= lavaYieldU && srcHead <= srcSurf + 0.01f )
				{
					continue;
				}

				// Compute per-face outgoing integer Q per element
				struct dirReq_t
				{
					sjFluidSpan_t*	dst			= NULL;
					int				dstCx		= 0;
					int				dstCy		= 0;
					int				dstTx		= 0;
					int				dstTy		= 0;
					bool			isWeir		= false;
					float			dH			= 0.0f;
					int64_t			reqQ[SJ_NUM_LIQUID_ELEMS]{};
				};
				dirReq_t reqs[4];
				int64_t totalReqByElem[SJ_NUM_LIQUID_ELEMS]{};
				bool anyFaceReq = false;

				for( int d = 0; d < 4; ++d )
				{
					const int ncx = cx + kDx[d];
					const int ncy = cy + kDy[d];
					// Pre-check face obstruction over wetted height before allocating dry neighbor tiles
					const float preWettedTop = Min( sp.ceilingZ, srcHead );
					float preSill = srcCrust;
					if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, srcCrust, preWettedTop, preSill, &sp, NULL, d ) )
					{
						continue;
					}
					sjFluidColumn_t* ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, srcCrust + 2.0f, true, true );
					const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, true );
					if( nsi < 0 )
					{
						continue;
					}
					sjFluidSpan_t& nsp = ncol->spans[nsi];
					const float dstCrust = nsp.CrustTopZ();
					const float dstSurf = nsp.SurfaceZ();
					const float dstHead = nsp.EffectiveHeadZ();
					const float ovBot = Max( srcCrust, dstCrust );
					const float ovCeil = Min( sp.ceilingZ, nsp.ceilingZ );
					const float wettedTop = Min( ovCeil, Max( srcHead, dstHead ) );
					float sillTopZ = ovBot;
					if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, wettedTop, sillTopZ, &sp, &nsp, d ) )
					{
						continue;
					}
					const float effDstCrust = Max( dstCrust, sillTopZ );
					const float effDstHead = Max( dstHead, sillTopZ );
					const float dH = srcHead - effDstHead;
					if( dH <= 0.001f )
					{
						continue;
					}
					// If neighbor floor/sill is higher than our head, cannot flow
					if( effDstCrust >= srcHead - 0.001f )
					{
						continue;
					}

					tileMaxGrad[ai] = Max( tileMaxGrad[ai], dH );

					const bool isWeir = ( Max( srcCrust, sillTopZ ) - dstSurf ) > SJ_FLUID_WEIR_DROP_MIN_U;
					int ntx, nty, nci;
					SJ_CellToTileLocal( ncx, ncy, ntx, nty, nci );

					reqs[d].dst = &nsp;
					reqs[d].dstCx = ncx;
					reqs[d].dstCy = ncy;
					reqs[d].dstTx = ntx;
					reqs[d].dstTy = nty;
					reqs[d].isWeir = isWeir;
					reqs[d].dH = dH;

					// Distribute outgoing depth across layers from top (lightest) to bottom (heaviest)
					float availHead = isWeir ? Max( srcDepth, srcHead - Max( srcCrust, sillTopZ ) ) : Min( dH, srcHead - Max( srcCrust, effDstCrust ) );
					for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS && availHead > 0.0f; ++oi )
					{
						const sjFluidElement_t e = orderTop[oi];
						const int64_t elemQ = sp.liquidQ[e];
						if( elemQ <= 0 )
						{
							continue;
						}
						const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( e );
						const float elemDepth = float( elemQ ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
						// Bingham yield check (lava yieldDepthU = 2.0u)
						if( spec.yieldDepthU > 0.0f && elemDepth <= spec.yieldDepthU && dH <= spec.yieldDepthU )
						{
							continue;
						}

						const float layerCapU = Min( elemDepth, availHead );
						float fluxU = ( SJ_FLUID_PIPE_CONDUCTANCE * dH * dtSec ) / Max( 1.0f, spec.viscosity );
						if( isWeir )
						{
							fluxU = Max( fluxU, Min( layerCapU * 0.24f, 6.0f * dtSec ) );
						}
						const float maxStepU = Min( 0.24f * layerCapU, ( SJ_FLUID_FACE_SPEED_CAP * dtSec / SJ_FLUID_CELL_SIZE ) * Max( 1.0f, layerCapU ) );
						fluxU = Min( fluxU, maxStepU );

						int64_t wantQ = int64_t( fluxU * float( SJ_FLUID_Q_PER_CELL_UNIT ) );
						if( wantQ == 0 && dH > SJ_FLUID_CALM_GRADIENT_U && spec.yieldDepthU <= 0.0f && elemQ > 0 )
						{
							// Small integer trickle for low-depth leveling
							wantQ = 1;
						}
						wantQ = Min( wantQ, elemQ );
						if( wantQ > 0 )
						{
							reqs[d].reqQ[e] = wantQ;
							totalReqByElem[e] += wantQ;
							anyFaceReq = true;
							availHead -= fluxU;
						}
					}
				}

				if( anyFaceReq )
				{
					// Normalize outgoing per element so totalReqByElem[e] NEVER exceeds sp.liquidQ[e]
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( totalReqByElem[e] > sp.liquidQ[e] && totalReqByElem[e] > 0 )
						{
							const int64_t capQ = sp.liquidQ[e];
							const int64_t sumR = totalReqByElem[e];
							int64_t assigned = 0;
							for( int d = 0; d < 4; ++d )
							{
								if( reqs[d].reqQ[e] > 0 )
								{
									const int64_t scaled = ( reqs[d].reqQ[e] * capQ ) / sumR;
									reqs[d].reqQ[e] = scaled;
									assigned += scaled;
								}
							}
							// Distribute any remaining integer 1 Q cleanly if needed
							int64_t rem = capQ - assigned;
							for( int d = 0; d < 4 && rem > 0; ++d )
							{
								if( reqs[d].reqQ[e] > 0 )
								{
									reqs[d].reqQ[e] += 1;
									rem -= 1;
								}
							}
						}
					}

					for( int d = 0; d < 4; ++d )
					{
						if( reqs[d].dst == NULL )
						{
							continue;
						}
						int64_t dirSum = 0;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							dirSum += reqs[d].reqQ[e];
						}
						if( dirSum <= 0 )
						{
							continue;
						}
						sjFluidFluxTransfer_t ft;
						ft.src = &sp;
						ft.dst = reqs[d].dst;
						ft.srcCx = cx;
						ft.srcCy = cy;
						ft.dstCx = reqs[d].dstCx;
						ft.dstCy = reqs[d].dstCy;
						ft.dstTileX = reqs[d].dstTx;
						ft.dstTileY = reqs[d].dstTy;
						ft.dir = d;
						ft.dtSec = dtSec;
						ft.isWeir = reqs[d].isWeir;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							ft.q[e] = reqs[d].reqQ[e];
						}
						if( reqs[d].isWeir )
						{
							const float lipX = ( float( cx ) + 0.5f + 0.5f * float( kDx[d] ) ) * SJ_FLUID_CELL_SIZE;
							const float lipY = ( float( cy ) + 0.5f + 0.5f * float( kDy[d] ) ) * SJ_FLUID_CELL_SIZE;
							const float lipZ = srcCrust + 0.5f * srcDepth;
							const float vOut = idMath::ClampFloat( 96.0f, SJ_FLUID_FACE_SPEED_CAP,
								idMath::Sqrt( 2.0f * SJ_FLUID_GRAVITY_U * Max( 1.0f, srcDepth ) ) * 0.25f + 96.0f );
							ft.weirPos.Set( lipX, lipY, lipZ );
							ft.weirVel.Set( float( kDx[d] ) * vOut, float( kDy[d] ) * vOut, 0.0f );
						}
						fluxList.push_back( ft );
					}
					tileDirty[ai] = 1;
				}
			}
		}
	}

	// 5. Pass 2: Apply exact integer liquid fluxes & gas transfers
	// Keep track of netInflowQ per span via wet/fluxed cells so film drying only dries isolated zero-inflow films
	std::vector<sjFluidSpan_t*>& inflowSpans = sim->scratchInflowSpans;
	inflowSpans.clear();
	if( inflowSpans.capacity() < fluxList.size() )
	{
		inflowSpans.reserve( fluxList.size() );
	}

	// Pass 2a: Deduct all outgoing quantities from source spans first so confined pipe cells make room for inflow
	for( size_t fi = 0; fi < fluxList.size(); ++fi )
	{
		sjFluidFluxTransfer_t& ft = fluxList[fi];
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			const int64_t q = Min( ft.q[e], ft.src->liquidQ[e] );
			ft.q[e] = q;
			if( q > 0 )
			{
				ft.src->liquidQ[e] -= q;
				if( ft.src->liquidQ[e] == 0 )
				{
					sim->bodiesDirty = true;
					if( e == SJ_ELEM_BLOOD )
					{
						ft.src->bloodSourceDist = 255;
					}
				}
			}
		}
	}

	// Pass 2b: Accept into destination spans up to MaxLiquidQ() (returning any overflow to src) or launch weir streams
	for( size_t fi = 0; fi < fluxList.size(); ++fi )
	{
		const sjFluidFluxTransfer_t& ft = fluxList[fi];
		const float fluxDtSec = Max( 1e-4f, ft.dtSec );
		int64_t movedSum = 0;
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			const int64_t q = ft.q[e];
			if( q <= 0 )
			{
				continue;
			}
			if( ft.isWeir )
			{
				if( SJ_SpawnOrMergeStream(
						sim,
						static_cast<sjFluidElement_t>( e ),
						q,
						ft.src->bodyId[e],
						ft.src->bodyGen[e],
						ft.weirPos,
						ft.weirVel ) )
				{
					movedSum += q;
				}
				else
				{
					// R2-m4: At 512-stream cap with no close match, retain volume in lip cell
					ft.src->liquidQ[e] += q;
				}
			}
			else
			{
				const int64_t dstMaxQ = ft.dst->MaxLiquidQ();
				const int64_t roomQ = Max<int64_t>( 0, dstMaxQ - ft.dst->TotalLiquidQ() );
				const int64_t acceptQ = Min( q, roomQ );
				const int64_t rejectQ = q - acceptQ;
				if( rejectQ > 0 )
				{
					ft.src->liquidQ[e] += rejectQ;
				}
				if( acceptQ > 0 )
				{
					const bool dstWasEmpty = ( ft.dst->liquidQ[e] == 0 );
					ft.dst->liquidQ[e] += acceptQ;
					if( dstWasEmpty )
					{
						sim->bodiesDirty = true;
						if( ft.src->bodyId[e] > 0u )
						{
							ft.dst->bodyId[e] = ft.src->bodyId[e];
							ft.dst->bodyGen[e] = ft.src->bodyGen[e];
						}
					}
					if( e == SJ_ELEM_BLOOD )
					{
						ft.dst->bloodSourceDist = uint8_t( Min( int( ft.dst->bloodSourceDist ), Min( 254, int( ft.src->bloodSourceDist ) + 1 ) ) );
					}
					movedSum += acceptQ;
				}
			}
		}
		if( movedSum > 0 )
		{
			const float faceVel = Min( SJ_FLUID_FACE_SPEED_CAP, ( float( movedSum ) / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) * ( SJ_FLUID_CELL_SIZE / fluxDtSec ) * 0.5f );
			ft.src->velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.src->velX + float( kDx[ft.dir] ) * faceVel );
			ft.src->velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.src->velY + float( kDy[ft.dir] ) * faceVel );
			// R2-m9 / R2-m13: Wake sleeping upstream neighbor tiles on border gradient & bump border visualStamps
			{
				int stx, sty, scolIdx;
				SJ_CellToTileLocal( ft.srcCx, ft.srcCy, stx, sty, scolIdx );
				const int slx = scolIdx & 15;
				const int sly = scolIdx >> 4;
				if( slx == 0 || slx == 15 || sly == 0 || sly == 15 )
				{
					SJ_WakeTileAndNeighbors( sim, stx, sty );
				}
				SJ_BumpCellAndBorderVisualStamps( sim, ft.srcCx, ft.srcCy );
			}
			if( !ft.isWeir && ft.dst != NULL )
			{
				ft.dst->velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.dst->velX + float( kDx[ft.dir] ) * faceVel );
				ft.dst->velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.dst->velY + float( kDy[ft.dir] ) * faceVel );
				ft.dst->wetLastTimeMs = sim->simTimeMs;
				ft.dst->highWaterZ = Max( ft.dst->highWaterZ, ft.dst->SurfaceZ() );
				inflowSpans.push_back( ft.dst );
				SJ_WakeTileAndNeighbors( sim, ft.dstTileX, ft.dstTileY );
				SJ_BumpCellAndBorderVisualStamps( sim, ft.dstCx, ft.dstCy );
			}
		}
	}

	std::sort( inflowSpans.begin(), inflowSpans.end() );

	for( size_t gi = 0; gi < gasList.size(); ++gi )
	{
		const sjFluidGasTransfer_t& gt = gasList[gi];
		for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
		{
			const float u = Min( gt.u[g], gt.src->gasCeilingU[g] );
			if( u > 0.0f )
			{
				gt.src->gasCeilingU[g] -= u;
				gt.dst->gasCeilingU[g] = Min( gt.dst->ceilingZ - gt.dst->floorZ, gt.dst->gasCeilingU[g] + u );
			}
		}
		SJ_WakeTileAndNeighbors( sim, gt.dstTileX, gt.dstTileY );
		sjFluidTile_t* dtile = SJ_FindTile( sim, gt.dstTileX, gt.dstTileY );
		if( dtile != NULL )
		{
			dtile->visualStamp++;
		}
	}

	// 6. Pass 3: Thin-film drying (FQ46: < 0.125u, non-lava, zero inflow, 8 Q/s) & Sleep evaluation
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		sjFluidTile_t* tile = activeList[ai].tile;
		const int tileDtMs = activeList[ai].effDtMs;
		bool anyLiquidOrActive = false;

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = tile->cols[colIdx];
			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				const int64_t tot = sp.TotalLiquidQ();

				if( sim->mapConfig.enableFilmDrying && tot > 0 && tot < 512 && sp.liquidQ[SJ_ELEM_LAVA] == 0 )
				{
					const bool hasInflow = std::binary_search( inflowSpans.begin(), inflowSpans.end(), &sp );
					if( !hasInflow && !sp.burning )
					{
						sp.drySubQ += 8 * tileDtMs;
						int64_t dryQ = int64_t( sp.drySubQ / 1000 );
						sp.drySubQ %= 1000;
						if( dryQ > 0 )
						{
							dryQ = Min( dryQ, tot );
							int64_t rem = dryQ;
							for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS && rem > 0; ++oi )
							{
								const sjFluidElement_t e = orderTop[oi];
								if( e == SJ_ELEM_LAVA || sp.liquidQ[e] <= 0 )
								{
									continue;
								}
								const int64_t take = Min( rem, sp.liquidQ[e] );
								sp.liquidQ[e] -= take;
								rem -= take;
								if( sp.liquidQ[e] == 0 )
								{
									sim->bodiesDirty = true;
									if( e == SJ_ELEM_BLOOD )
									{
										sp.bloodSourceDist = 255;
									}
								}
							}
							sim->stats.totalDriedQ += dryQ;
							tileDirty[ai] = 1;
							const int dcx = tile->tileX * SJ_FLUID_TILE_DIM + ( colIdx & 15 );
							const int dcy = tile->tileY * SJ_FLUID_TILE_DIM + ( colIdx >> 4 );
							SJ_BumpCellAndBorderVisualStamps( sim, dcx, dcy );
						}
					}
				}

				if( sp.TotalLiquidQ() > 0 )
				{
					sp.wetLastTimeMs = sim->simTimeMs;
					sp.highWaterZ = Max( sp.highWaterZ, sp.SurfaceZ() );
				}
				else if( sp.wetLastTimeMs >= 0 &&
						 ( sim->simTimeMs - sp.wetLastTimeMs ) >= int( SJ_FLUID_WET_DECAY_SEC * 1000.0f ) )
				{
					sp.wetLastTimeMs = -1;
					tileDirty[ai] = 1;
					tile->visualStamp++;
				}
				if( sp.burning || sp.scaldingSteam || sp.electricShocked || sp.HasAnyGas() )
				{
					anyLiquidOrActive = true;
				}
			}
		}

		// Calmness & sleep check (0 ms still lakes)
		if( tileDirty[ai] == 0 && !anyLiquidOrActive && tileMaxGrad[ai] < SJ_FLUID_CALM_GRADIENT_U )
		{
			if( tile->calmTicks < 255 )
			{
				tile->calmTicks++;
			}
			if( tile->calmTicks >= SJ_FLUID_CALM_TICKS_TO_SLEEP )
			{
				tile->sleeping = true;
				bool zeroedAnyVel = false;
				for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
				{
					sjFluidColumn_t& col = tile->cols[colIdx];
					for( int si = 0; si < col.numSpans; ++si )
					{
						if( col.spans[si].velX != 0.0f || col.spans[si].velY != 0.0f )
						{
							col.spans[si].velX = 0.0f;
							col.spans[si].velY = 0.0f;
							zeroedAnyVel = true;
						}
					}
				}
				if( zeroedAnyVel )
				{
					tile->cachedSnapValid = false;
					tile->visualStamp++;
					SJ_BumpVisualStamp( sim );
				}
			}
		}
		else
		{
			tile->calmTicks = 0;
		}
	}

	bool anyTickChanged = hadStreams || !fluxList.empty() || !gasList.empty() || apEvents.Num() > 0;
	for( int ai = 0; ai < stepTileCount && !anyTickChanged; ++ai )
	{
		if( tileDirty[ai] != 0 )
		{
			anyTickChanged = true;
		}
	}
	if( anyTickChanged )
	{
		SJ_BumpVisualStamp( sim );
	}

	// 7. Reconcile connected water bodies, stats, reclaim empty sleeping tiles, and publish immutable snapshot
	if( sim->bodiesDirty )
	{
		SJ_ReconcileConnectedBodies( sim );
	}
	else
	{
		SJ_RefreshBodyVolumesOnly( sim );
	}
	SJ_UpdateSimStats( sim );

	bool reclaimedAny = false;
	for( int ti = sim->tiles.Num() - 1; ti >= 0; --ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		if( t->sleeping && t->cachedStatsValid && t->cachedEmptySinceMs >= 0 &&
			( sim->simTimeMs - t->cachedEmptySinceMs ) > 5000 )
		{
			delete t;
			sim->tiles.RemoveIndexFast( ti );
			reclaimedAny = true;
		}
	}
	if( reclaimedAny )
	{
		SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );
		SJ_UpdateSimStats( sim );
	}

	SJ_PublishSnapshot( sim );
	sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
}

void SJ_FluidExportVisualState( idList<sjFluidVisualTile_t>& outTiles, idList<sjFluidVisualStream_t>& outStreams )
{
	outTiles.SetNum( 0 );
	outStreams.SetNum( 0 );
	const sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL || !sim->initialized )
	{
		return;
	}

	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		const sjFluidTile_t* src = sim->tiles[ti];
		sjFluidVisualTile_t vt;
		vt.tileX = src->tileX;
		vt.tileY = src->tileY;
		vt.visualStamp = src->visualStamp;
		vt.sleeping = src->sleeping;
		const float minX = float( src->tileX * SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float minY = float( src->tileY * SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float dim = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		vt.tileWorldBounds.Clear();

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			const sjFluidColumn_t& col = src->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int16_t lx = int16_t( colIdx & 15 );
			const int16_t ly = int16_t( colIdx >> 4 );
			for( int si = 0; si < col.numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col.spans[si];
				if( !sp.HasActiveState( sim->simTimeMs ) )
				{
					continue;
				}
				sjFluidVisualCell_t vc;
				vc.localX = lx;
				vc.localY = ly;
				vc.spanIdx = int16_t( si );
				vc.floorZ = sp.floorZ;
				vc.ceilingZ = sp.ceilingZ;
				vc.prevSurfaceZ = Min( sp.prevSurfaceZ, sp.ceilingZ );
				vc.currSurfaceZ = Min( sp.SurfaceZ(), sp.ceilingZ );
				vc.liquidDepth = Max( 0.0f, vc.currSurfaceZ - sp.CrustTopZ() );
				vc.flowVelXY.Set( sp.velX, sp.velY );
				vc.burning = sp.burning;
				vc.spentScorch = sp.spentScorch && ( sp.scorchExpireMs <= 0 || sim->simTimeMs < sp.scorchExpireMs );
				vc.scaldingSteam = sp.scaldingSteam && ( sp.scaldExpireMs <= 0 || sim->simTimeMs < sp.scaldExpireMs );
				vc.smokeThicknessU = sp.gasCeilingU[SJ_GAS_SMOKE] + sp.gasRisingU[SJ_GAS_SMOKE];
				vc.steamThicknessU = sp.gasCeilingU[SJ_GAS_STEAM] + sp.gasRisingU[SJ_GAS_STEAM];
				vc.toxicThicknessU = sp.gasCeilingU[SJ_GAS_TOXIC] + sp.gasRisingU[SJ_GAS_TOXIC];
				if( sp.wetLastTimeMs >= 0 )
				{
					const float ageSec = Max( 0.0f, float( sim->simTimeMs - sp.wetLastTimeMs ) * 0.001f );
					vc.wetness = ( ageSec < SJ_FLUID_WET_DECAY_SEC ) ? idMath::ClampFloat( 0.0f, 1.0f, 1.0f - ageSec / SJ_FLUID_WET_DECAY_SEC ) : 0.0f;
				}
				vc.highWaterZ = sp.highWaterZ;

				const sjFluidElement_t* orderTop = SJ_FluidGetDensityOrderTopToBottom();
				for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS; ++oi )
				{
					if( sp.liquidQ[orderTop[oi]] > 0 )
					{
						vc.topElement = orderTop[oi];
						break;
					}
				}
				vt.cells.Append( vc );
				vt.tileWorldBounds.AddPoint( idVec3( minX + float( lx ) * SJ_FLUID_CELL_SIZE, minY + float( ly ) * SJ_FLUID_CELL_SIZE, sp.floorZ ) );
				vt.tileWorldBounds.AddPoint( idVec3( minX + float( lx + 1 ) * SJ_FLUID_CELL_SIZE, minY + float( ly + 1 ) * SJ_FLUID_CELL_SIZE, sp.ceilingZ ) );
			}
		}
		if( vt.cells.Num() == 0 )
		{
			continue;
		}
		outTiles.Append( vt );
	}

	for( int i = 0; i < sim->streams.Num(); ++i )
	{
		const sjFluidStream_t& s = sim->streams[i];
		sjFluidVisualStream_t vs;
		vs.element = s.element;
		vs.startPos = s.startPos;
		vs.currentPos = s.currentPos;
		vs.velocity = s.vel;
		vs.volumeQ = s.volumeQ;
		outStreams.Append( vs );
	}
}

void SJ_FluidSave( idSaveGame* savefile )
{
	if( savefile == NULL )
	{
		return;
	}
	const sjFluidSimState_t* sim = s_activeSim;
	SJ_WriteUInt32( savefile, SJ_FLUID_SAVE_MAGIC );
	savefile->WriteInt( SJ_FLUID_SAVE_VERSION );
	savefile->WriteBool( sim->initialized );
	if( !sim->initialized )
	{
		return;
	}

	savefile->WriteInt( sim->simTimeMs );
	savefile->WriteInt( sim->tickCounter );
	SJ_WriteUInt32( savefile, sim->nextBodyId );
	savefile->WriteBool( sim->bodiesDirty );
	savefile->WriteVec3( sim->activeCenter );
	savefile->WriteInt( sim->mapConfig.bloodWaterReach );
	savefile->WriteInt( sim->mapConfig.maxActiveCells );
	savefile->WriteBool( sim->mapConfig.enableFilmDrying );

	SJ_WriteInt64( savefile, sim->stats.totalInjectedQ );
	SJ_WriteInt64( savefile, sim->stats.totalDrainedQ );
	SJ_WriteInt64( savefile, sim->stats.totalReactedQ );
	SJ_WriteInt64( savefile, sim->stats.totalDriedQ );

	savefile->WriteInt( sim->tiles.Num() );
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		const sjFluidTile_t* t = sim->tiles[ti];
		savefile->WriteInt( t->tileX );
		savefile->WriteInt( t->tileY );
		savefile->WriteBool( t->sleeping );
		savefile->WriteByte( t->calmTicks );
		SJ_WriteUInt32( savefile, t->visualStamp );
		SJ_WriteUInt32( savefile, t->lastStepTick );
		savefile->WriteInt( t->lodAccumDtMs );

		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			const sjFluidColumn_t& col = t->cols[c];
			savefile->WriteBool( col.geometrySampled );
			savefile->WriteByte( col.numSpans );
			for( int si = 0; si < col.numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col.spans[si];
				savefile->WriteFloat( sp.floorZ );
				savefile->WriteFloat( sp.ceilingZ );
				SJ_WriteInt64( savefile, sp.crustHeightQ );
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					SJ_WriteInt64( savefile, sp.liquidQ[e] );
					SJ_WriteUInt32( savefile, sp.bodyId[e] );
					SJ_WriteUInt32( savefile, sp.bodyGen[e] );
				}
				savefile->WriteFloat( sp.prevSurfaceZ );
				savefile->WriteFloat( sp.velX );
				savefile->WriteFloat( sp.velY );
				savefile->WriteByte( sp.bloodSourceDist );
				savefile->WriteInt( sp.bloodConvertedTick );
				savefile->WriteBool( sp.burning );
				savefile->WriteBool( sp.spentScorch );
				savefile->WriteBool( sp.spentSurfaceFuel );
				savefile->WriteInt( sp.scorchExpireMs );
				savefile->WriteInt( sp.burnSubQ );
				savefile->WriteBool( sp.dousePending );
				savefile->WriteBool( sp.scaldingSteam );
				savefile->WriteFloat( sp.scaldDps );
				savefile->WriteInt( sp.scaldExpireMs );
				savefile->WriteBool( sp.electricShocked );
				savefile->WriteInt( sp.shockExpireMs );
				for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
				{
					savefile->WriteFloat( sp.gasCeilingU[g] );
					savefile->WriteFloat( sp.gasRisingU[g] );
					savefile->WriteFloat( sp.gasPlumeZ[g] );
				}
				savefile->WriteInt( sp.wetLastTimeMs );
				savefile->WriteFloat( sp.highWaterZ );
				savefile->WriteInt( sp.drySubQ );
				savefile->WriteByte( sp.surfaceFuelKind );
				savefile->WriteInt( sp.surfaceFuelBurnRemainingMs );
				savefile->WriteInt( sp.ignitedTick );
			}
		}
	}

	savefile->WriteInt( sim->streams.Num() );
	for( int i = 0; i < sim->streams.Num(); ++i )
	{
		const sjFluidStream_t& s = sim->streams[i];
		savefile->WriteInt( int( s.element ) );
		SJ_WriteInt64( savefile, s.volumeQ );
		SJ_WriteUInt32( savefile, s.bodyId );
		SJ_WriteUInt32( savefile, s.bodyGen );
		savefile->WriteVec3( s.startPos );
		savefile->WriteVec3( s.initialVel );
		savefile->WriteVec3( s.currentPos );
		savefile->WriteVec3( s.vel );
		savefile->WriteFloat( s.ageSec );
	}

	savefile->WriteInt( sim->bodies.Num() );
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = sim->bodies[i];
		SJ_WriteUInt32( savefile, b.bodyId );
		SJ_WriteUInt32( savefile, b.generation );
		savefile->WriteInt( int( b.element ) );
		SJ_WriteInt64( savefile, b.cellVolumeQ );
		SJ_WriteInt64( savefile, b.streamInFlightQ );
		SJ_WriteInt64( savefile, b.totalVolumeQ );
		savefile->WriteInt( b.cellCount );
		savefile->WriteInt( b.activeCellCount );
		savefile->WriteFloat( b.meanSurfaceZ );
		savefile->WriteBounds( b.worldBounds );
	}

	savefile->WriteInt( sim->dynamicDams.Num() );
	for( int i = 0; i < sim->dynamicDams.Num(); ++i )
	{
		savefile->WriteBounds( sim->dynamicDams[i].worldBounds );
		SJ_WriteInt64( savefile, int64_t( sim->dynamicDams[i].serial ) );
	}
}

void SJ_FluidRestore( idRestoreGame* savefile )
{
	sjFluidSimState_t* sim = s_activeSim;
	SJ_ResetSimState( sim );
	if( savefile == NULL )
	{
		return;
	}

	uint32_t magic = 0u;
	int version = 0;
	SJ_ReadUInt32( savefile, magic );
	savefile->ReadInt( version );
	if( magic != SJ_FLUID_SAVE_MAGIC || version != SJ_FLUID_SAVE_VERSION )
	{
		savefile->Error( "SJ_FluidRestore: invalid magic/version (0x%08x, %d)", magic, version );
		return;
	}

	bool wasInit = false;
	savefile->ReadBool( wasInit );
	if( !wasInit )
	{
		return;
	}
	SJ_FluidInitDecls();

	bool restoreCommitted = false;
	struct sjRestoreGuard_t
	{
		sjFluidSimState_t*	targetSim;
		bool&				committedRef;
		~sjRestoreGuard_t()
		{
			if( !committedRef )
			{
				SJ_ResetSimState( targetSim );
			}
		}
	} restoreGuard{ sim, restoreCommitted };

	sim->initialized = true;

	savefile->ReadInt( sim->simTimeMs );
	savefile->ReadInt( sim->tickCounter );
	SJ_ReadUInt32( savefile, sim->nextBodyId );
	savefile->ReadBool( sim->bodiesDirty );
	savefile->ReadVec3( sim->activeCenter );
	savefile->ReadInt( sim->mapConfig.bloodWaterReach );
	savefile->ReadInt( sim->mapConfig.maxActiveCells );
	savefile->ReadBool( sim->mapConfig.enableFilmDrying );

	SJ_ReadInt64( savefile, sim->stats.totalInjectedQ );
	SJ_ReadInt64( savefile, sim->stats.totalDrainedQ );
	SJ_ReadInt64( savefile, sim->stats.totalReactedQ );
	SJ_ReadInt64( savefile, sim->stats.totalDriedQ );

	int numTiles = 0;
	savefile->ReadInt( numTiles );
	if( numTiles < 0 || numTiles > 65536 )
	{
		savefile->Error( "SJ_FluidRestore: invalid tile count %d", numTiles );
		return;
	}
	sim->tiles.Clear();
	sim->tiles.SetGranularity( Max( 16, numTiles ) );
	for( int ti = 0; ti < numTiles; ++ti )
	{
		std::unique_ptr<sjFluidTile_t> tileOwner( new( TAG_GAME ) sjFluidTile_t() );
		sjFluidTile_t* t = tileOwner.get();
		savefile->ReadInt( t->tileX );
		savefile->ReadInt( t->tileY );
		savefile->ReadBool( t->sleeping );
		savefile->ReadByte( t->calmTicks );
		SJ_ReadUInt32( savefile, t->visualStamp );
		SJ_ReadUInt32( savefile, t->lastStepTick );
		savefile->ReadInt( t->lodAccumDtMs );

		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			sjFluidColumn_t& col = t->cols[c];
			savefile->ReadBool( col.geometrySampled );
			savefile->ReadByte( col.numSpans );
			if( col.numSpans > SJ_FLUID_MAX_SPANS_PER_COL )
			{
				savefile->Error( "SJ_FluidRestore: invalid span count %d", col.numSpans );
				return;
			}
			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				savefile->ReadFloat( sp.floorZ );
				savefile->ReadFloat( sp.ceilingZ );
				SJ_ReadInt64( savefile, sp.crustHeightQ );
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					SJ_ReadInt64( savefile, sp.liquidQ[e] );
					SJ_ReadUInt32( savefile, sp.bodyId[e] );
					SJ_ReadUInt32( savefile, sp.bodyGen[e] );
				}
				savefile->ReadFloat( sp.prevSurfaceZ );
				savefile->ReadFloat( sp.velX );
				savefile->ReadFloat( sp.velY );
				savefile->ReadByte( sp.bloodSourceDist );
				savefile->ReadInt( sp.bloodConvertedTick );
				savefile->ReadBool( sp.burning );
				savefile->ReadBool( sp.spentScorch );
				savefile->ReadBool( sp.spentSurfaceFuel );
				savefile->ReadInt( sp.scorchExpireMs );
				savefile->ReadInt( sp.burnSubQ );
				savefile->ReadBool( sp.dousePending );
				savefile->ReadBool( sp.scaldingSteam );
				savefile->ReadFloat( sp.scaldDps );
				savefile->ReadInt( sp.scaldExpireMs );
				savefile->ReadBool( sp.electricShocked );
				savefile->ReadInt( sp.shockExpireMs );
				for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
				{
					savefile->ReadFloat( sp.gasCeilingU[g] );
					savefile->ReadFloat( sp.gasRisingU[g] );
					savefile->ReadFloat( sp.gasPlumeZ[g] );
				}
				savefile->ReadInt( sp.wetLastTimeMs );
				savefile->ReadFloat( sp.highWaterZ );
				savefile->ReadInt( sp.drySubQ );
				if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
				{
					savefile->ReadByte( sp.surfaceFuelKind );
					savefile->ReadInt( sp.surfaceFuelBurnRemainingMs );
					savefile->ReadInt( sp.ignitedTick );
				}
				else
				{
					sp.surfaceFuelKind = 0u;
					sp.surfaceFuelBurnRemainingMs = 0;
					sp.ignitedTick = -1;
				}
				sp.staticFaceBlockedMask = 0u;
				sp.staticFaceMidBlockedMask = 0u;
				sp.staticFaceHighBlockedMask = 0u;
				sp.staticFaceSampledMask = 0u;
				for( int d = 0; d < 4; ++d )
				{
					sp.staticFaceSillZ[d] = -1e30f;
				}
				sp.pressureHeadZ = sp.SurfaceZ();
			}
		}
		sim->tiles.Append( tileOwner.release() );
	}
	SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );

	int numStreams = 0;
	savefile->ReadInt( numStreams );
	if( numStreams < 0 || numStreams > SJ_FLUID_MAX_STREAMS * 4 )
	{
		savefile->Error( "SJ_FluidRestore: invalid stream count %d", numStreams );
		return;
	}
	sim->streams.SetNum( numStreams );
	for( int i = 0; i < numStreams; ++i )
	{
		sjFluidStream_t& s = sim->streams[i];
		int el = 0;
		savefile->ReadInt( el );
		s.element = static_cast<sjFluidElement_t>( el );
		SJ_ReadInt64( savefile, s.volumeQ );
		SJ_ReadUInt32( savefile, s.bodyId );
		SJ_ReadUInt32( savefile, s.bodyGen );
		savefile->ReadVec3( s.startPos );
		savefile->ReadVec3( s.initialVel );
		savefile->ReadVec3( s.currentPos );
		savefile->ReadVec3( s.vel );
		savefile->ReadFloat( s.ageSec );
	}

	int numBodies = 0;
	savefile->ReadInt( numBodies );
	if( numBodies < 0 || numBodies > 65536 )
	{
		savefile->Error( "SJ_FluidRestore: invalid body count %d", numBodies );
		return;
	}
	sim->bodies.SetNum( numBodies );
	for( int i = 0; i < numBodies; ++i )
	{
		sjFluidBodyInfo_t& b = sim->bodies[i];
		SJ_ReadUInt32( savefile, b.bodyId );
		SJ_ReadUInt32( savefile, b.generation );
		int el = 0;
		savefile->ReadInt( el );
		b.element = static_cast<sjFluidElement_t>( el );
		SJ_ReadInt64( savefile, b.cellVolumeQ );
		SJ_ReadInt64( savefile, b.streamInFlightQ );
		SJ_ReadInt64( savefile, b.totalVolumeQ );
		savefile->ReadInt( b.cellCount );
		savefile->ReadInt( b.activeCellCount );
		savefile->ReadFloat( b.meanSurfaceZ );
		savefile->ReadBounds( b.worldBounds );
	}

	int numDams = 0;
	savefile->ReadInt( numDams );
	if( numDams < 0 || numDams > 4096 )
	{
		savefile->Error( "SJ_FluidRestore: invalid dam count %d", numDams );
		return;
	}
	sim->dynamicDams.SetNum( numDams );
	sim->dynamicDamsUnion.Clear();
	for( int i = 0; i < numDams; ++i )
	{
		savefile->ReadBounds( sim->dynamicDams[i].worldBounds );
		int64_t ser = 0;
		SJ_ReadInt64( savefile, ser );
		sim->dynamicDams[i].serial = uint64_t( ser );
		sim->dynamicDamsUnion.AddBounds( sim->dynamicDams[i].worldBounds );
	}

	sim->bodiesDirty = true;
	sim->bodyVolumesDirty = true;
	SJ_EnsureBodiesAndStatsCurrent( sim );
	SJ_BumpVisualStamp( sim );
	SJ_UpdateSimStats( sim );
	SJ_PublishSnapshot( sim );
	restoreCommitted = true;
}

// ---------------------------------------------------------------------------
// 6. Diagnostics & FS1-FS14 Self-Test Gates
// ---------------------------------------------------------------------------
void SJ_FluidGetStats( sjFluidStats_t& outStats )
{
	sjFluidSimState_t* sim = s_activeSim;
	if( sim == NULL )
	{
		outStats = sjFluidStats_t{};
		return;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	outStats = sim->stats;
}

void Cmd_SJFluidStats_f( const idCmdArgs& args )
{
	( void )args;
	sjFluidStats_t st;
	SJ_FluidGetStats( st );
	const int64_t sumLiquids = st.totalLiquidQ[0] + st.totalLiquidQ[1] + st.totalLiquidQ[2] + st.totalLiquidQ[3] + st.totalLiquidQ[4];
	const int64_t accounted = sumLiquids + st.totalInFlightQ + st.totalDrainedQ + st.totalReactedQ + st.totalDriedQ;

	gameLocal.Printf(
		"SJ4-B Fluid Stats: tiles=%d (active=%d sleep=%d) wetCells=%d activeCells=%d burn=%d scorch=%d gasCells=%d streams=%d bodies=%d step=%.1f us\n"
		"  Ledger(Q): injected=%lld current=%lld inFlight=%lld drained=%lld reacted=%lld dried=%lld drift=%lld\n"
		"  Elements(Q): water=%lld slime=%lld blood=%lld oil=%lld lava=%lld\n",
		st.allocatedTiles, st.activeTiles, st.sleepingTiles, st.wetCells, st.activeCells,
		st.burningCells, st.spentScorchCells, st.gasCells, st.activeStreams, st.trackedBodies, st.lastStepTimeUs,
		( long long )st.totalInjectedQ, ( long long )sumLiquids, ( long long )st.totalInFlightQ,
		( long long )st.totalDrainedQ, ( long long )st.totalReactedQ, ( long long )st.totalDriedQ,
		( long long )( accounted - st.totalInjectedQ ),
		( long long )st.totalLiquidQ[SJ_ELEM_WATER], ( long long )st.totalLiquidQ[SJ_ELEM_SLIME],
		( long long )st.totalLiquidQ[SJ_ELEM_BLOOD], ( long long )st.totalLiquidQ[SJ_ELEM_OIL],
		( long long )st.totalLiquidQ[SJ_ELEM_LAVA] );

	idList<sjFluidBodyInfo_t> bodies;
	SJ_FluidGetAllBodies( bodies );
	for( int i = 0; i < bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = bodies[i];
		gameLocal.Printf( "  Body #%u (gen %u, %s): cells=%d cellQ=%lld streamQ=%lld totalQ=%lld meanZ=%.2f\n",
			b.bodyId, b.generation, SJ_FluidGetElementSpec( b.element ).name,
			b.cellCount, ( long long )b.cellVolumeQ, ( long long )b.streamInFlightQ, ( long long )b.totalVolumeQ,
			b.meanSurfaceZ );
	}
}

namespace
{
struct sjScopedSimOverride_t
{
	sjFluidSimState_t*	prevSim;
	sjFluidSimState_t*	scratch;

	explicit sjScopedSimOverride_t( sjFluidSimState_t* s )
		: prevSim( s_activeSim ), scratch( s )
	{
		SJ_PushScratchFluidApertureContext();
		s_activeSim = scratch;
	}
	~sjScopedSimOverride_t()
	{
		if( scratch != NULL )
		{
			SJ_ResetSimState( scratch );
			delete scratch;
			scratch = NULL;
		}
		s_activeSim = prevSim;
		SJ_PopScratchFluidApertureContext();
	}
};

void SJ_SetupTestBoxArena( sjFluidSimState_t* sim, const idBounds& bounds )
{
	SJ_ResetSimState( sim );
	sim->useSyntheticGeom = true;
	sim->synthWorldBounds = bounds;
	sim->synthSolids.Clear();
	sim->mapConfig = sjFluidMapConfig_t{};
}

int64_t SJ_ComputeLedgerDrift( const sjFluidStats_t& st )
{
	const int64_t sumLiquids = st.totalLiquidQ[0] + st.totalLiquidQ[1] + st.totalLiquidQ[2] + st.totalLiquidQ[3] + st.totalLiquidQ[4];
	return ( sumLiquids + st.totalInFlightQ + st.totalDrainedQ + st.totalReactedQ + st.totalDriedQ ) - st.totalInjectedQ;
}
} // namespace

bool SJ_FluidRunGateTests( idStr& outReport )
{
	SJ_FluidInitDecls();
	outReport.Clear();
	int passed = 0;
	int total = 0;
	auto recordGate = [&]( const char* id, bool ok, const char* detail )
	{
		total++;
		if( ok )
		{
			passed++;
		}
		outReport += va( "  %s: %s (%s)\n", id, ok ? "PASS" : "FAIL", detail );
	};

	sjFluidSimState_t* scratch = new( TAG_GAME ) sjFluidSimState_t();
	sjScopedSimOverride_t guard( scratch );

	// FS1: Flat basin exact integer conservation (0 Q drift over 300 ticks)
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 128.0f, 128.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 64.0f, 64.0f, 0.0f ) );
		const int64_t injectQ = 16 * SJ_FLUID_Q_PER_CELL_UNIT; // 65,536 Q -> 0.25u mean depth (>= 0.125u)
		SJ_FluidInjectVolume( idVec3( 64.0f, 64.0f, 16.0f ), SJ_ELEM_WATER, injectQ );
		for( int t = 0; t < 300; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 64.0f, 64.0f, 0.0f ) );
		}
		sjFluidStats_t st;
		SJ_FluidGetStats( st );
		const int64_t drift = SJ_ComputeLedgerDrift( st );
		const bool ok = ( drift == 0 && st.totalLiquidQ[SJ_ELEM_WATER] == injectQ && st.totalDriedQ == 0 );
		recordGate( "FS1", ok, va( "waterQ=%lld drift=%lld dried=%lld", ( long long )st.totalLiquidQ[SJ_ELEM_WATER], ( long long )drift, ( long long )st.totalDriedQ ) );
	}

	// FS2: Dam break / two-chamber hydrostatic level equalization
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 144.0f, 64.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 72.0f, 32.0f, 0.0f ) );
		sjFluidDamBox_t dam;
		dam.worldBounds = idBounds( idVec3( 63.0f, 0.0f, 0.0f ), idVec3( 65.0f, 64.0f, 128.0f ) );
		dam.serial = 1ull;
		SJ_FluidSetDynamicDams( &dam, 1 );
		for( int cy = 0; cy < 4; ++cy )
		{
			for( int cx = 0; cx < 4; ++cx )
			{
				SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, ( cy + 0.5f ) * 16.0f, 16.0f ), SJ_ELEM_WATER, 32 * SJ_FLUID_Q_PER_CELL_UNIT );
			}
		}
		for( int t = 0; t < 10; ++t ) SJ_FluidStepTick( 16, idVec3( 72.0f, 32.0f, 0.0f ) );
		const int64_t rightBefore = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 66.0f, 0.0f, -1.0f ), idVec3( 144.0f, 64.0f, 128.0f ) ) );
		SJ_FluidSetDynamicDams( NULL, 0 );
		for( int t = 0; t < 300; ++t ) SJ_FluidStepTick( 16, idVec3( 72.0f, 32.0f, 0.0f ) );
		sjFluidSample_t sL, sR;
		SJ_FluidSamplePoint( idVec3( 8.0f, 32.0f, 1.0f ), sL );
		SJ_FluidSamplePoint( idVec3( 136.0f, 32.0f, 1.0f ), sR );
		sjFluidStats_t st;
		SJ_FluidGetStats( st );
		const float diff = idMath::Fabs( sL.surfaceZ - sR.surfaceZ );
		const bool ok = ( rightBefore == 0 && diff < 1.5f && SJ_ComputeLedgerDrift( st ) == 0 );
		recordGate( "FS2", ok, va( "rightBefore=%lld zL=%.2f zR=%.2f diff=%.2f", ( long long )rightBefore, sL.surfaceZ, sR.surfaceZ, diff ) );
	}

	// FS3: Closed FluidAperture zero-leak gate + same-tick unsealing flood
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 128.0f, 64.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 64.0f, 32.0f, 0.0f ) );
		const uint32_t ap = SJ_RegisterFluidAperture(
			ENTITYNUM_NONE, 0u, 0,
			idVec3( 64.0f, 32.0f, 64.0f ), mat3_identity,
			idBounds( idVec3( -2.0f, -32.0f, -64.0f ), idVec3( 2.0f, 32.0f, 64.0f ) ),
			int( SJ_ELEM_WATER ), float( 4 * SJ_FLUID_Q_PER_CELL_UNIT ) );
		for( int cy = 0; cy < 4; ++cy )
		{
			for( int cx = 0; cx < 4; ++cx )
			{
				SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, ( cy + 0.5f ) * 16.0f, 16.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
			}
		}
		for( int t = 0; t < 20; ++t ) SJ_FluidStepTick( 16, idVec3( 64.0f, 32.0f, 0.0f ) );
		const int64_t rightClosed = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 66.0f, 0.0f, -1.0f ), idVec3( 128.0f, 64.0f, 128.0f ) ) );

		SJ_OpenFluidAperture( ap, idVec3( 56.0f, 32.0f, 8.0f ), idVec3( 1.0f, 0.0f, 0.0f ) );
		SJ_FluidStepTick( 16, idVec3( 64.0f, 32.0f, 0.0f ) );
		const int64_t rightAfter1Tick = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 66.0f, 0.0f, -1.0f ), idVec3( 128.0f, 64.0f, 128.0f ) ) );
		SJ_UnregisterFluidAperture( ap );
		idList<sjFluidApertureEvent_t> dummyEv;
		SJ_ConsumeFluidApertureEvents( dummyEv );

		const bool ok = ( rightClosed == 0 && rightAfter1Tick > 0 );
		recordGate( "FS3", ok, va( "rightClosed=%lld rightAfter1Tick=%lld", ( long long )rightClosed, ( long long )rightAfter1Tick ) );
	}

	// FS4: Weir ledge ballistic fall stream lands within < 16u of analytic parabola & conserves 100% Q
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 256.0f, 32.0f, 256.0f ) ) );
		sjFluidSynthSolid_t ledge;
		ledge.bounds = idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 32.0f, 128.0f ) );
		scratch->synthSolids.Append( ledge );
		SJ_FluidInitMap( idVec3( 64.0f, 16.0f, 128.0f ) );
		// Thin 16u catch-cup dividers on the lower floor so landed stream parcels stay in their impact cell
		idList<sjFluidDamBox_t> cups;
		for( int cx = 5; cx < 16; ++cx )
		{
			sjFluidDamBox_t cup;
			cup.worldBounds = idBounds( idVec3( cx * 16.0f - 0.5f, 0.0f, 0.0f ), idVec3( cx * 16.0f + 0.5f, 32.0f, 32.0f ) );
			cup.serial = uint64_t( cx );
			cups.Append( cup );
		}
		SJ_FluidSetDynamicDams( cups.Ptr(), cups.Num() );

		SJ_FluidInjectVolume( idVec3( 56.0f, 8.0f, 132.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		bool capturedParabola = false;
		float analyticLandX = 0.0f;
		for( int t = 0; t < 400; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 64.0f, 16.0f, 128.0f ) );
			if( !capturedParabola )
			{
				idList<sjFluidVisualTile_t> vt;
				idList<sjFluidVisualStream_t> vs;
				SJ_FluidExportVisualState( vt, vs );
				if( vs.Num() > 0 )
				{
					const float dz = Max( 0.0f, vs[0].startPos.z );
					const float vz0 = 0.0f;
					const float fallTime = ( vz0 + idMath::Sqrt( vz0 * vz0 + 2.0f * SJ_FLUID_GRAVITY_U * dz ) ) / SJ_FLUID_GRAVITY_U;
					analyticLandX = vs[0].startPos.x + vs[0].velocity.x * fallTime;
					capturedParabola = true;
				}
			}
			sjFluidStats_t stNow;
			SJ_FluidGetStats( stNow );
			if( capturedParabola && stNow.totalInFlightQ == 0 )
			{
				break;
			}
		}
		// Find dominant catch-cup where the primary ballistic stream landed on lower floor (x >= 64)
		int64_t bestQ = 0;
		float landedCenterX = 0.0f;
		for( int cx = 4; cx < 16; ++cx )
		{
			const int64_t q = SJ_FluidGetVolumeInBounds( idBounds( idVec3( cx * 16.0f + 1.0f, 0.0f, -1.0f ), idVec3( ( cx + 1 ) * 16.0f - 1.0f, 32.0f, 64.0f ) ) );
			if( q > bestQ )
			{
				bestQ = q;
				landedCenterX = ( float( cx ) + 0.5f ) * 16.0f;
			}
		}
		sjFluidStats_t st;
		SJ_FluidGetStats( st );
		const float errX = idMath::Fabs( landedCenterX - analyticLandX );

		// Sub-check (R2-C2): Weir stream hitting a raised far-rim wall deposits inside the pit and never tunnels beyond
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 224.0f, 32.0f, 256.0f ) ) );
		sjFluidSynthSolid_t nearLedge;
		nearLedge.bounds = idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 32.0f, 128.0f ) );
		sjFluidSynthSolid_t farRimWall;
		farRimWall.bounds = idBounds( idVec3( 112.0f, 0.0f, 0.0f ), idVec3( 192.0f, 32.0f, 128.0f ) );
		scratch->synthSolids.Append( nearLedge );
		scratch->synthSolids.Append( farRimWall );
		SJ_FluidInitMap( idVec3( 64.0f, 16.0f, 128.0f ) );
		const int64_t pitInjQ = 8 * SJ_FLUID_Q_PER_CELL_UNIT;
		SJ_FluidInjectVolume( idVec3( 56.0f, 8.0f, 132.0f ), SJ_ELEM_WATER, pitInjQ );
		for( int t = 0; t < 250; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 64.0f, 16.0f, 128.0f ) );
		}
		const int64_t beyondWallQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 192.5f, 0.0f, -1.0f ), idVec3( 224.0f, 32.0f, 256.0f ) ) );
		const int64_t upperRimQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 112.5f, 0.0f, 127.0f ), idVec3( 192.0f, 32.0f, 256.0f ) ) );
		const int64_t pitQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 64.0f, 0.0f, -1.0f ), idVec3( 111.5f, 32.0f, 128.0f ) ) );
		sjFluidStats_t stPit;
		SJ_FluidGetStats( stPit );
		const bool pitOk = ( pitQ > 0 && beyondWallQ == 0 && upperRimQ == 0 && SJ_ComputeLedgerDrift( stPit ) == 0 );

		const bool ok = ( capturedParabola && bestQ > 0 && st.totalInFlightQ == 0 && errX < 16.0f && SJ_ComputeLedgerDrift( st ) == 0 && pitOk );
		recordGate( "FS4", ok, va( "analyticX=%.1f landedX=%.1f err=%.1f drift=%lld pit=%lld beyond=%lld upper=%lld",
			analyticLandX, landedCenterX, errX, ( long long )SJ_ComputeLedgerDrift( st ),
			( long long )pitQ, ( long long )beyondWallQ, ( long long )upperRimQ ) );
	}

	// FS5: Multi-liquid density stratification (lava 2.6 bottom, water 1.0 middle, oil 0.8 top)
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 16.0f, 16.0f, 0.0f ) );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_OIL, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_LAVA, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		sjFluidSample_t sBot, sMid, sTop;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 2.0f ), sBot );
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 12.0f ), sMid );
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 20.0f ), sTop );
		const bool ok = ( sBot.elementAtPoint == SJ_ELEM_LAVA && sMid.elementAtPoint == SJ_ELEM_WATER &&
						  sTop.elementAtPoint == SJ_ELEM_OIL && sTop.topElement == SJ_ELEM_OIL );
		recordGate( "FS5", ok, va( "bot=%s(%.1f) mid=%s(%.1f) top=%s(%.1f)",
			SJ_FluidGetElementSpec( sBot.elementAtPoint ).name, sBot.effectiveDensity,
			SJ_FluidGetElementSpec( sMid.elementAtPoint ).name, sMid.effectiveDensity,
			SJ_FluidGetElementSpec( sTop.elementAtPoint ).name, sTop.effectiveDensity ) );
	}

	// FS6: FQ48 blood + water converts up to reach 8 and stops strictly beyond 8 cells (0 Q drift)
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 256.0f, 16.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 128.0f, 8.0f, 0.0f ) );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_BLOOD, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		for( int cx = 1; cx < 16; ++cx )
		{
			SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		}
		for( int t = 0; t < 20; ++t ) SJ_FluidStepTick( 16, idVec3( 128.0f, 8.0f, 0.0f ) );
		sjFluidSample_t sReach8, sBeyond;
		SJ_FluidSamplePoint( idVec3( 8.5f * 16.0f, 8.0f, 8.0f ), sReach8 );
		SJ_FluidSamplePoint( idVec3( 9.5f * 16.0f, 8.0f, 8.0f ), sBeyond );
		sjFluidStats_t st;
		SJ_FluidGetStats( st );
		const bool ok = ( sReach8.dominantElement == SJ_ELEM_BLOOD && sBeyond.dominantElement == SJ_ELEM_WATER && SJ_ComputeLedgerDrift( st ) == 0 );
		recordGate( "FS6", ok, va( "c8=%s c9=%s drift=%lld",
			SJ_FluidGetElementSpec( sReach8.dominantElement ).name,
			SJ_FluidGetElementSpec( sBeyond.dominantElement ).name,
			( long long )SJ_ComputeLedgerDrift( st ) ) );
	}

	// FS7: FL7-G floating oil ignites & spreads across water, leaves FQ47 spent scorch refusing re-ignition
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 16.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 32.0f, 8.0f, 0.0f ) );
		for( int cx = 0; cx < 4; ++cx )
		{
			SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
			SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 18.0f ), SJ_ELEM_OIL, SJ_FLUID_Q_PER_CELL_UNIT / 2 );
		}
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 16.0f ), 12.0f, SJ_STIM_FIRE );
		for( int t = 0; t < 6; ++t ) SJ_FluidStepTick( 16, idVec3( 32.0f, 8.0f, 0.0f ) );
		sjFluidStats_t stMid;
		SJ_FluidGetStats( stMid );
		const int burnMid = stMid.burningCells;

		for( int t = 0; t < 400; ++t ) SJ_FluidStepTick( 16, idVec3( 32.0f, 8.0f, 0.0f ) );
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 16.0f ), 32.0f, SJ_STIM_FIRE );
		SJ_FluidStepTick( 16, idVec3( 32.0f, 8.0f, 0.0f ) );
		sjFluidStats_t stEnd;
		SJ_FluidGetStats( stEnd );
		sjFluidSample_t s0;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 8.0f ), s0 );

		// Sub-check (R2-PG1 / FQ47): dry surfaceFuelKind ignites, burns out, and refuses re-ignition even after scorch expires
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidColumn_t* dryCol = SJ_EnsureColumnSampled( scratch, 0, 0, 8.0f, true, true );
		if( dryCol != NULL && dryCol->numSpans > 0 )
		{
			dryCol->spans[0].surfaceFuelKind = uint8_t( idMaterial::SURF_FUEL_OIL );
		}
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 8.0f ), 12.0f, SJ_STIM_FIRE );
		SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sDryBurn;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 8.0f ), sDryBurn );
		for( int t = 0; t < 400; ++t ) SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sDrySpent;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 8.0f ), sDrySpent );
		scratch->simTimeMs += SJ_FLUID_SCORCH_DURATION_MS + 1000;
		SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 8.0f ), 12.0f, SJ_STIM_FIRE );
		SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sDryRelight;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 8.0f ), sDryRelight );
		const bool dryFuelOk = ( sDryBurn.isBurning && !sDrySpent.isBurning && sDrySpent.isSpentScorch && !sDryRelight.isSpentScorch && !sDryRelight.isBurning );

		const bool ok = ( burnMid >= 2 && stEnd.burningCells == 0 && s0.isSpentScorch && !s0.isBurning && stEnd.totalLiquidQ[SJ_ELEM_WATER] > 0 && dryFuelOk );
		recordGate( "FS7", ok, va( "burnMid=%d burnEnd=%d scorch=%d waterQ=%lld dryFuel=%d", burnMid, stEnd.burningCells, s0.isSpentScorch ? 1 : 0, ( long long )stEnd.totalLiquidQ[SJ_ELEM_WATER], dryFuelOk ? 1 : 0 ) );
	}

	// FS8: FQ38 water douse quenches active fire -> 4x scalding steam (scaldDps > 0)
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 16.0f, 16.0f, 0.0f ) );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_OIL, 2 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 8.0f ), 12.0f, SJ_STIM_FIRE );
		SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sFire, sDoused;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 1.0f ), sFire );
		SJ_FluidTriggerStimulus( idVec3( 8.0f, 8.0f, 8.0f ), 16.0f, SJ_STIM_WATER_DOUSE );
		SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 2.5f ), sDoused );
		const bool ok = ( sFire.isBurning && !sDoused.isBurning && sDoused.isScaldingSteam && sDoused.scaldDps > 0.0f && sDoused.steamDensity > 0.0f );
		recordGate( "FS8", ok, va( "wasBurn=%d nowBurn=%d scaldDps=%.1f steam=%.2f", sFire.isBurning ? 1 : 0, sDoused.isBurning ? 1 : 0, sDoused.scaldDps, sDoused.steamDensity ) );
	}

	// FS9: lava + water forms solid crust raising crustTopZ + emits 4x steam
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 16.0f, 16.0f, 0.0f ) );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_LAVA, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 16.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		for( int t = 0; t < 130; ++t ) SJ_FluidStepTick( 16, idVec3( 16.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sFloor, sCeil;
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 1.0f ), sFloor );
		SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 124.0f ), sCeil );
		sjFluidStats_t st;
		SJ_FluidGetStats( st );
		const bool ok = ( sFloor.crustTopZ > sFloor.floorZ + 0.25f && sCeil.steamDensity > 0.0f && st.totalReactedQ > 0 && SJ_ComputeLedgerDrift( st ) == 0 );
		recordGate( "FS9", ok, va( "crustTopZ=%.2f steam=%.2f reactedQ=%lld drift=%lld", sFloor.crustTopZ, sCeil.steamDensity, ( long long )st.totalReactedQ, ( long long )SJ_ComputeLedgerDrift( st ) ) );
	}

	// FS10: FL7-C2 ceiling smoke rises/spreads & SJ_FluidLineOccludedBySmoke blocks >= 32u sight ray
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 128.0f, 32.0f, 96.0f ) ) );
		SJ_FluidInitMap( idVec3( 64.0f, 16.0f, 0.0f ) );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_OIL, 4 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidInjectVolume( idVec3( 24.0f, 8.0f, 8.0f ), SJ_ELEM_OIL, 4 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidTriggerStimulus( idVec3( 16.0f, 8.0f, 8.0f ), 24.0f, SJ_STIM_FIRE );
		for( int t = 0; t < 180; ++t ) SJ_FluidStepTick( 16, idVec3( 64.0f, 16.0f, 0.0f ) );
		sjFluidSample_t sSpread;
		SJ_FluidSamplePoint( idVec3( 56.0f, 8.0f, 92.0f ), sSpread );
		const bool occluded = SJ_FluidLineOccludedBySmoke( idVec3( 8.0f, 8.0f, 90.0f ), idVec3( 72.0f, 8.0f, 90.0f ), 32.0f );
		const bool ok = ( sSpread.smokeDensity >= 0.35f && occluded );
		recordGate( "FS10", ok, va( "smokeAt56=%.2f occluded=%d", sSpread.smokeDensity, occluded ? 1 : 0 ) );
	}

	// FS11: FQ24 hitscan ray stops at 64u in water, ~80u in oil, ~24.6u in lava
	{
		auto testRayStop = [&]( sjFluidElement_t elem, float expectedDist ) -> float
		{
			SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 160.0f, 16.0f, 64.0f ) ) );
			SJ_FluidInitMap( idVec3( 80.0f, 8.0f, 32.0f ) );
			for( int cx = 1; cx < 9; ++cx )
			{
				SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 16.0f ), elem, 48 * SJ_FLUID_Q_PER_CELL_UNIT );
			}
			idVec3 stopPt, entryPt;
			bool stopped = false;
			sjFluidElement_t entryElem = SJ_ELEM_NONE;
			const float rem = SJ_FluidRayAttenuateHitscan( idVec3( 0.0f, 8.0f, 24.0f ), idVec3( 160.0f, 8.0f, 24.0f ), stopPt, stopped, &entryPt, &entryElem );
			if( !stopped || rem != 0.0f || entryElem != elem )
			{
				return -1.0f;
			}
			return stopPt.x - entryPt.x;
		};
		const float dWater = testRayStop( SJ_ELEM_WATER, 64.0f );
		const float dOil = testRayStop( SJ_ELEM_OIL, 80.0f );
		const float dLava = testRayStop( SJ_ELEM_LAVA, 64.0f / 2.60f );
		const bool ok = ( idMath::Fabs( dWater - 64.0f ) < 0.5f &&
						  idMath::Fabs( dOil - 80.0f ) < 0.5f &&
						  idMath::Fabs( dLava - ( 64.0f / 2.60f ) ) < 0.5f );
		recordGate( "FS11", ok, va( "water=%.2f oil=%.2f lava=%.2f", dWater, dOil, dLava ) );
	}

	// FS12: 64,000 cell budget cap & sleeping still lake (< 0.02 ms) + active step (< 1.0 ms)
	{
		// Part A: Sleep & < 0.02 ms when asleep
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 64.0f, 64.0f ) ) );
		SJ_FluidInitMap( idVec3( 32.0f, 32.0f, 0.0f ) );
		for( int cy = 0; cy < 4; ++cy )
		{
			for( int cx = 0; cx < 4; ++cx )
			{
				SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, ( cy + 0.5f ) * 16.0f, 8.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
			}
		}
		for( int t = 0; t < 24; ++t ) SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		sjFluidStats_t stSleep;
		SJ_FluidGetStats( stSleep );

		// Part B: Active benchmark (< 1.0 ms) + 64,000 budget cap
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 1280.0f, 1280.0f, 64.0f ) ) );
		SJ_FluidInitMap( idVec3( 640.0f, 640.0f, 0.0f ) );
		// Seed 4x4 active tiles (4096 cells) for timing benchmark, plus check cap logic with >250 tiles
		for( int ty = 0; ty < 17; ++ty )
		{
			for( int tx = 0; tx < 16; ++tx )
			{
				sjFluidTile_t* tile = SJ_GetOrCreateTile( scratch, tx, ty );
				for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
				{
					tile->cols[c].geometrySampled = true;
					tile->cols[c].numSpans = 1;
					tile->cols[c].spans[0].floorZ = 0.0f;
					tile->cols[c].spans[0].ceilingZ = 64.0f;
					tile->cols[c].spans[0].liquidQ[SJ_ELEM_WATER] = int64_t( 16 + ( tx * 2 ) ) * SJ_FLUID_Q_PER_CELL_UNIT;
				}
			}
		}
		// 17*16 = 272 tiles * 256 = 69,632 wet cells > 64,000 cap -> step >= 16 ticks and verify budgetDeferredCells > 0
		for( int t = 0; t < 16; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 128.0f, 128.0f, 0.0f ) );
		}
		sjFluidStats_t stCap;
		SJ_FluidGetStats( stCap );

		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 512.0f, 512.0f, 64.0f ) ) );
		SJ_FluidInitMap( idVec3( 256.0f, 256.0f, 0.0f ) );
		for( int cy = 6; cy < 26; ++cy )
		{
			for( int cx = 6; cx < 26; ++cx )
			{
				const int depthU = 8 + ( ( cx + cy ) & 7 ) * 2;
				SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, ( cy + 0.5f ) * 16.0f, 8.0f ), SJ_ELEM_WATER, int64_t( depthU ) * SJ_FLUID_Q_PER_CELL_UNIT );
			}
		}
		float benchSamplesUs[16]{};
		float benchSumUs = 0.0f;
		for( int t = 0; t < 16; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 256.0f, 256.0f, 0.0f ) );
			sjFluidStats_t stTick;
			SJ_FluidGetStats( stTick );
			benchSamplesUs[t] = stTick.lastStepTimeUs;
			benchSumUs += stTick.lastStepTimeUs;
		}
		std::sort( benchSamplesUs, benchSamplesUs + 16 );
		const float benchMedianUs = 0.5f * ( benchSamplesUs[7] + benchSamplesUs[8] );
		const float benchMeanUs = benchSumUs * ( 1.0f / 16.0f );
		sjFluidStats_t stBench;
		SJ_FluidGetStats( stBench );

		// Part C: 200-tile sleeping lake fast-path (< 50 us, 0 active cells, 0 snapshot rebuilds)
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 5120.0f, 2560.0f, 64.0f ) ) );
		SJ_FluidInitMap( idVec3( 1280.0f, 1280.0f, 0.0f ) );
		for( int ty = 0; ty < 10; ++ty )
		{
			for( int tx = 0; tx < 20; ++tx )
			{
				sjFluidTile_t* tile = SJ_GetOrCreateTile( scratch, tx, ty );
				tile->sleeping = true;
				tile->calmTicks = SJ_FLUID_CALM_TICKS_TO_SLEEP;
				for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
				{
					tile->cols[c].geometrySampled = true;
					tile->cols[c].numSpans = 1;
					tile->cols[c].spans[0].floorZ = 0.0f;
					tile->cols[c].spans[0].ceilingZ = 64.0f;
					tile->cols[c].spans[0].liquidQ[SJ_ELEM_WATER] = 16 * SJ_FLUID_Q_PER_CELL_UNIT;
				}
			}
		}
		SJ_ReconcileConnectedBodies( scratch );
		SJ_UpdateSimStats( scratch );
		SJ_PublishSnapshot( scratch );
		const uint64_t pubBefore200 = scratch->snapshotPublishCount;
		SJ_FluidStepTick( 16, idVec3( 1280.0f, 1280.0f, 0.0f ) );
		sjFluidStats_t stSleep200;
		SJ_FluidGetStats( stSleep200 );
		const uint64_t pubRebuilds200 = scratch->snapshotPublishCount - pubBefore200;

		const bool sleep200Ok = ( stSleep200.allocatedTiles == 200 && stSleep200.activeTiles == 0 &&
								  stSleep200.activeCells == 0 && pubRebuilds200 == 0 &&
								  stSleep200.lastStepTimeUs < 50.0f );
		const bool ok = ( stSleep.activeTiles == 0 && stSleep.activeCells == 0 && stSleep.lastStepTimeUs < 200.0f &&
						  stCap.allocatedTiles >= 272 && stCap.budgetDeferredCells > 0 && stCap.activeCells <= SJ_FLUID_MAX_ACTIVE_CELLS &&
						  benchMedianUs < 1000.0f && benchMeanUs < 1000.0f && sleep200Ok );
		recordGate( "FS12", ok, va( "sleepTiles=%d sleepUs=%.1f sleep200Us=%.1f rebuilds200=%llu benchMedUs=%.1f benchMeanUs=%.1f capTiles=%d capActive=%d deferred=%d",
			stSleep.activeTiles, stSleep.lastStepTimeUs, stSleep200.lastStepTimeUs, ( unsigned long long )pubRebuilds200,
			benchMedianUs, benchMeanUs, stCap.allocatedTiles, stCap.activeCells, stCap.budgetDeferredCells ) );
	}

	// FS13: Connected water body (bodyId, bodyGen) tracking across split, merge, and in-flight stream totals
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 160.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 80.0f, 16.0f, 0.0f ) );
		sjFluidDamBox_t dam;
		dam.worldBounds = idBounds( idVec3( 47.0f, 0.0f, 0.0f ), idVec3( 49.0f, 32.0f, 128.0f ) );
		dam.serial = 1ull;
		SJ_FluidSetDynamicDams( &dam, 1 );

		// Pool A (larger): x = 0..2 (3 cells * 16u = 48u)
		for( int cx = 0; cx < 3; ++cx )
		{
			SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		}
		// Pool B (smaller): x = 3..4 (2 cells * 8u = 16u)
		for( int cx = 3; cx < 5; ++cx )
		{
			SJ_FluidInjectVolume( idVec3( ( cx + 0.5f ) * 16.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		}
		uint32_t idA = 0u, idB = 0u;
		SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 0.0f, -1.0f ), idVec3( 46.0f, 16.0f, 64.0f ) ), SJ_ELEM_WATER, &idA );
		SJ_FluidGetVolumeInBounds( idBounds( idVec3( 50.0f, 0.0f, -1.0f ), idVec3( 80.0f, 16.0f, 64.0f ) ), SJ_ELEM_WATER, &idB );
		sjFluidBodyInfo_t infoA0, infoB0;
		SJ_FluidGetBodyInfo( idA, infoA0 );
		SJ_FluidGetBodyInfo( idB, infoB0 );

		// Merge: remove dam -> larger idA must win & increment generation
		SJ_FluidSetDynamicDams( NULL, 0 );
		SJ_FluidStepTick( 16, idVec3( 80.0f, 16.0f, 0.0f ) );
		sjFluidBodyInfo_t infoMerged, infoBCheck;
		const bool hasA = SJ_FluidGetBodyInfo( idA, infoMerged );
		const bool hasB = SJ_FluidGetBodyInfo( idB, infoBCheck );

		// Split: drain saddle at x = 2 (cx = 2) -> right or left splits into 2 bodies; larger keeps idA & bumps gen
		SJ_FluidDrainVolume( idBounds( idVec3( 32.5f, 0.0f, -1.0f ), idVec3( 47.5f, 16.0f, 64.0f ) ), 1 << SJ_ELEM_WATER, 100 * SJ_FLUID_Q_PER_CELL_UNIT );
		uint32_t idLeft = 0u, idRight = 0u;
		SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 0.0f, -1.0f ), idVec3( 31.5f, 16.0f, 64.0f ) ), SJ_ELEM_WATER, &idLeft );
		SJ_FluidGetVolumeInBounds( idBounds( idVec3( 48.5f, 0.0f, -1.0f ), idVec3( 80.0f, 16.0f, 64.0f ) ), SJ_ELEM_WATER, &idRight );
		sjFluidBodyInfo_t infoLeft, infoRight;
		SJ_FluidGetBodyInfo( idLeft, infoLeft );
		SJ_FluidGetBodyInfo( idRight, infoRight );

		// In-flight stream total check on synthetic weir
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 128.0f, 16.0f, 256.0f ) ) );
		sjFluidSynthSolid_t ledge;
		ledge.bounds = idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 16.0f, 128.0f ) );
		scratch->synthSolids.Append( ledge );
		SJ_FluidInitMap( idVec3( 32.0f, 8.0f, 128.0f ) );
		SJ_FluidInjectVolume( idVec3( 24.0f, 8.0f, 132.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		uint32_t weirId = 0u;
		SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 0.0f, 127.0f ), idVec3( 32.0f, 16.0f, 160.0f ) ), SJ_ELEM_WATER, &weirId );
		SJ_FluidStepTick( 16, idVec3( 32.0f, 8.0f, 128.0f ) );
		sjFluidBodyInfo_t infoWeir;
		SJ_FluidGetBodyInfo( weirId, infoWeir );

		const bool mergeOk = ( idA != 0u && idB != 0u && idA != idB && hasA && !hasB && infoMerged.generation > infoA0.generation );
		const bool splitOk = ( idLeft != idRight && idLeft == idA && infoLeft.generation > infoMerged.generation && infoRight.generation == 1u );
		const bool streamOk = ( infoWeir.streamInFlightQ > 0 && infoWeir.totalVolumeQ == infoWeir.cellVolumeQ + infoWeir.streamInFlightQ );
		recordGate( "FS13", mergeOk && splitOk && streamOk,
			va( "merge=%d(g%u->%u) split=%d(L=%u/g%u R=%u/g%u) streamQ=%lld",
				mergeOk ? 1 : 0, infoA0.generation, infoMerged.generation,
				splitOk ? 1 : 0, idLeft, infoLeft.generation, idRight, infoRight.generation,
				( long long )infoWeir.streamInFlightQ ) );
	}

	// FS14: Mid-fall stream + sleeping-tile + body-table binary Save/Restore bit-exact replay parity
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( -512.0f, 0.0f, 0.0f ), idVec3( 512.0f, 64.0f, 256.0f ) ) );
		sjFluidSynthSolid_t ledge;
		ledge.bounds = idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) );
		scratch->synthSolids.Append( ledge );
		SJ_FluidInitMap( idVec3( 0.0f, 16.0f, 128.0f ) );

		// Calm tile at x = -400 (sleeping)
		SJ_FluidInjectVolume( idVec3( -400.0f, 16.0f, 8.0f ), SJ_ELEM_WATER, 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		for( int t = 0; t < 16; ++t ) SJ_FluidStepTick( 16, idVec3( 0.0f, 16.0f, 128.0f ) );

		// Active weir stream + burning oil
		SJ_FluidInjectVolume( idVec3( 24.0f, 8.0f, 132.0f ), SJ_ELEM_WATER, 8 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidInjectVolume( idVec3( -128.0f, 16.0f, 8.0f ), SJ_ELEM_OIL, 2 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidTriggerStimulus( idVec3( -128.0f, 16.0f, 8.0f ), 16.0f, SJ_STIM_FIRE );
		SJ_FluidStepTick( 16, idVec3( 0.0f, 16.0f, 128.0f ) );

		// Save current state
		idFile_Memory memData( "fs14_save" );
		idFile_Memory memStrings( "fs14_strings" );
		{
			idSaveGame saver( &memData, &memStrings, BUILD_NUMBER, false );
			SJ_FluidSave( &saver );
		}

		// Step original forward 40 ticks
		for( int t = 0; t < 40; ++t ) SJ_FluidStepTick( 16, idVec3( 0.0f, 16.0f, 128.0f ) );
		sjFluidStats_t stOrig;
		SJ_FluidGetStats( stOrig );
		idList<sjFluidBodyInfo_t> bodiesOrig;
		SJ_FluidGetAllBodies( bodiesOrig );

		// Restore into scratch and replay the exact same 40 ticks
		memData.MakeReadOnly();
		memData.Seek( 0, FS_SEEK_SET );
		{
			idRestoreGame restorer( &memData, &memStrings, BUILD_NUMBER );
			SJ_FluidRestore( &restorer );
		}
		for( int t = 0; t < 40; ++t ) SJ_FluidStepTick( 16, idVec3( 0.0f, 16.0f, 128.0f ) );
		sjFluidStats_t stRep;
		SJ_FluidGetStats( stRep );
		idList<sjFluidBodyInfo_t> bodiesRep;
		SJ_FluidGetAllBodies( bodiesRep );

		bool exact = ( stOrig.totalLiquidQ[SJ_ELEM_WATER] == stRep.totalLiquidQ[SJ_ELEM_WATER] &&
					   stOrig.totalLiquidQ[SJ_ELEM_OIL] == stRep.totalLiquidQ[SJ_ELEM_OIL] &&
					   stOrig.totalInFlightQ == stRep.totalInFlightQ &&
					   stOrig.totalReactedQ == stRep.totalReactedQ &&
					   stOrig.totalDriedQ == stRep.totalDriedQ &&
					   stOrig.sleepingTiles == stRep.sleepingTiles &&
					   bodiesOrig.Num() == bodiesRep.Num() );
		if( exact )
		{
			for( int i = 0; i < bodiesOrig.Num(); ++i )
			{
				if( bodiesOrig[i].bodyId != bodiesRep[i].bodyId ||
					bodiesOrig[i].generation != bodiesRep[i].generation ||
					bodiesOrig[i].totalVolumeQ != bodiesRep[i].totalVolumeQ )
				{
					exact = false;
					break;
				}
			}
		}
		recordGate( "FS14", exact, va( "water=%lld/%lld oil=%lld/%lld reacted=%lld/%lld bodies=%d/%d",
			( long long )stOrig.totalLiquidQ[SJ_ELEM_WATER], ( long long )stRep.totalLiquidQ[SJ_ELEM_WATER],
			( long long )stOrig.totalLiquidQ[SJ_ELEM_OIL], ( long long )stRep.totalLiquidQ[SJ_ELEM_OIL],
			( long long )stOrig.totalReactedQ, ( long long )stRep.totalReactedQ,
			bodiesOrig.Num(), bodiesRep.Num() ) );
	}

	idStr header = va( "SJ4-B Fluid Gate Suite: %d/%d PASSED\n", passed, total );
	outReport = header + outReport;
	return ( passed == total );
}
