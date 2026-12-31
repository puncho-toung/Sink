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
#include "../../aas/AASFile_router.h"

#include <algorithm>
#include <vector>

/*
============
idAASLocal::RunObstacleProbe

WP-AD0 (R2-A12): Read-only synthetic probe measuring stock SetObstacleState line-test
complexity on high-degree areas and single giant-cluster UpdateAreaRoutingCache reflood time.
Does not mutate live reachabilities, disableCount, routing caches, or travelSaturated.
============
*/
void idAASLocal::RunObstacleProbe( int areaOverride, float boxHalf ) const
{
	if( file == NULL )
	{
		gameLocal.Printf( "aasObstacleProbe: no AAS file loaded\n" );
		return;
	}
	const int numAreas = file->GetNumAreas();
	if( numAreas <= 1 )
	{
		gameLocal.Printf( "aasObstacleProbe: %s has no areas\n", file->GetName() );
		return;
	}
	if( boxHalf <= 0.0f )
	{
		boxHalf = 24.0f;
	}

	struct topArea_t
	{
		int areaNum;
		int inDeg;
		int outDeg;
		uint64 prod;
		int cluster;
	};
	topArea_t top[5] = {};
	int topCount = 0;

	const bool useFlat = file->HasFlatReach();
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
			for( const idReachability* rr = area.legacyRevReach; rr != NULL; rr = rr->rev_next )
			{
				inDeg++;
			}
			for( const idReachability* r = area.legacyReach; r != NULL; r = r->next )
			{
				outDeg++;
			}
		}
		const uint64 prod = ( uint64 )inDeg * ( uint64 )outDeg;
		if( topCount < 5 || prod > top[ topCount - 1 ].prod )
		{
			int pos = ( topCount < 5 ) ? topCount++ : 4;
			while( pos > 0 && prod > top[ pos - 1 ].prod )
			{
				top[ pos ] = top[ pos - 1 ];
				pos--;
			}
			top[ pos ].areaNum = a;
			top[ pos ].inDeg = inDeg;
			top[ pos ].outDeg = outDeg;
			top[ pos ].prod = prod;
			top[ pos ].cluster = area.cluster;
		}
	}

	int giantCluster = -1;
	int giantReachable = 0;
	const int numClusters = file->GetNumClusters();
	for( int c = 1; c < numClusters; c++ )
	{
		const int nr = file->GetCluster( c ).numReachableAreas;
		if( nr > giantReachable )
		{
			giantReachable = nr;
			giantCluster = c;
		}
	}

	gameLocal.Printf( "aasObstacleProbe: %s (areas=%d, clusters=%d, giantCluster=%d with %d reachable)\n",
					  file->GetName(), numAreas, numClusters, giantCluster, giantReachable );
	gameLocal.Printf( "  top-5 reachable areas by (inDeg * outDeg):\n" );
	for( int i = 0; i < topCount; i++ )
	{
		gameLocal.Printf( "    #%d area=%d cluster=%d in=%d out=%d in*out=%llu\n",
						  i + 1, top[i].areaNum, top[i].cluster, top[i].inDeg, top[i].outDeg,
						  ( unsigned long long )top[i].prod );
	}

	const int maxProdArea = ( topCount > 0 ) ? top[0].areaNum : 0;
	const int probeArea = ( areaOverride > 0 && areaOverride < numAreas ) ? areaOverride : maxProdArea;
	if( probeArea <= 0 )
	{
		gameLocal.Printf( "  probe1: no reachable area found\n" );
		return;
	}

	// Probe 1a: center box expanded by boundingBoxes[0] (exact AddObstacle + SetObstacleState loop, read-only)
	const aasArea_t& pArea = file->GetArea( probeArea );
	const idVec3 halfExt( boxHalf, boxHalf, boxHalf * 1.5f );
	const idBounds rawBounds( pArea.center - halfExt, pArea.center + halfExt );
	idBounds expBounds;
	expBounds[0] = rawBounds[0] - file->GetSettings().boundingBoxes[0][1];
	expBounds[1] = rawBounds[1] - file->GetSettings().boundingBoxes[0][0];

	idList<int> touchedAreas;
	uint64 revReachesVisited = 0;
	uint64 containsHits = 0;
	uint64 lineTests = 0;
	uint64 matchedReaches = 0;

	const uint64 p1StartUs = Sys_Microseconds();
	if( file->GetNumNodes() > 1 )
	{
		GetBoundsAreas_r( 1, expBounds, touchedAreas );
	}
	for( int i = 0; i < touchedAreas.Num(); i++ )
	{
		const int tAreaNum = touchedAreas[i];
		if( useFlat )
		{
			const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
			const aasReachCold_t* const reachCold = file->GetReachColdPtr();
			const uint32 revBegin = file->GetAreaRevReachBegin( tAreaNum );
			const uint32 revEnd = file->GetAreaRevReachEnd( tAreaNum );
			const uint32 rBegin = file->GetAreaReachBegin( tAreaNum );
			const uint32 rEnd = file->GetAreaReachEnd( tAreaNum );
			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				const uint32 reachId = revHot[rIdx].reachId;
				if( EffectiveReachTravelType( reachId, revHot[rIdx].travelType ) & TFL_INVALID )
				{
					continue;
				}
				revReachesVisited++;
				bool inside = false;
				const idVec3& revEndPos = reachCold[reachId].end;
				if( expBounds.ContainsPoint( revEndPos ) )
				{
					containsHits++;
					inside = true;
				}
				else
				{
					for( uint32 outId = rBegin; outId < rEnd; outId++ )
					{
						lineTests++;
						if( expBounds.LineIntersection( revEndPos, reachCold[outId].start ) )
						{
							inside = true;
							break;
						}
					}
				}
				if( inside )
				{
					matchedReaches++;
				}
			}
		}
		else
		{
			const aasArea_t* area = &file->GetArea( tAreaNum );
			for( const idReachability* rev_reach = area->legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
			{
				if( rev_reach->travelType & TFL_INVALID )
				{
					continue;
				}
				revReachesVisited++;
				bool inside = false;
				if( expBounds.ContainsPoint( rev_reach->end ) )
				{
					containsHits++;
					inside = true;
				}
				else
				{
					for( const idReachability* reach = area->legacyReach; reach != NULL; reach = reach->next )
					{
						lineTests++;
						if( expBounds.LineIntersection( rev_reach->end, reach->start ) )
						{
							inside = true;
							break;
						}
					}
				}
				if( inside )
				{
					matchedReaches++;
				}
			}
		}
	}
	const uint64 p1EndUs = Sys_Microseconds();
	const uint64 centerUs = ( p1EndUs > p1StartUs ) ? ( p1EndUs - p1StartUs ) : 0;
	g_aasLoadCensus.obstacleRegisterUs = centerUs;

	// Probe 1b: tiny 1u corner box at areaBounds[0] (unexpanded, testing probeArea directly for worst-case in * out line tests)
	const idBounds cornerBounds( pArea.bounds[0], pArea.bounds[0] + idVec3( 1.0f, 1.0f, 1.0f ) );
	uint64 worstRevVisited = 0;
	uint64 worstContainsHits = 0;
	uint64 worstLineTests = 0;
	uint64 worstMatched = 0;

	const uint64 p1wStartUs = Sys_Microseconds();
	if( useFlat )
	{
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();
		const uint32 revBegin = file->GetAreaRevReachBegin( probeArea );
		const uint32 revEnd = file->GetAreaRevReachEnd( probeArea );
		const uint32 rBegin = file->GetAreaReachBegin( probeArea );
		const uint32 rEnd = file->GetAreaReachEnd( probeArea );
		for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
		{
			const uint32 reachId = revHot[rIdx].reachId;
			if( EffectiveReachTravelType( reachId, revHot[rIdx].travelType ) & TFL_INVALID )
			{
				continue;
			}
			worstRevVisited++;
			bool inside = false;
			const idVec3& revEndPos = reachCold[reachId].end;
			if( cornerBounds.ContainsPoint( revEndPos ) )
			{
				worstContainsHits++;
				inside = true;
			}
			else
			{
				for( uint32 outId = rBegin; outId < rEnd; outId++ )
				{
					worstLineTests++;
					if( cornerBounds.LineIntersection( revEndPos, reachCold[outId].start ) )
					{
						inside = true;
						break;
					}
				}
			}
			if( inside )
			{
				worstMatched++;
			}
		}
	}
	else
	{
		for( const idReachability* rev_reach = pArea.legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
		{
			if( rev_reach->travelType & TFL_INVALID )
			{
				continue;
			}
			worstRevVisited++;
			bool inside = false;
			if( cornerBounds.ContainsPoint( rev_reach->end ) )
			{
				worstContainsHits++;
				inside = true;
			}
			else
			{
				for( const idReachability* reach = pArea.legacyReach; reach != NULL; reach = reach->next )
				{
					worstLineTests++;
					if( cornerBounds.LineIntersection( rev_reach->end, reach->start ) )
					{
						inside = true;
						break;
					}
				}
			}
			if( inside )
			{
				worstMatched++;
			}
		}
	}
	const uint64 p1wEndUs = Sys_Microseconds();
	const uint64 worstUs = ( p1wEndUs > p1wStartUs ) ? ( p1wEndUs - p1wStartUs ) : 0;

	gameLocal.Printf( "  probe1 [center, area=%d, boxHalf=%.1f]: areasTouched=%d revVisited=%llu containsHits=%llu lineTests=%llu matched=%llu obstacleRegisterUs=%llu (%.3f ms)\n",
					  probeArea, boxHalf, touchedAreas.Num(),
					  ( unsigned long long )revReachesVisited,
					  ( unsigned long long )containsHits,
					  ( unsigned long long )lineTests,
					  ( unsigned long long )matchedReaches,
					  ( unsigned long long )centerUs,
					  ( double )centerUs * 0.001 );
	gameLocal.Printf( "  probe1 [corner-1u, area=%d]: revVisited=%llu containsHits=%llu lineTests=%llu matched=%llu worstUs=%llu (%.3f ms)\n",
					  probeArea,
					  ( unsigned long long )worstRevVisited,
					  ( unsigned long long )worstContainsHits,
					  ( unsigned long long )worstLineTests,
					  ( unsigned long long )worstMatched,
					  ( unsigned long long )worstUs,
					  ( double )worstUs * 0.001 );

	// Probe 2: single giant-cluster area cache re-flood on temporary idRoutingCache(s)
	if( giantCluster <= 0 || giantReachable <= 0 || areaUpdate == NULL || zeroAreaTravelTimes == NULL )
	{
		gameLocal.Printf( "  probe2: skipped (giantCluster=%d, reachable=%d, routing=%s)\n",
						  giantCluster, giantReachable, ( areaUpdate != NULL ) ? "ready" : "uninitialized" );
		return;
	}

	// Select walk seed strictly from AREA_REACHABLE_WALK areas in giantCluster (highest inDeg, preferring probeArea
	// only if it is itself walk-reachable in giantCluster) and detect whether giantCluster has fly areas so air-only
	// om64k hubs are never flooded solely with walker flags.
	int walkFloodArea = 0;
	int walkBestInDeg = -1;
	int flyFloodArea = 0;
	int flyBestInDeg = -1;
	bool giantHasFly = false;

	for( int a = 1; a < numAreas; a++ )
	{
		const aasArea_t& area = file->GetArea( a );
		if( area.cluster != giantCluster )
		{
			continue;
		}
		if( area.flags & AREA_REACHABLE_FLY )
		{
			giantHasFly = true;
		}
		if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}
		int inDeg = 0;
		if( useFlat )
		{
			inDeg = ( int )file->GetAreaRevReachCount( a );
		}
		else
		{
			for( const idReachability* r = area.legacyRevReach; r != NULL; r = r->rev_next )
			{
				inDeg++;
			}
		}
		if( ( area.flags & AREA_REACHABLE_WALK ) && inDeg > walkBestInDeg )
		{
			walkBestInDeg = inDeg;
			walkFloodArea = a;
		}
		if( inDeg > flyBestInDeg )
		{
			flyBestInDeg = inDeg;
			flyFloodArea = a;
		}
	}

	if( file->GetArea( probeArea ).cluster == giantCluster )
	{
		if( file->GetArea( probeArea ).flags & AREA_REACHABLE_WALK )
		{
			walkFloodArea = probeArea;
		}
		if( file->GetArea( probeArea ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			flyFloodArea = probeArea;
		}
	}

	if( walkFloodArea <= 0 && flyFloodArea <= 0 )
	{
		gameLocal.Printf( "  probe2: no reachable area found in giantCluster=%d\n", giantCluster );
		return;
	}

	const int savedSat = travelSaturated;
	uint64 maxRefloodUs = 0;

	if( walkFloodArea > 0 )
	{
		idRoutingCache* tmp = new( TAG_AAS ) idRoutingCache( giantReachable );
		tmp->type = CACHETYPE_AREA;
		tmp->cluster = giantCluster;
		tmp->areaNum = walkFloodArea;
		tmp->startTravelTime = 1;
		tmp->travelFlags = TFL_WALK | TFL_AIR;

		const uint64 p2StartUs = Sys_Microseconds();
		UpdateAreaRoutingCache( tmp );
		const uint64 p2EndUs = Sys_Microseconds();
		const uint64 walkRefloodUs = ( p2EndUs > p2StartUs ) ? ( p2EndUs - p2StartUs ) : 0;

		int filledCount = 0;
		for( int k = 0; k < giantReachable; k++ )
		{
			if( tmp->travelTimes[k] != 0 )
			{
				filledCount++;
			}
		}
		delete tmp;

		if( walkRefloodUs > maxRefloodUs )
		{
			maxRefloodUs = walkRefloodUs;
		}
		gameLocal.Printf( "  probe2 [walk, giantCluster=%d, floodArea=%d]: numReachableAreas=%d filled=%d refloodUs=%llu (%.3f ms)%s\n",
						  giantCluster, walkFloodArea, giantReachable, filledCount,
						  ( unsigned long long )walkRefloodUs, ( double )walkRefloodUs * 0.001,
						  ( giantReachable >= 10 && filledCount * 10 < giantReachable ) ? " [WARN: low fill]" : "" );
	}

	if( giantHasFly && flyFloodArea > 0 )
	{
		idRoutingCache* tmp = new( TAG_AAS ) idRoutingCache( giantReachable );
		tmp->type = CACHETYPE_AREA;
		tmp->cluster = giantCluster;
		tmp->areaNum = flyFloodArea;
		tmp->startTravelTime = 1;
		tmp->travelFlags = TFL_WALK | TFL_FLY | TFL_AIR;

		const uint64 p2StartUs = Sys_Microseconds();
		UpdateAreaRoutingCache( tmp );
		const uint64 p2EndUs = Sys_Microseconds();
		const uint64 flyRefloodUs = ( p2EndUs > p2StartUs ) ? ( p2EndUs - p2StartUs ) : 0;

		int filledCount = 0;
		for( int k = 0; k < giantReachable; k++ )
		{
			if( tmp->travelTimes[k] != 0 )
			{
				filledCount++;
			}
		}
		delete tmp;

		if( flyRefloodUs > maxRefloodUs )
		{
			maxRefloodUs = flyRefloodUs;
		}
		gameLocal.Printf( "  probe2 [fly,  giantCluster=%d, floodArea=%d]: numReachableAreas=%d filled=%d refloodUs=%llu (%.3f ms)%s\n",
						  giantCluster, flyFloodArea, giantReachable, filledCount,
						  ( unsigned long long )flyRefloodUs, ( double )flyRefloodUs * 0.001,
						  ( giantReachable >= 10 && filledCount * 10 < giantReachable ) ? " [WARN: low fill]" : "" );
	}

	travelSaturated = savedSat;
	g_aasLoadCensus.giantClusterRefloodUs = maxRefloodUs;
	gameLocal.Printf( "  probe2 [summary]: giantClusterRefloodUs=%llu (%.3f ms)\n",
					  ( unsigned long long )maxRefloodUs, ( double )maxRefloodUs * 0.001 );
}

/*
============
AASObstacleProbe_Command_f
============
*/
void AASObstacleProbe_Command_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	idAASLocal* aas = static_cast<idAASLocal*>( gameLocal.GetAAS( aas_test.GetInteger() ) );
	if( aas == NULL )
	{
		gameLocal.Printf( "aasObstacleProbe: no AAS #%d loaded (aas_test)\n", aas_test.GetInteger() );
		return;
	}
	const int areaOverride = ( args.Argc() > 1 ) ? atoi( args.Argv( 1 ) ) : 0;
	const float boxHalf = ( args.Argc() > 2 ) ? ( float )atof( args.Argv( 2 ) ) : 24.0f;
	aas->RunObstacleProbe( areaOverride, boxHalf );
}

/*
============
HashFlatReachBytes

WP-AD3: 64-bit FNV-1a hash of immutable reachHot[], revReachHot[], and reachCold[] byte buffers.
============
*/
static uint64 HashFlatReachBytes( const idAASFile* file )
{
	uint64 h = 14695981039346656037ULL;
	auto feed = [&]( const void* ptr, size_t nbytes )
	{
		const byte* p = ( const byte* )ptr;
		for( size_t i = 0; i < nbytes; i++ )
		{
			h ^= ( uint64 )p[i];
			h *= 1099511628211ULL;
		}
	};
	const int numReach = file->GetNumReachabilities();
	uint64 totalRev = 0;
	for( int a = 0; a < file->GetNumAreas(); a++ )
	{
		totalRev += file->GetAreaRevReachCount( a );
	}
	if( numReach > 0 )
	{
		feed( file->GetReachHotPtr(), ( size_t )numReach * sizeof( aasReachHot_t ) );
		feed( file->GetReachColdPtr(), ( size_t )numReach * sizeof( aasReachCold_t ) );
	}
	if( totalRev > 0 )
	{
		feed( file->GetRevReachHotPtr(), ( size_t )totalRev * sizeof( aasRevReachHot_t ) );
	}
	return h;
}

/*
============
idAASLocal::RunFlatVerifyTest

WP-AD3: Automated Gate AAS-A verifier for the selected aas_test AAS.
Checks:
  1. idAASRouterMap build parity (walk & fly masks)
  2. GetWallQuads & GetWallEdges parity across up to 64 sampled reachable areas
  3. FindNearestGoal parity across up to 16 sampled reachable areas + lazy non-allocation check
  4. UpdateAreaRoutingCache & RouteToGoalAreaId parity across sampled pairs
  5. Active obstacle + zero-write immutability hash of reachHot[], revReachHot[], reachCold[]
============
*/
void idAASLocal::RunFlatVerifyTest()
{
	if( file == NULL )
	{
		gameLocal.Printf( "aasFlatTest: no AAS file loaded\n" );
		return;
	}
	if( !file->HasFlatReach() )
	{
		gameLocal.Printf( "aasFlatTest: %s is not using flat reachability (set aas_flatReach 1)\n", file->GetName() );
		return;
	}
	const int numAreas = file->GetNumAreas();
	if( numAreas <= 1 || areaUpdate == NULL || zeroAreaTravelTimes == NULL )
	{
		gameLocal.Printf( "aasFlatTest: %s has no routing data\n", file->GetName() );
		return;
	}

	const bool hasLegacy = file->HasLegacyReach();
	const bool verifyActive = hasLegacy && AAS_FlatReachVerifyEnabled();
	int routerMapsChecked = 0;
	int wallAreasChecked = 0;
	int findNearestChecked = 0;
	int cachesChecked = 0;
	int routePairsChecked = 0;
	int obsCachesChecked = 0;
	int obsMarkedCount = 0;

	// Collect reachable walk areas (fallback to any reachable area)
	idList<int> reachableAreas;
	for( int a = 1; a < numAreas; a++ )
	{
		if( file->GetArea( a ).flags & AREA_REACHABLE_WALK )
		{
			reachableAreas.Append( a );
		}
	}
	if( reachableAreas.Num() == 0 )
	{
		for( int a = 1; a < numAreas; a++ )
		{
			if( file->GetArea( a ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
			{
				reachableAreas.Append( a );
			}
		}
	}

	// -------------------------------------------------------------------------
	// 1. idAASRouterMap build parity (walk & fly masks)
	// -------------------------------------------------------------------------
	{
		const int masks[2] = { TFL_WALK | TFL_AIR, TFL_WALK | TFL_AIR | TFL_FLY };
		for( int m = 0; m < 2; m++ )
		{
			idAASRouterMap built;
			idStr err;
			if( !built.Build( file, masks[m], err ) )
			{
				common->Error( "aasFlatTest: routerMap build failed (mask=%d): %s", masks[m], err.c_str() );
			}
			if( built.reachId.Num() != built.edges.Num() )
			{
				common->Error( "aasFlatTest: routerMap reachId count mismatch (mask=%d): reachId=%d edges=%d",
							   masks[m], built.reachId.Num(), built.edges.Num() );
			}
			const uint32 numReach = ( uint32 )file->GetNumReachabilities();
			for( int e = 0; e < built.reachId.Num(); e++ )
			{
				if( built.reachId[e] >= numReach )
				{
					common->Error( "aasFlatTest: routerMap reachId out of range (mask=%d edge=%d rid=%u numReach=%u)",
								   masks[m], e, built.reachId[e], numReach );
				}
			}
			if( verifyActive )
			{
				routerMapsChecked++;
			}
		}
	}

	// -------------------------------------------------------------------------
	// 2. GetWallQuads & GetWallEdges parity across up to 64 sampled reachable areas
	// -------------------------------------------------------------------------
	if( reachableAreas.Num() > 0 )
	{
		const int sampleCount = Min( 64, reachableAreas.Num() );
		const int stride = Max( 1, reachableAreas.Num() / sampleCount );
		int flatEdges[512];
		aasWallQuad_t flatQuads[512];
		idList<byte> visitedFlat;
		idList<byte> visitedLeg;
		idList<int> queueFlat;
		idList<int> queueLeg;
		if( hasLegacy )
		{
			visitedFlat.AssureSize( numAreas, 0 );
			visitedLeg.AssureSize( numAreas, 0 );
		}

		const bool cacheDecides = cvarSystem->GetCVarBool( "ai_wallSharedEdges" ) || ( cvarSystem->GetCVarInteger( "ai_edge0Walls" ) >= 1 && cvarSystem->GetCVarBool( "ai_edge0WallProbe" ) );
		const bool edge0NoWall = !cacheDecides && ( cvarSystem->GetCVarInteger( "ai_edge0Walls" ) >= 1 );
		idList<int> legEdges;

		for( int s = 0; s < sampleCount; s++ )
		{
			const int a = reachableAreas[( s * stride ) % reachableAreas.Num()];
			const idBounds searchBounds = idBounds( file->GetArea( a ).center ).Expand( 256.0f );
			const int numFlatEdges = GetWallEdges( a, searchBounds, TFL_WALK, flatEdges, 512 );
			const int numFlatQuads = GetWallQuads( a, searchBounds, TFL_WALK, 24.0f, flatQuads, 512 );

			if( !hasLegacy )
			{
				continue;
			}

			// Verify BFS area visit sequence matches legacyReach exactly
			queueFlat.SetNum( 0 );
			queueLeg.SetNum( 0 );
			legEdges.SetNum( 0 );
			queueFlat.Append( a );
			queueLeg.Append( a );
			visitedFlat[a] = 1;
			visitedLeg[a] = 1;

			const aasReachHot_t* const reachHot = file->GetReachHotPtr();
			for( int q = 0; q < queueFlat.Num(); q++ )
			{
				const int cur = queueFlat[q];
				const uint32 rBegin = file->GetAreaReachBegin( cur );
				const uint32 rEnd = file->GetAreaReachEnd( cur );
				for( uint32 rid = rBegin; rid < rEnd; rid++ )
				{
					if( EffectiveReachTravelType( rid, reachHot[rid].travelType ) & TFL_WALK )
					{
						const int toArea = reachHot[rid].toAreaNum;
						if( !visitedFlat[toArea] && searchBounds.IntersectsBounds( file->GetArea( toArea ).bounds ) )
						{
							visitedFlat[toArea] = 1;
							queueFlat.Append( toArea );
						}
					}
				}
			}
			for( int q = 0; q < queueLeg.Num(); q++ )
			{
				const int cur = queueLeg[q];
				for( const idReachability* r = file->GetArea( cur ).legacyReach; r != NULL; r = r->next )
				{
					if( r->travelType & TFL_WALK )
					{
						if( !visitedLeg[r->toAreaNum] && searchBounds.IntersectsBounds( file->GetArea( r->toAreaNum ).bounds ) )
						{
							visitedLeg[r->toAreaNum] = 1;
							queueLeg.Append( r->toAreaNum );
						}
					}
				}
			}
			if( queueFlat.Num() != queueLeg.Num() )
			{
				common->Error( "aasFlatTest: wall BFS count mismatch area=%d flat=%d legacy=%d", a, queueFlat.Num(), queueLeg.Num() );
			}
			const float step = file->GetSettings().maxStepHeight;
			const aasReachCold_t* const reachCold = file->GetReachColdPtr();
			for( int q = 0; q < queueFlat.Num(); q++ )
			{
				if( queueFlat[q] != queueLeg[q] )
				{
					common->Error( "aasFlatTest: wall BFS order mismatch area=%d idx=%d flat=%d legacy=%d", a, q, queueFlat[q], queueLeg[q] );
				}
				const int u = queueFlat[q];
				const aasArea_t& uArea = file->GetArea( u );
				const uint32 rBegin = file->GetAreaReachBegin( u );
				const uint32 rEnd = file->GetAreaReachEnd( u );
				for( int fi = 0; fi < uArea.numFaces; fi++ )
				{
					const aasFace_t& face = file->GetFace( abs( file->GetFaceIndex( uArea.firstFace + fi ) ) );
					if( !( face.flags & FACE_FLOOR ) )
					{
						continue;
					}
					for( int ei = 0; ei < face.numEdges; ei++ )
					{
						const int edge1Num = file->GetEdgeIndex( face.firstEdge + ei );
						const int absEdge1Num = abs( edge1Num );

						// 2a: edge used by reachability
						bool flatUsed = false;
						for( uint32 rid = rBegin; rid < rEnd; rid++ )
						{
							if( ( EffectiveReachTravelType( rid, reachHot[rid].travelType ) & TFL_WALK ) && reachCold[rid].edgeNum == absEdge1Num )
							{
								flatUsed = true;
								break;
							}
						}
						bool legUsed = false;
						for( const idReachability* r = uArea.legacyReach; r != NULL; r = r->next )
						{
							if( ( r->travelType & TFL_WALK ) && r->edgeNum == absEdge1Num )
							{
								legUsed = true;
								break;
							}
						}
						if( flatUsed != legUsed )
						{
							common->Error( "aasFlatTest: wall usedByReach mismatch area=%d edge=%d flat=%d legacy=%d", u, absEdge1Num, ( int )flatUsed, ( int )legUsed );
						}

						// 2b: EdgeSharedWithWalkArea
						const bool flatShared = EdgeSharedWithWalkArea( u, absEdge1Num, TFL_WALK );
						bool legShared = false;
						for( const idReachability* r = uArea.legacyReach; r != NULL && !legShared; r = r->next )
						{
							if( !( r->travelType & TFL_WALK ) )
							{
								continue;
							}
							const aasArea_t& toA = file->GetArea( r->toAreaNum );
							for( int tf = 0; tf < toA.numFaces && !legShared; tf++ )
							{
								const aasFace_t& tFace = file->GetFace( abs( file->GetFaceIndex( toA.firstFace + tf ) ) );
								if( !( tFace.flags & FACE_FLOOR ) )
								{
									continue;
								}
								for( int te = 0; te < tFace.numEdges; te++ )
								{
									if( abs( file->GetEdgeIndex( tFace.firstEdge + te ) ) == absEdge1Num )
									{
										legShared = true;
										break;
									}
								}
							}
						}
						if( flatShared != legShared )
						{
							common->Error( "aasFlatTest: wall EdgeSharedWithWalkArea mismatch area=%d edge=%d flat=%d legacy=%d", u, absEdge1Num, ( int )flatShared, ( int )legShared );
						}

						// 2c: EdgeEndsAtEdge0Reach
						const int flatEnds = EdgeEndsAtEdge0Reach( u, edge1Num );
						const aasEdge_t& edge = file->GetEdge( absEdge1Num );
						int legEnds = 0;
						for( int e = 0; e < 2; e++ )
						{
							const idVec3& v = file->GetVertex( edge.vertexNum[e] );
							for( const idReachability* r = uArea.legacyReach; r != NULL && !( legEnds & ( 1 << e ) ); r = r->next )
							{
								if( r->travelType == TFL_WALK && r->edgeNum == 0 && ( r->start.ToVec2() - v.ToVec2() ).LengthSqr() <= 1.0f && idMath::Fabs( r->start.z - v.z ) <= step )
								{
									legEnds |= ( 1 << e );
								}
							}
							for( const idReachability* r = uArea.legacyRevReach; r != NULL && !( legEnds & ( 1 << e ) ); r = r->rev_next )
							{
								if( r->travelType == TFL_WALK && r->edgeNum == 0 && ( r->end.ToVec2() - v.ToVec2() ).LengthSqr() <= 1.0f && idMath::Fabs( r->end.z - v.z ) <= step )
								{
									legEnds |= ( 1 << e );
								}
							}
						}
						if( flatEnds != legEnds )
						{
							common->Error( "aasFlatTest: wall EdgeEndsAtEdge0Reach mismatch area=%d edge=%d flat=%d legacy=%d", u, edge1Num, flatEnds, legEnds );
						}

						// 2d: collect legacy GetWallEdges entry for bit-for-bit edge list parity
						if( legEdges.Num() < 512 && !legUsed )
						{
							bool sharedInArea = false;
							for( int k = 0; k < uArea.numFaces && !sharedInArea; k++ )
							{
								if( k == fi )
								{
									continue;
								}
								const aasFace_t& face2 = file->GetFace( abs( file->GetFaceIndex( uArea.firstFace + k ) ) );
								if( !( face2.flags & FACE_FLOOR ) )
								{
									continue;
								}
								for( int l = 0; l < face2.numEdges; l++ )
								{
									if( abs( file->GetEdgeIndex( face2.firstEdge + l ) ) == absEdge1Num )
									{
										sharedInArea = true;
										break;
									}
								}
							}
							if( !sharedInArea )
							{
								bool keepEdge = true;
								if( cacheDecides )
								{
									const aasAreaWalls_t& walls = areaWalls[u];
									keepEdge = false;
									for( int k = 0; k < walls.numQuads; k++ )
									{
										if( wallQuads[walls.firstQuad + k].edgeNum == edge1Num )
										{
											keepEdge = true;
											break;
										}
									}
								}
								else if( edge0NoWall && legEnds != 0 )
								{
									keepEdge = false;
								}
								if( keepEdge )
								{
									legEdges.AddUnique( edge1Num );
								}
							}
						}
					}
				}
			}

			if( legEdges.Num() != numFlatEdges || ( numFlatEdges > 0 && memcmp( legEdges.Ptr(), flatEdges, ( size_t )numFlatEdges * sizeof( int ) ) != 0 ) )
			{
				common->Error( "aasFlatTest: GetWallEdges mismatch area=%d flat=%d legacy=%d", a, numFlatEdges, legEdges.Num() );
			}

			// Verify wallQuad deduplicated count over legacy BFS matches GetWallQuads exactly
			idList<int> legQuadEdges;
			for( int q = 0; q < queueLeg.Num(); q++ )
			{
				const aasAreaWalls_t& walls = areaWalls[queueLeg[q]];
				for( int wi = 0; wi < walls.numQuads; wi++ )
				{
					const int eNum = wallQuads[walls.firstQuad + wi].edgeNum;
					legQuadEdges.AddUnique( eNum );
				}
			}
			if( legQuadEdges.Num() != numFlatQuads )
			{
				common->Error( "aasFlatTest: GetWallQuads count mismatch area=%d flat=%d legacy=%d", a, numFlatQuads, legQuadEdges.Num() );
			}

			for( int q = 0; q < queueFlat.Num(); q++ )
			{
				visitedFlat[queueFlat[q]] = 0;
				visitedLeg[queueLeg[q]] = 0;
			}
			wallAreasChecked++;
		}
	}

	// -------------------------------------------------------------------------
	// 3. FindNearestGoal parity across up to 16 sampled reachable areas
	//    (MUST run before UpdateAreaRoutingCache to verify lazy non-allocation!)
	// -------------------------------------------------------------------------
	if( reachableAreas.Num() > 0 )
	{
		class idAASFlatTestCallback : public idAASCallback
		{
		public:
			int startArea;
			virtual bool TestArea( const idAAS* aasPtr, int areaNum )
			{
				( void )aasPtr;
				return ( areaNum != startArea ) && ( ( ( ( uint32 )areaNum * 2654435761u ) >> 24 ) < 32u );
			}
		};

		const bool wasUnallocated = ( areaTravelTimes == NULL );
		const int savedSat = travelSaturated;
		const int sampleCount = Min( 16, reachableAreas.Num() );
		const int stride = Max( 1, reachableAreas.Num() / sampleCount );
		const bool saturate = aas_saturateTravelTime.GetBool();
		const int flagSets[2] = { TFL_WALK | TFL_AIR, TFL_WALK | TFL_FLY | TFL_AIR };

		idList<unsigned short> legGoalTT;
		idList<idRoutingUpdate> legUpdates;
		if( hasLegacy )
		{
			legGoalTT.SetNum( numAreas );
			legUpdates.SetNum( numAreas );
		}

		for( int fs = 0; fs < 2; fs++ )
		{
		const int flags = flagSets[fs];
		const int badFlags = ~flags;
		for( int s = 0; s < sampleCount; s++ )
		{
			const int startArea = reachableAreas[( s * stride ) % reachableAreas.Num()];
			const idVec3 startOrg = AreaCenter( startArea );
			const idVec3 targetOrg = startOrg + idVec3( 256.0f, 128.0f, 0.0f );

			aasObstacle_t obs;
			obs.absBounds = idBounds( startOrg + idVec3( 64.0f, 0.0f, 0.0f ) ).Expand( 16.0f );

			idAASFlatTestCallback cb;
			cb.startArea = startArea;

			aasGoal_t flatGoal;
			const bool flatFound = FindNearestGoal( flatGoal, startArea, startOrg, targetOrg, flags, &obs, 1, cb );

			if( wasUnallocated && areaTravelTimes != NULL )
			{
				common->Error( "aasFlatTest: FindNearestGoal allocated areaTravelTimes[] while lazy!" );
			}

			if( !hasLegacy )
			{
				continue;
			}

			// Local legacy FindNearestGoal pass on legacyReach
			aasObstacle_t legObs = obs;
			legObs.expAbsBounds[0] = legObs.absBounds[0] - file->GetSettings().boundingBoxes[0][1];
			legObs.expAbsBounds[1] = legObs.absBounds[1] - file->GetSettings().boundingBoxes[0][0];

			memset( legGoalTT.Ptr(), 0, ( size_t )numAreas * sizeof( unsigned short ) );
			for( int u = 0; u < numAreas; u++ )
			{
				legUpdates[u].next = NULL;
				legUpdates[u].prev = NULL;
				legUpdates[u].isInList = false;
			}

			const float targetDist = ( targetOrg - startOrg ).Length();
			idRoutingUpdate* curUp = &legUpdates[startArea];
			curUp->areaNum = startArea;
			curUp->tmpTravelTime = 0;
			curUp->start = startOrg;
			curUp->next = NULL;
			curUp->prev = NULL;
			idRoutingUpdate* listStart = curUp;
			idRoutingUpdate* listEnd = curUp;
			unsigned short bestTT = 0;
			int bestArea = 0;

			while( listStart != NULL )
			{
				curUp = listStart;
				if( curUp->next != NULL )
				{
					curUp->next->prev = NULL;
				}
				else
				{
					listEnd = NULL;
				}
				listStart = curUp->next;
				curUp->isInList = false;

				if( bestTT && curUp->tmpTravelTime >= bestTT )
				{
					continue;
				}

				for( const idReachability* r = file->GetArea( curUp->areaNum ).legacyReach; r != NULL; r = r->next )
				{
					if( r->travelType & badFlags )
					{
						continue;
					}
					const int nextA = r->toAreaNum;
					const aasArea_t* nextArea = &file->GetArea( nextA );
					if( nextArea->travelFlags & badFlags )
					{
						continue;
					}
					unsigned short t = ClampTravelTime( curUp->tmpTravelTime +
														AreaTravelTimeNoStat( curUp->areaNum, curUp->start, r->start, saturate ) +
														r->travelTime, saturate );
					idVec3 v1 = r->end - curUp->start;
					v1.Normalize();
					const idVec3 v2 = targetOrg - curUp->start;
					const idVec3 p = curUp->start + ( v2 * v1 ) * v1;
					int j;
					for( j = 0; j < 3; j++ )
					{
						if( ( p[j] > curUp->start[j] + 0.1f && p[j] > r->end[j] + 0.1f ) ||
								( p[j] < curUp->start[j] - 0.1f && p[j] < r->end[j] - 0.1f ) )
						{
							break;
						}
					}
					const float dist = ( j >= 3 ) ? ( targetOrg - p ).Length() : ( targetOrg - r->end ).Length();
					if( dist < targetDist )
					{
						if( saturate )
						{
							const float penalty = ( targetDist - dist ) * 10.0f;
							t = ClampTravelTime( t + ( int )Min( penalty, 65536.0f ), true );
						}
						else
						{
							t = ( unsigned short )( ( float )t + ( targetDist - dist ) * 10.0f );
						}
					}
					if( bestTT && t >= bestTT )
					{
						continue;
					}
					if( legGoalTT[nextA] && t >= legGoalTT[nextA] )
					{
						continue;
					}
					if( legObs.expAbsBounds.LineIntersection( curUp->start, r->end ) )
					{
						continue;
					}
					legGoalTT[nextA] = t;
					idRoutingUpdate* nextUp = &legUpdates[nextA];
					nextUp->areaNum = nextA;
					nextUp->tmpTravelTime = t;
					nextUp->start = r->end;
					if( ( badFlags & TFL_FLY ) && ( nextArea->flags & AREA_LEDGE ) )
					{
						nextUp->tmpTravelTime = ClampTravelTime( nextUp->tmpTravelTime + LEDGE_TRAVELTIME_PANALTY, saturate );
					}
					if( !nextUp->isInList )
					{
						nextUp->next = NULL;
						nextUp->prev = listEnd;
						if( listEnd != NULL )
						{
							listEnd->next = nextUp;
						}
						else
						{
							listStart = nextUp;
						}
						listEnd = nextUp;
						nextUp->isInList = true;
					}
					if( !( nextArea->flags & AREA_LEDGE ) )
					{
						t += AreaTravelTimeNoStat( nextA, r->end, nextArea->center, saturate );
						if( !bestTT || t < bestTT )
						{
							if( cb.TestArea( this, nextA ) )
							{
								bestTT = t;
								bestArea = nextA;
							}
						}
					}
				}
			}

			const bool legFound = ( bestArea != 0 );
			if( flatFound != legFound || ( flatFound && ( flatGoal.areaNum != bestArea || flatGoal.origin != AreaCenter( bestArea ) ) ) )
			{
				common->Error( "aasFlatTest: FindNearestGoal mismatch startArea=%d flags=0x%x flat=(found=%d area=%d) legacy=(found=%d area=%d)",
							   startArea, flags, ( int )flatFound, flatGoal.areaNum, ( int )legFound, bestArea );
			}
			findNearestChecked++;
		}
		}
		travelSaturated = savedSat;
	}

	// Helper: compare flat UpdateAreaRoutingCache vs fresh legacy UpdateAreaRoutingCache on a cluster/area
	auto verifyClusterCacheParity = [&]( int clusterNum, int goalArea, int travelFlags, const char* tag )
	{
		if( clusterNum <= 0 || clusterNum >= file->GetNumClusters() )
		{
			return;
		}
		const int numReachable = file->GetCluster( clusterNum ).numReachableAreas;
		if( numReachable <= 0 )
		{
			return;
		}

		idRoutingCache* flatCache = new( TAG_AAS ) idRoutingCache( numReachable );
		flatCache->type = CACHETYPE_AREA;
		flatCache->cluster = clusterNum;
		flatCache->areaNum = goalArea;
		flatCache->startTravelTime = 1;
		flatCache->travelFlags = travelFlags;
		UpdateAreaRoutingCache( flatCache );

		if( hasLegacy )
		{
			idRoutingCache* legCache = new( TAG_AAS ) idRoutingCache( numReachable );
			legCache->type = CACHETYPE_AREA;
			legCache->cluster = clusterNum;
			legCache->areaNum = goalArea;
			legCache->startTravelTime = 1;
			legCache->travelFlags = travelFlags;

			const bool saturate = aas_saturateTravelTime.GetBool();
			const int badTravelFlags = ~travelFlags;
			const int startClusterArea = ClusterAreaNum( clusterNum, goalArea );
			if( startClusterArea < numReachable )
			{
				idList<idRoutingUpdate> legUpdate;
				idList<idVec3> prevStart;
				idList<byte> hasPrevStart;
				legUpdate.SetNum( numReachable );
				prevStart.SetNum( numReachable );
				hasPrevStart.SetNum( numReachable );
				for( int u = 0; u < numReachable; u++ )
				{
					legUpdate[u].next = NULL;
					legUpdate[u].prev = NULL;
					legUpdate[u].isInList = false;
				}
				memset( hasPrevStart.Ptr(), 0, ( size_t )numReachable );

				legCache->travelTimes[startClusterArea] = legCache->startTravelTime;
				idRoutingUpdate* curUp = &legUpdate[startClusterArea];
				curUp->areaNum = goalArea;
				curUp->tmpTravelTime = legCache->startTravelTime;
				curUp->next = NULL;
				curUp->prev = NULL;
				idRoutingUpdate* listStart = curUp;
				idRoutingUpdate* listEnd = curUp;

				while( listStart != NULL )
				{
					curUp = listStart;
					if( curUp->next != NULL )
					{
						curUp->next->prev = NULL;
					}
					else
					{
						listEnd = NULL;
					}
					listStart = curUp->next;
					curUp->isInList = false;

					const int curClusterArea = ClusterAreaNum( clusterNum, curUp->areaNum );
					const bool curHasStart = ( hasPrevStart[curClusterArea] != 0 );
					const idVec3 curStartPt = curHasStart ? prevStart[curClusterArea] : vec3_origin;

					for( const idReachability* rev = file->GetArea( curUp->areaNum ).legacyRevReach; rev != NULL; rev = rev->rev_next )
					{
						if( rev->travelType & badTravelFlags )
						{
							continue;
						}
						const int nextAreaNum = rev->fromAreaNum;
						const aasArea_t* nextArea = &file->GetArea( nextAreaNum );
						if( nextArea->travelFlags & badTravelFlags )
						{
							continue;
						}
						const int nextCluster = nextArea->cluster;
						if( nextCluster > 0 && nextCluster != clusterNum )
						{
							continue;
						}
						const int nextClusterArea = ClusterAreaNum( clusterNum, nextAreaNum );
						if( nextClusterArea >= numReachable )
						{
							continue;
						}
						const unsigned short inAreaTime = curHasStart ? AreaTravelTimeNoStat( curUp->areaNum, curStartPt, rev->end, areaTravelTimeSaturate ) : 0;
						const unsigned short t = ClampTravelTime( curUp->tmpTravelTime + inAreaTime + rev->travelTime, saturate );
						if( !legCache->travelTimes[nextClusterArea] || t < legCache->travelTimes[nextClusterArea] )
						{
							legCache->travelTimes[nextClusterArea] = t;
							legCache->reachabilities[nextClusterArea] = rev->number;
							idRoutingUpdate* nextUp = &legUpdate[nextClusterArea];
							nextUp->areaNum = nextAreaNum;
							nextUp->tmpTravelTime = t;
							prevStart[nextClusterArea] = rev->start;
							hasPrevStart[nextClusterArea] = 1;
							if( ( badTravelFlags & TFL_FLY ) && ( nextArea->flags & AREA_LEDGE ) )
							{
								nextUp->tmpTravelTime = ClampTravelTime( nextUp->tmpTravelTime + LEDGE_TRAVELTIME_PANALTY, saturate );
							}
							if( !nextUp->isInList )
							{
								nextUp->next = NULL;
								nextUp->prev = listEnd;
								if( listEnd != NULL )
								{
									listEnd->next = nextUp;
								}
								else
								{
									listStart = nextUp;
								}
								listEnd = nextUp;
								nextUp->isInList = true;
							}
						}
					}
				}
			}

			for( int k = 0; k < numReachable; k++ )
			{
				if( flatCache->travelTimes[k] != legCache->travelTimes[k] ||
						flatCache->reachabilities[k] != legCache->reachabilities[k] )
				{
					const unsigned fTT = ( unsigned )flatCache->travelTimes[k];
					const unsigned fR = ( unsigned )flatCache->reachabilities[k];
					const unsigned lTT = ( unsigned )legCache->travelTimes[k];
					const unsigned lR = ( unsigned )legCache->reachabilities[k];
					delete legCache;
					delete flatCache;
					common->Error( "aasFlatTest: UpdateAreaRoutingCache (%s) mismatch cluster=%d goal=%d idx=%d flat=(tt=%u r=%u) legacy=(tt=%u r=%u)",
								   tag, clusterNum, goalArea, k, fTT, fR, lTT, lR );
				}
			}
			delete legCache;
		}
		delete flatCache;
	};

	// -------------------------------------------------------------------------
	// 4. UpdateAreaRoutingCache & RouteToGoalAreaId parity across sampled pairs
	// -------------------------------------------------------------------------
	if( reachableAreas.Num() > 0 )
	{
		const int savedSat = travelSaturated;
		const int cacheGoals = Min( 8, reachableAreas.Num() );
		const int goalStride = Max( 1, reachableAreas.Num() / cacheGoals );
		const int flagSets[2] = { TFL_WALK | TFL_AIR, TFL_WALK | TFL_FLY | TFL_AIR };
		for( int fs = 0; fs < 2; fs++ )
		{
			for( int g = 0; g < cacheGoals; g++ )
			{
				const int goalA = reachableAreas[( g * goalStride ) % reachableAreas.Num()];
				int cNum = file->GetArea( goalA ).cluster;
				if( cNum < 0 )
				{
					cNum = file->GetPortal( -cNum ).clusters[0];
				}
				verifyClusterCacheParity( cNum, goalA, flagSets[fs], ( fs == 0 ) ? "walk" : "fly" );
				if( hasLegacy )
				{
					cachesChecked++;
				}
			}
		}

		const int pairCount = Min( 16, reachableAreas.Num() );
		const int pairStride = Max( 1, reachableAreas.Num() / pairCount );
		for( int fs = 0; fs < 2; fs++ )
		{
			for( int p = 0; p < pairCount; p++ )
			{
				const int fromA = reachableAreas[( p * pairStride ) % reachableAreas.Num()];
				const int toA = reachableAreas[( ( p + 1 ) * pairStride ) % reachableAreas.Num()];
				int tt = 0;
				uint32 rid = AAS_REACH_NONE;
				const bool ok = RouteToGoalAreaId( fromA, AreaCenter( fromA ), toA, flagSets[fs], tt, rid );
				if( ok && fromA != toA )
				{
					aasReachInfo_t info;
					if( rid == AAS_REACH_NONE || !GetReachabilityInfo( rid, info ) || info.fromAreaNum != fromA )
					{
						common->Error( "aasFlatTest: RouteToGoalAreaId returned invalid reachId=%u for %d -> %d (flags=0x%x)", rid, fromA, toA, flagSets[fs] );
					}
				}
				routePairsChecked++;
			}
		}
		travelSaturated = savedSat;
	}

	// -------------------------------------------------------------------------
	// 5. Active obstacle + zero-write immutability test
	// -------------------------------------------------------------------------
	const uint64 hashBefore = HashFlatReachBytes( file );

	int obsArea = 0;
	int obsFromArea = 0;
	int obsGoalArea = 0;
	for( int i = 0; i < reachableAreas.Num(); i++ )
	{
		const int a = reachableAreas[i];
		if( file->GetArea( a ).cluster <= 0 )
		{
			continue;
		}
		if( file->GetAreaRevReachCount( a ) == 0 || file->GetAreaReachCount( a ) == 0 )
		{
			continue;
		}
		const uint32 revBegin = file->GetAreaRevReachBegin( a );
		const uint32 revEnd = file->GetAreaRevReachEnd( a );
		const uint32 rBegin = file->GetAreaReachBegin( a );
		const uint32 rEnd = file->GetAreaReachEnd( a );
		int candFrom = 0;
		for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
		{
			const aasRevReachHot_t& rev = file->GetRevReachHot( rIdx );
			if( rev.fromAreaNum != a && ( EffectiveReachTravelType( rev.reachId, rev.travelType ) & TFL_WALK ) &&
					file->GetArea( rev.fromAreaNum ).cluster == file->GetArea( a ).cluster )
			{
				candFrom = rev.fromAreaNum;
				break;
			}
		}
		int candGoal = 0;
		for( uint32 rid = rBegin; rid < rEnd; rid++ )
		{
			const aasReachHot_t& hot = file->GetReachHot( rid );
			if( hot.toAreaNum != a && hot.toAreaNum != candFrom &&
					( EffectiveReachTravelType( rid, hot.travelType ) & TFL_WALK ) &&
					file->GetArea( hot.toAreaNum ).cluster == file->GetArea( a ).cluster )
			{
				candGoal = hot.toAreaNum;
				break;
			}
		}
		if( candFrom > 0 && candGoal > 0 )
		{
			obsArea = a;
			obsFromArea = candFrom;
			obsGoalArea = candGoal;
			break;
		}
	}

	if( obsArea > 0 )
	{
		const int savedSat = travelSaturated;
		const idBounds obsBox = idBounds( file->GetArea( obsArea ).center ).Expand( 24.0f );

		// Snapshot pre-test dynamic obstacle state so the live map is restored after verifying immutability
		const idList<uint16, TAG_AAS> savedDisable = reachDisableCount;
		const idList<uint64, TAG_AAS> savedBits = disabledReachBits;
		const int savedActiveBlocked = activeBlockedReaches;
		struct savedLegacyReach_t
		{
			idReachability* ptr;
			int travelType;
			byte disableCount;
		};
		idList<savedLegacyReach_t> savedLegacy;
		const bool verifyLegacyObs = verifyActive && !AAS_ObstacleFixActive();
		idList<int> obsTouchedAreas;
		{
			idBounds expObs;
			expObs[0] = obsBox[0] - file->GetSettings().boundingBoxes[0][1];
			expObs[1] = obsBox[1] - file->GetSettings().boundingBoxes[0][0];
			GetBoundsAreas_r( 1, expObs, obsTouchedAreas );
		}
		if( verifyLegacyObs )
		{
			for( int i = 0; i < obsTouchedAreas.Num(); i++ )
			{
				for( idReachability* rev = file->GetArea( obsTouchedAreas[i] ).legacyRevReach; rev != NULL; rev = rev->rev_next )
				{
					savedLegacyReach_t s;
					s.ptr = rev;
					s.travelType = rev->travelType;
					s.disableCount = rev->disableCount;
					savedLegacy.Append( s );
				}
			}
		}

		const aasHandle_t handle = AddObstacle( obsBox );
		if( AAS_ObstacleFixActive() )
		{
			const int totalR = GetTotalReachCount();
			for( int i = 0; i < totalR; i++ )
			{
				const bool wasSet = ( ( i >> 6 ) < savedBits.Num() ) && ( ( ( savedBits[i >> 6] >> ( i & 63 ) ) & 1ull ) != 0 );
				if( IsReachDynDisabled( ( uint32 )i ) && !wasSet )
				{
					obsMarkedCount++;
				}
			}
		}
		int tObs = 0;
		uint32 rObs = AAS_REACH_NONE;
		const bool okObs = RouteToGoalAreaId( obsFromArea, AreaCenter( obsFromArea ), obsGoalArea, TFL_WALK | TFL_AIR, tObs, rObs );
		if( okObs && rObs != AAS_REACH_NONE )
		{
			aasReachInfo_t info;
			if( !GetReachabilityInfo( rObs, info ) || info.fromAreaNum != obsFromArea )
			{
				common->Error( "aasFlatTest: obstacle-add RouteToGoalAreaId invalid reachId=%u", rObs );
			}
		}
		if( verifyLegacyObs )
		{
			verifyClusterCacheParity( file->GetArea( obsArea ).cluster, obsGoalArea, TFL_WALK | TFL_AIR, "obstacle-add" );
			obsCachesChecked++;
		}

		RemoveObstacle( handle );
		if( !AAS_ObstacleFixActive() )
		{
			const int totalR = GetTotalReachCount();
			for( int i = 0; i < totalR; i++ )
			{
				const bool wasSet = ( ( i >> 6 ) < savedBits.Num() ) && ( ( ( savedBits[i >> 6] >> ( i & 63 ) ) & 1ull ) != 0 );
				if( IsReachDynDisabled( ( uint32 )i ) && !wasSet )
				{
					obsMarkedCount++;
				}
			}
		}
		int tAfter = 0;
		uint32 rAfter = AAS_REACH_NONE;
		const bool okAfter = RouteToGoalAreaId( obsFromArea, AreaCenter( obsFromArea ), obsGoalArea, TFL_WALK | TFL_AIR, tAfter, rAfter );
		if( okAfter && rAfter != AAS_REACH_NONE )
		{
			aasReachInfo_t info;
			if( !GetReachabilityInfo( rAfter, info ) || info.fromAreaNum != obsFromArea )
			{
				common->Error( "aasFlatTest: obstacle-remove RouteToGoalAreaId invalid reachId=%u", rAfter );
			}
		}
		if( verifyLegacyObs )
		{
			verifyClusterCacheParity( file->GetArea( obsArea ).cluster, obsGoalArea, TFL_WALK | TFL_AIR, "obstacle-remove" );
			obsCachesChecked++;
		}

		const uint64 hashAfterObs = HashFlatReachBytes( file );
		if( hashAfterObs != hashBefore )
		{
			common->Error( "aasFlatTest: idAASFile flat reachability mutated! before=0x%016llx after=0x%016llx",
						   ( unsigned long long )hashBefore, ( unsigned long long )hashAfterObs );
		}

		// Restore pre-test obstacle arrays & caches across every touched area so live gameplay stays clean
		reachDisableCount = savedDisable;
		disabledReachBits = savedBits;
		activeBlockedReaches = savedActiveBlocked;
		for( int i = 0; i < savedLegacy.Num(); i++ )
		{
			savedLegacy[i].ptr->travelType = savedLegacy[i].travelType;
			savedLegacy[i].ptr->disableCount = savedLegacy[i].disableCount;
		}
		for( int i = 0; i < obsTouchedAreas.Num(); i++ )
		{
			RemoveRoutingCacheUsingArea( obsTouchedAreas[i] );
		}
		RemoveRoutingCacheUsingArea( obsArea );
		travelSaturated = savedSat;
	}

	const uint64 hashAfter = HashFlatReachBytes( file );
	if( hashAfter != hashBefore )
	{
		common->Error( "aasFlatTest: idAASFile flat reachability mutated! before=0x%016llx after=0x%016llx",
					   ( unsigned long long )hashBefore, ( unsigned long long )hashAfter );
	}

	if( verifyActive )
	{
		gameLocal.Printf( "aasFlatTest: PASS (routerMap=%d checked 0 diffs, wallQuads=%d areas 0 diffs, findNearest=%d queries 0 diffs, clusterCache=%d floods 0 diffs, routeSanity=%d pairs, obstacle=%d caches %d reachesMarked 0 diffs, immutableHash=0x%016llx MATCH)\n",
						  routerMapsChecked, wallAreasChecked, findNearestChecked, cachesChecked, routePairsChecked, obsCachesChecked, obsMarkedCount,
						  ( unsigned long long )hashAfter );
	}
	else
	{
		gameLocal.Printf( "aasFlatTest: PARTIAL (legacy parity SKIPPED: load with +set aas_flatReachVerify 1; routeSanity=%d pairs, obstacleMarked=%d, immutableHash=0x%016llx MATCH)\n",
						  routePairsChecked, obsMarkedCount, ( unsigned long long )hashAfter );
	}
}

/*
============
AASFlatTest_Command_f
============
*/
void AASFlatTest_Command_f( const idCmdArgs& args )
{
	( void )args;
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	idAASLocal* aas = static_cast<idAASLocal*>( gameLocal.GetAAS( aas_test.GetInteger() ) );
	if( aas == NULL )
	{
		gameLocal.Printf( "aasFlatTest: no AAS #%d loaded (aas_test)\n", aas_test.GetInteger() );
		return;
	}
	aas->RunFlatVerifyTest();
}


/*
============
idAASLocal::RunC2GateTest

WP-AD6: Automated Gate C2 verification harness (sampled walk/fly pairs, portal starts/goals
with aas_runtimeFixes 0/1, dynamic portal seal + shut goal via SetAreaStateOwned, dry<->water,
and cluster-0 / boundary guards).
============
*/
bool idAASLocal::RunC2GateTest( const idCmdArgs& args )
{
	const bool verbose = ( args.Argc() > 2 && idStr::Icmp( args.Argv( 2 ), "verbose" ) == 0 ) ||
						 ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "verbose" ) == 0 );
	if( file == NULL )
	{
		gameLocal.Printf( "WP-AD6 GATE C2: FAIL (no AAS file)\n" );
		return false;
	}
	if( !connBuilt )
	{
		SetupConnectivity();
	}
	if( !connBuilt )
	{
		gameLocal.Printf( "WP-AD6 GATE C2: FAIL (C2 connectivity not built)\n" );
		return false;
	}

	struct scopedC2CvarGuard_t
	{
		bool	savedReject;
		bool	savedVerify;
		bool	savedRuntimeFixes;
		bool	savedVerifyingFlag;
		bool&	verifyingRef;
		scopedC2CvarGuard_t( bool& vRef ) : verifyingRef( vRef )
		{
			savedReject = aas_unreachableReject.GetBool();
			savedVerify = aas_unreachableRejectVerify.GetBool();
			savedRuntimeFixes = aas_runtimeFixes.GetBool();
			savedVerifyingFlag = vRef;
		}
		~scopedC2CvarGuard_t()
		{
			verifyingRef = savedVerifyingFlag;
			aas_unreachableReject.SetBool( savedReject );
			aas_unreachableRejectVerify.SetBool( savedVerify );
			aas_runtimeFixes.SetBool( savedRuntimeFixes );
		}
	};
	scopedC2CvarGuard_t cvarGuard( c2Verifying );

	const int numAreas = file->GetNumAreas();
	const int numClusters = file->GetNumClusters();
	const int numPortals = file->GetNumPortals();
	const int walkFlags = TFL_WALK | TFL_AIR;
	const int flyFlags = TFL_WALK | TFL_AIR | TFL_FLY;

	int totalTested = 0;
	int totalRejected = 0;
	int falseNegatives = 0;
	int failures = 0;
	int portalTested = 0;
	int portalGuardVerified = 0;
	int waterDryTested = 0;
	int dryWaterTested = 0;
	int waterDryRejected = 0;
	int detourTested = 0;
	bool bridgeTested = false;
	bool bridgeSealRejected = false;
	bool shutGoalChecked = false;

	auto checkPair = [&]( int startA, int goalA, int flags, const char* label )
	{
		totalTested++;
		const bool c2Reject = IsProvablyUnreachable( startA, goalA, flags );

		// Ground truth from stock flooding (allowRouter=false) with C2 hook bypassed.
		aas_unreachableReject.SetBool( false );
		aas_unreachableRejectVerify.SetBool( false );
		int stockTime = 0;
		uint32 stockReach = AAS_REACH_NONE;
		const bool prevVerifying = c2Verifying;
		c2Verifying = true;
		const bool stockFound = RouteToGoalAreaIdImpl( startA, AreaCenter( startA ), goalA, flags, stockTime, stockReach, false );
		c2Verifying = prevVerifying;

		if( c2Reject && stockFound )
		{
			falseNegatives++;
			failures++;
			gameLocal.Printf( "WP-AD6 GATE C2: FALSE NEGATIVE [%s] %d (c=%d) -> %d (c=%d) flags=0x%x runtimeFixes=%d\n",
							  label, startA, file->GetArea( startA ).cluster, goalA, file->GetArea( goalA ).cluster,
							  flags, aas_runtimeFixes.GetInteger() );
			return;
		}
		if( c2Reject )
		{
			totalRejected++;
		}

		// Also exercise public RouteToGoalAreaId hook with shadow-verify active.
		aas_unreachableReject.SetBool( true );
		aas_unreachableRejectVerify.SetBool( true );
		int hookTime = 0;
		uint32 hookReach = AAS_REACH_NONE;
		const bool hookFound = RouteToGoalAreaId( startA, AreaCenter( startA ), goalA, flags, hookTime, hookReach );
		if( c2Reject && hookFound )
		{
			falseNegatives++;
			failures++;
		}
	};

	// 1. Deterministic sampled pairs on walk and fly
	idList<int, TAG_AAS> sampleWalk;
	idList<int, TAG_AAS> sampleFly;
	const int stride = Max( 1, numAreas / 32 );
	for( int a = 1; a < numAreas && sampleWalk.Num() < 28; a += stride )
	{
		const aasArea_t& area = file->GetArea( a );
		if( area.flags & AREA_REACHABLE_WALK )
		{
			sampleWalk.Append( a );
		}
	}
	for( int a = 1; a < numAreas && sampleFly.Num() < 28; a += stride )
	{
		const aasArea_t& area = file->GetArea( a );
		if( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			sampleFly.Append( a );
		}
	}
	// Include up to 4 zero-out-edge areas if present.
	for( int a = 1; a < numAreas && sampleWalk.Num() < 32; a++ )
	{
		if( ( connNodes[0][a].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u && ( file->GetArea( a ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			sampleWalk.Append( a );
		}
	}
	for( int a = 1; a < numAreas && sampleFly.Num() < 32; a++ )
	{
		if( ( connNodes[1][a].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u && ( file->GetArea( a ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			sampleFly.Append( a );
		}
	}

	for( int i = 0; i < sampleWalk.Num(); i++ )
	{
		for( int j = 0; j < sampleWalk.Num(); j++ )
		{
			if( sampleWalk[i] != sampleWalk[j] )
			{
				checkPair( sampleWalk[i], sampleWalk[j], walkFlags, "sample_walk" );
			}
		}
	}
	for( int i = 0; i < sampleFly.Num(); i++ )
	{
		for( int j = 0; j < sampleFly.Num(); j++ )
		{
			if( sampleFly[i] != sampleFly[j] )
			{
				checkPair( sampleFly[i], sampleFly[j], flyFlags, "sample_fly" );
			}
		}
	}

	// 2. Portal-area start and goal queries (cluster < 0) with aas_runtimeFixes 0 and 1
	idList<int, TAG_AAS> portalAreas;
	const int pStride = Max( 1, numPortals / 8 );
	for( int q = 1; q < numPortals && portalAreas.Num() < 8; q += pStride )
	{
		const int pArea = file->GetPortal( q ).areaNum;
		if( pArea > 0 && pArea < numAreas && ( file->GetArea( pArea ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			portalAreas.Append( pArea );
		}
	}
	int normalWalkA = ( sampleWalk.Num() > 0 ) ? sampleWalk[0] : 0;
	int normalWalkB = ( sampleWalk.Num() > 1 ) ? sampleWalk[sampleWalk.Num() - 1] : normalWalkA;
	for( int rf = 0; rf <= 1; rf++ )
	{
		aas_runtimeFixes.SetBool( rf != 0 );
		for( int i = 0; i < portalAreas.Num(); i++ )
		{
			const int pa = portalAreas[i];
			if( rf == 0 )
			{
				// Guard MUST prevent rejecting portal starts when aas_runtimeFixes == 0.
				if( normalWalkA > 0 && normalWalkA != pa )
				{
					if( IsProvablyUnreachable( pa, normalWalkA, walkFlags ) || IsProvablyUnreachable( pa, normalWalkA, flyFlags ) )
					{
						failures++;
						gameLocal.Printf( "WP-AD6 GATE C2: FAIL (portal-start rejected with aas_runtimeFixes 0, portalArea=%d)\n", pa );
					}
					else
					{
						portalGuardVerified++;
					}
				}
			}
			if( normalWalkA > 0 && normalWalkA != pa )
			{
				checkPair( pa, normalWalkA, walkFlags, "portal_start_walk" );
				checkPair( pa, normalWalkA, flyFlags, "portal_start_fly" );
				checkPair( normalWalkA, pa, walkFlags, "portal_goal_walk" );
				checkPair( normalWalkA, pa, flyFlags, "portal_goal_fly" );
				portalTested += 4;
			}
			if( normalWalkB > 0 && normalWalkB != pa && normalWalkB != normalWalkA )
			{
				checkPair( pa, normalWalkB, walkFlags, "portal_startB_walk" );
				checkPair( normalWalkB, pa, flyFlags, "portal_goalB_walk" );
				portalTested += 2;
			}
		}
		if( portalAreas.Num() >= 2 )
		{
			checkPair( portalAreas[0], portalAreas[1], walkFlags, "portal_to_portal_walk" );
			checkPair( portalAreas[0], portalAreas[1], flyFlags, "portal_to_portal_fly" );
			portalTested += 2;
		}
	}

	// 3. Dynamic portal seal test via SetAreaStateOwned + shut portal/normal goal parity
	aas_runtimeFixes.SetBool( true );
	int sealPortalIdx = -1;
	bool sealIsBridge = false;
	idList<byte, TAG_AAS> bridgeClusterVisited;
	idList<int, TAG_AAS> bridgeBfs;
	if( numClusters > 2 )
	{
		bridgeClusterVisited.SetNum( numClusters );
		bridgeBfs.SetNum( numClusters );
	}
	for( int q = 1; q < numPortals; q++ )
	{
		const aasPortal_t& portal = file->GetPortal( q );
		if( portal.areaNum <= 0 || portal.areaNum >= numAreas )
		{
			continue;
		}
		const aasArea_t& pa = file->GetArea( portal.areaNum );
		if( ( pa.contents & AREACONTENTS_CLUSTERPORTAL ) == 0 || ( pa.travelFlags & TFL_INVALID ) != 0 )
		{
			continue;
		}
		if( portal.clusters[0] <= 0 || portal.clusters[0] >= numClusters ||
				portal.clusters[1] <= 0 || portal.clusters[1] >= numClusters ||
				portal.clusters[0] == portal.clusters[1] )
		{
			continue;
		}
		if( sealPortalIdx < 0 )
		{
			sealPortalIdx = q;
		}
		// Check if sealing portal q alone disconnects clusters[0] from clusters[1] (bridge portal).
		if( numClusters > 2 )
		{
			memset( bridgeClusterVisited.Ptr(), 0, ( size_t )numClusters * sizeof( byte ) );
			int* const bfsBuf = bridgeBfs.Ptr();
			int qHead = 0;
			int qTail = 0;
			bridgeClusterVisited[portal.clusters[0]] = 1;
			bfsBuf[qTail++] = portal.clusters[0];
			bool reachedOther = false;
			while( qHead < qTail && !reachedOther )
			{
				const int c = bfsBuf[qHead++];
				const int pBegin = connClusterPortalOff[c];
				const int pEnd = connClusterPortalOff[c + 1];
				for( int idx = pBegin; idx < pEnd; idx++ )
				{
					const int oq = connClusterPortalIds[idx];
					if( oq == q )
					{
						continue;
					}
					const aasPortal_t& op = file->GetPortal( oq );
					if( op.areaNum <= 0 || op.areaNum >= numAreas || ( file->GetArea( op.areaNum ).travelFlags & ~walkFlags ) != 0 )
					{
						continue;
					}
					const int oc = ( op.clusters[0] == c ) ? op.clusters[1] : op.clusters[0];
					if( oc == portal.clusters[1] )
					{
						reachedOther = true;
						break;
					}
					if( oc > 0 && oc < numClusters && bridgeClusterVisited[oc] == 0 )
					{
						bridgeClusterVisited[oc] = 1;
						bfsBuf[qTail++] = oc;
					}
				}
				if( !reachedOther && connDirectOff[0].Num() > c + 1 )
				{
					for( int idx = connDirectOff[0][c]; idx < connDirectOff[0][c + 1]; idx++ )
					{
						const int oc = connDirectAdj[0][idx];
						if( oc == portal.clusters[1] )
						{
							reachedOther = true;
							break;
						}
						if( oc > 0 && oc < numClusters && bridgeClusterVisited[oc] == 0 )
						{
							bridgeClusterVisited[oc] = 1;
							bfsBuf[qTail++] = oc;
						}
					}
				}
			}
			if( !reachedOther )
			{
				sealPortalIdx = q;
				sealIsBridge = true;
				break;
			}
		}
	}

	struct scopedAreaSealGuard_t
	{
		idAASLocal*				self;
		bool					active;
		bool					useOwned;
		aasOwnerKey_t			owner;
		idList<int, TAG_AAS>	legacyNewlyDisabled;

		explicit scopedAreaSealGuard_t( idAASLocal* s ) : self( s ), active( false ), useOwned( false )
		{
			owner.entityNumber = 0;
			owner.spawnId = 0;
			owner.channel = AAS_OWNER_LEGACY;
		}
		void Acquire( const aasOwnerKey_t& inOwner, const idBounds& bounds, int areaContents )
		{
			Release();
			useOwned = AAS_ObstacleFixActive();
			owner = inOwner;
			active = true;
			if( useOwned )
			{
				self->SetAreaStateOwned( owner, bounds, areaContents, true );
			}
			else
			{
				legacyNewlyDisabled.Clear();
				const int nAreas = self->file->GetNumAreas();
				idBounds expBounds;
				expBounds[0] = bounds[0] - self->file->GetSettings().boundingBoxes[0][1];
				expBounds[1] = bounds[1] - self->file->GetSettings().boundingBoxes[0][0];
				idList<int, TAG_AAS> affected;
				self->CollectAreaStateAreas_r( 1, expBounds, areaContents, affected );
				for( int i = 0; i < affected.Num(); i++ )
				{
					const int a = affected[i];
					if( a > 0 && a < nAreas && ( self->file->GetArea( a ).travelFlags & TFL_INVALID ) == 0 )
					{
						legacyNewlyDisabled.AddUnique( a );
					}
				}
				self->SetAreaState( bounds, areaContents, true );
			}
		}
		void Release()
		{
			if( !active )
			{
				return;
			}
			active = false;
			if( useOwned )
			{
				self->ReleaseAreaStateOwner( owner );
			}
			else if( legacyNewlyDisabled.Num() > 0 )
			{
				self->BeginAreaStateBatch();
				for( int i = 0; i < legacyNewlyDisabled.Num(); i++ )
				{
					self->EnableArea( legacyNewlyDisabled[i] );
				}
				self->EndAreaStateBatch();
				legacyNewlyDisabled.Clear();
			}
		}
		~scopedAreaSealGuard_t()
		{
			Release();
		}
	};

	if( sealPortalIdx > 0 )
	{
		const aasPortal_t& sealPortal = file->GetPortal( sealPortalIdx );
		const int c0 = sealPortal.clusters[0];
		const int c1 = sealPortal.clusters[1];
		int c0Area = 0;
		int c1Area = 0;
		for( int a = 1; a < numAreas; a++ )
		{
			const aasArea_t& area = file->GetArea( a );
			if( !( area.flags & AREA_REACHABLE_WALK ) || ( area.travelFlags & TFL_INVALID ) )
			{
				continue;
			}
			if( c0Area == 0 && area.cluster == c0 )
			{
				c0Area = a;
			}
			else if( c1Area == 0 && area.cluster == c1 )
			{
				c1Area = a;
			}
			if( c0Area != 0 && c1Area != 0 )
			{
				break;
			}
		}

		const aasOwnerKey_t testOwner = { 99999, 1, AAS_OWNER_AAS_PORTAL };
		const idBounds sealBounds( file->GetArea( sealPortal.areaNum ).center );
		scopedAreaSealGuard_t sealGuard( this );
		sealGuard.Acquire( testOwner, sealBounds, AREACONTENTS_CLUSTERPORTAL );

		if( ( file->GetArea( sealPortal.areaNum ).travelFlags & TFL_INVALID ) == 0 )
		{
			failures++;
			gameLocal.Printf( "WP-AD6 GATE C2: FAIL (portal %d area %d did not receive TFL_INVALID on seal)\n",
							  sealPortalIdx, sealPortal.areaNum );
		}
		else
		{
			if( c0Area > 0 && c1Area > 0 )
			{
				checkPair( c0Area, c1Area, walkFlags, "seal_c0_to_c1" );
				checkPair( c1Area, c0Area, walkFlags, "seal_c1_to_c0" );
				if( sealIsBridge )
				{
					bridgeTested = true;
					bridgeSealRejected = IsProvablyUnreachable( c0Area, c1Area, walkFlags ) && IsProvablyUnreachable( c1Area, c0Area, walkFlags );
					if( !bridgeSealRejected )
					{
						failures++;
						gameLocal.Printf( "WP-AD6 GATE C2: FAIL (bridge portal %d seal failed to reject %d <-> %d)\n",
										  sealPortalIdx, c0Area, c1Area );
					}
				}
			}
			if( c0Area > 0 )
			{
				// Shut portal goal itself: must produce 0 false negatives against stock.
				checkPair( c0Area, sealPortal.areaNum, walkFlags, "shut_portal_goal_c0" );
				shutGoalChecked = true;
			}
			if( c1Area > 0 )
			{
				checkPair( c1Area, sealPortal.areaNum, walkFlags, "shut_portal_goal_c1" );
				shutGoalChecked = true;
			}
		}

		sealGuard.Release();
	}

	// Also test a shut normal area goal (if any AREACONTENTS_OBSTACLE area exists or an initially-invalid reachable area exists).
	int obsArea = 0;
	for( int a = 1; a < numAreas; a++ )
	{
		const aasArea_t& area = file->GetArea( a );
		if( area.cluster > 0 && ( area.flags & AREA_REACHABLE_WALK ) && ( area.contents & AREACONTENTS_OBSTACLE ) && ( area.travelFlags & TFL_INVALID ) == 0 )
		{
			obsArea = a;
			break;
		}
	}
	if( obsArea > 0 && normalWalkA > 0 && normalWalkA != obsArea )
	{
		const aasOwnerKey_t obsOwner = { 99998, 1, AAS_OWNER_AAS_OBSTACLE };
		const idBounds obsBounds( file->GetArea( obsArea ).center );
		scopedAreaSealGuard_t obsGuard( this );
		obsGuard.Acquire( obsOwner, obsBounds, AREACONTENTS_OBSTACLE );
		checkPair( normalWalkA, obsArea, walkFlags, "shut_normal_goal" );
		shutGoalChecked = true;
		obsGuard.Release();
	}

	// 3b. Verify C2DetourHook_s on/off parity on live LocalDetour paths when router is active (Fable M7).
	if( router != NULL && router->IsProfileActive( 0 ) && AAS_ObstacleFixActive() && sampleWalk.Num() >= 2 )
	{
		struct scopedObsHandleGuard_t
		{
			aasHandle_t handle;
			scopedObsHandleGuard_t() : handle( -1 ) {}
			void Reset()
			{
				if( handle >= 0 )
				{
					gameLocal.RemoveAASObstacle( handle );
					handle = -1;
				}
			}
			void Set( aasHandle_t h )
			{
				Reset();
				handle = h;
			}
			~scopedObsHandleGuard_t() { Reset(); }
		};

		idList<int, TAG_AAS> visitStamp;
		visitStamp.SetNum( numAreas );
		memset( visitStamp.Ptr(), 0, ( size_t )numAreas * sizeof( int ) );
		int curStamp = 0;

		for( int si = 0; si < sampleWalk.Num() && detourTested == 0; si++ )
		{
			const int candS = sampleWalk[si];
			for( int gi = 0; gi < sampleWalk.Num() && detourTested == 0; gi++ )
			{
				const int candG = sampleWalk[gi];
				if( candS == candG )
				{
					continue;
				}
				idList<uint32, TAG_AAS> routeReaches;
				curStamp++;
				int cur = candS;
				visitStamp[cur] = curStamp;
				for( int hop = 0; hop < 64 && cur != candG; hop++ )
				{
					int tt = 0;
					uint32 rid = AAS_REACH_NONE;
					if( !RouteToGoalAreaIdImpl( cur, AreaCenter( cur ), candG, walkFlags, tt, rid, true ) || rid == AAS_REACH_NONE )
					{
						routeReaches.Clear();
						break;
					}
					aasReachInfo_t rinfo;
					if( !GetReachabilityInfo( rid, rinfo ) || rinfo.toAreaNum <= 0 || rinfo.toAreaNum >= numAreas || visitStamp[rinfo.toAreaNum] == curStamp )
					{
						routeReaches.Clear();
						break;
					}
					routeReaches.Append( rid );
					cur = rinfo.toAreaNum;
					visitStamp[cur] = curStamp;
				}
				if( cur != candG || routeReaches.Num() < 2 )
				{
					continue;
				}

				aasReachInfo_t midInfo;
				if( !GetReachabilityInfo( routeReaches[routeReaches.Num() / 2], midInfo ) )
				{
					continue;
				}
				const idBounds obsBox = idBounds( midInfo.end ).Expand( 2.0f );
				scopedObsHandleGuard_t obsHandle;

				long long f0 = 0, nr0 = 0, us0 = 0;
				router->GetDetourStats( 0, f0, nr0, us0 );
				obsHandle.Set( gameLocal.AddAASObstacle( obsBox ) );
				if( obsHandle.handle < 0 )
				{
					continue;
				}

				aas_unreachableReject.SetBool( false );
				aas_unreachableRejectVerify.SetBool( false );
				c2Verifying = false;
				bool foundOff = false;
				int timeOff = 0;
				uint32 ridOff = AAS_REACH_NONE;
				if( !router->Route( candS, candG, walkFlags, foundOff, timeOff, ridOff ) )
				{
					continue;
				}
				long long f1 = 0, nr1 = 0, us1 = 0;
				router->GetDetourStats( 0, f1, nr1, us1 );
				if( ( f1 + nr1 ) <= ( f0 + nr0 ) )
				{
					continue;
				}

				// Remove first (1 -> 0) before re-adding (0 -> 1) so goalTable is cleared and the second pass invokes LocalDetour + C2DetourHook_s fresh.
				obsHandle.Reset();
				obsHandle.Set( gameLocal.AddAASObstacle( obsBox ) );
				if( obsHandle.handle < 0 )
				{
					continue;
				}
				aas_unreachableReject.SetBool( true );
				aas_unreachableRejectVerify.SetBool( false );
				c2Verifying = false;
				bool foundOn = false;
				int timeOn = 0;
				uint32 ridOn = AAS_REACH_NONE;
				const bool okOn = router->Route( candS, candG, walkFlags, foundOn, timeOn, ridOn );
				long long f2 = 0, nr2 = 0, us2 = 0;
				router->GetDetourStats( 0, f2, nr2, us2 );
				obsHandle.Reset();

				if( !okOn || ( f2 + nr2 ) <= ( f1 + nr1 ) )
				{
					failures++;
					gameLocal.Printf( "WP-AD6 GATE C2: FAIL (router C2DetourHook_s pass did not re-enter LocalDetour: %d -> %d)\n", candS, candG );
					break;
				}
				if( foundOff != foundOn || ( foundOff && timeOff != timeOn ) )
				{
					failures++;
					gameLocal.Printf( "WP-AD6 GATE C2: FAIL (C2DetourHook_s parity mismatch %d -> %d: off=(%d,%d) on=(%d,%d))\n",
									  candS, candG, foundOff ? 1 : 0, timeOff, foundOn ? 1 : 0, timeOn );
					break;
				}
				detourTested++;
			}
		}
	}

	// 4. Water areas (dry -> water vs water -> dry) & cluster-0 / boundary guards
	idList<int, TAG_AAS> waterAreas;
	idList<int, TAG_AAS> dryAreas;
	idList<int, TAG_AAS> clusterZeroAreas;
	for( int a = 1; a < numAreas; a++ )
	{
		const aasArea_t& area = file->GetArea( a );
		if( area.cluster == 0 && clusterZeroAreas.Num() < 4 )
		{
			clusterZeroAreas.Append( a );
		}
		if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}
		if( ( area.travelFlags & TFL_WATER ) != 0 )
		{
			if( waterAreas.Num() < 8 )
			{
				waterAreas.Append( a );
			}
		}
		else if( ( area.flags & AREA_REACHABLE_WALK ) != 0 && dryAreas.Num() < 8 )
		{
			dryAreas.Append( a );
		}
	}

	for( int wi = 0; wi < waterAreas.Num(); wi++ )
	{
		const int wa = waterAreas[wi];
		for( int di = 0; di < dryAreas.Num(); di++ )
		{
			const int da = dryAreas[di];
			checkPair( da, wa, walkFlags, "dry_to_water_walk" );
			checkPair( da, wa, flyFlags, "dry_to_water_fly" );
			dryWaterTested += 2;

			if( IsProvablyUnreachable( wa, da, walkFlags ) )
			{
				waterDryRejected++;
			}
			else
			{
				failures++;
				gameLocal.Printf( "WP-AD6 GATE C2: FAIL (water->dry not rejected: %d -> %d)\n", wa, da );
			}
			checkPair( wa, da, walkFlags, "water_to_dry_walk" );
			checkPair( wa, da, flyFlags, "water_to_dry_fly" );
			waterDryTested += 2;
		}
	}

	for( int ci = 0; ci < clusterZeroAreas.Num(); ci++ )
	{
		const int cza = clusterZeroAreas[ci];
		if( normalWalkA > 0 && normalWalkA != cza )
		{
			checkPair( cza, normalWalkA, walkFlags, "cluster0_start" );
			checkPair( normalWalkA, cza, walkFlags, "cluster0_goal" );
		}
	}

	// Out-of-bounds & unsupported travel-flag guards (must never crash or reject OOB falsely).
	if( IsProvablyUnreachable( -1, 1, walkFlags ) ||
			IsProvablyUnreachable( 0, 1, walkFlags ) ||
			IsProvablyUnreachable( numAreas, 1, walkFlags ) ||
			IsProvablyUnreachable( 1, 0, walkFlags ) ||
			IsProvablyUnreachable( 1, numAreas, walkFlags ) ||
			( normalWalkA > 0 && normalWalkB > 0 && IsProvablyUnreachable( normalWalkA, normalWalkB, TFL_WALK | TFL_SWIM ) ) )
	{
		failures++;
		gameLocal.Printf( "WP-AD6 GATE C2: FAIL (boundary / unsupported travelFlags guard returned true)\n" );
	}

	const bool passed = ( falseNegatives == 0 && failures == 0 );
	if( verbose || !passed )
	{
		gameLocal.Printf( "WP-AD6 GATE C2 details: areas=%d clusters=%d portals=%d portalGuard=%d portalPairs=%d bridge=%d/%d shutGoal=%d detour=%d dryToWater=%d waterToDry=%d(rej=%d) alt=(%d,%d)\n",
						  numAreas, numClusters, numPortals, portalGuardVerified, portalTested,
						  bridgeTested ? 1 : 0, bridgeSealRejected ? 1 : 0, shutGoalChecked ? 1 : 0,
						  detourTested, dryWaterTested, waterDryTested, waterDryRejected,
						  connAltNumLandmarks[0], connAltNumLandmarks[1] );
	}
	gameLocal.Printf( "WP-AD6 GATE C2: %s (tested=%d rejected=%d falseNeg=%d failures=%d)\n",
					  passed ? "PASS" : "FAIL", totalTested, totalRejected, falseNegatives, failures );
	return passed;
}

/*
============
AAS_RunC2GateTest
============
*/
bool AAS_RunC2GateTest( idAAS* aas, const idCmdArgs& args )
{
	if( aas == NULL )
	{
		gameLocal.Printf( "WP-AD6 GATE C2: FAIL (null AAS)\n" );
		return false;
	}
	idAASLocal* local = static_cast<idAASLocal*>( aas );
	return local->RunC2GateTest( args );
}
#endif // !defined( ID_RETAIL )
