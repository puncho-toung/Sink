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
#include "Game_local.h"
#include "FluidGrid_local.h"

sjFluidSimState_t		g_fgLiveSim;
sjFluidSimState_t*		g_fgActiveSim = &g_fgLiveSim;
std::atomic<bool>		g_fgLiveHasActiveOrWetState{ false };
std::atomic<bool>		g_fgLiveHasWetState{ false };
std::atomic<bool>		g_fgLiveHasSmoke{ false };
std::atomic<uint32_t>	g_fgLiveVisualChangeStamp{ 0u };
std::atomic<uint32_t>	g_fgLiveSimChangeStamp{ 0u };
std::atomic<uint64_t>	g_fgLiveSnapshotPublishCount{ 0ull };

void SJ_EnsureTileDamSlices( sjFluidSimState_t* sim )
{
	if( sim == NULL )
	{
		return;
	}
	if( sim->dynamicDams.Num() == 0 )
	{
		if( sim->builtDamSpatialStamp != sim->damSpatialStamp )
		{
			sim->tileDamIndices.SetNum( 0 );
			for( int ti = 0; ti < sim->tiles.Num(); ++ti )
			{
				sjFluidTile_t* t = sim->tiles[ti];
				t->damSliceStart = 0u;
				t->damSliceCount = 0u;
				t->damSpatialStamp = sim->damSpatialStamp;
			}
			sim->builtDamSpatialStamp = sim->damSpatialStamp;
		}
		return;
	}
	if( sim->builtDamSpatialStamp == sim->damSpatialStamp )
	{
		return;
	}

	sim->tileDamIndices.SetNum( 0 );
	const float tileDimU = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const int numDams = sim->dynamicDams.Num();
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		const float minX = float( t->tileX ) * tileDimU - SJ_FLUID_CELL_SIZE;
		const float maxX = float( t->tileX + 1 ) * tileDimU + SJ_FLUID_CELL_SIZE;
		const float minY = float( t->tileY ) * tileDimU - SJ_FLUID_CELL_SIZE;
		const float maxY = float( t->tileY + 1 ) * tileDimU + SJ_FLUID_CELL_SIZE;

		t->damSliceStart = uint32_t( sim->tileDamIndices.Num() );
		if( maxX >= sim->dynamicDamsUnion[0].x && minX <= sim->dynamicDamsUnion[1].x &&
			maxY >= sim->dynamicDamsUnion[0].y && minY <= sim->dynamicDamsUnion[1].y )
		{
			for( int i = 0; i < numDams; ++i )
			{
				const idBounds& db = sim->dynamicDams[i].worldBounds;
				if( db[1].x >= minX && db[0].x <= maxX && db[1].y >= minY && db[0].y <= maxY )
				{
					sim->tileDamIndices.Append( i );
				}
			}
		}
		t->damSliceCount = uint32_t( sim->tileDamIndices.Num() ) - t->damSliceStart;
		t->damSpatialStamp = sim->damSpatialStamp;
	}
	sim->builtDamSpatialStamp = sim->damSpatialStamp;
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


bool SJ_WakeBoundsTiles( sjFluidSimState_t* sim, const idBounds& b )
{
	if( b.IsCleared() )
	{
		return false;
	}
	const int minCx = SJ_FloorCell( b[0].x - SJ_FLUID_CELL_SIZE );
	const int maxCx = SJ_FloorCell( b[1].x + SJ_FLUID_CELL_SIZE );
	const int minCy = SJ_FloorCell( b[0].y - SJ_FLUID_CELL_SIZE );
	const int maxCy = SJ_FloorCell( b[1].y + SJ_FLUID_CELL_SIZE );
	const int minTx = SJ_FloorDiv16( minCx );
	const int maxTx = SJ_FloorDiv16( maxCx );
	const int minTy = SJ_FloorDiv16( minCy );
	const int maxTy = SJ_FloorDiv16( maxCy );
	bool wokeAny = false;
	for( int ty = minTy; ty <= maxTy; ++ty )
	{
		for( int tx = minTx; tx <= maxTx; ++tx )
		{
			sjFluidTile_t* t = SJ_FindTile( sim, tx, ty );
			if( t != NULL )
			{
				t->sleeping = false;
				t->calmTicks = 0;
				t->cachedSnapValid = false;
				for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
				{
					sjFluidColumn_t& col = t->cols[c];
					for( int si = 0; si < col.numSpans; ++si )
					{
						col.spans[si].lastBlockedFaceMask = 0u;
					}
				}
				SJ_AddTileSteppedBounds( sim, t );
				wokeAny = true;
			}
		}
	}
	return wokeAny;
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

static void SJ_AddSpanIntervalUnique( sjFluidColumn_t& col, float floorZ, float ceilingZ, uint8_t surfaceFuelKind = 0u )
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

static int SJ_ContentsWorldAndStaticEnts(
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

static sjFluidColumn_t* SJ_GetExistingColumnSampled( sjFluidSimState_t* sim, int cx, int cy )
{
	return SJ_EnsureColumnSampled( sim, cx, cy, 0.0f, false, false );
}

// ---------------------------------------------------------------------------
// Seed Brush Helpers & Internal Reset
// ---------------------------------------------------------------------------
static bool SJ_PointInsideSeedBrush( const sjFluidSeedBrush_t& brush, const idVec3& pt )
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
	sim->tileDamIndices.Clear();
	sim->damSpatialStamp = 1u;
	sim->builtDamSpatialStamp = 0u;
	sim->displacers.Clear();
	sim->hasExplicitDisplacers = false;
	sim->needsInitialDisplacerSync = false;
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
	sim->simChangeStamp = 0u;
	sim->snapshotPublishCount = 0ull;
	sim->pendingSteppedBounds.Clear();
	sim->initialized = false;
	sim->scratchActiveList.clear();
	sim->scratchFluxList.clear();
	sim->scratchGasList.clear();
	sim->scratchTileDirty.clear();
	sim->scratchTileMaxGrad.clear();
	sim->scratchInflowSpans.clear();
	sim->scratchConfinedSpans.clear();
	sim->scratchOccupiedSpans.clear();
	sim->scratchPrevOccupiedSpans.clear();
	sim->scratchOccupiedPhysDispU.clear();
	sim->scratchDisplacerHits.clear();
	for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
	{
		sim->scratchElemNodes[e].clear();
	}
	sim->scratchBodyHashSlots.clear();
	sim->scratchBfsQueue.clear();
	for( uint32_t s = 0; s < sjFluidSimState_t::NUM_SNAPSHOT_SLOTS; ++s )
	{
		sim->snapshots[s].tiles.Clear();
		sim->snapshots[s].spans.Clear();
		sim->snapshots[s].hashSlots.Clear();
		sim->snapshots[s].hashMask = 0;
		sim->snapshots[s].hasWetLiquid = false;
		sim->snapshots[s].hasSmoke = false;
		sim->snapshots[s].worldBounds.Clear();
		sim->snapshots[s].smokeBounds.Clear();
		sim->snapshots[s].lastSteppedBounds.Clear();
		sim->snapshotReaders[s].store( 0u, std::memory_order_release );
	}
	sim->writeSnapshotCursor = 0u;
	sim->publishedSnapshotSlot.store( 0u, std::memory_order_release );
	if( sim == &g_fgLiveSim )
	{
		g_fgLiveHasActiveOrWetState.store( false, std::memory_order_release );
		g_fgLiveHasWetState.store( false, std::memory_order_release );
		g_fgLiveHasSmoke.store( false, std::memory_order_release );
		g_fgLiveVisualChangeStamp.store( 0u, std::memory_order_release );
		g_fgLiveSimChangeStamp.store( 0u, std::memory_order_release );
		g_fgLiveSnapshotPublishCount.store( 0ull, std::memory_order_release );
	}
}

// ---------------------------------------------------------------------------
// 1. Map Lifecycle
// ---------------------------------------------------------------------------
void SJ_FluidInitMap( const idVec3& activeCenter )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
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
		for( int ti = 0; ti < sim->tiles.Num(); ++ti )
		{
			SJ_AddTileSteppedBounds( sim, sim->tiles[ti] );
		}
	}
	SJ_BumpSimChangeStamp( sim );
	SJ_BumpVisualStamp( sim );
	SJ_UpdateSimStats( sim );
	SJ_PublishSnapshot( sim );
}

void SJ_FluidShutdownMap()
{
	SJ_ResetSimState( g_fgActiveSim );
	SJ_FluidResetDeclsCache();
}

bool SJ_FluidHasAnyActiveOrWetState()
{
	const sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveHasActiveOrWetState.load( std::memory_order_acquire );
	}
	if( sim == NULL || !sim->initialized )
	{
		return false;
	}
	SJ_EnsureBodiesAndStatsCurrent( const_cast<sjFluidSimState_t*>( sim ) );
	const sjFluidStats_t& st = sim->stats;
	return ( st.wetCells > 0 || st.burningCells > 0 || st.gasCells > 0 || st.spentScorchCells > 0 || st.activeStreams > 0 );
}

bool SJ_FluidHasAnyWetState()
{
	const sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveHasWetState.load( std::memory_order_relaxed );
	}
	if( sim == NULL || !sim->initialized )
	{
		return false;
	}
	SJ_EnsureBodiesAndStatsCurrent( const_cast<sjFluidSimState_t*>( sim ) );
	return ( sim->stats.wetCells > 0 || sim->stats.activeStreams > 0 );
}

bool SJ_FluidHasAnySmoke()
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveHasSmoke.load( std::memory_order_relaxed );
	}
	if( sim == NULL || !sim->initialized )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	return reader.Snap().hasSmoke;
}

uint32_t SJ_FluidGetSimChangeStamp()
{
	const sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveSimChangeStamp.load( std::memory_order_acquire );
	}
	return ( sim != NULL ) ? sim->simChangeStamp : 0u;
}

uint64_t SJ_FluidGetSnapshotPublishCount()
{
	const sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveSnapshotPublishCount.load( std::memory_order_acquire );
	}
	return ( sim != NULL ) ? sim->snapshotPublishCount : 0ull;
}

bool SJ_FluidGetLastSteppedBounds( idBounds& outBounds )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL )
	{
		outBounds.Clear();
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( snap.lastSteppedBounds.IsCleared() )
	{
		outBounds.Clear();
		return false;
	}
	outBounds = snap.lastSteppedBounds;
	return true;
}

bool SJ_FluidHasWetCellNearBounds( const idBounds& worldBounds )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || worldBounds.IsCleared() )
	{
		return false;
	}
	if( sim == &g_fgLiveSim && !g_fgLiveHasWetState.load( std::memory_order_relaxed ) )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( !snap.hasWetLiquid || snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() || !worldBounds.IntersectsBounds( snap.worldBounds ) )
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
			if( tile != NULL )
			{
				const int countX = tileMaxCx - cx + 1;
				for( int i = 0; i < countX; ++i )
				{
					const int colIdx = ( ly << 4 ) | ( lx + i );
					const uint8_t nSpans = tile->colNumSpans[colIdx];
					const uint32_t sStart = tile->colSpanStart[colIdx];
					for( uint8_t si = 0; si < nSpans; ++si )
					{
						const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
						if( sp.totalDepth > 0.0f && sp.surfaceZ >= worldBounds[0].z && sp.floorZ <= worldBounds[1].z )
						{
							return true;
						}
					}
				}
			}
			cx = tileMaxCx + 1;
		}
	}
	return false;
}

void SJ_FluidRebindRestoredDamSerials( const sjFluidDamBox_t* dams, int count )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || dams == NULL || count <= 0 || sim->dynamicDams.Num() == 0 )
	{
		return;
	}
	idList<uint8_t> used;
	used.SetNum( count );
	for( int j = 0; j < count; ++j )
	{
		used[j] = 0u;
	}
	for( int i = 0; i < sim->dynamicDams.Num(); ++i )
	{
		for( int j = 0; j < count; ++j )
		{
			if( used[j] == 0u && sim->dynamicDams[i].worldBounds.Compare( dams[j].worldBounds, 0.05f ) )
			{
				sim->dynamicDams[i].serial = dams[j].serial;
				used[j] = 1u;
				break;
			}
		}
	}
}

void SJ_FluidInvalidateStaticGeometry( const idBounds& worldBounds )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || !sim->initialized || sim->useSyntheticGeom || sim->tiles.Num() == 0 || worldBounds.IsCleared() )
	{
		return;
	}

	const idBounds faceBounds = worldBounds.Expand( 16.0f );
	const idBounds colBounds = worldBounds.Expand( 4.0f );
	const int minTx = SJ_FloorDiv16( SJ_FloorCell( faceBounds[0].x ) );
	const int maxTx = SJ_FloorDiv16( SJ_FloorCell( faceBounds[1].x ) );
	const int minTy = SJ_FloorDiv16( SJ_FloorCell( faceBounds[0].y ) );
	const int maxTy = SJ_FloorDiv16( SJ_FloorCell( faceBounds[1].y ) );

	const int faceMinCx = SJ_FloorCell( faceBounds[0].x );
	const int faceMaxCx = SJ_FloorCell( faceBounds[1].x );
	const int faceMinCy = SJ_FloorCell( faceBounds[0].y );
	const int faceMaxCy = SJ_FloorCell( faceBounds[1].y );

	struct remapOverflow_t
	{
		int					cx;
		int					cy;
		int					spanIdx;
		float				refZ;
		sjFluidElement_t	elem;
		int64_t				amountQ;
		uint32_t			bodyId;
		uint32_t			bodyGen;
		uint8_t				bloodDist;
		idVec2				velXY;
	};
	idList<remapOverflow_t> overflows;

	bool anyTouched = false;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* tile = sim->tiles[ti];
		if( tile->tileX < minTx || tile->tileX > maxTx || tile->tileY < minTy || tile->tileY > maxTy )
		{
			continue;
		}
		const int tileBaseCx = tile->tileX * SJ_FLUID_TILE_DIM;
		const int tileBaseCy = tile->tileY * SJ_FLUID_TILE_DIM;
		const int lx0 = Max( 0, faceMinCx - tileBaseCx );
		const int lx1 = Min( SJ_FLUID_TILE_DIM - 1, faceMaxCx - tileBaseCx );
		const int ly0 = Max( 0, faceMinCy - tileBaseCy );
		const int ly1 = Min( SJ_FLUID_TILE_DIM - 1, faceMaxCy - tileBaseCy );
		if( lx0 > lx1 || ly0 > ly1 )
		{
			continue;
		}

		bool tileTouched = false;
		for( int ly = ly0; ly <= ly1; ++ly )
		{
			const int cy = tileBaseCy + ly;
			const float cellY0 = float( cy ) * SJ_FLUID_CELL_SIZE;
			const float cellY1 = cellY0 + SJ_FLUID_CELL_SIZE;
			for( int lx = lx0; lx <= lx1; ++lx )
			{
				const int cx = tileBaseCx + lx;
				const float cellX0 = float( cx ) * SJ_FLUID_CELL_SIZE;
				const float cellX1 = cellX0 + SJ_FLUID_CELL_SIZE;
				sjFluidColumn_t& col = tile->cols[( ly << 4 ) | lx];

				for( int si = 0; si < col.numSpans; ++si )
				{
					sjFluidSpan_t& sp = col.spans[si];
					sp.staticFaceSampledMask = 0u;
					sp.staticFaceBlockedMask = 0u;
					sp.staticFaceMidBlockedMask = 0u;
					sp.staticFaceHighBlockedMask = 0u;
					sp.lastBlockedFaceMask = 0u;
					for( int d = 0; d < 4; ++d )
					{
						sp.staticFaceSillZ[d] = -1e30f;
					}
				}
				tileTouched = true;

				const bool inColBounds = ( cellX1 >= colBounds[0].x && cellX0 <= colBounds[1].x &&
										   cellY1 >= colBounds[0].y && cellY0 <= colBounds[1].y );
				if( !inColBounds || !col.geometrySampled )
				{
					continue;
				}

				const sjFluidColumn_t oldCol = col;
				float hintZ = worldBounds.GetCenter().z;
				if( oldCol.numSpans > 0 )
				{
					hintZ = 0.5f * ( oldCol.spans[0].floorZ + oldCol.spans[0].ceilingZ );
					for( int oi = 0; oi < oldCol.numSpans; ++oi )
					{
						if( oldCol.spans[oi].TotalLiquidQ() > 0 )
						{
							hintZ = oldCol.spans[oi].SurfaceZ();
							break;
						}
					}
				}

				SJ_SampleWorldCMColumn( col, cx, cy, hintZ, true );

				for( int oi = 0; oi < oldCol.numSpans; ++oi )
				{
					const sjFluidSpan_t& oldSp = oldCol.spans[oi];
					int bestNew = -1;
					float bestOverlap = 0.5f;
					for( int ni = 0; ni < col.numSpans; ++ni )
					{
						const float ov = Min( oldSp.ceilingZ, col.spans[ni].ceilingZ ) - Max( oldSp.floorZ, col.spans[ni].floorZ );
						if( ov > bestOverlap )
						{
							bestOverlap = ov;
							bestNew = ni;
						}
					}
					if( bestNew < 0 && oldSp.TotalLiquidQ() > 0 )
					{
						bestNew = SJ_FindBestSpanForZ( &col, oldSp.SurfaceZ() );
					}

					if( bestNew >= 0 )
					{
						sjFluidSpan_t& dst = col.spans[bestNew];
						const int64_t oldDstTot = dst.TotalLiquidQ();
						dst.crustHeightQ = Min<int64_t>( 8 * SJ_FLUID_Q_PER_CELL_UNIT, dst.crustHeightQ + oldSp.crustHeightQ );
						dst.burning = dst.burning || oldSp.burning;
						dst.spentScorch = dst.spentScorch || oldSp.spentScorch;
						dst.spentSurfaceFuel = dst.spentSurfaceFuel || oldSp.spentSurfaceFuel;
						dst.surfaceFuelBurnRemainingMs = Max( dst.surfaceFuelBurnRemainingMs, oldSp.surfaceFuelBurnRemainingMs );
						if( oldSp.ignitedTick >= 0 )
						{
							dst.ignitedTick = ( dst.ignitedTick < 0 ) ? oldSp.ignitedTick : Min( dst.ignitedTick, oldSp.ignitedTick );
						}
						dst.scorchExpireMs = Max( dst.scorchExpireMs, oldSp.scorchExpireMs );
						dst.burnSubQ += oldSp.burnSubQ;
						dst.dousePending = dst.dousePending || oldSp.dousePending;
						dst.scaldingSteam = dst.scaldingSteam || oldSp.scaldingSteam;
						dst.scaldDps = Max( dst.scaldDps, oldSp.scaldDps );
						dst.scaldExpireMs = Max( dst.scaldExpireMs, oldSp.scaldExpireMs );
						dst.electricShocked = dst.electricShocked || oldSp.electricShocked;
						dst.shockExpireMs = Max( dst.shockExpireMs, oldSp.shockExpireMs );
						dst.wetLastTimeMs = Max( dst.wetLastTimeMs, oldSp.wetLastTimeMs );
						dst.highWaterZ = Max( dst.highWaterZ, oldSp.highWaterZ );
						dst.drySubQ += oldSp.drySubQ;
						dst.bloodSourceDist = uint8_t( Min( int( dst.bloodSourceDist ), int( oldSp.bloodSourceDist ) ) );
						dst.bloodConvertedTick = Max( dst.bloodConvertedTick, oldSp.bloodConvertedTick );

						const float spanH = Max( 0.0f, dst.ceilingZ - dst.floorZ );
						for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
						{
							dst.gasCeilingU[g] = Min( spanH, dst.gasCeilingU[g] + oldSp.gasCeilingU[g] );
							dst.gasRisingU[g] = Min( spanH, dst.gasRisingU[g] + oldSp.gasRisingU[g] );
							if( oldSp.gasRisingU[g] > 0.0f )
							{
								dst.gasPlumeZ[g] = idMath::ClampFloat( dst.floorZ, dst.ceilingZ, oldSp.gasPlumeZ[g] );
							}
						}
						if( oldDstTot == 0 && oldSp.TotalLiquidQ() > 0 )
						{
							dst.velX = oldSp.velX;
							dst.velY = oldSp.velY;
						}

						const sjFluidElement_t* orderBot = SJ_FluidGetDensityOrderBottomToTop();
						for( int ei = 0; ei < SJ_NUM_LIQUID_ELEMS; ++ei )
						{
							const sjFluidElement_t e = orderBot[ei];
							const int64_t wantQ = oldSp.liquidQ[e];
							if( wantQ <= 0 )
							{
								continue;
							}
							const int64_t acceptQ = Min( wantQ, dst.RemainingCapQ() );
							if( acceptQ > 0 )
							{
								dst.liquidQ[e] += acceptQ;
								if( dst.bodyId[e] == 0u && oldSp.bodyId[e] != 0u )
								{
									dst.bodyId[e] = oldSp.bodyId[e];
									dst.bodyGen[e] = oldSp.bodyGen[e];
								}
							}
							const int64_t remQ = wantQ - acceptQ;
							if( remQ > 0 )
							{
								overflows.Append( { cx, cy, bestNew, oldSp.SurfaceZ(), e, remQ, oldSp.bodyId[e], oldSp.bodyGen[e], oldSp.bloodSourceDist, idVec2( oldSp.velX, oldSp.velY ) } );
							}
						}
						dst.prevSurfaceZ = dst.SurfaceZ();
						dst.pressureHeadZ = dst.SurfaceZ();
					}
					else if( oldSp.TotalLiquidQ() > 0 )
					{
						const sjFluidElement_t* orderBot = SJ_FluidGetDensityOrderBottomToTop();
						for( int ei = 0; ei < SJ_NUM_LIQUID_ELEMS; ++ei )
						{
							const sjFluidElement_t e = orderBot[ei];
							if( oldSp.liquidQ[e] > 0 )
							{
								overflows.Append( { cx, cy, -1, oldSp.SurfaceZ(), e, oldSp.liquidQ[e], oldSp.bodyId[e], oldSp.bodyGen[e], oldSp.bloodSourceDist, idVec2( oldSp.velX, oldSp.velY ) } );
							}
						}
					}
				}
			}
		}

		if( tileTouched )
		{
			SJ_WakeTileAndNeighbors( sim, tile->tileX, tile->tileY );
			tile->visualStamp++;
			for( int ndy = -1; ndy <= 1; ++ndy )
			{
				for( int ndx = -1; ndx <= 1; ++ndx )
				{
					if( ndx == 0 && ndy == 0 )
					{
						continue;
					}
					if( sjFluidTile_t* nt = SJ_FindTile( sim, tile->tileX + ndx, tile->tileY + ndy ) )
					{
						nt->visualStamp++;
					}
				}
			}
			tile->cachedStatsValid = false;
			tile->cachedSnapValid = false;
			tile->cachedTileBodyVolValid = false;
			SJ_AddTileSteppedBounds( sim, tile );
			anyTouched = true;
		}
	}

	static const int kDx[4] = { 1, -1, 0, 0 };
	static const int kDy[4] = { 0, 0, 1, -1 };
	for( int oi = 0; oi < overflows.Num(); ++oi )
	{
		const remapOverflow_t& ov = overflows[oi];
		int64_t remQ = ov.amountQ;
		if( ov.spanIdx >= 0 )
		{
			remQ -= SJ_DepositLiquidWithCap( sim, ov.cx, ov.cy, ov.spanIdx, ov.elem, remQ, ov.bodyId, ov.bodyGen, ov.velXY, true, 0, 0, -1, ov.bloodDist );
		}
		for( int d = 0; d < 4 && remQ > 0; ++d )
		{
			const int ncx = ov.cx + kDx[d];
			const int ncy = ov.cy + kDy[d];
			sjFluidColumn_t* ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, ov.refZ, true, true );
			const int nsi = SJ_FindBestSpanForZ( ncol, ov.refZ );
			if( nsi >= 0 )
			{
				remQ -= SJ_DepositLiquidWithCap( sim, ncx, ncy, nsi, ov.elem, remQ, ov.bodyId, ov.bodyGen, ov.velXY, true, 0, 0, -1, ov.bloodDist );
			}
		}
		if( remQ > 0 )
		{
			sim->stats.totalDrainedQ += remQ;
		}
	}

	if( anyTouched )
	{
		sim->bodiesDirty = true;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}
}

uint32_t SJ_FluidGetVisualChangeStamp()
{
	const sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == &g_fgLiveSim )
	{
		return g_fgLiveVisualChangeStamp.load( std::memory_order_acquire );
	}
	return ( sim != NULL ) ? sim->visualChangeStamp : 0u;
}

bool SJ_FluidGetActiveWorldBounds( idBounds& outBounds )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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
	SJ_BumpSimChangeStamp( sim );
	SJ_BumpVisualStamp( sim );
	return acceptedQ;
}

int64_t SJ_FluidSpawnStream(
	const idVec3& startPos,
	const idVec3& velocity,
	sjFluidElement_t elem,
	int64_t volumeQ )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || volumeQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0;
	}
	if( !std::isfinite( startPos.x ) || !std::isfinite( startPos.y ) || !std::isfinite( startPos.z ) )
	{
		return 0;
	}
	const idVec3 safeVel = ( std::isfinite( velocity.x ) && std::isfinite( velocity.y ) && std::isfinite( velocity.z ) )
		? velocity
		: vec3_origin;

	if( !sim->initialized )
	{
		SJ_FluidInitDecls();
		sim->initialized = true;
	}

	const int startCx = SJ_FloorCell( startPos.x );
	const int startCy = SJ_FloorCell( startPos.y );
	SJ_EnsureColumnSampled( sim, startCx, startCy, startPos.z, true, true );

	constexpr int64_t kStreamPacketTargetQ = 5 * SJ_FLUID_Q_PER_GALLON;
	const int desiredPackets = idMath::ClampInt( 1, 8, int( ( volumeQ + kStreamPacketTargetQ - 1 ) / kStreamPacketTargetQ ) );
	const int availSlots = Max( 0, SJ_FLUID_MAX_STREAMS - sim->streams.Num() );

	int64_t streamedQ = 0;
	int64_t remainingQ = volumeQ;
	if( availSlots > 0 )
	{
		const int packetCount = Min( desiredPackets, availSlots );
		const int64_t baseQ = remainingQ / int64_t( packetCount );
		int64_t extraQ = remainingQ % int64_t( packetCount );

		idVec3 fwd = safeVel;
		const float speed = fwd.Normalize();
		idVec3 right( 1.0f, 0.0f, 0.0f );
		idVec3 up( 0.0f, 1.0f, 0.0f );
		if( speed > 1.0f )
		{
			const idVec3 refUp = ( idMath::Fabs( fwd.z ) < 0.95f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
			right = fwd.Cross( refUp );
			right.Normalize();
			up = right.Cross( fwd );
			up.Normalize();
		}

		for( int p = 0; p < packetCount; ++p )
		{
			const int64_t pktQ = baseQ + ( ( extraQ > 0 ) ? 1 : 0 );
			if( extraQ > 0 )
			{
				--extraQ;
			}
			if( pktQ <= 0 )
			{
				continue;
			}

			idVec3 pktVel = safeVel;
			if( packetCount > 1 )
			{
				const float frac = ( float( p ) / float( packetCount - 1 ) ) - 0.5f;
				const float angle = float( p ) * 2.3999632f;
				if( speed > 1.0f )
				{
					const float speedScale = 1.0f + frac * 0.14f;
					const float radial = ( p == 0 ) ? 0.0f : ( 0.025f * speed );
					pktVel = fwd * ( speed * speedScale ) +
							 right * ( idMath::Cos( angle ) * radial ) +
							 up * ( idMath::Sin( angle ) * radial );
				}
				else if( p > 0 )
				{
					pktVel += idVec3( idMath::Cos( angle ) * 8.0f, idMath::Sin( angle ) * 8.0f, 0.0f );
				}
			}

			sjFluidStream_t ns;
			ns.element = elem;
			ns.volumeQ = pktQ;
			ns.bodyId = 0u;
			ns.bodyGen = 0u;
			ns.startPos = startPos;
			ns.initialVel = pktVel;
			ns.currentPos = startPos;
			ns.vel = pktVel;
			ns.ageSec = 0.0f;
			sim->streams.Append( ns );
			streamedQ += pktQ;
			remainingQ -= pktQ;
		}
	}

	int64_t fallbackQ = 0;
	if( remainingQ > 0 )
	{
		fallbackQ = SJ_FluidInjectVolume( startPos, elem, remainingQ, safeVel );
	}

	if( streamedQ > 0 )
	{
		sim->stats.totalInjectedQ += streamedQ;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
		SJ_UpdateSimStats( sim );
		SJ_PublishSnapshot( sim );
	}
	else if( fallbackQ > 0 )
	{
		SJ_UpdateSimStats( sim );
		SJ_PublishSnapshot( sim );
	}

	return streamedQ + fallbackQ;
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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
					sp.wetLastTimeMs = sim->simTimeMs;
					int tx, ty, colIdx;
					SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
					SJ_WakeTileAndNeighbors( sim, tx, ty );
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
					SJ_AddCellSteppedBounds( sim, cx, cy, sp.floorZ, sp.ceilingZ );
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
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}
	return totalDrained;
}

void SJ_FluidApplyBlastImpulse( const idVec3& center, float radius, float pushSpeed )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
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
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}
}

void SJ_FluidTriggerStimulus( const idVec3& worldPos, float radius, int stimulusFlags )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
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
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}
}

void SJ_FluidSetDynamicDams( const sjFluidDamBox_t* dams, int count )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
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
	SJ_InvalidateDamSpatialIndex( sim );
	if( sim->initialized && sim->tiles.Num() > 0 )
	{
		sim->bodiesDirty = true;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}
}
