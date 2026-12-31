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

#ifndef __FLUID_GRID_LOCAL_H__
#define __FLUID_GRID_LOCAL_H__

#include <cmath>
#include "Game_local.h"
#include "FluidGrid.h"

inline constexpr float		SJ_FLUID_GRAVITY_U			= 1066.0f;
inline constexpr float		SJ_FLUID_WEIR_DROP_MIN_U	= 8.0f;
inline constexpr float		SJ_FLUID_PIPE_CONDUCTANCE	= 8.0f;
inline constexpr float		SJ_FLUID_CALM_GRADIENT_U	= 0.04f;
inline constexpr int		SJ_FLUID_CALM_TICKS_TO_SLEEP = 8;
inline constexpr int		SJ_FLUID_MAX_STREAMS		= 512;
inline constexpr uint32_t	SJ_FLUID_SAVE_MAGIC			= 0x4C464A53u; // 'SJFL'
inline constexpr int		SJ_FLUID_SAVE_VERSION		= 1;

extern sjFluidSimState_t		g_fgLiveSim;
extern sjFluidSimState_t*		g_fgActiveSim;
extern std::atomic<bool>		g_fgLiveHasActiveOrWetState;
extern std::atomic<bool>		g_fgLiveHasWetState;
extern std::atomic<bool>		g_fgLiveHasSmoke;
extern std::atomic<uint32_t>	g_fgLiveVisualChangeStamp;
extern std::atomic<uint32_t>	g_fgLiveSimChangeStamp;
extern std::atomic<uint64_t>	g_fgLiveSnapshotPublishCount;

// FluidGrid.cpp
void SJ_EnsureTileDamSlices( sjFluidSimState_t* sim );
void SJ_BuildTileHashTable( const idList<sjFluidTile_t*>& tiles, idList<sjFluidSnapTileHashSlot_t>& outSlots, int32_t& outMask );
bool SJ_WakeBoundsTiles( sjFluidSimState_t* sim, const idBounds& b );
bool SJ_PointInsideSynthSolids( const sjFluidSimState_t* sim, float x, float y, float z );
void SJ_SampleSyntheticColumn( const sjFluidSimState_t* sim, int cx, int cy, sjFluidColumn_t& outCol );
void SJ_SampleWorldCMColumn( sjFluidColumn_t& outCol, int cx, int cy, float hintZ, bool hasHint );
void SJ_ResetSimState( sjFluidSimState_t* sim );

// FluidGrid_step.cpp (default arguments live ONLY on these declarations per FP1-7)
bool SJ_TraceStaticHorizontalHit( const sjFluidSimState_t* sim, float srcX, float srcY, float dstX, float dstY, float z, idClipModel* const* staticCMs, int numStaticCMs );
bool SJ_EvaluateFaceObstruction(
	const sjFluidSimState_t* sim, int cx, int cy, int nx, int ny,
	float wettedBottomZ, float wettedTopZ, float& outSillTopZ,
	sjFluidSpan_t* srcSpan = NULL, sjFluidSpan_t* dstSpan = NULL,
	int dir = -1, const sjFluidTile_t* srcTile = NULL, bool updateFaceBlockCache = false );
int64_t SJ_DepositLiquidWithCap(
	sjFluidSimState_t* sim, int startCx, int startCy, int startSpanIdx,
	sjFluidElement_t elem, int64_t amountQ, uint32_t bodyId, uint32_t bodyGen,
	const idVec2& velXY, bool blendVelByWeight,
	int upstreamCx = 0, int upstreamCy = 0, int upstreamSpanIdx = -1, uint8_t bloodDist = 0 );

// FluidGrid_bodies.cpp (default argument lives ONLY here per FP1-7)
void SJ_ReconcileConnectedBodies( sjFluidSimState_t* sim );
void SJ_RefreshBodyVolumesOnly( sjFluidSimState_t* sim );
void SJ_UpdateSolidOccupancy( sjFluidSimState_t* sim, bool allowWakeAndMomentum, float dtSec, bool postFluxRefresh = false );

// FluidGrid_snapshot.cpp
void SJ_UpdateSimStats( sjFluidSimState_t* sim );
void SJ_PublishSnapshot( sjFluidSimState_t* sim );

static ID_INLINE void SJ_BumpVisualStamp( sjFluidSimState_t* sim )
{
	if( sim != NULL )
	{
		sim->visualChangeStamp++;
		if( sim == &g_fgLiveSim )
		{
			g_fgLiveVisualChangeStamp.store( sim->visualChangeStamp, std::memory_order_release );
		}
	}
}

static ID_INLINE void SJ_BumpSimChangeStamp( sjFluidSimState_t* sim )
{
	if( sim != NULL )
	{
		sim->simChangeStamp++;
		if( sim == &g_fgLiveSim )
		{
			g_fgLiveSimChangeStamp.store( sim->simChangeStamp, std::memory_order_release );
		}
	}
}

static ID_INLINE void SJ_InvalidateDamSpatialIndex( sjFluidSimState_t* sim )
{
	if( sim != NULL )
	{
		sim->damSpatialStamp++;
		if( sim->damSpatialStamp == 0u )
		{
			sim->damSpatialStamp = 1u;
		}
	}
}

static ID_INLINE void SJ_AddTileSteppedBounds( sjFluidSimState_t* sim, const sjFluidTile_t* tile )
{
	if( sim == NULL || tile == NULL )
	{
		return;
	}
	const float tileDimU = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float minX = float( tile->tileX ) * tileDimU - SJ_FLUID_CELL_SIZE;
	const float minY = float( tile->tileY ) * tileDimU - SJ_FLUID_CELL_SIZE;
	sim->pendingSteppedBounds.AddPoint( idVec3( minX, minY, -16384.0f ) );
	sim->pendingSteppedBounds.AddPoint( idVec3( minX + tileDimU + 2.0f * SJ_FLUID_CELL_SIZE, minY + tileDimU + 2.0f * SJ_FLUID_CELL_SIZE, 16384.0f ) );
}

static ID_INLINE void SJ_AddCellSteppedBounds( sjFluidSimState_t* sim, int cx, int cy, float minZ, float maxZ )
{
	if( sim == NULL )
	{
		return;
	}
	const float minX = float( cx - 1 ) * SJ_FLUID_CELL_SIZE;
	const float minY = float( cy - 1 ) * SJ_FLUID_CELL_SIZE;
	sim->pendingSteppedBounds.AddPoint( idVec3( minX, minY, minZ - 16.0f ) );
	sim->pendingSteppedBounds.AddPoint( idVec3( minX + 3.0f * SJ_FLUID_CELL_SIZE, minY + 3.0f * SJ_FLUID_CELL_SIZE, maxZ + 16.0f ) );
}


// ---------------------------------------------------------------------------
// Coordinate & Tile Hash Helpers
// ---------------------------------------------------------------------------
static ID_INLINE int SJ_FloorCell( float coord )
{
	const float clamped = idMath::ClampFloat( -1048576.0f, 1048576.0f, coord );
	return idMath::Ftoi( idMath::Floor( clamped * SJ_FLUID_INV_CELL_SIZE ) );
}

static ID_INLINE int SJ_FloorDiv16( int c )
{
	return ( c >= 0 ) ? ( c >> 4 ) : -int( ( -( int64_t( c ) ) + 15 ) >> 4 );
}

static ID_INLINE void SJ_CellToTileLocal( int cx, int cy, int& outTileX, int& outTileY, int& outColIdx )
{
	outTileX = SJ_FloorDiv16( cx );
	outTileY = SJ_FloorDiv16( cy );
	const int lx = cx - outTileX * SJ_FLUID_TILE_DIM;
	const int ly = cy - outTileY * SJ_FLUID_TILE_DIM;
	outColIdx = ( ly << 4 ) | lx;
}

static ID_INLINE uint32_t SJ_HashTileCoords( int32_t tx, int32_t ty )
{
	uint32_t h = uint32_t( tx ) * 73856093u ^ uint32_t( ty ) * 19349663u;
	h ^= h >> 16;
	h *= 0x85ebca6bu;
	h ^= h >> 13;
	return h;
}

[[maybe_unused]] static int SJ_LookupTileIndexInTable( const idList<sjFluidSnapTileHashSlot_t>& slots, int32_t mask, int32_t tx, int32_t ty )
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

[[maybe_unused]] static sjFluidTile_t* SJ_FindTile( sjFluidSimState_t* sim, int tileX, int tileY )
{
	const int idx = SJ_LookupTileIndexInTable( sim->tileHashSlots, sim->tileHashMask, tileX, tileY );
	return ( idx >= 0 && idx < sim->tiles.Num() ) ? sim->tiles[idx] : NULL;
}

[[maybe_unused]] static sjFluidTile_t* SJ_GetOrCreateTile( sjFluidSimState_t* sim, int tileX, int tileY )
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
	if( sim->dynamicDams.Num() > 0 )
	{
		SJ_InvalidateDamSpatialIndex( sim );
	}
	else
	{
		tile->damSliceStart = 0u;
		tile->damSliceCount = 0u;
		tile->damSpatialStamp = sim->damSpatialStamp;
	}
	return tile;
}

[[maybe_unused]] static void SJ_WakeTileAndNeighbors( sjFluidSimState_t* sim, int tileX, int tileY )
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

[[maybe_unused]] static void SJ_BumpCellAndBorderVisualStamps( sjFluidSimState_t* sim, int cx, int cy )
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
	const int dx = ( lx <= 1 ) ? -1 : ( ( lx >= SJ_FLUID_TILE_DIM - 2 ) ? 1 : 0 );
	const int dy = ( ly <= 1 ) ? -1 : ( ( ly >= SJ_FLUID_TILE_DIM - 2 ) ? 1 : 0 );
	if( dx != 0 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx + dx, ty ) )
		{
			nt->visualStamp++;
		}
	}
	if( dy != 0 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx, ty + dy ) )
		{
			nt->visualStamp++;
		}
	}
	if( dx != 0 && dy != 0 )
	{
		if( sjFluidTile_t* nt = SJ_FindTile( sim, tx + dx, ty + dy ) )
		{
			nt->visualStamp++;
		}
	}
}

[[maybe_unused]] static bool SJ_IsLiveClipReady( const sjFluidSimState_t* sim )
{
	if( sim != NULL && ( sim->useSyntheticGeom || sim->synthSolids.Num() > 0 ) )
	{
		return false;
	}
	return gameLocal.GameState() != GAMESTATE_UNINITIALIZED && gameLocal.entities[ENTITYNUM_WORLD] != NULL;
}

[[maybe_unused]] static int SJ_GatherStaticEntityClipModels( const sjFluidSimState_t* sim, const idBounds& queryBounds, idClipModel** outList, int maxCount )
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

[[maybe_unused]] static void SJ_TraceWorldAndStaticEnts(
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

[[maybe_unused]] static sjFluidColumn_t* SJ_EnsureColumnSampled( sjFluidSimState_t* sim, int cx, int cy, float hintZ, bool hasHint, bool createTile )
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

[[maybe_unused]] static sjFluidColumn_t* SJ_GetExistingPopulatedColumn( sjFluidSimState_t* sim, int cx, int cy )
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

[[maybe_unused]] static int SJ_FindBestSpanForZ( const sjFluidColumn_t* col, float z )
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

[[maybe_unused]] static int SJ_FindMatchingNeighborSpan( const sjFluidColumn_t* dstCol, const sjFluidSpan_t& srcSpan, bool allowDropBelow )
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
[[maybe_unused]] static idBounds SJ_MakeFaceBounds( int cx, int cy, int nx, int ny, float zBot, float zTop )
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

[[maybe_unused]] static sjFluidReactionSpan_t SJ_MakeReactionSpan( sjFluidSpan_t& sp, int cx, int cy )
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

[[maybe_unused]] static void SJ_EnsureBodiesAndStatsCurrent( sjFluidSimState_t* sim )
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

static ID_INLINE void SJ_EnsureSnapshotPublishedForSingleThreadQuery( sjFluidSimState_t* sim )
{
	if( sim != NULL && sim->useSyntheticGeom && sim->snapshotDirty )
	{
		SJ_PublishSnapshot( sim );
	}
}

[[maybe_unused]] static bool SJ_ClipSegmentToBounds( const idVec3& start, const idVec3& delta, const idBounds& bounds, float& outTEnter, float& outTExit )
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

[[maybe_unused]] static const sjFluidSnapTile_t* SJ_FindSnapTile( const sjFluidSnapshot_t& snap, int tx, int ty )
{
	const int idx = SJ_LookupTileIndexInTable( snap.hashSlots, snap.hashMask, tx, ty );
	return ( idx >= 0 && idx < snap.tiles.Num() ) ? &snap.tiles[idx] : NULL;
}


#endif /* !__FLUID_GRID_LOCAL_H__ */
