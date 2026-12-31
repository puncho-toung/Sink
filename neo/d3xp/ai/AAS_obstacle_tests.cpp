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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#if !defined( ID_RETAIL )

#include "AAS_local.h"
#include "../Game_local.h"
#include "AAS_router.h"

/*
============
idAASLocal::RunObstacleGateTest

WP-AD4: Automated verification harness for Gates A1, A2 (a2_setup / a2_check), A3, A4, and om64k_bench.
============
*/
void idAASLocal::RunObstacleGateTest( const idCmdArgs& args )
{
	if( file == NULL )
	{
		gameLocal.Printf( "aasObstacleTest: no AAS file loaded\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: aasObstacleTest <a1|a2_setup|a2_check|a3|a4|om64k_bench> [size]\n" );
		return;
	}

	const idStr mode = args.Argv( 1 );
	const int numAreas = file->GetNumAreas();
	const bool useFlat = file->HasFlatReach();

	auto findValidRevReach = [&]( int skipArea, int& outArea, uint32& outReachId, idVec3& outEndPos ) -> bool
	{
		for( int a = 1; a < numAreas; a++ )
		{
			if( a == skipArea )
			{
				continue;
			}
			const aasArea_t& area = file->GetArea( a );
			if( !( area.flags & AREA_REACHABLE_WALK ) || ( area.travelFlags & TFL_INVALID ) )
			{
				continue;
			}
			if( useFlat )
			{
				const uint32 revBegin = file->GetAreaRevReachBegin( a );
				const uint32 revEnd = file->GetAreaRevReachEnd( a );
				for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
				{
					const aasRevReachHot_t& rev = file->GetRevReachHot( rIdx );
					if( ( rev.travelType & TFL_INVALID ) == 0 && ( rev.travelType & TFL_WALK ) != 0 )
					{
						outArea = a;
						outReachId = rev.reachId;
						outEndPos = file->GetReachCold( rev.reachId ).end;
						return true;
					}
				}
			}
			else
			{
				for( const idReachability* r = area.legacyRevReach; r != NULL; r = r->rev_next )
				{
					if( ( r->travelType & TFL_INVALID ) == 0 && ( r->travelType & TFL_WALK ) != 0 &&
							r->fromAreaNum >= 0 && r->fromAreaNum + 1 < legacyAreaReachOffset.Num() )
					{
						const uint32 rid = legacyAreaReachOffset[r->fromAreaNum] + ( uint32 )r->number;
						if( rid < ( uint32 )legacyReachById.Num() && legacyReachById[( int )rid] == r )
						{
							outArea = a;
							outReachId = rid;
							outEndPos = r->end;
							return true;
						}
					}
				}
			}
		}
		return false;
	};

	// =========================================================================
	// Gate A1: Symmetry, Multi-AAS, 300-Overlap No-Wrap, Per-Owner Dedup & OD-6
	// =========================================================================
	if( mode.Icmp( "a1" ) == 0 )
	{
		if( !AAS_ObstacleFixActive() )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (requires aas_obstacleFix 1)\n" );
			return;
		}
		int targetArea = 0;
		uint32 targetReachId = AAS_REACH_NONE;
		idVec3 targetEndPos = vec3_origin;
		if( !findValidRevReach( 0, targetArea, targetReachId, targetEndPos ) )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (no valid walk reachability found)\n" );
			return;
		}

		const idBounds box = idBounds( targetEndPos ).Expand( 8.0f );

		// 1a. 100 overlapping AddAASObstacle across all aasList + scrambled remove + stale double-remove
		const int N100 = 100;
		aasHandle_t h100[N100];
		for( int i = 0; i < N100; i++ )
		{
			h100[i] = gameLocal.AddAASObstacle( box );
			if( h100[i] < 0 )
			{
				gameLocal.Printf( "aasObstacleTest a1: FAIL (100-overlap AddAASObstacle[%d] returned %d)\n", i, h100[i] );
				for( int j = 0; j < i; j++ )
				{
					gameLocal.RemoveAASObstacle( h100[j] );
				}
				return;
			}
			for( int j = 0; j < i; j++ )
			{
				if( h100[j] == h100[i] )
				{
					gameLocal.Printf( "aasObstacleTest a1: FAIL (duplicate handle %d at %d and %d)\n", h100[i], j, i );
					for( int k = 0; k <= i; k++ )
					{
						gameLocal.RemoveAASObstacle( h100[k] );
					}
					return;
				}
			}
		}
		if( activeBlockedReaches <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (expected activeBlockedReaches > 0 after 100 adds)\n" );
			for( int i = 0; i < N100; i++ )
			{
				gameLocal.RemoveAASObstacle( h100[i] );
			}
			return;
		}
		// Scrambled remove (gcd(37, 100) == 1 visits every index exactly once)
		for( int i = 0; i < N100; i++ )
		{
			const int idx = ( i * 37 + 13 ) % N100;
			gameLocal.RemoveAASObstacle( h100[idx] );
		}
		// Stale double-remove & invalid handle remove
		for( int i = 0; i < 10; i++ )
		{
			gameLocal.RemoveAASObstacle( h100[i] );
		}
		gameLocal.RemoveAASObstacle( -1 );

		// Fable M4: Slot-reuse anti-aliasing check — re-add 10 obstacles on freed slots,
		// attempt to remove with old stale h100[0..9] handles, and verify the new obstacles survive!
		aasHandle_t hReuse[10];
		for( int i = 0; i < 10; i++ )
		{
			hReuse[i] = gameLocal.AddAASObstacle( box );
			if( hReuse[i] < 0 )
			{
				for( int j = 0; j < i; j++ )
				{
					gameLocal.RemoveAASObstacle( hReuse[j] );
				}
				gameLocal.Printf( "aasObstacleTest a1: FAIL (reuse AddAASObstacle[%d] returned %d)\n", i, hReuse[i] );
				return;
			}
		}
		const int reuseBlockedBefore = activeBlockedReaches;
		for( int i = 0; i < 10; i++ )
		{
			gameLocal.RemoveAASObstacle( h100[i] );
		}
		const int reuseBlockedAfter = activeBlockedReaches;
		for( int i = 0; i < 10; i++ )
		{
			gameLocal.RemoveAASObstacle( hReuse[i] );
		}
		if( reuseBlockedBefore <= 0 || reuseBlockedAfter != reuseBlockedBefore )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (slot-reuse aliasing: before=%d after=%d)\n", reuseBlockedBefore, reuseBlockedAfter );
			return;
		}

		for( int aasIdx = 0; aasIdx < gameLocal.NumAAS(); aasIdx++ )
		{
			const idAASLocal* other = static_cast<const idAASLocal*>( gameLocal.GetAAS( aasIdx ) );
			if( other == NULL || other->file == NULL )
			{
				continue;
			}
			if( other->activeBlockedReaches != 0 )
			{
				gameLocal.Printf( "aasObstacleTest a1: FAIL (AAS #%d activeBlockedReaches=%d after scrambled remove)\n", aasIdx, other->activeBlockedReaches );
				return;
			}
			for( int r = 0; r < other->reachDisableCount.Num(); r++ )
			{
				if( other->reachDisableCount[r] != 0 )
				{
					gameLocal.Printf( "aasObstacleTest a1: FAIL (AAS #%d reachDisableCount[%d]=%u)\n", aasIdx, r, ( unsigned )other->reachDisableCount[r] );
					return;
				}
			}
			for( int w = 0; w < other->disabledReachBits.Num(); w++ )
			{
				if( other->disabledReachBits[w] != 0ull )
				{
					gameLocal.Printf( "aasObstacleTest a1: FAIL (AAS #%d disabledReachBits[%d]!=0)\n", aasIdx, w );
					return;
				}
			}
		}

		// 1b. 300 overlapping obstacles on 1 reach (verify uint16 >= 300, no uint8 wrap at 256)
		const int N300 = 300;
		aasHandle_t h300[N300];
		for( int i = 0; i < N300; i++ )
		{
			h300[i] = gameLocal.AddAASObstacle( box );
			if( h300[i] < 0 )
			{
				gameLocal.Printf( "aasObstacleTest a1: FAIL (300-overlap AddAASObstacle[%d] returned %d)\n", i, h300[i] );
				for( int j = 0; j < i; j++ )
				{
					gameLocal.RemoveAASObstacle( h300[j] );
				}
				return;
			}
		}
		const uint16 maxCount = ( ( int )targetReachId < reachDisableCount.Num() ) ? reachDisableCount[( int )targetReachId] : 0u;
		for( int i = 0; i < N300; i++ )
		{
			gameLocal.RemoveAASObstacle( h300[i] );
		}
		if( maxCount < 300u )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (300-overlap maxCount=%u < 300)\n", ( unsigned )maxCount );
			return;
		}
		if( activeBlockedReaches != 0 || ( ( int )targetReachId < reachDisableCount.Num() && reachDisableCount[( int )targetReachId] != 0u ) )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (300-overlap did not restore to 0)\n" );
			return;
		}

		// 1c. Per-owner (entA, LOCK) x3 dedup + (entA, PLAYERONLY) OD-6 independence + (entB, AAS_OBSTACLE) + ReleaseAllAreaStateForEntity
		int ownerArea = 0;
		int ownerContents = 0;
		for( int pass = 0; pass < 2 && ownerArea == 0; pass++ )
		{
			for( int a = 1; a < numAreas; a++ )
			{
				const aasArea_t& area = file->GetArea( a );
				if( ( area.travelFlags & TFL_INVALID ) != 0 )
				{
					continue;
				}
				if( pass == 0 )
				{
					if( area.contents & AREACONTENTS_CLUSTERPORTAL )
					{
						ownerArea = a;
						ownerContents = AREACONTENTS_CLUSTERPORTAL;
						break;
					}
					if( area.contents & AREACONTENTS_OBSTACLE )
					{
						ownerArea = a;
						ownerContents = AREACONTENTS_OBSTACLE;
						break;
					}
				}
				else if( area.contents != 0 )
				{
					ownerArea = a;
					ownerContents = area.contents;
					break;
				}
			}
		}
		if( ownerArea <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (no enabled area with non-zero contents for per-owner test)\n" );
			return;
		}

		const idBounds ownerBounds = idBounds( file->GetArea( ownerArea ).center ).Expand( 2.0f );
		const int baseBlockers = areaBlockers.Num();
		const uint16 baseOwnerCnt = ( ownerArea < areaOwnerCount.Num() ) ? areaOwnerCount[ownerArea] : 0u;
		const aasOwnerKey_t keyALock = { 800001, 11, AAS_OWNER_LOCK };
		const aasOwnerKey_t keyAPlayer = { 800001, 11, AAS_OWNER_PLAYERONLY };
		const aasOwnerKey_t keyBObs = { 800002, 22, AAS_OWNER_AAS_OBSTACLE };

		for( int k = 0; k < 3; k++ )
		{
			SetAreaStateOwned( keyALock, ownerBounds, ownerContents, true );
		}
		const uint16 afterLock3 = areaOwnerCount[ownerArea];
		if( afterLock3 != baseOwnerCnt + 1u || ( AreaTravelFlags( ownerArea ) & TFL_INVALID ) == 0 )
		{
			ReleaseAllAreaStateForEntity( 800001, 11 );
			gameLocal.Printf( "aasObstacleTest a1: FAIL (LOCK x3 dedup count=%u expected %u)\n", ( unsigned )afterLock3, ( unsigned )( baseOwnerCnt + 1u ) );
			return;
		}
		SetAreaStateOwned( keyAPlayer, ownerBounds, ownerContents, true );
		SetAreaStateOwned( keyBObs, ownerBounds, ownerContents, true );
		if( areaOwnerCount[ownerArea] != baseOwnerCnt + 3u )
		{
			ReleaseAllAreaStateForEntity( 800001, 11 );
			ReleaseAllAreaStateForEntity( 800002, 22 );
			gameLocal.Printf( "aasObstacleTest a1: FAIL (3-channel overlap count=%u expected %u)\n", ( unsigned )areaOwnerCount[ownerArea], ( unsigned )( baseOwnerCnt + 3u ) );
			return;
		}
		SetAreaStateOwned( keyALock, ownerBounds, ownerContents, false );
		if( areaOwnerCount[ownerArea] != baseOwnerCnt + 2u || ( AreaTravelFlags( ownerArea ) & TFL_INVALID ) == 0 )
		{
			ReleaseAllAreaStateForEntity( 800001, 11 );
			ReleaseAllAreaStateForEntity( 800002, 22 );
			gameLocal.Printf( "aasObstacleTest a1: FAIL (OD-6 unlock stomped PLAYERONLY/entB)\n" );
			return;
		}
		ReleaseAllAreaStateForEntity( 800001, 11 );
		if( areaOwnerCount[ownerArea] != baseOwnerCnt + 1u || ( AreaTravelFlags( ownerArea ) & TFL_INVALID ) == 0 )
		{
			ReleaseAllAreaStateForEntity( 800002, 22 );
			gameLocal.Printf( "aasObstacleTest a1: FAIL (ReleaseAll(entA) stomped entB)\n" );
			return;
		}
		ReleaseAllAreaStateForEntity( 800002, 22 );
		if( areaOwnerCount[ownerArea] != baseOwnerCnt || ( AreaTravelFlags( ownerArea ) & TFL_INVALID ) != 0 || areaBlockers.Num() != baseBlockers )
		{
			gameLocal.Printf( "aasObstacleTest a1: FAIL (final teardown leaked ownerCount=%u blockers=%d vs %d)\n",
							  ( unsigned )areaOwnerCount[ownerArea], areaBlockers.Num(), baseBlockers );
			return;
		}

		// Fable M4 / Carbon Minor 2: Real entity spawn/activate/delete teardown via idEntity + ~idFuncAASObstacle
		idEntity* dynEnt = NULL;
		idDict dynArgs;
		dynArgs.Set( "classname", "func_aas_obstacle" );
		dynArgs.Set( "name", "_ad4_gate_a1_obs" );
		dynArgs.Set( "start_on", "1" );
		dynArgs.SetVector( "origin", file->GetArea( ownerArea ).center );
		if( gameLocal.SpawnEntityDef( dynArgs, &dynEnt ) && dynEnt != NULL )
		{
			gameLocal.SetAASAreaStateOwned( dynEnt, AAS_OWNER_AAS_OBSTACLE, ownerBounds, ownerContents, true );
			const uint16 entCnt = areaOwnerCount[ownerArea];
			delete dynEnt; // triggers ~idFuncAASObstacle() -> ReleaseAASAreaState(this)
			dynEnt = NULL;
			if( entCnt != baseOwnerCnt + 1u || areaOwnerCount[ownerArea] != baseOwnerCnt || areaBlockers.Num() != baseBlockers || ( AreaTravelFlags( ownerArea ) & TFL_INVALID ) != 0 )
			{
				gameLocal.Printf( "aasObstacleTest a1: FAIL (real entity destructor teardown: entCnt=%u postCnt=%u blockers=%d vs %d)\n",
								  ( unsigned )entCnt, ( unsigned )areaOwnerCount[ownerArea], areaBlockers.Num(), baseBlockers );
				return;
			}
		}

		gameLocal.Printf( "aasObstacleTest a1: PASS (100-overlap multiAAS=0 leaks, reuseAlias=0, 300-overlap maxCount=%u restored=0, ownerArea=%d LOCKx3/OD-6/overlap/realDtor=0 leaks)\n",
						  ( unsigned )maxCount, ownerArea );
		return;
	}

	// =========================================================================
	// Gate A2 Setup: Dirty >= 5 areas + >= 2 obstacles before Keeping reload
	// =========================================================================
	if( mode.Icmp( "a2_setup" ) == 0 )
	{
		if( !AAS_ObstacleFixActive() )
		{
			gameLocal.Printf( "aasObstacleTest a2_setup: FAIL (requires aas_obstacleFix 1)\n" );
			return;
		}
		idList<int> disabledAreas;
		auto tryDisableArea = [&]( int a, int contentsMask, uint8 channel, int entNum )
		{
			if( disabledAreas.FindIndex( a ) >= 0 || ( file->GetArea( a ).travelFlags & TFL_INVALID ) != 0 )
			{
				return;
			}
			const aasOwnerKey_t key = { entNum, 77, channel };
			const idBounds b = idBounds( file->GetArea( a ).center ).Expand( 2.0f );
			SetAreaStateOwned( key, b, contentsMask, true );
			if( ( file->GetArea( a ).travelFlags & TFL_INVALID ) == 0 )
			{
				DisableArea( a );
			}
			if( ( file->GetArea( a ).travelFlags & TFL_INVALID ) != 0 )
			{
				disabledAreas.Append( a );
			}
		};

		int portalsDone = 0;
		for( int a = 1; a < numAreas && portalsDone < 3; a++ )
		{
			if( ( file->GetArea( a ).contents & AREACONTENTS_CLUSTERPORTAL ) && !( file->GetArea( a ).travelFlags & TFL_INVALID ) )
			{
				tryDisableArea( a, AREACONTENTS_CLUSTERPORTAL, AAS_OWNER_AAS_PORTAL, 800100 + portalsDone );
				portalsDone++;
			}
		}
		int obsAreasDone = 0;
		for( int a = 1; a < numAreas && obsAreasDone < 2; a++ )
		{
			if( ( file->GetArea( a ).contents & AREACONTENTS_OBSTACLE ) && !( file->GetArea( a ).travelFlags & TFL_INVALID ) && disabledAreas.FindIndex( a ) < 0 )
			{
				tryDisableArea( a, AREACONTENTS_OBSTACLE, AAS_OWNER_AAS_OBSTACLE, 800200 + obsAreasDone );
				obsAreasDone++;
			}
		}
		for( int a = 1; a < numAreas && disabledAreas.Num() < 5; a++ )
		{
			if( !( file->GetArea( a ).travelFlags & TFL_INVALID ) && ( file->GetArea( a ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
			{
				const int c = file->GetArea( a ).contents;
				if( c != 0 )
				{
					tryDisableArea( a, c, AAS_OWNER_AAS_OBSTACLE, 800300 + disabledAreas.Num() );
				}
				else
				{
					DisableArea( a );
					if( file->GetArea( a ).travelFlags & TFL_INVALID )
					{
						disabledAreas.Append( a );
					}
				}
			}
		}

		int obsAdded = 0;
		int prevObsArea = 0;
		for( int k = 0; k < 2; k++ )
		{
			int oa = 0;
			uint32 rid = AAS_REACH_NONE;
			idVec3 endPos = vec3_origin;
			if( findValidRevReach( prevObsArea, oa, rid, endPos ) )
			{
				const aasHandle_t h = gameLocal.AddAASObstacle( idBounds( endPos ).Expand( 8.0f ) );
				if( h >= 0 )
				{
					obsAdded++;
				}
				prevObsArea = oa;
			}
		}

		if( disabledAreas.Num() < 5 || obsAdded < 2 || activeBlockedReaches <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a2_setup: FAIL (disabledAreas=%d obsAdded=%d blockedReaches=%d)\n",
							  disabledAreas.Num(), obsAdded, activeBlockedReaches );
			return;
		}
		gameLocal.Printf( "aasObstacleTest a2_setup: PASS (disabledAreas=%d portals=%d obsAreas=%d obsAdded=%d activeObstacles=%d blockedReaches=%d)\n",
						  disabledAreas.Num(), portalsDone, obsAreasDone, obsAdded, activeObstacleSlotCount, activeBlockedReaches );
		return;
	}

	// =========================================================================
	// Gate A2 Check: Verify E-OMW-29 Keep Reset ran cleanly before SetupRouter
	// =========================================================================
	if( mode.Icmp( "a2_check" ) == 0 )
	{
		if( !lastKeepResetRan )
		{
			gameLocal.Printf( "aasObstacleTest a2_check: FAIL (lastKeepResetRan == false; run a2_setup then restart/devmap same map)\n" );
			return;
		}
		if( lastKeepClearedAreas < 5 )
		{
			gameLocal.Printf( "aasObstacleTest a2_check: FAIL (clearedAreas=%d < 5)\n", lastKeepClearedAreas );
			return;
		}
		if( activeBlockedReaches != 0 || activeObstacleSlotCount != 0 )
		{
			gameLocal.Printf( "aasObstacleTest a2_check: FAIL (activeBlockedReaches=%d activeObstacleSlotCount=%d)\n",
							  activeBlockedReaches, activeObstacleSlotCount );
			return;
		}
		for( int i = 0; i < areaBlockers.Num(); i++ )
		{
			if( areaBlockers[i].owner.entityNumber >= 800000 )
			{
				gameLocal.Printf( "aasObstacleTest a2_check: FAIL (leaked synthetic blocker ent=%d)\n", areaBlockers[i].owner.entityNumber );
				return;
			}
		}
		int dynA = 0, dynE = 0;
		bool routerOk = true;
		if( router != NULL )
		{
			router->GetDynamicBlockCounts( 0, dynA, dynE );
			routerOk = router->IsProfileActive( 0 ) && dynA == 0 && dynE == 0;
			if( !routerOk )
			{
				gameLocal.Printf( "aasObstacleTest a2_check: FAIL (router active=%d dynAreas=%d dynEdges=%d)\n",
								  ( int )router->IsProfileActive( 0 ), dynA, dynE );
				return;
			}
		}
		gameLocal.Printf( "aasObstacleTest a2_check: PASS (keepReset=1 clearedAreas=%d clearedObstacles=%d activeBlockedReaches=0 liveBlockers=%d router=%s dynBlocks=%d/%d)\n",
						  lastKeepClearedAreas, lastKeepClearedObstacles, areaBlockers.Num(),
						  ( router != NULL ) ? "active" : "none", dynA, dynE );
		return;
	}

	// =========================================================================
	// Gate A3: Scoped Invalidation (1-Portal Cluster A) + Dead-End Cluster C
	// =========================================================================
	if( mode.Icmp( "a3" ) == 0 )
	{
		if( !AAS_ObstacleFixActive() )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (requires aas_obstacleFix 1)\n" );
			return;
		}
		// Carbon Minor 2 / Fable M4: Bypass baked router for Gate A3 so stock dual-stamp portal cache
		// and flow-field revision invariants (R2-B1) are always exercised directly.
		struct scopedRouterBypass_t
		{
			idAASRouter*& slot;
			idAASRouter* saved;
			explicit scopedRouterBypass_t( idAASRouter*& r ) : slot( r ), saved( r ) { slot = NULL; }
			~scopedRouterBypass_t() { slot = saved; }
		} routerBypass( router );
		const int walkFlags = TFL_WALK | TFL_AIR;
		const int numClusters = file->GetNumClusters();

		// Part (a): locate 1-portal cluster A (numPortals == 1, numReachableAreas >= 2) and >= 2 other clusters B..K
		int clusterA = -1;
		int interiorA = 0;
		for( int c = 1; c < numClusters && clusterA < 0; c++ )
		{
			const aasCluster_t& cl = file->GetCluster( c );
			if( cl.numPortals == 1 && cl.numReachableAreas >= 2 )
			{
				for( int a = 1; a < numAreas; a++ )
				{
					const aasArea_t& area = file->GetArea( a );
					if( area.cluster == c && ( area.flags & AREA_REACHABLE_WALK ) && !( area.travelFlags & TFL_INVALID ) )
					{
						clusterA = c;
						interiorA = a;
						break;
					}
				}
			}
		}
		if( clusterA < 0 || interiorA <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (no 1-portal cluster with >= 2 reachable areas found)\n" );
			return;
		}

		idList<int> goalsBK;
		for( int c = 1; c < numClusters && goalsBK.Num() < 10; c++ )
		{
			if( c == clusterA )
			{
				continue;
			}
			for( int a = 1; a < numAreas; a++ )
			{
				const aasArea_t& area = file->GetArea( a );
				if( area.cluster == c && ( area.flags & AREA_REACHABLE_WALK ) && !( area.travelFlags & TFL_INVALID ) )
				{
					goalsBK.Append( a );
					break;
				}
			}
		}
		if( goalsBK.Num() < 2 )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (fewer than 2 other reachable clusters B..K found)\n" );
			return;
		}

		// Warm portal caches for B..K, wall quads on A, and flow fields for B..K
		for( int k = 0; k < goalsBK.Num(); k++ )
		{
			const int g = goalsBK[k];
			GetPortalRoutingCache( file->GetArea( g ).cluster, g, walkFlags );
		}
		aasWallQuad_t tmpQuads[32];
		GetWallQuads( interiorA, idBounds( AreaCenter( interiorA ) ).Expand( 128.0f ), TFL_WALK, 24.0f, tmpQuads, 32 );
		for( int k = 1; k < goalsBK.Num(); k++ )
		{
			idVec3 ex;
			int exArea = 0;
			FlowFieldExit( goalsBK[0], AreaCenter( goalsBK[0] ), 16.0f, goalsBK[k], walkFlags, ex, exArea );
		}

		const int batch0 = batchCommitCount;
		const int wallFlush0 = wallFlushCount;
		const int rebuilds0 = portalCacheRebuilds;
		const int hits0 = portalCacheHits;

		BeginAreaStateBatch();
		BeginAreaStateBatch();
		DisableArea( interiorA );
		EndAreaStateBatch();
		EndAreaStateBatch();
		const int batchAfterDisable = batchCommitCount;

		BeginAreaStateBatch();
		BeginAreaStateBatch();
		EnableArea( interiorA );
		EndAreaStateBatch();
		EndAreaStateBatch();
		const int batchAfterEnable = batchCommitCount;

		for( int k = 0; k < goalsBK.Num(); k++ )
		{
			const int g = goalsBK[k];
			GetPortalRoutingCache( file->GetArea( g ).cluster, g, walkFlags );
		}

		if( batchAfterDisable != batch0 + 1 || batchAfterEnable != batch0 + 2 )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (nested batchCommitCount expected +1/+2, got +%d/+%d)\n",
							  batchAfterDisable - batch0, batchAfterEnable - batch0 );
			return;
		}
		if( wallFlushCount != wallFlush0 )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (wallFlushCount delta=%d != 0)\n", wallFlushCount - wallFlush0 );
			return;
		}
		if( portalCacheRebuilds != rebuilds0 || portalCacheHits < hits0 + goalsBK.Num() )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (B..K portal caches rebuilt=%d hitsDelta=%d expected 0 / >=%d)\n",
							  portalCacheRebuilds - rebuilds0, portalCacheHits - hits0, goalsBK.Num() );
			return;
		}

		// Part (b): 1-portal dead-end cluster C — block interior separation between P and G without disabling P
		int clusterC = -1;
		int portalAreaC = 0;
		int goalG = 0;
		int srcS = 0;
		idList<int> interiorSeparators;
		bool useObstacleBlock = false;

		// First try to find a 1-portal cluster C with a walk goal G reachable from outside S,
		// preferring one where interior non-G areas separate P from G
		for( int pass = 0; pass < 2 && goalG == 0; pass++ )
		{
			for( int c = 1; c < numClusters && goalG == 0; c++ )
			{
				const aasCluster_t& cl = file->GetCluster( c );
				if( cl.numPortals != 1 || cl.numReachableAreas < 2 )
				{
					continue;
				}
				const int pIdx = file->GetPortalIndex( cl.firstPortal );
				const aasPortal_t& portal = file->GetPortal( pIdx );
				const int pArea = portal.areaNum;
				if( pArea <= 0 || ( file->GetArea( pArea ).travelFlags & TFL_INVALID ) )
				{
					continue;
				}
				const int outsideCluster = ( portal.clusters[0] == c ) ? portal.clusters[1] : portal.clusters[0];
				if( outsideCluster <= 0 )
				{
					continue;
				}
				// Find a source S in outsideCluster (or any cluster != c)
				int candS = 0;
				for( int a = 1; a < numAreas; a++ )
				{
					const aasArea_t& area = file->GetArea( a );
					if( area.cluster == outsideCluster && ( area.flags & AREA_REACHABLE_WALK ) && !( area.travelFlags & TFL_INVALID ) )
					{
						candS = a;
						break;
					}
				}
				if( candS <= 0 )
				{
					continue;
				}
				// Collect interior walk areas in c
				idList<int> cInteriors;
				for( int a = 1; a < numAreas; a++ )
				{
					const aasArea_t& area = file->GetArea( a );
					if( area.cluster == c && a != pArea && ( area.flags & AREA_REACHABLE_WALK ) && !( area.travelFlags & TFL_INVALID ) )
					{
						cInteriors.Append( a );
					}
				}
				if( cInteriors.Num() == 0 )
				{
					continue;
				}

				for( int gi = 0; gi < cInteriors.Num() && goalG == 0; gi++ )
				{
					const int candG = cInteriors[gi];
					// Check whether pArea directly connects to candG
					bool directFromPortal = false;
					if( useFlat )
					{
						const uint32 rb = file->GetAreaReachBegin( pArea );
						const uint32 re = file->GetAreaReachEnd( pArea );
						for( uint32 r = rb; r < re; r++ )
						{
							if( file->GetReachHot( r ).toAreaNum == candG )
							{
								directFromPortal = true;
								break;
							}
						}
					}
					else
					{
						for( const idReachability* r = file->GetArea( pArea ).legacyReach; r != NULL; r = r->next )
						{
							if( r->toAreaNum == candG )
							{
								directFromPortal = true;
								break;
							}
						}
					}
					if( pass == 0 && ( directFromPortal || cInteriors.Num() < 2 ) )
					{
						continue;
					}

					int tt = 0;
					uint32 rid = AAS_REACH_NONE;
					idVec3 ex;
					int exArea = 0;
					if( RouteToGoalAreaId( candS, AreaCenter( candS ), candG, walkFlags, tt, rid ) &&
							FlowFieldExit( candS, AreaCenter( candS ), 16.0f, candG, walkFlags, ex, exArea ) )
					{
						clusterC = c;
						portalAreaC = pArea;
						goalG = candG;
						srcS = candS;
						if( pass == 0 )
						{
							useObstacleBlock = false;
							for( int k = 0; k < cInteriors.Num(); k++ )
							{
								if( cInteriors[k] != candG )
								{
									interiorSeparators.Append( cInteriors[k] );
								}
							}
						}
						else
						{
							useObstacleBlock = true;
						}
					}
				}
			}
		}

		if( goalG <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (no reachable 1-portal dead-end cluster C found)\n" );
			return;
		}

		const uint32 deadEndPortalRevBefore = portalRev;
		const uint32 deadEndClusterRevBefore = ( clusterC > 0 && clusterC < clusterRev.Num() ) ? clusterRev[clusterC] : 0u;
		idList<aasHandle_t> blockHandles;
		if( !useObstacleBlock )
		{
			BeginAreaStateBatch();
			for( int i = 0; i < interiorSeparators.Num(); i++ )
			{
				DisableArea( interiorSeparators[i] );
			}
			EndAreaStateBatch();
			const uint32 deadEndClusterRevAfter = ( clusterC > 0 && clusterC < clusterRev.Num() ) ? clusterRev[clusterC] : 0u;
			if( portalRev != deadEndPortalRevBefore || deadEndClusterRevAfter <= deadEndClusterRevBefore )
			{
				BeginAreaStateBatch();
				for( int i = 0; i < interiorSeparators.Num(); i++ )
				{
					EnableArea( interiorSeparators[i] );
				}
				EndAreaStateBatch();
				gameLocal.Printf( "aasObstacleTest a3: FAIL (dead-end C=%d expected portalRev unchanged %u==%u and clusterRev bumped %u>%u)\n",
								  clusterC, portalRev, deadEndPortalRevBefore, deadEndClusterRevAfter, deadEndClusterRevBefore );
				return;
			}
		}
		else
		{
			// Block all incoming reaches into G via small obstacle boxes around each revReach->end
			if( useFlat )
			{
				const uint32 rb = file->GetAreaRevReachBegin( goalG );
				const uint32 re = file->GetAreaRevReachEnd( goalG );
				for( uint32 rIdx = rb; rIdx < re; rIdx++ )
				{
					const uint32 rId = file->GetRevReachHot( rIdx ).reachId;
					const idVec3& pt = file->GetReachCold( rId ).end;
					const aasHandle_t h = gameLocal.AddAASObstacle( idBounds( pt ).Expand( 4.0f ) );
					if( h >= 0 )
					{
						blockHandles.Append( h );
					}
				}
			}
			else
			{
				for( const idReachability* r = file->GetArea( goalG ).legacyRevReach; r != NULL; r = r->rev_next )
				{
					const aasHandle_t h = gameLocal.AddAASObstacle( idBounds( r->end ).Expand( 4.0f ) );
					if( h >= 0 )
					{
						blockHandles.Append( h );
					}
				}
			}
		}

		const bool portalStillEnabled = ( ( AreaTravelFlags( portalAreaC ) & TFL_INVALID ) == 0 );
		int ttBlocked = 0;
		uint32 ridBlocked = AAS_REACH_NONE;
		idVec3 exBlocked;
		int exAreaBlocked = 0;
		const bool routeWhileBlocked = RouteToGoalAreaId( srcS, AreaCenter( srcS ), goalG, walkFlags, ttBlocked, ridBlocked );
		const bool flowWhileBlocked = FlowFieldExit( srcS, AreaCenter( srcS ), 16.0f, goalG, walkFlags, exBlocked, exAreaBlocked );

		// Restore
		if( !useObstacleBlock )
		{
			BeginAreaStateBatch();
			for( int i = 0; i < interiorSeparators.Num(); i++ )
			{
				EnableArea( interiorSeparators[i] );
			}
			EndAreaStateBatch();
		}
		else
		{
			for( int i = 0; i < blockHandles.Num(); i++ )
			{
				gameLocal.RemoveAASObstacle( blockHandles[i] );
			}
		}

		int ttRestored = 0;
		uint32 ridRestored = AAS_REACH_NONE;
		idVec3 exRestored;
		int exAreaRestored = 0;
		const bool routeAfterRestore = RouteToGoalAreaId( srcS, AreaCenter( srcS ), goalG, walkFlags, ttRestored, ridRestored );
		const bool flowAfterRestore = FlowFieldExit( srcS, AreaCenter( srcS ), 16.0f, goalG, walkFlags, exRestored, exAreaRestored );

		if( !portalStillEnabled || routeWhileBlocked || flowWhileBlocked || !routeAfterRestore || !flowAfterRestore )
		{
			gameLocal.Printf( "aasObstacleTest a3: FAIL (dead-end C=%d P=%d G=%d S=%d portalOpen=%d blocked=(route=%d flow=%d) restored=(route=%d flow=%d))\n",
							  clusterC, portalAreaC, goalG, srcS, ( int )portalStillEnabled,
							  ( int )routeWhileBlocked, ( int )flowWhileBlocked, ( int )routeAfterRestore, ( int )flowAfterRestore );
			return;
		}

		gameLocal.Printf( "aasObstacleTest a3: PASS (clusterA=%d B..K=%d rebuilds=0 hits=+%d wallFlush=0 nestedBatches=+2, deadEnd C=%d P=%d G=%d S=%d blocked=0/0 restored=1/1)\n",
						  clusterA, goalsBK.Num(), portalCacheHits - hits0, clusterC, portalAreaC, goalG, srcS );
		return;
	}

	// =========================================================================
	// Gate A4: Consult-10 Router Block / LocalDetour / Neighbor Merge / Cap / Unblock
	// =========================================================================
	if( mode.Icmp( "a4" ) == 0 )
	{
		if( !AAS_ObstacleFixActive() )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (requires aas_obstacleFix 1)\n" );
			return;
		}
		if( router == NULL || !router->IsProfileActive( 0 ) )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (requires aas_router 1 with active walk .nlw4 profile)\n" );
			return;
		}

		const int walkFlags = TFL_WALK | TFL_AIR;
		idList<int> walkAreas;
		for( int a = 1; a < numAreas; a++ )
		{
			const aasArea_t& area = file->GetArea( a );
			if( ( area.flags & AREA_REACHABLE_WALK ) && !( area.travelFlags & TFL_INVALID ) )
			{
				walkAreas.Append( a );
			}
		}
		if( walkAreas.Num() < 8 )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (too few walk areas: %d)\n", walkAreas.Num() );
			return;
		}

		idList<int> visitStamp;
		visitStamp.AssureSize( numAreas, 0 );
		int curStamp = 0;

		auto walkRoute = [&]( int startA, int goalA, idList<int>& outAreas, idList<uint32>& outReaches, int maxHops ) -> bool
		{
			outAreas.SetNum( 0 );
			outReaches.SetNum( 0 );
			curStamp++;
			int cur = startA;
			outAreas.Append( cur );
			visitStamp[cur] = curStamp;
			for( int step = 0; step < maxHops && cur != goalA; step++ )
			{
				int tt = 0;
				uint32 rid = AAS_REACH_NONE;
				if( !RouteToGoalAreaId( cur, AreaCenter( cur ), goalA, walkFlags, tt, rid ) )
				{
					return false;
				}
				if( rid == AAS_REACH_NONE || IsReachDynDisabled( rid ) )
				{
					return false;
				}
				aasReachInfo_t info;
				if( !GetReachabilityInfo( rid, info ) || info.fromAreaNum != cur )
				{
					return false;
				}
				outReaches.Append( rid );
				cur = info.toAreaNum;
				if( cur <= 0 || cur >= numAreas || visitStamp[cur] == curStamp )
				{
					return false; // cycle!
				}
				visitStamp[cur] = curStamp;
				outAreas.Append( cur );
			}
			return ( cur == goalA );
		};

		// Search for a multi-hop pair (S, G) with a real alternate bypass around a blocked edge on the baked route
		int chosenS = 0;
		int chosenG = 0;
		idBounds chosenObsBox;
		chosenObsBox.Clear();
		idList<int> baseAreas;
		idList<uint32> baseReaches;
		idList<int> detourAreas;
		idList<uint32> detourReaches;

		const int stride = Max( 1, walkAreas.Num() / 64 );
		for( int si = 0; si < walkAreas.Num() && chosenS == 0; si += stride )
		{
			const int candS = walkAreas[si];
			for( int offset = 1; offset <= 8 && chosenS == 0; offset++ )
			{
				const int candG = walkAreas[( si + offset * stride * 3 + 7 ) % walkAreas.Num()];
				if( candG == candS )
				{
					continue;
				}
				if( !walkRoute( candS, candG, baseAreas, baseReaches, 128 ) || baseReaches.Num() < 3 )
				{
					continue;
				}
				// Try blocking middle hop via a small obstacle around its end point
				const int midIdx = baseReaches.Num() / 2;
				const uint32 midReach = baseReaches[midIdx];
				aasReachInfo_t midInfo;
				if( !GetReachabilityInfo( midReach, midInfo ) )
				{
					continue;
				}
				const idBounds obsBox = idBounds( midInfo.end ).Expand( 2.0f );
				long long f0 = 0, nr0 = 0, us0 = 0;
				router->GetDetourStats( 0, f0, nr0, us0 );
				const aasHandle_t h = gameLocal.AddAASObstacle( obsBox );
				if( h < 0 )
				{
					continue;
				}
				int dynA = 0, dynE = 0;
				router->GetDynamicBlockCounts( 0, dynA, dynE );
				bool okDetour = false;
				if( ( dynA > 0 || dynE > 0 ) && walkRoute( candS, candG, detourAreas, detourReaches, 256 ) )
				{
					long long f1 = 0, nr1 = 0, us1 = 0;
					router->GetDetourStats( 0, f1, nr1, us1 );
					if( f1 > f0 && router->IsProfileActive( 0 ) )
					{
						okDetour = true;
					}
				}
				gameLocal.RemoveAASObstacle( h );
				if( okDetour )
				{
					chosenS = candS;
					chosenG = candG;
					chosenObsBox = obsBox;
				}
			}
		}

		if( chosenS <= 0 || chosenG <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (could not find multi-hop pair with alternate bypass for obstacle)\n" );
			return;
		}

		// (1) Baseline via router
		if( !walkRoute( chosenS, chosenG, baseAreas, baseReaches, 256 ) || !router->IsProfileActive( 0 ) )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (baseline route failed)\n" );
			return;
		}

		// (2) Block edge on baked path -> triggers LocalDetour -> walk hop-by-hop with 0 cycles & 0 blocked edges
		long long f0 = 0, nr0 = 0, us0 = 0;
		router->GetDetourStats( 0, f0, nr0, us0 );
		const aasHandle_t obsHandle = gameLocal.AddAASObstacle( chosenObsBox );
		if( obsHandle < 0 )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (AddAASObstacle failed)\n" );
			return;
		}
		if( !walkRoute( chosenS, chosenG, detourAreas, detourReaches, 512 ) || !router->IsProfileActive( 0 ) )
		{
			gameLocal.RemoveAASObstacle( obsHandle );
			gameLocal.Printf( "aasObstacleTest a4: FAIL (detour walk failed or router switched off)\n" );
			return;
		}
		long long f1 = 0, nr1 = 0, us1 = 0;
		router->GetDetourStats( 0, f1, nr1, us1 );
		if( f1 <= f0 )
		{
			gameLocal.RemoveAASObstacle( obsHandle );
			gameLocal.Printf( "aasObstacleTest a4: FAIL (expected LocalDetour found count to increase)\n" );
			return;
		}

		// (3) Query from an adjacent neighbor S2 -> merges cleanly into detour without throw/cycle
		int neighborS2 = 0;
		if( useFlat )
		{
			const uint32 rb = file->GetAreaReachBegin( chosenS );
			const uint32 re = file->GetAreaReachEnd( chosenS );
			for( uint32 r = rb; r < re; r++ )
			{
				const aasReachHot_t& hot = file->GetReachHot( r );
				if( !IsReachDynDisabled( r ) && ( hot.travelType & TFL_WALK ) &&
						hot.toAreaNum != chosenS && hot.toAreaNum != chosenG &&
						!( file->GetArea( hot.toAreaNum ).travelFlags & TFL_INVALID ) )
				{
					neighborS2 = hot.toAreaNum;
					break;
				}
			}
		}
		else
		{
			for( const idReachability* r = file->GetArea( chosenS ).legacyReach; r != NULL; r = r->next )
			{
				if( !( r->travelType & TFL_INVALID ) && ( r->travelType & TFL_WALK ) &&
						r->toAreaNum != chosenS && r->toAreaNum != chosenG &&
						!( file->GetArea( r->toAreaNum ).travelFlags & TFL_INVALID ) )
				{
					neighborS2 = r->toAreaNum;
					break;
				}
			}
		}
		if( neighborS2 <= 0 )
		{
			gameLocal.RemoveAASObstacle( obsHandle );
			gameLocal.Printf( "aasObstacleTest a4: FAIL (no valid adjacent neighbor S2 found for S=%d)\n", chosenS );
			return;
		}
		{
			idList<int> s2Areas;
			idList<uint32> s2Reaches;
			if( !walkRoute( neighborS2, chosenG, s2Areas, s2Reaches, 512 ) || !router->IsProfileActive( 0 ) )
			{
				gameLocal.RemoveAASObstacle( obsHandle );
				gameLocal.Printf( "aasObstacleTest a4: FAIL (adjacent neighbor S2=%d merge failed)\n", neighborS2 );
				return;
			}
		}

		// (4) 512-cap EDGE_USE_STOCK test (temporarily lower cap to 4, then restore)
		const int savedCap = cvarSystem->GetCVarInteger( "aas_routerDetourExpansions" );
		cvarSystem->SetCVarInteger( "aas_routerDetourExpansions", 4 );

		// Re-apply obstacle to void goal table slots cleanly so a fresh miss hits the cap
		gameLocal.RemoveAASObstacle( obsHandle );
		const aasHandle_t obsHandle2 = gameLocal.AddAASObstacle( chosenObsBox );

		long long capF0 = 0, capNR0 = 0, capUS0 = 0;
		router->GetDetourStats( 0, capF0, capNR0, capUS0 );
		int capS = 0;
		int capG = 0;
		bool hitCap = false;

		// Try chosen pair first, then search additional pairs whose baked route hits our obstacle
		for( int attempt = 0; attempt < 2 && !hitCap; attempt++ )
		{
			if( attempt == 1 )
			{
				cvarSystem->SetCVarInteger( "aas_routerDetourExpansions", 1 );
				gameLocal.RemoveAASObstacle( obsHandle2 );
				// Re-add on fresh slot to clear goal table again
				const aasHandle_t tmpH = gameLocal.AddAASObstacle( chosenObsBox );
				int tt = 0;
				uint32 rid = AAS_REACH_NONE;
				RouteToGoalAreaId( chosenS, AreaCenter( chosenS ), chosenG, walkFlags, tt, rid );
				long long tf = 0, tnr = 0, tus = 0;
				router->GetDetourStats( 0, tf, tnr, tus );
				if( tus == capUS0 + 1 && router->IsProfileActive( 0 ) )
				{
					// Repeat same query: must hit cached EDGE_USE_STOCK without incrementing useStock!
					RouteToGoalAreaId( chosenS, AreaCenter( chosenS ), chosenG, walkFlags, tt, rid );
					long long tf2 = 0, tnr2 = 0, tus2 = 0;
					router->GetDetourStats( 0, tf2, tnr2, tus2 );
					if( tus2 == tus && router->IsProfileActive( 0 ) )
					{
						capS = chosenS;
						capG = chosenG;
						hitCap = true;
					}
				}
				gameLocal.RemoveAASObstacle( tmpH );
				break;
			}
			// Attempt 0: cap == 4, try chosenS->chosenG and a handful of other pairs
			for( int p = 0; p < 32 && !hitCap; p++ )
			{
				const int qS = ( p == 0 ) ? chosenS : walkAreas[( p * stride * 5 ) % walkAreas.Num()];
				const int qG = chosenG;
				if( qS == qG )
				{
					continue;
				}
				long long bF = 0, bNR = 0, bUS = 0;
				router->GetDetourStats( 0, bF, bNR, bUS );
				int tt = 0;
				uint32 rid = AAS_REACH_NONE;
				RouteToGoalAreaId( qS, AreaCenter( qS ), qG, walkFlags, tt, rid );
				long long aF = 0, aNR = 0, aUS = 0;
				router->GetDetourStats( 0, aF, aNR, aUS );
				if( aUS == bUS + 1 && router->IsProfileActive( 0 ) )
				{
					// Repeat exact same query -> O(1) EDGE_USE_STOCK hit (no second increment!)
					RouteToGoalAreaId( qS, AreaCenter( qS ), qG, walkFlags, tt, rid );
					long long aF2 = 0, aNR2 = 0, aUS2 = 0;
					router->GetDetourStats( 0, aF2, aNR2, aUS2 );
					if( aUS2 == aUS && router->IsProfileActive( 0 ) )
					{
						capS = qS;
						capG = qG;
						hitCap = true;
					}
				}
			}
			if( hitCap )
			{
				// Remove obsHandle2 cleanly in step (5)
				break;
			}
		}

		cvarSystem->SetCVarInteger( "aas_routerDetourExpansions", savedCap );

		if( !hitCap )
		{
			gameLocal.RemoveAASObstacle( obsHandle2 );
			gameLocal.Printf( "aasObstacleTest a4: FAIL (EDGE_USE_STOCK cap test did not trigger or re-expanded on repeat)\n" );
			return;
		}

		// (5) Remove all dynamic blocks -> table->Clear() runs, numDynBlocked == 0, direct route restored, router stays active
		// If attempt == 1 already removed tmpH, add and remove obsBox once to verify unblock clear cleanly
		int dynA = 0, dynE = 0;
		router->GetDynamicBlockCounts( 0, dynA, dynE );
		if( dynA == 0 && dynE == 0 )
		{
			const aasHandle_t hFinal = gameLocal.AddAASObstacle( chosenObsBox );
			const long long clearsBefore = router->GetTableClears( 0 );
			gameLocal.RemoveAASObstacle( hFinal );
			const long long clearsAfter = router->GetTableClears( 0 );
			router->GetDynamicBlockCounts( 0, dynA, dynE );
			if( clearsAfter <= clearsBefore || dynA != 0 || dynE != 0 )
			{
				gameLocal.Printf( "aasObstacleTest a4: FAIL (unblock did not clear table/dynBlocks)\n" );
				return;
			}
		}
		else
		{
			const long long clearsBefore = router->GetTableClears( 0 );
			gameLocal.RemoveAASObstacle( obsHandle2 );
			const long long clearsAfter = router->GetTableClears( 0 );
			router->GetDynamicBlockCounts( 0, dynA, dynE );
			if( clearsAfter <= clearsBefore || dynA != 0 || dynE != 0 )
			{
				gameLocal.Printf( "aasObstacleTest a4: FAIL (unblock clears=%lld->%lld dyn=%d/%d)\n", clearsBefore, clearsAfter, dynA, dynE );
				return;
			}
		}

		idList<int> restoredAreas;
		idList<uint32> restoredReaches;
		if( !walkRoute( chosenS, chosenG, restoredAreas, restoredReaches, 256 ) || !router->IsProfileActive( 0 ) )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (restored route failed or router switched off)\n" );
			return;
		}
		bool restoredExact = ( restoredReaches.Num() == baseReaches.Num() );
		for( int i = 0; restoredExact && i < baseReaches.Num(); i++ )
		{
			if( restoredReaches[i] != baseReaches[i] )
			{
				restoredExact = false;
			}
		}
		if( !restoredExact )
		{
			gameLocal.Printf( "aasObstacleTest a4: FAIL (restored route hops=%d differs from baseline hops=%d)\n",
							  restoredReaches.Num(), baseReaches.Num() );
			return;
		}

		long long finalF = 0, finalNR = 0, finalUS = 0;
		router->GetDetourStats( 0, finalF, finalNR, finalUS );
		gameLocal.Printf( "aasObstacleTest a4: PASS (S=%d G=%d S2=%d baseHops=%d detourHops=%d capPair=%d->%d detours=%lld/%lld/%lld routerActive=1)\n",
						  chosenS, chosenG, neighborS2, baseReaches.Num(), detourReaches.Num(),
						  capS, capG, finalF, finalNR, finalUS );
		return;
	}

	// =========================================================================
	// om64k_bench: Time AddAASObstacle + RemoveAASObstacle on max-degree area
	// =========================================================================
	if( mode.Icmp( "om64k_bench" ) == 0 )
	{
		if( !AAS_ObstacleFixActive() )
		{
			gameLocal.Printf( "aasObstacleTest om64k_bench: FAIL (requires aas_obstacleFix 1)\n" );
			return;
		}
		int maxArea = 0;
		int maxIn = 0;
		int maxOut = 0;
		uint64 maxProd = 0;
		for( int a = 1; a < numAreas; a++ )
		{
			const aasArea_t& area = file->GetArea( a );
			if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
			{
				continue;
			}
			int inDeg = 0;
			int outDeg = 0;
			if( useFlat )
			{
				inDeg = ( int )file->GetAreaRevReachCount( a );
				outDeg = ( int )file->GetAreaReachCount( a );
			}
			else
			{
				for( const idReachability* r = area.legacyRevReach; r != NULL; r = r->rev_next )
				{
					inDeg++;
				}
				for( const idReachability* r = area.legacyReach; r != NULL; r = r->next )
				{
					outDeg++;
				}
			}
			const uint64 prod = ( uint64 )inDeg * ( uint64 )outDeg;
			if( prod > maxProd )
			{
				maxProd = prod;
				maxArea = a;
				maxIn = inDeg;
				maxOut = outDeg;
			}
		}
		if( maxArea <= 0 )
		{
			gameLocal.Printf( "aasObstacleTest om64k_bench: FAIL (no reachable area)\n" );
			return;
		}

		const float boxSize = ( args.Argc() > 2 ) ? ( float )atof( args.Argv( 2 ) ) : 400.0f;
		const float halfXY = ( boxSize > 1.0f ) ? ( boxSize * 0.5f ) : 200.0f;
		const idVec3 center = file->GetArea( maxArea ).center;
		const idBounds benchBox( center - idVec3( halfXY, halfXY, 64.0f ), center + idVec3( halfXY, halfXY, 64.0f ) );

		const uint64 tAdd0 = Sys_Microseconds();
		const aasHandle_t h = gameLocal.AddAASObstacle( benchBox );
		const uint64 tAdd1 = Sys_Microseconds();
		const uint64 usAdd = ( tAdd1 > tAdd0 ) ? ( tAdd1 - tAdd0 ) : 0;
		const int blocked = activeBlockedReaches;
		const uint64 runTests = lastObsLineTestsRun;
		const uint64 skipTests = lastObsLineTestsSkipped;

		const uint64 tRem0 = Sys_Microseconds();
		gameLocal.RemoveAASObstacle( h );
		const uint64 tRem1 = Sys_Microseconds();
		const uint64 usRemove = ( tRem1 > tRem0 ) ? ( tRem1 - tRem0 ) : 0;

		gameLocal.Printf( "aasObstacleTest om64k_bench: area=%d inDeg=%d outDeg=%d box=%.0fx%.0f usAdd=%llu (%.3f ms) usRemove=%llu (%.3f ms) blockedReaches=%d lineTestsRun=%llu lineTestsSkipped=%llu\n",
						  maxArea, maxIn, maxOut, halfXY * 2.0f, halfXY * 2.0f,
						  ( unsigned long long )usAdd, ( double )usAdd * 0.001,
						  ( unsigned long long )usRemove, ( double )usRemove * 0.001,
						  blocked, ( unsigned long long )runTests, ( unsigned long long )skipTests );
		return;
	}

	gameLocal.Printf( "aasObstacleTest: unknown subcommand '%s' (expected a1|a2_setup|a2_check|a3|a4|om64k_bench)\n", mode.c_str() );
}

/*
============
AASObstacleTest_Command_f
============
*/
void AASObstacleTest_Command_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	idAASLocal* aas = static_cast<idAASLocal*>( gameLocal.GetAAS( aas_test.GetInteger() ) );
	if( aas == NULL )
	{
		gameLocal.Printf( "aasObstacleTest: no AAS #%d loaded (aas_test)\n", aas_test.GetInteger() );
		return;
	}
	aas->RunObstacleGateTest( args );
}

#endif // !defined( ID_RETAIL )
