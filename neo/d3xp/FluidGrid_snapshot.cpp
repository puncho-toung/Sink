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
#include <memory>
#include "Game_local.h"
#include "FluidGrid_local.h"
#include "FluidAperture.h"
#include "FluidContainer.h"

// ---------------------------------------------------------------------------
// Stats & Double-Buffered Immutable Snapshot Publisher
// ---------------------------------------------------------------------------
static void SJ_BuildSnapSpan( const sjFluidSpan_t& sp, int simTimeMs, sjFluidSnapSpan_t& dst )
{
	dst = sjFluidSnapSpan_t{};
	dst.floorZ = sp.floorZ;
	dst.ceilingZ = sp.ceilingZ;
	dst.crustTopZ = sp.CrustTopZ();
	dst.surfaceZ = sp.SurfaceZ();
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

	// NB-19: Standing liquid always reports wetness = 1.0 even on >60s sleeping lakes.
	if( sp.TotalLiquidQ() > 0 )
	{
		dst.wetness = 1.0f;
	}
	else if( sp.wetLastTimeMs >= 0 )
	{
		const float ageSec = Max( 0.0f, float( simTimeMs - sp.wetLastTimeMs ) * 0.001f );
		dst.wetness = ( ageSec < SJ_FLUID_WET_DECAY_SEC ) ? idMath::ClampFloat( 0.0f, 1.0f, 1.0f - ageSec / SJ_FLUID_WET_DECAY_SEC ) : 0.0f;
	}
	dst.highWaterZ = sp.highWaterZ;
	dst.faceOpenMask = static_cast<uint8_t>( 0x0Fu & ~( sp.staticFaceBlockedMask | sp.lastBlockedFaceMask ) );

	// Build stratified layer intervals from heaviest (bottom) to lightest (top)
	const sjFluidElement_t* order = SJ_FluidGetDensityOrderBottomToTop();
	float curZ = dst.crustTopZ;
	int64_t domQ = 0;
	int64_t totalLiquidQ = 0;
	double weightedDensitySum = 0.0;
	sjFluidElement_t domElem = SJ_ELEM_NONE;
	sjFluidElement_t topElem = SJ_ELEM_NONE;
	int contentsMask = 0;

	const float rawDepthU = sp.TotalDepthU();
	const float dispLayerScale = ( rawDepthU > 1.0e-5f ) ? ( dst.totalDepth / rawDepthU ) : 1.0f;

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
		const float layerH = float( q ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) * dispLayerScale;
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
	if( topElem != SJ_ELEM_NONE )
	{
		dst.layerTopZ[topElem] = dst.surfaceZ;
	}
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

static void SJ_RefreshTileSummaryAndSnapCache( sjFluidTile_t* t, int simTimeMs, bool needStats, bool needSnap )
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
		t->cachedSmokeBounds.Clear();
		t->cachedAnyLiveActive = false;
		t->cachedHasWetLiquid = false;
		t->cachedHasSmoke = false;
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
			if( sp.wetLastTimeMs >= 0 && sp.TotalLiquidQ() == 0 && ( simTimeMs - sp.wetLastTimeMs ) >= wetDecayMs )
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
				const int64_t spanTotQ = sp.TotalLiquidQ();
				if( spanTotQ > 0 )
				{
					t->cachedHasWetLiquid = true;
				}
				if( sp.gasCeilingU[SJ_GAS_SMOKE] > 0.0f || sp.gasRisingU[SJ_GAS_SMOKE] > 0.0f )
				{
					t->cachedHasSmoke = true;
					t->cachedSmokeBounds.AddPoint( idVec3( minX, minY, sp.floorZ ) );
					t->cachedSmokeBounds.AddPoint( idVec3( minX + SJ_FLUID_CELL_SIZE, minY + SJ_FLUID_CELL_SIZE, sp.ceilingZ ) );
				}
				if( spanTotQ > 0 || sp.burning || sp.HasAnyGas() || sp.spentScorch )
				{
					t->cachedAnyLiveActive = true;
				}
				if( sp.wetLastTimeMs >= 0 && spanTotQ == 0 )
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
	snap.smokeBounds.Clear();
	snap.hasWetLiquid = false;
	snap.hasSmoke = false;

	bool anyLiveActive = ( sim->streams.Num() > 0 );
	bool anyLiquid = ( sim->streams.Num() > 0 );
	bool anySmoke = false;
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
		if( srcTile->cachedHasWetLiquid )
		{
			anyLiquid = true;
		}
		if( srcTile->cachedHasSmoke )
		{
			anySmoke = true;
			if( !srcTile->cachedSmokeBounds.IsCleared() )
			{
				snap.smokeBounds.AddBounds( srcTile->cachedSmokeBounds );
			}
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
	if( !snap.smokeBounds.IsCleared() )
	{
		snap.smokeBounds.ExpandSelf( 1.0f );
	}
	snap.hasWetLiquid = anyLiquid;
	snap.hasSmoke = anySmoke;
	snap.lastSteppedBounds = sim->pendingSteppedBounds;
	sim->pendingSteppedBounds.Clear();

	SJ_BuildTileHashTable( sim->tiles, snap.hashSlots, snap.hashMask );
	sim->publishedSnapshotSlot.store( nextSlot, std::memory_order_release );
	sim->snapshotDirty = false;
	sim->snapshotPublishCount++;

	if( sim == &g_fgLiveSim )
	{
		const bool prevWet = g_fgLiveHasWetState.exchange( anyLiquid, std::memory_order_release );
		g_fgLiveHasActiveOrWetState.store( anyLiveActive, std::memory_order_release );
		g_fgLiveHasSmoke.store( anySmoke, std::memory_order_release );
		g_fgLiveVisualChangeStamp.store( sim->visualChangeStamp, std::memory_order_release );
		g_fgLiveSimChangeStamp.store( sim->simChangeStamp, std::memory_order_release );
		g_fgLiveSnapshotPublishCount.store( sim->snapshotPublishCount, std::memory_order_release );
		if( !prevWet && anyLiquid )
		{
			SJ_ContainerWakeRestingForFluid();
		}
	}
}

static void SJ_ComputeGasDensitiesAtZ( const sjFluidSnapSpan_t& sp, float z, float& outSmoke, float& outSteam, float& outToxic )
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

static void SJ_FillSampleFromSnapSpan( const sjFluidSnapSpan_t& sp, float queryZ, bool isPointQuery, sjFluidSample_t& outSample )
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
								  queryZ >= sp.floorZ - 2.0f;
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

	// FS2-5: Crust has no physical floor collision, so [floorZ, crustTopZ) under active liquid counts as submerged.
	if( sp.totalDepth > 0.0f && queryZ < sp.surfaceZ && queryZ >= sp.floorZ )
	{
		outSample.submersionDepth = sp.surfaceZ - queryZ;
	}

	if( isPointQuery )
	{
		if( sp.totalDepth > 0.0f && queryZ >= sp.floorZ && queryZ <= sp.surfaceZ )
		{
			bool matchedLayer = false;
			if( queryZ >= sp.crustTopZ )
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
						matchedLayer = true;
						break;
					}
				}
			}
			if( !matchedLayer )
			{
				// queryZ in [floorZ, crustTopZ) under active liquid: select lowest active liquid layer
				const sjFluidElement_t* orderBot = SJ_FluidGetDensityOrderBottomToTop();
				for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS; ++oi )
				{
					const sjFluidElement_t elem = orderBot[oi];
					if( sp.layerTopZ[elem] > sp.layerBottomZ[elem] )
					{
						const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( elem );
						outSample.elementAtPoint = elem;
						outSample.effectiveDensity = spec.relDensity;
						outSample.effectiveViscosity = spec.viscosity;
						if( sp.layerBodyId[elem] != 0u )
						{
							outSample.bodyId = sp.layerBodyId[elem];
						}
						break;
					}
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
// Save / Restore Serialization Helpers
// ---------------------------------------------------------------------------
static void SJ_WriteInt64( idSaveGame* savefile, int64_t v )
{
	const uint64_t uv = static_cast<uint64_t>( v );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( uv & 0xFFFFFFFFull ) ) );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( ( uv >> 32 ) & 0xFFFFFFFFull ) ) );
}

static void SJ_ReadInt64( idRestoreGame* savefile, int64_t& v )
{
	int lo = 0, hi = 0;
	savefile->ReadInt( lo );
	savefile->ReadInt( hi );
	const uint64_t uv = static_cast<uint64_t>( static_cast<uint32_t>( lo ) ) |
						( static_cast<uint64_t>( static_cast<uint32_t>( hi ) ) << 32 );
	v = static_cast<int64_t>( uv );
}

static void SJ_WriteUInt32( idSaveGame* savefile, uint32_t v )
{
	savefile->WriteInt( static_cast<int>( v ) );
}

static void SJ_ReadUInt32( idRestoreGame* savefile, uint32_t& v )
{
	int tmp = 0;
	savefile->ReadInt( tmp );
	v = static_cast<uint32_t>( tmp );
}

// ---------------------------------------------------------------------------
// 4. Worker-Thread-Safe Immutable Snapshot Queries (WP-CQ4 g_clipParallel safe)
// ---------------------------------------------------------------------------
int SJ_FluidContentsAtBounds( const idBounds& worldBounds, int contentMask )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || contentMask == 0 || worldBounds.IsCleared() )
	{
		return 0;
	}
	// NP-15: Lock-free relaxed fast reject BEFORE sjScopedSnapReader_t -> 0 atomic RMWs on dry maps!
	if( sim == &g_fgLiveSim && !g_fgLiveHasWetState.load( std::memory_order_relaxed ) )
	{
		return 0;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( !snap.hasWetLiquid || snap.tiles.Num() == 0 || snap.worldBounds.IsCleared() || !worldBounds.IntersectsBounds( snap.worldBounds ) )
	{
		return 0;
	}

	// FS2-3: Clamped inset when bounds > 2u wide so boundary slop doesn't bleed across thin walls.
	const float extX = Max( 0.0f, worldBounds[1].x - worldBounds[0].x );
	const float extY = Max( 0.0f, worldBounds[1].y - worldBounds[0].y );
	const float insetX = ( extX > 2.0f ) ? Min( 1.0f, 0.25f * extX ) : 0.0f;
	const float insetY = ( extY > 2.0f ) ? Min( 1.0f, 0.25f * extY ) : 0.0f;
	const float cMinX = Max( worldBounds[0].x + insetX, snap.worldBounds[0].x );
	const float cMaxX = Min( worldBounds[1].x - insetX, snap.worldBounds[1].x );
	const float cMinY = Max( worldBounds[0].y + insetY, snap.worldBounds[0].y );
	const float cMaxY = Min( worldBounds[1].y - insetY, snap.worldBounds[1].y );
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
					// FS2-5: treat [floorZ, crustTopZ) under active liquid as submerged
					if( topZ >= worldBounds[0].z && sp.floorZ <= worldBounds[1].z && topZ > sp.crustTopZ )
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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

	// FS2-3: Clamped inset (never inverts 4u feet bounds or 0-width queries)
	const float extX = Max( 0.0f, worldBounds[1].x - worldBounds[0].x );
	const float extY = Max( 0.0f, worldBounds[1].y - worldBounds[0].y );
	const float insetX = Min( 1.0f, 0.25f * extX );
	const float insetY = Min( 1.0f, 0.25f * extY );
	const float qMinX = worldBounds[0].x + insetX;
	const float qMaxX = worldBounds[1].x - insetX;
	const float qMinY = worldBounds[0].y + insetY;
	const float qMaxY = worldBounds[1].y - insetY;

	const float cMinX = Max( qMinX, snap.worldBounds[0].x );
	const float cMaxX = Min( qMaxX, snap.worldBounds[1].x );
	const float cMinY = Max( qMinY, snap.worldBounds[0].y );
	const float cMaxY = Min( qMaxY, snap.worldBounds[1].y );
	if( cMinX > cMaxX || cMinY > cMaxY )
	{
		return false;
	}

	const int minCx = SJ_FloorCell( cMinX );
	const int maxCx = SJ_FloorCell( cMaxX );
	const int minCy = SJ_FloorCell( cMinY );
	const int maxCy = SJ_FloorCell( cMaxY );
	const int centerCx = SJ_FloorCell( 0.5f * ( qMinX + qMaxX ) );
	const int centerCy = SJ_FloorCell( 0.5f * ( qMinY + qMaxY ) );

	const float qWidth = Max( 0.0f, qMaxX - qMinX );
	const float qHeight = Max( 0.0f, qMaxY - qMinY );
	const bool isDegenerateArea = ( qWidth <= 1.0e-4f || qHeight <= 1.0e-4f );
	const double totalQueryArea = isDegenerateArea ? 1.0 : ( double( qWidth ) * double( qHeight ) );

	// Barrier-aware BFS reachability mask from center cell across open faces (up to 16x16 query window).
	const int bfsMinCx = Min( minCx, centerCx );
	const int bfsMaxCx = Max( maxCx, centerCx );
	const int bfsMinCy = Min( minCy, centerCy );
	const int bfsMaxCy = Max( maxCy, centerCy );
	const int bfsW = bfsMaxCx - bfsMinCx + 1;
	const int bfsH = bfsMaxCy - bfsMinCy + 1;
	const bool useBfsFilter = ( bfsW > 0 && bfsH > 0 && bfsW <= 16 && bfsH <= 16 && ( bfsW > 1 || bfsH > 1 ) );

	uint8_t cellAllowed[256] = {};
	if( useBfsFilter )
	{
		const sjFluidSnapSpan_t* gridSpan[256] = {};
		int cachedTx = INT32_MIN;
		int cachedTy = INT32_MIN;
		const sjFluidSnapTile_t* cachedTile = NULL;
		for( int cy = bfsMinCy; cy <= bfsMaxCy; ++cy )
		{
			const int ty = SJ_FloorDiv16( cy );
			const int ly = cy - ty * SJ_FLUID_TILE_DIM;
			for( int cx = bfsMinCx; cx <= bfsMaxCx; ++cx )
			{
				const int tx = SJ_FloorDiv16( cx );
				const int lx = cx - tx * SJ_FLUID_TILE_DIM;
				if( tx != cachedTx || ty != cachedTy )
				{
					cachedTx = tx;
					cachedTy = ty;
					cachedTile = SJ_FindSnapTile( snap, tx, ty );
				}
				if( cachedTile == NULL )
				{
					continue;
				}
				const int colIdx = ( ly << 4 ) | lx;
				const uint8_t nSpans = cachedTile->colNumSpans[colIdx];
				const uint32_t sStart = cachedTile->colSpanStart[colIdx];
				const sjFluidSnapSpan_t* picked = NULL;
				bool pickedWet = false;
				for( uint8_t si = 0; si < nSpans; ++si )
				{
					const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
					if( sp.ceilingZ < worldBounds[0].z || sp.floorZ > worldBounds[1].z )
					{
						continue;
					}
					const bool spWet = ( sp.totalDepth > 0.0f && sp.surfaceZ >= worldBounds[0].z && sp.floorZ <= worldBounds[1].z );
					if( picked == NULL || ( spWet && !pickedWet ) || ( spWet == pickedWet && sp.surfaceZ > picked->surfaceZ ) )
					{
						picked = &sp;
						pickedWet = spWet;
					}
				}
				gridSpan[( cy - bfsMinCy ) * bfsW + ( cx - bfsMinCx )] = picked;
			}
		}

		const int startGx = centerCx - bfsMinCx;
		const int startGy = centerCy - bfsMinCy;
		const int startIdx = startGy * bfsW + startGx;
		int queue[256];
		int qHead = 0;
		int qTail = 0;
		cellAllowed[startIdx] = 1u;
		queue[qTail++] = startIdx;

		static const int kDx[4] = { 1, -1, 0, 0 };
		static const int kDy[4] = { 0, 0, 1, -1 };

		while( qHead < qTail )
		{
			const int uIdx = queue[qHead++];
			const int ux = uIdx % bfsW;
			const int uy = uIdx / bfsW;
			const sjFluidSnapSpan_t* uSp = gridSpan[uIdx];
			for( int d = 0; d < 4; ++d )
			{
				const int vx = ux + kDx[d];
				const int vy = uy + kDy[d];
				if( vx < 0 || vx >= bfsW || vy < 0 || vy >= bfsH )
				{
					continue;
				}
				const int vIdx = vy * bfsW + vx;
				if( cellAllowed[vIdx] != 0u )
				{
					continue;
				}
				const sjFluidSnapSpan_t* vSp = gridSpan[vIdx];
				if( uSp != NULL && ( uSp->faceOpenMask & ( 1u << d ) ) == 0u )
				{
					continue;
				}
				if( vSp != NULL && ( vSp->faceOpenMask & ( 1u << ( d ^ 1 ) ) ) == 0u )
				{
					continue;
				}
				if( uSp != NULL && vSp != NULL )
				{
					if( Min( uSp->ceilingZ, vSp->ceilingZ ) <= Max( uSp->floorZ, vSp->floorZ ) + 0.5f )
					{
						continue;
					}
				}
				cellAllowed[vIdx] = 1u;
				queue[qTail++] = vIdx;
			}
		}
	}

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

	double wetArea = 0.0;
	double weightedSurfZ = 0.0;
	double weightedCentX = 0.0;
	double weightedCentY = 0.0;

	int cachedTx = INT32_MIN;
	int cachedTy = INT32_MIN;
	const sjFluidSnapTile_t* cachedTile = NULL;

	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		const int ty = SJ_FloorDiv16( cy );
		const int ly = cy - ty * SJ_FLUID_TILE_DIM;
		const float cellY0 = float( cy ) * SJ_FLUID_CELL_SIZE;
		const float cellY1 = cellY0 + SJ_FLUID_CELL_SIZE;
		const float ovY0 = Max( qMinY, cellY0 );
		const float ovY1 = Min( qMaxY, cellY1 );
		const float ovH = Max( 0.0f, ovY1 - ovY0 );

		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			if( useBfsFilter && cellAllowed[( cy - bfsMinCy ) * bfsW + ( cx - bfsMinCx )] == 0u )
			{
				continue;
			}
			const int tx = SJ_FloorDiv16( cx );
			const int lx = cx - tx * SJ_FLUID_TILE_DIM;
			if( tx != cachedTx || ty != cachedTy )
			{
				cachedTx = tx;
				cachedTy = ty;
				cachedTile = SJ_FindSnapTile( snap, tx, ty );
			}
			if( cachedTile == NULL )
			{
				continue;
			}
			const int colIdx = ( ly << 4 ) | lx;
			const uint8_t nSpans = cachedTile->colNumSpans[colIdx];
			const uint32_t sStart = cachedTile->colSpanStart[colIdx];

			bool colHasWet = false;
			float colBestSurfZ = -1e30f;

			for( uint8_t si = 0; si < nSpans; ++si )
			{
				const sjFluidSnapSpan_t& sp = snap.spans[int( sStart + si )];
				if( sp.ceilingZ < worldBounds[0].z || sp.floorZ > worldBounds[1].z )
				{
					continue;
				}
				const float surfMaxZ = Max( sp.surfaceZ, sp.crustTopZ );
				if( sp.totalDepth >= SJ_FLUID_DEPTH_WATER_MIN && sp.surfaceZ >= worldBounds[0].z && sp.floorZ <= worldBounds[1].z )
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
					sp.totalDepth > 0.0f && worldBounds[0].z <= sp.surfaceZ + 2.0f && worldBounds[1].z >= sp.floorZ - 2.0f )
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

				const bool isWetOverlap = ( sp.totalDepth > 0.0f && sp.surfaceZ >= worldBounds[0].z && sp.floorZ <= worldBounds[1].z );
				if( isWetOverlap )
				{
					if( !colHasWet || sp.surfaceZ > colBestSurfZ )
					{
						colHasWet = true;
						colBestSurfZ = sp.surfaceZ;
					}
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

			if( colHasWet )
			{
				const float cellX0 = float( cx ) * SJ_FLUID_CELL_SIZE;
				const float cellX1 = cellX0 + SJ_FLUID_CELL_SIZE;
				const float ovX0 = Max( qMinX, cellX0 );
				const float ovX1 = Min( qMaxX, cellX1 );
				const float ovW = Max( 0.0f, ovX1 - ovX0 );
				const double cellArea = isDegenerateArea ? 1.0 : ( double( ovW ) * double( ovH ) );
				if( cellArea > 0.0 )
				{
					const float centX = isDegenerateArea ? ( 0.5f * ( qMinX + qMaxX ) ) : ( 0.5f * ( ovX0 + ovX1 ) );
					const float centY = isDegenerateArea ? ( 0.5f * ( qMinY + qMaxY ) ) : ( 0.5f * ( ovY0 + ovY1 ) );
					wetArea += cellArea;
					weightedSurfZ += cellArea * double( colBestSurfZ );
					weightedCentX += cellArea * double( centX );
					weightedCentY += cellArea * double( centY );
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

	if( foundWet && wetArea > 1.0e-6 )
	{
		const float avgSurfZ = float( weightedSurfZ / wetArea );
		outSample.surfaceZ = avgSurfZ;
		outSample.totalLiquidDepth = Max( 0.0f, avgSurfZ - outSample.crustTopZ );
		outSample.submersionDepth = ( worldBounds[0].z < avgSurfZ && worldBounds[0].z >= outSample.floorZ ) ? ( avgSurfZ - worldBounds[0].z ) : 0.0f;
		outSample.wetFraction = idMath::ClampFloat( 0.0f, 1.0f, float( wetArea / Max( 1.0e-4, totalQueryArea ) ) );
		outSample.wetCentroidXY.Set( float( weightedCentX / wetArea ), float( weightedCentY / wetArea ) );
		outSample.hasWetCentroid = true;
	}
	else
	{
		outSample.wetFraction = 0.0f;
		outSample.wetCentroidXY = vec2_zero;
		outSample.hasWetCentroid = false;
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

	sjFluidSimState_t* sim = g_fgActiveSim;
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
	int cachedTx = INT32_MIN;
	int cachedTy = INT32_MIN;
	const sjFluidSnapTile_t* cachedTile = NULL;

	for( int iter = 0; iter < maxIters && tCur < tExit; ++iter )
	{
		const float tNext = Min( tExit, Min( tMaxX, tMaxY ) );
		if( tNext > tCur )
		{
			int tx, ty, colIdx;
			SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
			if( tx != cachedTx || ty != cachedTy )
			{
				cachedTx = tx;
				cachedTy = ty;
				cachedTile = SJ_FindSnapTile( snap, tx, ty );
			}
			const sjFluidSnapTile_t* tile = cachedTile;
			if( tile != NULL )
			{
				const uint8_t nSpans = tile->colNumSpans[colIdx];
				const uint32_t sStart = tile->colSpanStart[colIdx];
				// NB-28a: Iterate spans top-to-bottom when ray travels downward (delta.z < 0).
				const int spanStart = ( delta.z < 0.0f ) ? ( int( nSpans ) - 1 ) : 0;
				const int spanEnd = ( delta.z < 0.0f ) ? -1 : int( nSpans );
				const int spanStep = ( delta.z < 0.0f ) ? -1 : 1;
				for( int si = spanStart; si != spanEnd; si += spanStep )
				{
					const sjFluidSnapSpan_t& sp = snap.spans[int( sStart ) + si];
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
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || blockDistUnits <= 0.0f )
	{
		return false;
	}
	// NP-14: Lock-free fast reject when no smoke exists anywhere in the published snapshot.
	if( sim == &g_fgLiveSim && !g_fgLiveHasSmoke.load( std::memory_order_relaxed ) )
	{
		return false;
	}
	SJ_EnsureSnapshotPublishedForSingleThreadQuery( sim );
	sjScopedSnapReader_t reader( sim );
	const sjFluidSnapshot_t& snap = reader.Snap();
	if( !snap.hasSmoke || snap.tiles.Num() == 0 || snap.smokeBounds.IsCleared() )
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
	if( !SJ_ClipSegmentToBounds( start, delta, snap.smokeBounds.Expand( 16.0f ), tEnter, tExit ) || tExit <= tEnter )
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
	int cachedTx = INT32_MIN;
	int cachedTy = INT32_MIN;
	const sjFluidSnapTile_t* cachedTile = NULL;

	for( int iter = 0; iter < maxIters && tCur < tExit; ++iter )
	{
		const float tNext = Min( tExit, Min( tMaxX, tMaxY ) );
		if( tNext > tCur )
		{
			int tx, ty, colIdx;
			SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
			if( tx != cachedTx || ty != cachedTy )
			{
				cachedTx = tx;
				cachedTy = ty;
				cachedTile = SJ_FindSnapTile( snap, tx, ty );
			}
			const sjFluidSnapTile_t* tile = cachedTile;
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


void SJ_FluidExportVisualState( idList<sjFluidVisualTile_t>& outTiles, idList<sjFluidVisualStream_t>& outStreams )
{
	outTiles.SetNum( 0 );
	outStreams.SetNum( 0 );
	const sjFluidSimState_t* sim = g_fgActiveSim;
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
				if( sp.TotalLiquidQ() > 0 )
				{
					vc.wetness = 1.0f;
				}
				else if( sp.wetLastTimeMs >= 0 )
				{
					const float ageSec = Max( 0.0f, float( sim->simTimeMs - sp.wetLastTimeMs ) * 0.001f );
					vc.wetness = ( ageSec < SJ_FLUID_WET_DECAY_SEC ) ? idMath::ClampFloat( 0.0f, 1.0f, 1.0f - ageSec / SJ_FLUID_WET_DECAY_SEC ) : 0.0f;
				}
				vc.highWaterZ = sp.highWaterZ;

				// Export solid-wall perimeter mask (+X, -X, +Y, -Y) so FluidVisuals suppresses submerged
				// vertical back-face skirts against solid basin walls, higher steps, dynamic dams, and
				// closed FluidApertures (zero TIR bands) without mutating simulation static-face caches.
				uint8_t wallMask = static_cast<uint8_t>( sp.staticFaceBlockedMask | sp.lastBlockedFaceMask );
				if( sp.TotalLiquidQ() > 0 )
				{
					static const int kExportDx[4] = { 1, -1, 0, 0 };
					static const int kExportDy[4] = { 0, 0, 1, -1 };
					const int cx = src->tileX * SJ_FLUID_TILE_DIM + int( lx );
					const int cy = src->tileY * SJ_FLUID_TILE_DIM + int( ly );
					const float zBot = sp.CrustTopZ();
					const float zTop = vc.currSurfaceZ;
					const float zSpanLo = Min( zBot + 0.25f, Max( zBot, sp.ceilingZ - 0.25f ) );
					const float zSpanHi = Max( zSpanLo, sp.ceilingZ - 0.25f );

					for( int d = 0; d < 4; ++d )
					{
						const uint8_t bit = static_cast<uint8_t>( 1u << d );
						if( ( wallMask & bit ) != 0u )
						{
							continue;
						}
						if( ( sp.staticFaceSampledMask & bit ) != 0u && sp.staticFaceSillZ[d] >= zTop - 0.1f )
						{
							wallMask |= bit;
							continue;
						}

						const int ncx = cx + kExportDx[d];
						const int ncy = cy + kExportDy[d];

						// 1. Closed FluidApertures (doors, intact breakable glass/masonry dams) and dynamic dams:
						// must be checked even on frame 0 / sleeping reservoirs before stepping.
						if( zTop > zBot + 0.25f )
						{
							const idBounds faceSlab = SJ_MakeFaceBounds( cx, cy, ncx, ncy, zBot + 0.25f, zTop - 0.25f );
							if( faceSlab[0].z < faceSlab[1].z )
							{
								float apSillZ = zBot;
								if( SJ_FluidQueryClosedApertureSill( faceSlab, zBot, zTop, apSillZ ) || apSillZ >= zTop - 0.25f )
								{
									wallMask |= bit;
									continue;
								}
								if( sim->dynamicDams.Num() > 0 && sim->dynamicDamsUnion.IntersectsBounds( faceSlab ) )
								{
									bool damBlocked = false;
									for( int di = 0; di < sim->dynamicDams.Num(); ++di )
									{
										const idBounds& db = sim->dynamicDams[di].worldBounds;
										if( db[1].x >= faceSlab[0].x && db[0].x <= faceSlab[1].x &&
											db[1].y >= faceSlab[0].y && db[0].y <= faceSlab[1].y &&
											db[0].z <= zBot + 2.0f && db[1].z >= zTop - 0.25f )
										{
											damBlocked = true;
											break;
										}
									}
									if( damBlocked )
									{
										wallMask |= bit;
										continue;
									}
								}
							}
						}

						// 2. Sampled neighbor column check (solid rock, unmatched span, or dry higher-floor basin step).
						int ntx = 0, nty = 0, ncolIdx = 0;
						SJ_CellToTileLocal( ncx, ncy, ntx, nty, ncolIdx );
						const sjFluidTile_t* ntile = SJ_FindTile( const_cast<sjFluidSimState_t*>( sim ), ntx, nty );
						if( ntile != NULL && ntile->cols[ncolIdx].geometrySampled )
						{
							const sjFluidColumn_t& ncol = ntile->cols[ncolIdx];
							if( ncol.numSpans == 0 )
							{
								wallMask |= bit;
								continue;
							}
							const int nsi = SJ_FindMatchingNeighborSpan( &ncol, sp, true );
							if( nsi < 0 )
							{
								wallMask |= bit;
								continue;
							}
							const sjFluidSpan_t& nsp = ncol.spans[nsi];
							if( nsp.TotalLiquidQ() > 0 )
							{
								if( ( sp.staticFaceSampledMask & bit ) != 0u )
								{
									continue;
								}
							}
							else if( nsp.floorZ >= zTop - 0.1f )
							{
								wallMask |= bit;
								continue;
							}
						}

						// 3. Read-only static wall/step trace for unsampled faces (requires solid at both mid-depth
						// and near-surface so submerged overtopped curbs, open drop-off weirs, and flat shorelines stay open).
						if( ( sp.staticFaceSampledMask & bit ) == 0u )
						{
							const float srcX = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
							const float srcY = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
							const float dstX = ( float( ncx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
							const float dstY = ( float( ncy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
							const float zMid = idMath::ClampFloat( zSpanLo, zSpanHi, 0.5f * ( zBot + zTop ) );
							const float zNearTop = idMath::ClampFloat( zMid, zSpanHi, zTop - 0.35f );
							idClipModel* staticCMs[16];
							int numStaticCMs = 0;
							if( SJ_IsLiveClipReady( sim ) )
							{
								idBounds traceB;
								traceB.Clear();
								traceB.AddPoint( idVec3( srcX, srcY, zMid - 1.0f ) );
								traceB.AddPoint( idVec3( dstX, dstY, zNearTop + 1.0f ) );
								traceB.ExpandSelf( 1.0f );
								numStaticCMs = SJ_GatherStaticEntityClipModels( sim, traceB, staticCMs, 16 );
							}
							const bool hitMid = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zMid, staticCMs, numStaticCMs );
							if( hitMid )
							{
								const bool hitTop = ( zNearTop > zMid + 0.25f )
									? SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zNearTop, staticCMs, numStaticCMs )
									: true;
								if( hitTop )
								{
									wallMask |= bit;
								}
							}
						}
					}
				}
				vc.solidWallMask = wallMask;

				const sjFluidElement_t* orderTop = SJ_FluidGetDensityOrderTopToBottom();
				for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS; ++oi )
				{
					if( sp.liquidQ[orderTop[oi]] > 0 )
					{
						vc.topElement = orderTop[oi];
						break;
					}
				}
				if( sp.liquidQ[SJ_ELEM_LAVA] > 0 )
				{
					vc.hasLavaLayer = true;
					vc.lavaBottomZ = sp.floorZ;
					if( vc.topElement == SJ_ELEM_LAVA )
					{
						vc.lavaTopZ = vc.currSurfaceZ;
						vc.prevLavaTopZ = vc.prevSurfaceZ;
					}
					else
					{
						const float surfHi = Max( sp.floorZ, vc.currSurfaceZ );
						const float rawDepthU = sp.TotalDepthU();
						const float dispLayerScale = ( rawDepthU > 1.0e-5f ) ? ( vc.liquidDepth / rawDepthU ) : 1.0f;
						const float lavaLayerH = float( sp.liquidQ[SJ_ELEM_LAVA] ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) * dispLayerScale;
						vc.lavaTopZ = idMath::ClampFloat( sp.floorZ, surfHi, sp.CrustTopZ() + lavaLayerH );

						const int64_t totalLiquidQ = sp.TotalLiquidQ();
						const float lavaFrac = ( totalLiquidQ > 0 ) ? float( double( sp.liquidQ[SJ_ELEM_LAVA] ) / double( totalLiquidQ ) ) : 1.0f;
						const float prevHi = Max( sp.floorZ, vc.prevSurfaceZ );
						vc.prevLavaTopZ = idMath::ClampFloat( sp.floorZ, prevHi, vc.lavaTopZ + ( vc.prevSurfaceZ - vc.currSurfaceZ ) * lavaFrac );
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
	const sjFluidSimState_t* sim = g_fgActiveSim;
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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
				sp.lastBlockedFaceMask = 0u;
				for( int d = 0; d < 4; ++d )
				{
					sp.staticFaceSillZ[d] = -1e30f;
				}
				sp.solidDisplacedQ = 0;
				sp.solidSurfaceDisplacedQ = 0;
				sp.prevSolidDisplacedQ = 0;
				sp.surfaceOpenFrac = 1.0f;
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

	SJ_InvalidateDamSpatialIndex( sim );
	// Defer live world displacer gathering until gameLocal.GameState() == GAMESTATE_ACTIVE (after
	// RestoreObjects() links all entities/ragdolls/func_static clipModels), and preserve the exact
	// restored sim->bodies & sim->bodiesDirty table so 0-tick save1 -> restore1 -> save2 is byte-exact.
	sim->needsInitialDisplacerSync = !sim->useSyntheticGeom;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		uint8_t elemMask = 0u;
		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			for( int si = 0; si < t->cols[c].numSpans; ++si )
			{
				sjFluidSpan_t& sp = t->cols[c].spans[si];
				sp.pressureHeadZ = sp.SurfaceZ();
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 )
					{
						elemMask |= static_cast<uint8_t>( 1u << e );
					}
				}
			}
		}
		t->presentElemMask = elemMask;
		SJ_AddTileSteppedBounds( sim, t );
	}
	sim->bodyVolumesDirty = false;
	sim->statsDirty = false;
	SJ_BumpSimChangeStamp( sim );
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
	sjFluidSimState_t* sim = g_fgActiveSim;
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
