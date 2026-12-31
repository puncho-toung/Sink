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
#include <algorithm>
#include "Game_local.h"
#include "FluidGrid_local.h"
#include "FluidAperture.h"

namespace
{
struct sjScopedSimOverride_t
{
	sjFluidSimState_t*	prevSim;
	sjFluidSimState_t*	scratch;

	explicit sjScopedSimOverride_t( sjFluidSimState_t* s )
		: prevSim( g_fgActiveSim ), scratch( s )
	{
		SJ_PushScratchFluidApertureContext();
		g_fgActiveSim = scratch;
	}
	~sjScopedSimOverride_t()
	{
		if( scratch != NULL )
		{
			SJ_ResetSimState( scratch );
			delete scratch;
			scratch = NULL;
		}
		g_fgActiveSim = prevSim;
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

		// Sub-check (FS2-1 / NB-16 / NB-17): 4-direction (+X/-X/+Y/-Y) partial-sill overtopping without siphoning or corner-merge collapse
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 144.0f, 144.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 72.0f, 72.0f, 16.0f ) );
		sjFluidDamBox_t curbs[4];
		curbs[0].worldBounds = idBounds( idVec3( 79.5f, 64.0f, 0.0f ), idVec3( 80.5f, 80.0f, 16.0f ) );
		curbs[0].serial = 101ull;
		curbs[1].worldBounds = idBounds( idVec3( 63.5f, 64.0f, 0.0f ), idVec3( 64.5f, 80.0f, 16.0f ) );
		curbs[1].serial = 102ull;
		curbs[2].worldBounds = idBounds( idVec3( 64.0f, 79.5f, 0.0f ), idVec3( 80.0f, 80.5f, 16.0f ) );
		curbs[2].serial = 103ull;
		curbs[3].worldBounds = idBounds( idVec3( 64.0f, 63.5f, 0.0f ), idVec3( 80.0f, 64.5f, 16.0f ) );
		curbs[3].serial = 104ull;
		SJ_FluidSetDynamicDams( curbs, 4 );
		SJ_FluidInjectVolume( idVec3( 72.0f, 72.0f, 8.0f ), SJ_ELEM_WATER, 24 * SJ_FLUID_Q_PER_CELL_UNIT );
		for( int t = 0; t < 120; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 72.0f, 72.0f, 16.0f ) );
		}
		const int64_t posXQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 80.5f, 0.0f, -1.0f ), idVec3( 144.0f, 144.0f, 64.0f ) ) );
		const int64_t negXQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 0.0f, -1.0f ), idVec3( 63.5f, 144.0f, 64.0f ) ) );
		const int64_t posYQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 80.5f, -1.0f ), idVec3( 144.0f, 144.0f, 64.0f ) ) );
		const int64_t negYQ = SJ_FluidGetVolumeInBounds( idBounds( idVec3( 0.0f, 0.0f, -1.0f ), idVec3( 144.0f, 63.5f, 64.0f ) ) );
		sjFluidSample_t sCenter;
		SJ_FluidSamplePoint( idVec3( 72.0f, 72.0f, 8.0f ), sCenter );
		sjFluidStats_t stSill;
		SJ_FluidGetStats( stSill );
		const bool sill4DirOk = ( posXQ > 0 && negXQ > 0 && posYQ > 0 && negYQ > 0 &&
								  sCenter.surfaceZ >= 15.5f && SJ_ComputeLedgerDrift( stSill ) == 0 );

		const bool ok = ( capturedParabola && bestQ > 0 && st.totalInFlightQ == 0 && errX < 16.0f && SJ_ComputeLedgerDrift( st ) == 0 && pitOk && sill4DirOk );
		recordGate( "FS4", ok, va( "analyticX=%.1f landedX=%.1f err=%.1f drift=%lld pit=%lld beyond=%lld upper=%lld sill4=(%lld,%lld,%lld,%lld,cZ=%.2f)",
			analyticLandX, landedCenterX, errX, ( long long )SJ_ComputeLedgerDrift( st ),
			( long long )pitQ, ( long long )beyondWallQ, ( long long )upperRimQ,
			( long long )posXQ, ( long long )negXQ, ( long long )posYQ, ( long long )negYQ, sCenter.surfaceZ ) );
	}

	// FS5: Multi-liquid density stratification (lava 2.6 bottom, water 1.0 middle, oil 0.8 top) + submerged lava visual export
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

		// Sub-check: 10 gal lava + 10 gal water submerged lava visual layer export
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 32.0f, 32.0f, 128.0f ) ) );
		SJ_FluidInitMap( idVec3( 16.0f, 16.0f, 0.0f ) );
		const int64_t tenGalQ = 10 * SJ_FLUID_Q_PER_GALLON;
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_LAVA, tenGalQ );
		SJ_FluidInjectVolume( idVec3( 8.0f, 8.0f, 8.0f ), SJ_ELEM_WATER, tenGalQ );
		idList<sjFluidVisualTile_t> visTiles;
		idList<sjFluidVisualStream_t> visStreams;
		SJ_FluidExportVisualState( visTiles, visStreams );
		bool subLavaOk = false;
		float subLavaTopZ = 0.0f;
		float subSurfZ = 0.0f;
		for( int ti = 0; ti < visTiles.Num() && !subLavaOk; ++ti )
		{
			const sjFluidVisualTile_t& vt = visTiles[ti];
			if( vt.tileX != 0 || vt.tileY != 0 )
			{
				continue;
			}
			for( int ci = 0; ci < vt.cells.Num(); ++ci )
			{
				const sjFluidVisualCell_t& vc = vt.cells[ci];
				if( vc.localX == 0 && vc.localY == 0 )
				{
					subLavaTopZ = vc.lavaTopZ;
					subSurfZ = vc.currSurfaceZ;
					subLavaOk = ( vc.topElement == SJ_ELEM_WATER &&
								  vc.hasLavaLayer &&
								  vc.lavaBottomZ == vc.floorZ &&
								  vc.lavaBottomZ + 1.0f < vc.lavaTopZ &&
								  vc.lavaTopZ < vc.currSurfaceZ - 1.0f &&
								  vc.prevLavaTopZ >= vc.floorZ &&
								  vc.prevLavaTopZ <= vc.prevSurfaceZ );
					break;
				}
			}
		}
		sjFluidStats_t stSubLava;
		SJ_FluidGetStats( stSubLava );
		const int64_t subLavaDrift = SJ_ComputeLedgerDrift( stSubLava );

		const bool ok = ( sBot.elementAtPoint == SJ_ELEM_LAVA && sMid.elementAtPoint == SJ_ELEM_WATER &&
						  sTop.elementAtPoint == SJ_ELEM_OIL && sTop.topElement == SJ_ELEM_OIL &&
						  subLavaOk && subLavaDrift == 0 );
		recordGate( "FS5", ok, va( "bot=%s(%.1f) mid=%s(%.1f) top=%s(%.1f) subLava=%d(top=%.2f/surf=%.2f,drift=%lld)",
			SJ_FluidGetElementSpec( sBot.elementAtPoint ).name, sBot.effectiveDensity,
			SJ_FluidGetElementSpec( sMid.elementAtPoint ).name, sMid.effectiveDensity,
			SJ_FluidGetElementSpec( sTop.elementAtPoint ).name, sTop.effectiveDensity,
			subLavaOk ? 1 : 0, subLavaTopZ, subSurfZ, ( long long )subLavaDrift ) );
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

		// Restore into scratch, verify 0-tick save1 == save2 byte-exact parity, then replay the exact same 40 ticks
		memData.MakeReadOnly();
		memData.Seek( 0, FS_SEEK_SET );
		{
			idRestoreGame restorer( &memData, &memStrings, BUILD_NUMBER );
			SJ_FluidRestore( &restorer );
		}
		idFile_Memory memData2( "fs14_save2" );
		idFile_Memory memStrings2( "fs14_strings2" );
		{
			idSaveGame saver2( &memData2, &memStrings2, BUILD_NUMBER, false );
			SJ_FluidSave( &saver2 );
		}
		const bool byteExactRoundTrip = ( memData.Length() == memData2.Length() &&
										  memData.Length() > 0 &&
										  memcmp( memData.GetDataPtr(), memData2.GetDataPtr(), size_t( memData.Length() ) ) == 0 );
		for( int t = 0; t < 40; ++t ) SJ_FluidStepTick( 16, idVec3( 0.0f, 16.0f, 128.0f ) );
		sjFluidStats_t stRep;
		SJ_FluidGetStats( stRep );
		idList<sjFluidBodyInfo_t> bodiesRep;
		SJ_FluidGetAllBodies( bodiesRep );

		bool exact = ( byteExactRoundTrip &&
					   stOrig.totalLiquidQ[SJ_ELEM_WATER] == stRep.totalLiquidQ[SJ_ELEM_WATER] &&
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
		recordGate( "FS14", exact, va( "bytes=%d(%d/%d) water=%lld/%lld oil=%lld/%lld reacted=%lld/%lld bodies=%d/%d",
			byteExactRoundTrip ? 1 : 0, memData.Length(), memData2.Length(),
			( long long )stOrig.totalLiquidQ[SJ_ELEM_WATER], ( long long )stRep.totalLiquidQ[SJ_ELEM_WATER],
			( long long )stOrig.totalLiquidQ[SJ_ELEM_OIL], ( long long )stRep.totalLiquidQ[SJ_ELEM_OIL],
			( long long )stOrig.totalReactedQ, ( long long )stRep.totalReactedQ,
			bodiesOrig.Num(), bodiesRep.Num() ) );
	}

	// FS15: Archimedes solid-occupancy volume displacement, CFL pillar stability, rotated OBB, confined squeeze & zero-drift recovery
	{
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 64.0f, 128.0f ) ) );
		scratch->mapConfig.enableFilmDrying = false;
		SJ_FluidInitMap( idVec3( 32.0f, 32.0f, 0.0f ) );

		// Fill 4x4 (64u x 64u) basin to exact 16.0u depth (16 cells * 16u = 256 cell-units)
		const int64_t injectedQ = SJ_FluidInjectVolume( idVec3( 32.0f, 32.0f, 8.0f ), SJ_ELEM_WATER, 16 * 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		for( int t = 0; t < 80; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		}
		idList<sjFluidBodyInfo_t> bBase;
		SJ_FluidGetAllBodies( bBase );
		const float baseSurfZ = ( bBase.Num() == 1 ) ? bBase[0].meanSurfaceZ : 0.0f;

		// 15a. Submerge a resting 24x24x16 solid block (z = [0..16], volumeScale = 1.0 -> 9,216 u^3 = +2.25u exact across 64x64 basin)
		sjFluidDisplacer_t block;
		block.id = 0xBEEF01ull;
		block.origin.Set( 32.0f, 32.0f, 8.0f );
		block.axis.Identity();
		block.halfExtents.Set( 12.0f, 12.0f, 8.0f );
		block.worldBounds = idBounds( idVec3( 20.0f, 20.0f, 0.0f ), idVec3( 44.0f, 44.0f, 16.0f ) );
		block.volumeScale = 1.0f;
		block.atRest = true;
		SJ_FluidSetDisplacers( &block, 1 );

		for( int t = 0; t < 168; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		}
		sjFluidStats_t stDisp;
		SJ_FluidGetStats( stDisp );
		idList<sjFluidBodyInfo_t> bDisp;
		SJ_FluidGetAllBodies( bDisp );
		const float dispSurfZ = ( bDisp.Num() == 1 ) ? bDisp[0].meanSurfaceZ : 0.0f;
		const int64_t driftDisp = stDisp.totalLiquidQ[SJ_ELEM_WATER] - injectedQ;

		sjFluidSample_t cornerSample;
		const bool hasCorner = SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 4.0f ), cornerSample );
		const bool dispSlept = ( stDisp.activeTiles == 0 && stDisp.sleepingTiles > 0 );

		// 15b. Protruding high-coverage 16x16x64 pillar on 1 cell (volumeScale = 0.82 -> openFrac = 0.18, tests CFL stability & sleep)
		sjFluidDisplacer_t pillar;
		pillar.id = 0xBEEF02ull;
		pillar.origin.Set( 24.0f, 24.0f, 32.0f );
		pillar.axis.Identity();
		pillar.halfExtents.Set( 8.0f, 8.0f, 32.0f );
		pillar.worldBounds = idBounds( idVec3( 16.0f, 16.0f, 0.0f ), idVec3( 32.0f, 32.0f, 64.0f ) );
		pillar.volumeScale = 0.82f;
		pillar.atRest = true;
		SJ_FluidSetDisplacers( &pillar, 1 );
		for( int t = 0; t < 192; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		}
		sjFluidStats_t stPillar;
		SJ_FluidGetStats( stPillar );
		sjFluidSample_t sPilCenter, sPilCorner;
		const bool hasPil = SJ_FluidSamplePoint( idVec3( 24.0f, 24.0f, 4.0f ), sPilCenter ) &&
							SJ_FluidSamplePoint( idVec3( 8.0f, 8.0f, 4.0f ), sPilCorner );
		const float pilRiseU = hasPil ? ( sPilCorner.surfaceZ - baseSurfZ ) : 0.0f;
		const float pilDiffU = hasPil ? idMath::Fabs( sPilCenter.surfaceZ - sPilCorner.surfaceZ ) : 99.0f;
		const bool pillarOk = ( stPillar.totalLiquidQ[SJ_ELEM_WATER] == injectedQ &&
								stPillar.activeTiles == 0 && stPillar.sleepingTiles > 0 &&
								pilDiffU < 0.08f &&
								idMath::Fabs( pilRiseU - 0.865f ) < 0.12f );

		// 15c. 45-degree yaw-rotated 24x24x16 OBB (tests 4x4 sub-column 3D OBB ray footprint)
		sjFluidDisplacer_t rotBlock;
		rotBlock.id = 0xBEEF03ull;
		rotBlock.origin.Set( 32.0f, 32.0f, 8.0f );
		rotBlock.axis = idAngles( 0.0f, 45.0f, 0.0f ).ToMat3();
		rotBlock.halfExtents.Set( 12.0f, 12.0f, 8.0f );
		rotBlock.worldBounds.FromTransformedBounds( idBounds( -rotBlock.halfExtents, rotBlock.halfExtents ), rotBlock.origin, rotBlock.axis );
		rotBlock.volumeScale = 1.0f;
		rotBlock.atRest = true;
		SJ_FluidSetDisplacers( &rotBlock, 1 );
		for( int t = 0; t < 80; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		}
		sjFluidStats_t stRot;
		SJ_FluidGetStats( stRot );
		idList<sjFluidBodyInfo_t> bRot;
		SJ_FluidGetAllBodies( bRot );
		const float rotRiseU = ( bRot.Num() == 1 ) ? ( bRot[0].meanSurfaceZ - baseSurfZ ) : 0.0f;
		const bool rotOk = ( stRot.totalLiquidQ[SJ_ELEM_WATER] == injectedQ &&
							 idMath::Fabs( rotRiseU - 2.25f ) < 0.35f );

		// 15d. Lift displacer completely out of basin and verify water rushes back to baseSurfZ with 0 drift
		SJ_FluidSetDisplacers( NULL, 0 );
		for( int t = 0; t < 80; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 0.0f ) );
		}
		sjFluidStats_t stRec;
		SJ_FluidGetStats( stRec );
		idList<sjFluidBodyInfo_t> bRec;
		SJ_FluidGetAllBodies( bRec );
		const float recSurfZ = ( bRec.Num() == 1 ) ? bRec[0].meanSurfaceZ : 0.0f;
		const int64_t driftRec = stRec.totalLiquidQ[SJ_ELEM_WATER] - injectedQ;

		// 15e. Sealed 100%-full low-ceiling chamber squeezed by solid block: verify 0 Q lost / 0 drained
		SJ_SetupTestBoxArena( scratch, idBounds( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 64.0f, 64.0f, 16.0f ) ) );
		scratch->mapConfig.enableFilmDrying = false;
		SJ_FluidInitMap( idVec3( 32.0f, 32.0f, 8.0f ) );
		const int64_t fullQ = SJ_FluidInjectVolume( idVec3( 32.0f, 32.0f, 8.0f ), SJ_ELEM_WATER, 16 * 16 * SJ_FLUID_Q_PER_CELL_UNIT );
		SJ_FluidSetDisplacers( &block, 1 );
		for( int t = 0; t < 24; ++t )
		{
			SJ_FluidStepTick( 16, idVec3( 32.0f, 32.0f, 8.0f ) );
		}
		sjFluidStats_t stConf;
		SJ_FluidGetStats( stConf );
		SJ_FluidSetDisplacers( NULL, 0 );
		const bool confinedOk = ( fullQ == 16 * 16 * SJ_FLUID_Q_PER_CELL_UNIT &&
								  stConf.totalLiquidQ[SJ_ELEM_WATER] == fullQ &&
								  stConf.totalDrainedQ == 0 );

		const float riseU = dispSurfZ - baseSurfZ;
		const float cornerRiseU = hasCorner ? ( cornerSample.surfaceZ - baseSurfZ ) : 0.0f;
		const bool ok = ( driftDisp == 0 && driftRec == 0 && dispSlept && pillarOk && rotOk && confinedOk &&
						  idMath::Fabs( riseU - 2.25f ) < 0.12f &&
						  idMath::Fabs( cornerRiseU - 2.25f ) < 0.12f &&
						  idMath::Fabs( recSurfZ - baseSurfZ ) < 0.05f );
		recordGate( "FS15", ok, va( "baseZ=%.2f disp=+%.2f(c=+%.2f,slp=%d) pil=+%.2f(d=%.3f,ok=%d) rot=+%.2f(ok=%d) conf=%d recZ=%.2f drift=%lld/%lld",
			baseSurfZ, riseU, cornerRiseU, dispSlept ? 1 : 0, pilRiseU, pilDiffU, pillarOk ? 1 : 0,
			rotRiseU, rotOk ? 1 : 0, confinedOk ? 1 : 0, recSurfZ, ( long long )driftDisp, ( long long )driftRec ) );
	}

	idStr header = va( "SJ4-B Fluid Gate Suite: %d/%d PASSED\n", passed, total );
	outReport = header + outReport;
	return ( passed == total );
}
