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

#include "AAS_local.h"
#include "../Game_local.h"
#include "../FluidSystem.h"
#include "AAS_router.h"

#include <algorithm>

// Process-monotonic counters for idAASLocal::areaStateRev and portalGraphRev (never repeat across map loads/keeps)
static uint32 s_nextAreaStateRev = 1u;
uint32 AAS_NextGlobalAreaStateRev()
{
	uint32 r = ++s_nextAreaStateRev;
	if( r == 0u )
	{
		r = ++s_nextAreaStateRev;
	}
	return r;
}

static uint32 s_nextPortalGraphRev = 1u;
uint32 AAS_NextGlobalPortalGraphRev()
{
	uint32 r = ++s_nextPortalGraphRev;
	if( r == 0u )
	{
		r = ++s_nextPortalGraphRev;
	}
	return r;
}


/*
============
idAASLocal::BumpRevisionsForLegacyKeep
============
*/
void idAASLocal::BumpRevisionsForLegacyKeep()
{
	areaStateRev = AAS_NextGlobalAreaStateRev();
	portalGraphRev = AAS_NextGlobalPortalGraphRev();
}

/*
============
idAASLocal::AdvanceGlobalEpoch

WP-AD4 (R2-B1): Monotonic uint32 epoch for flow-field cells and clusterRev[].
On wraparound (>= UINT32_MAX - 1), resets globalEpoch = 1, zeroes flowCells, resets flowFields,
resets clusterRev[] = 1, resets portalRev = 1, and clears all portal caches.
============
*/
uint32 idAASLocal::AdvanceGlobalEpoch() const
{
	if( globalEpoch >= UINT32_MAX - 1u )
	{
		globalEpoch = 1u;
		if( flowCells != NULL && file != NULL )
		{
			memset( flowCells, 0, ( size_t )MAX_AAS_FLOW_FIELDS * ( size_t )file->GetNumAreas() * sizeof( aasFlowCell_t ) );
		}
		for( int i = 0; i < MAX_AAS_FLOW_FIELDS; i++ )
		{
			flowFields[i].goalAreaNum = 0;
			flowFields[i].travelFlags = 0;
			flowFields[i].lastUse = 0;
			flowFields[i].stamp = 0u;
			flowFields[i].portalRev = 0u;
			flowFields[i].goalClusterRev = 0u;
			flowFields[i].routerRev = 0u;
		}
		for( int c = 0; c < clusterRev.Num(); c++ )
		{
			clusterRev[c] = 1u;
		}
		portalRev = 1u;
		if( portalCacheIndex != NULL && file != NULL )
		{
			for( int i = 0; i < file->GetNumAreas(); i++ )
			{
				for( idRoutingCache* cache = portalCacheIndex[i]; cache != NULL; cache = portalCacheIndex[i] )
				{
					portalCacheIndex[i] = cache->next;
					UnlinkCache( cache );
					delete cache;
				}
			}
		}
		return globalEpoch;
	}
	return ++globalEpoch;
}

/*
============
idAASLocal::GetTotalReachCount
============
*/
int idAASLocal::GetTotalReachCount() const
{
	if( file == NULL )
	{
		return 0;
	}
	return file->HasFlatReach() ? file->GetNumReachabilities() : legacyReachById.Num();
}

/*
============
idAASLocal::EnsureDynReachArrays
============
*/
void idAASLocal::EnsureDynReachArrays()
{
	const int numReach = GetTotalReachCount();
	if( numReach <= 0 )
	{
		return;
	}
	if( reachDisableCount.Num() < numReach )
	{
		reachDisableCount.AssureSize( numReach, 0 );
	}
	const int numWords = ( numReach + 63 ) >> 6;
	if( disabledReachBits.Num() < numWords )
	{
		disabledReachBits.AssureSize( numWords, 0ull );
	}
}

/*
============
idAASLocal::InvalidateScopedAreas

WP-AD4: Coalesced scoped invalidation for a set of areas. If inside a BeginAreaStateBatch,
defers into pendingInvalidatedAreas; otherwise deletes touched cluster caches once and bumps
only the affected revisions.
============
*/
void idAASLocal::InvalidateScopedAreas( const idList<int, TAG_AAS>& areas )
{
	if( file == NULL || areas.Num() == 0 )
	{
		return;
	}
	if( areaStateBatchDepth > 0 )
	{
		for( int i = 0; i < areas.Num(); i++ )
		{
			pendingInvalidatedAreas.Append( areas[i] );
		}
		return;
	}

	idList<int, TAG_AAS> touchedClusters;
	bool bumpPortalRev = false;
	bool bumpPortalGraphRev = false;
	const int numAreas = file->GetNumAreas();

	for( int i = 0; i < areas.Num(); i++ )
	{
		const int a = areas[i];
		if( a <= 0 || a >= numAreas )
		{
			continue;
		}
		const int c = file->GetArea( a ).cluster;
		if( c > 0 )
		{
			touchedClusters.AddUnique( c );
			if( file->GetCluster( c ).numPortals >= 2 )
			{
				bumpPortalRev = true;
			}
		}
		else if( c < 0 )
		{
			const aasPortal_t& p = file->GetPortal( -c );
			if( p.clusters[0] > 0 )
			{
				touchedClusters.AddUnique( p.clusters[0] );
			}
			if( p.clusters[1] > 0 )
			{
				touchedClusters.AddUnique( p.clusters[1] );
			}
			bumpPortalRev = true;
			bumpPortalGraphRev = true;
		}
	}

	if( AAS_ObstacleFixActive() )
	{
		if( touchedClusters.Num() > 0 )
		{
			const uint32 newEpoch = AdvanceGlobalEpoch();
			for( int i = 0; i < touchedClusters.Num(); i++ )
			{
				const int c = touchedClusters[i];
				if( areaCacheIndex != NULL )
				{
					DeleteClusterCache( c );
				}
				if( c > 0 && c < clusterRev.Num() )
				{
					clusterRev[c] = newEpoch;
				}
			}
		}
		if( bumpPortalRev )
		{
			if( ++portalRev == 0u )
			{
				if( portalCacheIndex != NULL )
				{
					DeletePortalCache();
				}
				portalRev = 1u;
			}
		}
		if( bumpPortalGraphRev )
		{
			portalGraphRev = AAS_NextGlobalPortalGraphRev();
		}
	}
	else
	{
		if( areaCacheIndex != NULL )
		{
			for( int i = 0; i < touchedClusters.Num(); i++ )
			{
				DeleteClusterCache( touchedClusters[i] );
			}
		}
		if( portalCacheIndex != NULL )
		{
			DeletePortalCache();
		}
		FlushFlowFields();
		if( bumpPortalGraphRev )
		{
			portalGraphRev = AAS_NextGlobalPortalGraphRev();
		}
	}
}

/*
============
idAASLocal::ResetForKeepReload

WP-AD4 (E-OMW-29): Full dynamic state reset on Keeping reload BEFORE SetupRouter().
============
*/
void idAASLocal::ResetForKeepReload()
{
	if( file == NULL )
	{
		return;
	}

	const int prevObstacles = activeObstacleSlotCount + obstacleList.Num();
	// Carbon M4 / Fable Minor 2: Drop any leftover legacy obstacleList entries WITHOUT invoking
	// stock's inverted-polarity SetObstacleState(), then unconditionally zero dynamic reach state.
	for( int i = 0; i < obstacleList.Num(); i++ )
	{
		delete obstacleList[i];
	}
	obstacleList.Clear();
	RemoveAllObstacles();
	if( reachDisableCount.Num() > 0 )
	{
		memset( reachDisableCount.Ptr(), 0, ( size_t )reachDisableCount.Num() * sizeof( uint16 ) );
	}
	if( disabledReachBits.Num() > 0 )
	{
		memset( disabledReachBits.Ptr(), 0, ( size_t )disabledReachBits.Num() * sizeof( uint64 ) );
	}
	if( !file->HasFlatReach() && legacyReachById.Num() > 0 )
	{
		for( int r = 0; r < legacyReachById.Num(); r++ )
		{
			if( legacyReachById[r] != NULL )
			{
				legacyReachById[r]->travelType &= ~TFL_INVALID;
			}
		}
	}
	activeBlockedReaches = 0;
	fluidAreaVetoed.Clear();
	fluidAreaLastToggleMs.Clear();
	fluidCandidateAreas.Clear();
	fluidActiveVetoList.Clear();
	fluidScannedSleepingBodies.Clear();
	fluidNextScanCursor = 1;
	fluidProbeCursor = 0;
	fluidLastServiceMs = -1000;
	numFluidVetoedAreas = 0;
	lastFluidVetoSimStamp = 0u;
	fluidVetoStampValid = false;
	fluidVetoNeedsRetry = false;
	fluidRollingScanRemaining = 0;
	numRoutingFlagSets = 0;

	areaBlockers.Clear();
	if( areaOwnerCount.Num() > 0 )
	{
		memset( areaOwnerCount.Ptr(), 0, ( size_t )areaOwnerCount.Num() * sizeof( uint16 ) );
	}
	areaStateBatchDepth = 0;
	pendingInvalidatedAreas.SetNum( 0 );

	int clearedAreas = 0;
	const int numAreas = file->GetNumAreas();
	for( int a = 1; a < numAreas; a++ )
	{
		const bool wasInitInvalid = ( a < initiallyInvalidAreas.Num() && initiallyInvalidAreas[a] != 0 );
		if( !wasInitInvalid && ( file->GetArea( a ).travelFlags & TFL_INVALID ) )
		{
			file->RemoveAreaTravelFlag( a, TFL_INVALID );
			clearedAreas++;
		}
	}

	if( areaCacheIndex != NULL )
	{
		for( int c = 0; c < file->GetNumClusters(); c++ )
		{
			DeleteClusterCache( c );
		}
	}
	if( portalCacheIndex != NULL )
	{
		DeletePortalCache();
	}

	for( int c = 0; c < clusterRev.Num(); c++ )
	{
		clusterRev[c] = 1u;
	}
	portalRev = 1u;
	portalGraphRev = AAS_NextGlobalPortalGraphRev();
	routerRev = 1u;
	globalEpoch = 1u;
	portalCacheHits = 0;
	portalCacheRebuilds = 0;

	if( flowCells != NULL )
	{
		memset( flowCells, 0, ( size_t )MAX_AAS_FLOW_FIELDS * ( size_t )numAreas * sizeof( aasFlowCell_t ) );
	}
	for( int i = 0; i < MAX_AAS_FLOW_FIELDS; i++ )
	{
		flowFields[i].stamp = 0u;
		flowFields[i].portalRev = 0u;
		flowFields[i].goalClusterRev = 0u;
		flowFields[i].routerRev = 0u;
	}
	FlushFlowFields();
	FlushWallCache();

	areaStateRev = AAS_NextGlobalAreaStateRev();
	lastKeepResetRan = true;
	lastKeepClearedAreas = clearedAreas;
	lastKeepClearedObstacles = prevObstacles;

	if( aasLoadCensus.GetBool() || cvarSystem->GetCVarBool( "developer" ) )
	{
		common->Printf( "AAS Keep reset (E-OMW-29): %s clearedAreas=%d clearedObstacles=%d areaStateRev=%u\n",
						file->GetName(), clearedAreas, prevObstacles, areaStateRev );
	}
}

/*
============
idAASLocal::RemoveRoutingCacheUsingArea
============
*/
void idAASLocal::RemoveRoutingCacheUsingArea( int areaNum )
{
	int clusterNum;

	if( areaStateBatchDepth > 0 )
	{
		pendingInvalidatedAreas.Append( areaNum );
		return;
	}

	if( AAS_ObstacleFixActive() )
	{
		if( file == NULL || areaNum <= 0 || areaNum >= file->GetNumAreas() )
		{
			return;
		}
		clusterNum = file->GetArea( areaNum ).cluster;
		if( clusterNum > 0 )
		{
			if( areaCacheIndex != NULL )
			{
				DeleteClusterCache( clusterNum );
			}
			if( clusterNum < clusterRev.Num() )
			{
				clusterRev[clusterNum] = AdvanceGlobalEpoch();
			}
			if( file->GetCluster( clusterNum ).numPortals >= 2 )
			{
				if( ++portalRev == 0u )
				{
					if( portalCacheIndex != NULL )
					{
						DeletePortalCache();
					}
					portalRev = 1u;
				}
			}
		}
		else if( clusterNum < 0 )
		{
			const aasPortal_t& portal = file->GetPortal( -clusterNum );
			const int c0 = portal.clusters[0];
			const int c1 = portal.clusters[1];
			if( areaCacheIndex != NULL )
			{
				if( c0 > 0 )
				{
					DeleteClusterCache( c0 );
				}
				if( c1 > 0 && c1 != c0 )
				{
					DeleteClusterCache( c1 );
				}
			}
			const uint32 newEpoch = AdvanceGlobalEpoch();
			if( c0 > 0 && c0 < clusterRev.Num() )
			{
				clusterRev[c0] = newEpoch;
			}
			if( c1 > 0 && c1 < clusterRev.Num() )
			{
				clusterRev[c1] = newEpoch;
			}
			if( ++portalRev == 0u )
			{
				if( portalCacheIndex != NULL )
				{
					DeletePortalCache();
				}
				portalRev = 1u;
			}
			portalGraphRev = AAS_NextGlobalPortalGraphRev();
		}
		return;
	}

	clusterNum = ( file != NULL && areaNum > 0 && areaNum < file->GetNumAreas() ) ? file->GetArea( areaNum ).cluster : 0;
	if( areaCacheIndex != NULL )
	{
		if( clusterNum > 0 )
		{
			// remove all the cache in the cluster the area is in
			DeleteClusterCache( clusterNum );
		}
		else if( clusterNum < 0 )
		{
			// if this is a portal remove all cache in both the front and back cluster
			const int portalNum = -clusterNum;
			if( portalNum > 0 && portalNum < file->GetNumPortals() )
			{
				const aasPortal_t& portal = file->GetPortal( portalNum );
				if( portal.clusters[0] > 0 && portal.clusters[0] < file->GetNumClusters() )
				{
					DeleteClusterCache( portal.clusters[0] );
				}
				if( portal.clusters[1] > 0 && portal.clusters[1] < file->GetNumClusters() )
				{
					DeleteClusterCache( portal.clusters[1] );
				}
			}
		}
	}
	if( clusterNum < 0 )
	{
		portalGraphRev = AAS_NextGlobalPortalGraphRev();
	}
	if( portalCacheIndex != NULL )
	{
		DeletePortalCache();
	}
	FlushFlowFields();	//puncho - ai-avoidance (WP-A6): the fields index this cache
}

/*
============
idAASLocal::DisableArea
============
*/
void idAASLocal::DisableArea( int areaNum )
{
	assert( areaNum > 0 && areaNum < file->GetNumAreas() );

	if( file->GetArea( areaNum ).travelFlags & TFL_INVALID )
	{
		return;
	}

	file->SetAreaTravelFlag( areaNum, TFL_INVALID );
	areaStateRev = AAS_NextGlobalAreaStateRev();
	//puncho start - R2 router: its door state follows
	if( router != NULL )
	{
		router->SetAreaEnabled( areaNum, false );
		if( ++routerRev == 0u )
		{
			routerRev = 1u;
		}
	}
	//puncho end - R2 router

	RemoveRoutingCacheUsingArea( areaNum );
	if( !AAS_ObstacleFixActive() )
	{
		FlushWallCache();	//puncho - ai-avoidance (WP-A2)
	}
}

/*
============
idAASLocal::EnableArea
============
*/
void idAASLocal::EnableArea( int areaNum )
{
	assert( areaNum > 0 && areaNum < file->GetNumAreas() );

	if( !( file->GetArea( areaNum ).travelFlags & TFL_INVALID ) )
	{
		return;
	}
	if( AAS_ObstacleFixActive() && areaNum < initiallyInvalidAreas.Num() && initiallyInvalidAreas[areaNum] != 0 )
	{
		return;
	}

	file->RemoveAreaTravelFlag( areaNum, TFL_INVALID );
	areaStateRev = AAS_NextGlobalAreaStateRev();
	//puncho start - R2 router: its door state follows
	if( router != NULL )
	{
		router->SetAreaEnabled( areaNum, true );
		if( ++routerRev == 0u )
		{
			routerRev = 1u;
		}
	}
	//puncho end - R2 router

	RemoveRoutingCacheUsingArea( areaNum );
	if( !AAS_ObstacleFixActive() )
	{
		FlushWallCache();	//puncho - ai-avoidance (WP-A2)
	}
}

/*
============
idAASLocal::BeginAreaStateBatch
============
*/
void idAASLocal::BeginAreaStateBatch()
{
	if( !file )
	{
		return;
	}
	if( areaStateBatchDepth == 0 )
	{
		pendingInvalidatedAreas.SetNum( 0 );
		if( router != NULL )
		{
			router->BeginAreaChanges();
		}
	}
	areaStateBatchDepth++;
}

/*
============
idAASLocal::EndAreaStateBatch
============
*/
void idAASLocal::EndAreaStateBatch()
{
	if( !file )
	{
		return;
	}
	if( areaStateBatchDepth <= 0 )
	{
		areaStateBatchDepth = 0;
		return;
	}
	areaStateBatchDepth--;
	if( areaStateBatchDepth > 0 )
	{
		return;
	}

	if( pendingInvalidatedAreas.Num() > 0 )
	{
		InvalidateScopedAreas( pendingInvalidatedAreas );
		pendingInvalidatedAreas.SetNum( 0 );
	}
	if( router != NULL )
	{
		router->EndAreaChanges();
	}
	batchCommitCount++;
}

/*
============
idAASLocal::CollectAreaStateAreas_r
============
*/
void idAASLocal::CollectAreaStateAreas_r( int nodeNum, const idBounds& bounds, const int areaContents, idList<int, TAG_AAS>& outAreas ) const
{
	int res;
	const aasNode_t* node;

	while( nodeNum != 0 )
	{
		if( nodeNum < 0 )
		{
			if( file->GetArea( -nodeNum ).contents & areaContents )
			{
				outAreas.Append( -nodeNum );
			}
			break;
		}
		node = &file->GetNode( nodeNum );
		res = bounds.PlaneSide( file->GetPlane( node->planeNum ) );
		if( res == PLANESIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == PLANESIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else
		{
			CollectAreaStateAreas_r( node->children[1], bounds, areaContents, outAreas );
			nodeNum = node->children[0];
		}
	}
}

/*
============
idAASLocal::SetAreaState_r
============
*/
bool idAASLocal::SetAreaState_r( int nodeNum, const idBounds& bounds, const int areaContents, bool disabled )
{
	int res;
	const aasNode_t* node;
	bool foundClusterPortal = false;

	while( nodeNum != 0 )
	{
		if( nodeNum < 0 )
		{
			// if this area is a cluster portal
			if( file->GetArea( -nodeNum ).contents & areaContents )
			{
				if( disabled )
				{
					DisableArea( -nodeNum );
				}
				else
				{
					EnableArea( -nodeNum );
				}
				foundClusterPortal |= true;
			}
			break;
		}
		node = &file->GetNode( nodeNum );
		res = bounds.PlaneSide( file->GetPlane( node->planeNum ) );
		if( res == PLANESIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == PLANESIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else
		{
			foundClusterPortal |= SetAreaState_r( node->children[1], bounds, areaContents, disabled );
			nodeNum = node->children[0];
		}
	}

	return foundClusterPortal;
}

/*
============
idAASLocal::SetAreaState
============
*/
bool idAASLocal::SetAreaState( const idBounds& bounds, const int areaContents, bool disabled )
{
	idBounds expBounds;

	if( !file )
	{
		return false;
	}

	expBounds[0] = bounds[0] - file->GetSettings().boundingBoxes[0][1];
	expBounds[1] = bounds[1] - file->GetSettings().boundingBoxes[0][0];

	// find all areas within or touching the bounds with the given contents and disable/enable them for routing
	BeginAreaStateBatch();
	const bool found = SetAreaState_r( 1, expBounds, areaContents, disabled );
	EndAreaStateBatch();
	return found;
}

/*
============
idAASLocal::SetAreaStateOwned

WP-AD4 (R2-B3, E-P2b-5, OD-6): Per-owner deduplicated area sets with increment-before-decrement
replace rule (zero 1->0->1 flicker) and per-AAS AREACONTENTS_OBSTACLE | AREACONTENTS_CLUSTERPORTAL retry.
============
*/
bool idAASLocal::SetAreaStateOwned( const aasOwnerKey_t& owner, const idBounds& bounds, const int areaContents, bool disabled )
{
	if( !file )
	{
		return false;
	}
	if( !AAS_ObstacleFixActive() || !owner.IsValid() )
	{
		return SetAreaState( bounds, areaContents, disabled );
	}

	const int numAreas = file->GetNumAreas();
	if( areaOwnerCount.Num() < numAreas )
	{
		areaOwnerCount.AssureSize( numAreas, 0 );
	}

	idBounds expBounds;
	expBounds[0] = bounds[0] - file->GetSettings().boundingBoxes[0][1];
	expBounds[1] = bounds[1] - file->GetSettings().boundingBoxes[0][0];

	idList<int, TAG_AAS> matchedAreas;
	CollectAreaStateAreas_r( 1, expBounds, areaContents, matchedAreas );
	// E-P2b-5 per-AAS retry when AREACONTENTS_OBSTACLE matches 0 areas
	if( matchedAreas.Num() == 0 && areaContents == AREACONTENTS_OBSTACLE )
	{
		CollectAreaStateAreas_r( 1, expBounds, AREACONTENTS_OBSTACLE | AREACONTENTS_CLUSTERPORTAL, matchedAreas );
	}

	if( matchedAreas.Num() > 1 )
	{
		matchedAreas.SortWithTemplate();
		int writeIdx = 1;
		for( int i = 1; i < matchedAreas.Num(); i++ )
		{
			if( matchedAreas[i] != matchedAreas[writeIdx - 1] )
			{
				matchedAreas[writeIdx++] = matchedAreas[i];
			}
		}
		matchedAreas.SetNum( writeIdx );
	}

	int existingIdx = -1;
	for( int i = 0; i < areaBlockers.Num(); i++ )
	{
		if( areaBlockers[i].owner == owner )
		{
			existingIdx = i;
			break;
		}
	}

	if( !disabled )
	{
		if( existingIdx >= 0 )
		{
			BeginAreaStateBatch();
			const idList<int, TAG_AAS>& oldAreas = areaBlockers[existingIdx].areas;
			for( int i = 0; i < oldAreas.Num(); i++ )
			{
				const int a = oldAreas[i];
				if( a > 0 && a < areaOwnerCount.Num() && areaOwnerCount[a] > 0 )
				{
					areaOwnerCount[a]--;
					if( areaOwnerCount[a] == 0 )
					{
						EnableArea( a );
					}
				}
			}
			areaBlockers.RemoveIndexFast( existingIdx );
			EndAreaStateBatch();
		}
		return ( matchedAreas.Num() > 0 );
	}

	if( matchedAreas.Num() == 0 )
	{
		if( existingIdx >= 0 )
		{
			ReleaseAreaStateOwner( owner );
		}
		return false;
	}

	BeginAreaStateBatch();
	// Replace rule: increment NEW area set BEFORE decrementing OLD area set so shared areas never flicker 1->0->1
	for( int i = 0; i < matchedAreas.Num(); i++ )
	{
		const int a = matchedAreas[i];
		if( a > 0 && a < areaOwnerCount.Num() )
		{
			if( areaOwnerCount[a] == 0 )
			{
				areaOwnerCount[a] = 1;
				DisableArea( a );
			}
			else if( areaOwnerCount[a] < 65535u )
			{
				areaOwnerCount[a]++;
			}
		}
	}
	if( existingIdx >= 0 )
	{
		const idList<int, TAG_AAS>& oldAreas = areaBlockers[existingIdx].areas;
		for( int i = 0; i < oldAreas.Num(); i++ )
		{
			const int a = oldAreas[i];
			if( a > 0 && a < areaOwnerCount.Num() && areaOwnerCount[a] > 0 )
			{
				areaOwnerCount[a]--;
				if( areaOwnerCount[a] == 0 )
				{
					EnableArea( a );
				}
			}
		}
		areaBlockers[existingIdx].areas = matchedAreas;
	}
	else
	{
		aasAreaBlocker_t& rec = areaBlockers.Alloc();
		rec.owner = owner;
		rec.areas = matchedAreas;
	}
	EndAreaStateBatch();
	return true;
}

/*
============
idAASLocal::ReleaseAreaStateOwner
============
*/
void idAASLocal::ReleaseAreaStateOwner( const aasOwnerKey_t& owner )
{
	if( !file || !owner.IsValid() )
	{
		return;
	}
	for( int i = 0; i < areaBlockers.Num(); i++ )
	{
		if( areaBlockers[i].owner == owner )
		{
			BeginAreaStateBatch();
			const idList<int, TAG_AAS>& oldAreas = areaBlockers[i].areas;
			for( int j = 0; j < oldAreas.Num(); j++ )
			{
				const int a = oldAreas[j];
				if( a > 0 && a < areaOwnerCount.Num() && areaOwnerCount[a] > 0 )
				{
					areaOwnerCount[a]--;
					if( areaOwnerCount[a] == 0 )
					{
						EnableArea( a );
					}
				}
			}
			areaBlockers.RemoveIndexFast( i );
			EndAreaStateBatch();
			return;
		}
	}
}

/*
============
idAASLocal::ReleaseAllAreaStateForEntity
============
*/
void idAASLocal::ReleaseAllAreaStateForEntity( int entityNumber, int spawnId )
{
	if( !file || entityNumber < 0 )
	{
		return;
	}
	bool startedBatch = false;
	for( int i = areaBlockers.Num() - 1; i >= 0; i-- )
	{
		if( areaBlockers[i].owner.entityNumber == entityNumber && areaBlockers[i].owner.spawnId == spawnId )
		{
			if( !startedBatch )
			{
				BeginAreaStateBatch();
				startedBatch = true;
			}
			const idList<int, TAG_AAS>& oldAreas = areaBlockers[i].areas;
			for( int j = 0; j < oldAreas.Num(); j++ )
			{
				const int a = oldAreas[j];
				if( a > 0 && a < areaOwnerCount.Num() && areaOwnerCount[a] > 0 )
				{
					areaOwnerCount[a]--;
					if( areaOwnerCount[a] == 0 )
					{
						EnableArea( a );
					}
				}
			}
			areaBlockers.RemoveIndexFast( i );
		}
	}
	if( startedBatch )
	{
		EndAreaStateBatch();
	}
}

/*
============
idAASLocal::GetBoundsAreas_r
============
*/
void idAASLocal::GetBoundsAreas_r( int nodeNum, const idBounds& bounds, idList<int>& areas ) const
{
	int res;
	const aasNode_t* node;

	while( nodeNum != 0 )
	{
		if( nodeNum < 0 )
		{
			areas.Append( -nodeNum );
			break;
		}
		node = &file->GetNode( nodeNum );
		res = bounds.PlaneSide( file->GetPlane( node->planeNum ) );
		if( res == PLANESIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == PLANESIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else
		{
			GetBoundsAreas_r( node->children[1], bounds, areas );
			nodeNum = node->children[0];
		}
	}
}

/*
============
idAASLocal::SetObstacleState
============
*/
void idAASLocal::SetObstacleState( const idRoutingObstacle* obstacle, bool enable )
{
	int i;
	const aasArea_t* area;
	idReachability* reach, *rev_reach;
	bool inside;

	if( file->HasFlatReach() )
	{
		EnsureDynReachArrays();
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();

		for( i = 0; i < obstacle->areas.Num(); i++ )
		{
			const int areaNum = obstacle->areas[i];
			RemoveRoutingCacheUsingArea( areaNum );

			const uint32 revBegin = file->GetAreaRevReachBegin( areaNum );
			const uint32 revEnd = file->GetAreaRevReachEnd( areaNum );
			const uint32 rBegin = file->GetAreaReachBegin( areaNum );
			const uint32 rEnd = file->GetAreaReachEnd( areaNum );

			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				const uint32 reachId = revHot[rIdx].reachId;
				const int effType = EffectiveReachTravelType( reachId, revHot[rIdx].travelType );
				if( effType & TFL_INVALID )
				{
					continue;
				}

				inside = false;
				const idVec3& revEndPos = reachCold[reachId].end;
				if( obstacle->bounds.ContainsPoint( revEndPos ) )
				{
					inside = true;
				}
				else
				{
					for( uint32 outId = rBegin; outId < rEnd; outId++ )
					{
						if( obstacle->bounds.LineIntersection( revEndPos, reachCold[outId].start ) )
						{
							inside = true;
							break;
						}
					}
				}

				if( inside )
				{
					if( enable )
					{
						// Legacy inverted polarity preserved verbatim when !AAS_ObstacleFixActive() (Fable B1: exact byte-- wrap 0 -> 255)
						const byte legacyByte = ( byte )( reachDisableCount[( int )reachId] - 1 );
						reachDisableCount[( int )reachId] = legacyByte;
						if( legacyByte == 0 )
						{
							if( IsReachDynDisabled( reachId ) )
							{
								ClearReachDynBit( reachId );
								if( activeBlockedReaches > 0 )
								{
									activeBlockedReaches--;
								}
							}
						}
					}
					else
					{
						if( !IsReachDynDisabled( reachId ) )
						{
							SetReachDynBit( reachId );
							activeBlockedReaches++;
						}
						reachDisableCount[( int )reachId] = ( uint16 )( ( byte )( reachDisableCount[( int )reachId] + 1 ) );
					}
				}
			}

#if !defined( ID_RETAIL )
			if( AAS_FlatReachVerifyEnabled() && file->HasLegacyReach() )
			{
				area = &file->GetArea( areaNum );
				if( revEnd > revBegin && area->legacyRevReach != NULL )
				{
					for( rev_reach = area->legacyRevReach; rev_reach; rev_reach = rev_reach->rev_next )
					{
						if( rev_reach->travelType & TFL_INVALID )
						{
							continue;
						}
						bool legInside = false;
						if( obstacle->bounds.ContainsPoint( rev_reach->end ) )
						{
							legInside = true;
						}
						else
						{
							for( reach = area->legacyReach; reach; reach = reach->next )
							{
								if( obstacle->bounds.LineIntersection( rev_reach->end, reach->start ) )
								{
									legInside = true;
									break;
								}
							}
						}
						if( legInside )
						{
							if( enable )
							{
								rev_reach->disableCount--;
								if( rev_reach->disableCount <= 0 )
								{
									rev_reach->travelType &= ~TFL_INVALID;
									rev_reach->disableCount = 0;
								}
							}
							else
							{
								rev_reach->travelType |= TFL_INVALID;
								rev_reach->disableCount++;
							}
						}
					}

					rev_reach = area->legacyRevReach;
					for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++, rev_reach = rev_reach->rev_next )
					{
						if( rev_reach == NULL )
						{
							common->Error( "aas_flatReachVerify: SetObstacleState legacyRevReach shorter than flat area=%d", areaNum );
						}
						const uint32 reachId = revHot[rIdx].reachId;
						const int baseType = file->GetReachHot( reachId ).travelType;
						const int effType = EffectiveReachTravelType( reachId, baseType );
						if( baseType != revHot[rIdx].travelType || ( IsReachDynDisabled( reachId ) && ( baseType & TFL_INVALID ) != 0 ) )
						{
							common->Error( "aas_flatReachVerify: SetObstacleState mutated idAASFile reachId=%u baseType=%d", reachId, baseType );
						}
						if( effType != rev_reach->travelType || reachDisableCount[( int )reachId] != rev_reach->disableCount )
						{
							common->Error( "aas_flatReachVerify: SetObstacleState mismatch area=%d reachId=%u flat=(type=%d,cnt=%u) legacy=(type=%d,cnt=%u)",
										   areaNum, reachId, effType, ( unsigned )reachDisableCount[( int )reachId],
										   rev_reach->travelType, ( unsigned )rev_reach->disableCount );
						}
					}
					if( rev_reach != NULL )
					{
						common->Error( "aas_flatReachVerify: SetObstacleState legacyRevReach longer than flat area=%d", areaNum );
					}
				}
			}
#endif
		}
		return;
	}

	// Legacy path (aas_flatReach 0): unmodified stock
	for( i = 0; i < obstacle->areas.Num(); i++ )
	{

		RemoveRoutingCacheUsingArea( obstacle->areas[i] );

		area = &file->GetArea( obstacle->areas[i] );

		for( rev_reach = area->legacyRevReach; rev_reach; rev_reach = rev_reach->rev_next )
		{

			if( rev_reach->travelType & TFL_INVALID )
			{
				continue;
			}

			inside = false;

			if( obstacle->bounds.ContainsPoint( rev_reach->end ) )
			{
				inside = true;
			}
			else
			{
				for( reach = area->legacyReach; reach; reach = reach->next )
				{
					if( obstacle->bounds.LineIntersection( rev_reach->end, reach->start ) )
					{
						inside = true;
						break;
					}
				}
			}

			if( inside )
			{
				if( enable )
				{
					rev_reach->disableCount--;
					if( rev_reach->disableCount <= 0 )
					{
						rev_reach->travelType &= ~TFL_INVALID;
						rev_reach->disableCount = 0;
					}
				}
				else
				{
					rev_reach->travelType |= TFL_INVALID;
					rev_reach->disableCount++;
				}
			}
		}
	}
}

/*
============
idAASLocal::AddObstacleAtSlot

WP-AD4: Fixed-polarity generational obstacle registration with endpoint AABB pre-filtering,
zero writes to flat idAASFile, exact blockedReachIds[] capture for O(k) removal, batched router
reach updates, and scoped cluster/portal invalidation ONLY for 0 -> 1 transitioning reaches.
============
*/
bool idAASLocal::AddObstacleAtSlot( uint16 slot, uint16 gen, const idBounds& bounds )
{
	if( !file || ( int )slot >= MAX_AAS_OBSTACLE_SLOTS )
	{
		return false;
	}

	if( obstacleSlots.Num() <= ( int )slot )
	{
		const int oldNum = obstacleSlots.Num();
		const int needed = ( int )slot + 1;
		if( obstacleSlots.NumAllocated() < needed )
		{
			// Fable Minor 5: Grow geometrically to avoid O(N^2) reallocation/copy of slot idLists
			obstacleSlots.Resize( Max( needed, Max( 16, obstacleSlots.NumAllocated() * 2 ) ) );
		}
		obstacleSlots.SetNum( needed );
		for( int k = oldNum; k < obstacleSlots.Num(); k++ )
		{
			obstacleSlots[k].active = false;
			obstacleSlots[k].gen = 0;
		}
	}

	aasObstacleSlot_t& s = obstacleSlots[( int )slot];
	if( s.active )
	{
		RemoveObstacleAtSlot( slot, s.gen );
	}

	EnsureDynReachArrays();

	s.active = true;
	s.gen = gen;
	s.bounds[0] = bounds[0] - file->GetSettings().boundingBoxes[0][1];
	s.bounds[1] = bounds[1] - file->GetSettings().boundingBoxes[0][0];
	s.areas.SetNum( 0 );
	s.blockedReachIds.SetNum( 0 );
	activeObstacleSlotCount++;

	if( file->GetNumNodes() > 1 )
	{
		idList<int> rawAreas;
		GetBoundsAreas_r( 1, s.bounds, rawAreas );
		if( rawAreas.Num() > 1 )
		{
			rawAreas.SortWithTemplate();
			int writeIdx = 1;
			for( int i = 1; i < rawAreas.Num(); i++ )
			{
				if( rawAreas[i] != rawAreas[writeIdx - 1] )
				{
					rawAreas[writeIdx++] = rawAreas[i];
				}
			}
			rawAreas.SetNum( writeIdx );
		}
		s.areas.SetNum( rawAreas.Num() );
		for( int i = 0; i < rawAreas.Num(); i++ )
		{
			s.areas[i] = rawAreas[i];
		}
	}

	const idVec3 bMin = s.bounds[0];
	const idVec3 bMax = s.bounds[1];
	const bool useFlat = file->HasFlatReach();
	uint64 lineTestsRun = 0;
	uint64 lineTestsSkipped = 0;

	idList<int, TAG_AAS> invAreas;
	if( router != NULL )
	{
		router->BeginReachChanges();
	}

	auto markReachBlocked = [&]( uint32 reachId, int fromA, int toA )
	{
		if( ( int )reachId >= reachDisableCount.Num() )
		{
			return;
		}
		s.blockedReachIds.Append( reachId );
		const uint16 prevCount = reachDisableCount[( int )reachId];
		if( prevCount < 65535u )
		{
			reachDisableCount[( int )reachId] = ( uint16 )( prevCount + 1u );
		}
		if( prevCount == 0u )
		{
			SetReachDynBit( reachId );
			activeBlockedReaches++;
			if( !useFlat && ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
			{
				legacyReachById[( int )reachId]->travelType |= TFL_INVALID;
			}
			if( router != NULL )
			{
				router->SetReachBlocked( reachId, true );
			}
			if( toA > 0 )
			{
				invAreas.Append( toA );
			}
			if( fromA > 0 && fromA != toA && ( file->GetArea( fromA ).cluster < 0 || file->GetArea( fromA ).cluster != file->GetArea( toA ).cluster ) )
			{
				invAreas.Append( fromA );
			}
		}
	};

	if( useFlat )
	{
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();

		for( int i = 0; i < s.areas.Num(); i++ )
		{
			const int areaNum = s.areas[i];
			const uint32 revBegin = file->GetAreaRevReachBegin( areaNum );
			const uint32 revEnd = file->GetAreaRevReachEnd( areaNum );
			if( revBegin >= revEnd )
			{
				continue;
			}
			const uint32 rBegin = file->GetAreaReachBegin( areaNum );
			const uint32 rEnd = file->GetAreaReachEnd( areaNum );
			const uint32 outDeg = rEnd - rBegin;

			// Pre-filter 1: union AABB of all outgoing reach start points in this area
			idBounds outStartBounds;
			outStartBounds.Clear();
			for( uint32 outId = rBegin; outId < rEnd; outId++ )
			{
				outStartBounds.AddPoint( reachCold[outId].start );
			}

			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				// Only skip statically invalid reaches; NEVER skip reaches dynamically disabled by another obstacle
				if( revHot[rIdx].travelType & TFL_INVALID )
				{
					continue;
				}
				const uint32 reachId = revHot[rIdx].reachId;
				const idVec3& p0 = reachCold[reachId].end;
				bool inside = false;
				if( s.bounds.ContainsPoint( p0 ) )
				{
					inside = true;
				}
				else if( outDeg > 0 )
				{
					// Per-area union reject: if p0 and ALL outgoing starts lie on the same outer side of s.bounds
					const bool areaReject =
						( p0.x < bMin.x && outStartBounds[1].x < bMin.x ) ||
						( p0.x > bMax.x && outStartBounds[0].x > bMax.x ) ||
						( p0.y < bMin.y && outStartBounds[1].y < bMin.y ) ||
						( p0.y > bMax.y && outStartBounds[0].y > bMax.y ) ||
						( p0.z < bMin.z && outStartBounds[1].z < bMin.z ) ||
						( p0.z > bMax.z && outStartBounds[0].z > bMax.z );
					if( areaReject )
					{
						lineTestsSkipped += outDeg;
					}
					else
					{
						for( uint32 outId = rBegin; outId < rEnd; outId++ )
						{
							const idVec3& p1 = reachCold[outId].start;
							// Pre-filter 2: 6-compare segment-AABB reject
							if( ( p0.x < bMin.x && p1.x < bMin.x ) || ( p0.x > bMax.x && p1.x > bMax.x ) ||
									( p0.y < bMin.y && p1.y < bMin.y ) || ( p0.y > bMax.y && p1.y > bMax.y ) ||
									( p0.z < bMin.z && p1.z < bMin.z ) || ( p0.z > bMax.z && p1.z > bMax.z ) )
							{
								lineTestsSkipped++;
								continue;
							}
							lineTestsRun++;
							if( s.bounds.LineIntersection( p0, p1 ) )
							{
								inside = true;
								break;
							}
						}
					}
				}
				if( inside )
				{
					markReachBlocked( reachId, revHot[rIdx].fromAreaNum, areaNum );
				}
			}
		}
	}
	else
	{
		// Legacy mode (!file->HasFlatReach()): mirror 0 <-> 1 onto legacyReachById
		for( int i = 0; i < s.areas.Num(); i++ )
		{
			const int areaNum = s.areas[i];
			const aasArea_t* area = &file->GetArea( areaNum );
			if( area->legacyRevReach == NULL )
			{
				continue;
			}
			idBounds outStartBounds;
			outStartBounds.Clear();
			uint32 outDeg = 0;
			for( const idReachability* reach = area->legacyReach; reach != NULL; reach = reach->next )
			{
				outStartBounds.AddPoint( reach->start );
				outDeg++;
			}

			for( const idReachability* rev_reach = area->legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
			{
				uint32 reachId = AAS_REACH_NONE;
				const int fromA = rev_reach->fromAreaNum;
				if( fromA >= 0 && fromA + 1 < legacyAreaReachOffset.Num() )
				{
					const uint32 cand = legacyAreaReachOffset[fromA] + ( uint32 )rev_reach->number;
					if( cand < ( uint32 )legacyReachById.Num() && legacyReachById[( int )cand] == rev_reach )
					{
						reachId = cand;
					}
					else
					{
						const uint32 b = legacyAreaReachOffset[fromA];
						const uint32 e = legacyAreaReachOffset[fromA + 1];
						for( uint32 c = b; c < e; c++ )
						{
							if( legacyReachById[( int )c] == rev_reach )
							{
								reachId = c;
								break;
							}
						}
					}
				}
				if( reachId == AAS_REACH_NONE )
				{
					continue;
				}
				// Skip only statically invalid reaches; NEVER skip reaches already dynamically blocked
				if( ( rev_reach->travelType & TFL_INVALID ) && !IsReachDynDisabled( reachId ) )
				{
					continue;
				}

				const idVec3& p0 = rev_reach->end;
				bool inside = false;
				if( s.bounds.ContainsPoint( p0 ) )
				{
					inside = true;
				}
				else if( outDeg > 0 )
				{
					const bool areaReject =
						( p0.x < bMin.x && outStartBounds[1].x < bMin.x ) ||
						( p0.x > bMax.x && outStartBounds[0].x > bMax.x ) ||
						( p0.y < bMin.y && outStartBounds[1].y < bMin.y ) ||
						( p0.y > bMax.y && outStartBounds[0].y > bMax.y ) ||
						( p0.z < bMin.z && outStartBounds[1].z < bMin.z ) ||
						( p0.z > bMax.z && outStartBounds[0].z > bMax.z );
					if( areaReject )
					{
						lineTestsSkipped += outDeg;
					}
					else
					{
						for( const idReachability* reach = area->legacyReach; reach != NULL; reach = reach->next )
						{
							const idVec3& p1 = reach->start;
							if( ( p0.x < bMin.x && p1.x < bMin.x ) || ( p0.x > bMax.x && p1.x > bMax.x ) ||
									( p0.y < bMin.y && p1.y < bMin.y ) || ( p0.y > bMax.y && p1.y > bMax.y ) ||
									( p0.z < bMin.z && p1.z < bMin.z ) || ( p0.z > bMax.z && p1.z > bMax.z ) )
							{
								lineTestsSkipped++;
								continue;
							}
							lineTestsRun++;
							if( s.bounds.LineIntersection( p0, p1 ) )
							{
								inside = true;
								break;
							}
						}
					}
				}
				if( inside )
				{
					markReachBlocked( reachId, fromA, areaNum );
				}
			}
		}
	}

	if( router != NULL )
	{
		router->EndReachChanges();
		if( invAreas.Num() > 0 && ++routerRev == 0u )
		{
			routerRev = 1u;
		}
	}

	lastObsLineTestsRun = lineTestsRun;
	lastObsLineTestsSkipped = lineTestsSkipped;

	if( invAreas.Num() > 0 )
	{
		InvalidateScopedAreas( invAreas );
	}
	return true;
}

/*
============
idAASLocal::RemoveObstacleAtSlot

WP-AD4: O(k) symmetric obstacle removal over exact recorded blockedReachIds[], validating slot & gen.
============
*/
void idAASLocal::RemoveObstacleAtSlot( uint16 slot, uint16 gen )
{
	if( !file || ( int )slot >= obstacleSlots.Num() )
	{
		return;
	}
	aasObstacleSlot_t& s = obstacleSlots[( int )slot];
	if( !s.active || s.gen != gen )
	{
		return;
	}

	const bool useFlat = file->HasFlatReach();
	const aasReachHot_t* const reachHot = useFlat ? file->GetReachHotPtr() : NULL;
	idList<int, TAG_AAS> invAreas;

	if( router != NULL )
	{
		router->BeginReachChanges();
	}

	for( int i = 0; i < s.blockedReachIds.Num(); i++ )
	{
		const uint32 reachId = s.blockedReachIds[i];
		if( ( int )reachId >= reachDisableCount.Num() )
		{
			continue;
		}
		if( reachDisableCount[( int )reachId] > 0u )
		{
			reachDisableCount[( int )reachId]--;
			if( reachDisableCount[( int )reachId] == 0u )
			{
				ClearReachDynBit( reachId );
				if( activeBlockedReaches > 0 )
				{
					activeBlockedReaches--;
				}
				if( !useFlat && ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
				{
					legacyReachById[( int )reachId]->travelType &= ~TFL_INVALID;
				}
				if( router != NULL )
				{
					router->SetReachBlocked( reachId, false );
				}
				int fromA = 0;
				int toA = 0;
				if( useFlat )
				{
					fromA = reachHot[reachId].fromAreaNum;
					toA = reachHot[reachId].toAreaNum;
				}
				else if( ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
				{
					fromA = legacyReachById[( int )reachId]->fromAreaNum;
					toA = legacyReachById[( int )reachId]->toAreaNum;
				}
				if( toA > 0 )
				{
					invAreas.Append( toA );
				}
				if( fromA > 0 && fromA != toA && ( file->GetArea( fromA ).cluster < 0 || file->GetArea( fromA ).cluster != file->GetArea( toA ).cluster ) )
				{
					invAreas.Append( fromA );
				}
			}
		}
	}

	if( router != NULL )
	{
		router->EndReachChanges();
		if( invAreas.Num() > 0 && ++routerRev == 0u )
		{
			routerRev = 1u;
		}
	}

	s.active = false;
	s.areas.SetNum( 0 );
	s.blockedReachIds.SetNum( 0 );
	if( activeObstacleSlotCount > 0 )
	{
		activeObstacleSlotCount--;
	}

	if( invAreas.Num() > 0 )
	{
		InvalidateScopedAreas( invAreas );
	}
}

/*
============
idAASLocal::AddObstacle
============
*/
aasHandle_t idAASLocal::AddObstacle( const idBounds& bounds )
{
	idRoutingObstacle* obstacle;

	if( !file )
	{
		return -1;
	}

	if( AAS_ObstacleFixActive() )
	{
		int freeSlot = -1;
		for( int i = 0; i < obstacleSlots.Num(); i++ )
		{
			if( !obstacleSlots[i].active )
			{
				freeSlot = i;
				break;
			}
		}
		if( freeSlot < 0 )
		{
			if( obstacleSlots.Num() >= MAX_AAS_OBSTACLE_SLOTS )
			{
				return -1;
			}
			freeSlot = obstacleSlots.Num();
		}
		localSlotGen = ( uint16 )( ( localSlotGen + 1u ) & 0x7FFFu );
		if( localSlotGen == 0u )
		{
			localSlotGen = 1u;
		}
		if( !AddObstacleAtSlot( ( uint16 )freeSlot, localSlotGen, bounds ) )
		{
			return -1;
		}
		return AAS_HandleMake( ( uint16 )freeSlot, localSlotGen );
	}

	obstacle = new( TAG_AAS ) idRoutingObstacle;
	obstacle->bounds[0] = bounds[0] - file->GetSettings().boundingBoxes[0][1];
	obstacle->bounds[1] = bounds[1] - file->GetSettings().boundingBoxes[0][0];
	GetBoundsAreas_r( 1, obstacle->bounds, obstacle->areas );
	SetObstacleState( obstacle, true );

	obstacleList.Append( obstacle );
	return obstacleList.Num() - 1;
}

/*
============
idAASLocal::RemoveObstacle
============
*/
void idAASLocal::RemoveObstacle( const aasHandle_t handle )
{
	if( !file )
	{
		return;
	}
	if( AAS_ObstacleFixActive() )
	{
		if( handle >= 0 )
		{
			RemoveObstacleAtSlot( AAS_HandleSlot( handle ), AAS_HandleGen( handle ) );
		}
		return;
	}
	if( ( handle >= 0 ) && ( handle < obstacleList.Num() ) )
	{
		SetObstacleState( obstacleList[handle], false );

		delete obstacleList[handle];
		obstacleList.RemoveIndex( handle );
	}
}

/*
============
idAASLocal::RemoveAllObstacles
============
*/
void idAASLocal::RemoveAllObstacles()
{
	int i;

	if( !file )
	{
		return;
	}

	if( activeObstacleSlotCount > 0 || obstacleSlots.Num() > 0 || numFluidVetoedAreas > 0 || activeBlockedReaches > 0 )
	{
		idList<int, TAG_AAS> invAreas;
		const bool useFlat = file->HasFlatReach();
		const aasReachHot_t* const reachHot = useFlat ? file->GetReachHotPtr() : NULL;
		const int numFlatReach = useFlat ? file->GetNumReachabilities() : 0;
		if( router != NULL )
		{
			router->BeginReachChanges();
		}
		auto unblockReach = [&]( uint32 reachId )
		{
			if( ( int )reachId < reachDisableCount.Num() )
			{
				reachDisableCount[( int )reachId] = 0u;
			}
			if( IsReachDynDisabled( reachId ) )
			{
				ClearReachDynBit( reachId );
				if( activeBlockedReaches > 0 )
				{
					activeBlockedReaches--;
				}
				if( !useFlat && ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
				{
					legacyReachById[( int )reachId]->travelType &= ~TFL_INVALID;
				}
				if( router != NULL )
				{
					router->SetReachBlocked( reachId, false );
				}
				int fromA = 0;
				int toA = 0;
				if( useFlat && reachHot != NULL && ( int )reachId < numFlatReach )
				{
					fromA = reachHot[reachId].fromAreaNum;
					toA = reachHot[reachId].toAreaNum;
				}
				else if( ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
				{
					fromA = legacyReachById[( int )reachId]->fromAreaNum;
					toA = legacyReachById[( int )reachId]->toAreaNum;
				}
				if( toA > 0 )
				{
					invAreas.Append( toA );
				}
				if( fromA > 0 && fromA != toA && ( file->GetArea( fromA ).cluster < 0 || file->GetArea( fromA ).cluster != file->GetArea( toA ).cluster ) )
				{
					invAreas.Append( fromA );
				}
			}
		};
		for( i = 0; i < obstacleSlots.Num(); i++ )
		{
			aasObstacleSlot_t& s = obstacleSlots[i];
			if( !s.active )
			{
				continue;
			}
			for( int j = 0; j < s.blockedReachIds.Num(); j++ )
			{
				const uint32 reachId = s.blockedReachIds[j];
				if( ( int )reachId < reachDisableCount.Num() && reachDisableCount[( int )reachId] > 0u )
				{
					unblockReach( reachId );
				}
			}
			s.active = false;
			s.areas.SetNum( 0 );
			s.blockedReachIds.SetNum( 0 );
		}
		for( int wordIdx = 0; wordIdx < disabledReachBits.Num(); wordIdx++ )
		{
			uint64 word = disabledReachBits[wordIdx];
			while( word != 0ull )
			{
				int bit = 0;
				const uint64 lsb = word & ( ~word + 1ull );
				if( ( lsb & 0xFFFFFFFF00000000ull ) != 0ull ) { bit += 32; }
				if( ( lsb & 0xFFFF0000FFFF0000ull ) != 0ull ) { bit += 16; }
				if( ( lsb & 0xFF00FF00FF00FF00ull ) != 0ull ) { bit += 8; }
				if( ( lsb & 0xF0F0F0F0F0F0F0F0ull ) != 0ull ) { bit += 4; }
				if( ( lsb & 0xCCCCCCCCCCCCCCCCull ) != 0ull ) { bit += 2; }
				if( ( lsb & 0xAAAAAAAAAAAAAAAAull ) != 0ull ) { bit += 1; }
				word &= ( word - 1ull );
				const uint32 reachId = ( uint32 )( wordIdx << 6 ) + ( uint32 )bit;
				unblockReach( reachId );
			}
		}
		if( router != NULL )
		{
			router->EndReachChanges();
			if( invAreas.Num() > 0 && ++routerRev == 0u )
			{
				routerRev = 1u;
			}
		}
		activeObstacleSlotCount = 0;
		obstacleSlots.SetNum( 0 );
		if( reachDisableCount.Num() > 0 )
		{
			memset( reachDisableCount.Ptr(), 0, ( size_t )reachDisableCount.Num() * sizeof( uint16 ) );
		}
		if( disabledReachBits.Num() > 0 )
		{
			memset( disabledReachBits.Ptr(), 0, ( size_t )disabledReachBits.Num() * sizeof( uint64 ) );
		}
		activeBlockedReaches = 0;
		if( fluidAreaVetoed.Num() > 0 )
		{
			memset( fluidAreaVetoed.Ptr(), 0, ( size_t )fluidAreaVetoed.Num() * sizeof( uint8 ) );
		}
		if( fluidAreaLastToggleMs.Num() > 0 )
		{
			memset( fluidAreaLastToggleMs.Ptr(), 0, ( size_t )fluidAreaLastToggleMs.Num() * sizeof( int ) );
		}
		fluidCandidateAreas.SetNum( 0 );
		fluidActiveVetoList.SetNum( 0 );
		fluidScannedSleepingBodies.SetNum( 0 );
		fluidNextScanCursor = 1;
		fluidProbeCursor = 0;
		fluidLastServiceMs = -1000;
		numFluidVetoedAreas = 0;
		lastFluidVetoSimStamp = 0u;
		fluidVetoStampValid = false;
		fluidVetoNeedsRetry = false;
		fluidRollingScanRemaining = 0;
		if( invAreas.Num() > 0 )
		{
			InvalidateScopedAreas( invAreas );
		}
	}

	for( i = 0; i < obstacleList.Num(); i++ )
	{
		SetObstacleState( obstacleList[i], false );
		delete obstacleList[i];
	}
	obstacleList.Clear();
}

/*
============
idAASLocal::GetNumFluidVetoedAreas
============
*/
int idAASLocal::GetNumFluidVetoedAreas() const
{
	return numFluidVetoedAreas;
}

/*
============
idAASLocal::ServiceFluidAreaVetoes

SJ4-B FL4-A2: Dynamic fluid depth/hazard veto overlay via ref-counted reachDisableCount
and router->BeginReachChanges()/SetReachBlocked()/EndReachChanges() (ZERO SwitchOff).
============
*/
void idAASLocal::ServiceFluidAreaVetoes( int gameTimeMs, bool immediate )
{
	const bool fluidActive = SJ_FluidHasAnyActiveOrWetState();
	if( file == NULL || ( !fluidActive && numFluidVetoedAreas == 0 ) )
	{
		if( !fluidActive )
		{
			fluidScannedSleepingBodies.SetNum( 0 );
			lastFluidVetoSimStamp = 0u;
			fluidVetoStampValid = false;
			fluidVetoNeedsRetry = false;
			fluidRollingScanRemaining = 0;
		}
		return;
	}
	if( !immediate && gameTimeMs >= fluidLastServiceMs && ( gameTimeMs - fluidLastServiceMs ) < 250 )
	{
		return;
	}
	const uint32 curSimStamp = fluidActive ? SJ_FluidGetSimChangeStamp() : 0u;
	const bool stampChanged = fluidActive && ( !fluidVetoStampValid || curSimStamp != lastFluidVetoSimStamp );
	if( !immediate && fluidActive && !stampChanged && !fluidVetoNeedsRetry && fluidRollingScanRemaining <= 0 )
	{
		fluidLastServiceMs = gameTimeMs;
		return;
	}
	fluidLastServiceMs = gameTimeMs;

	const int numAreas = file->GetNumAreas();
	if( numAreas <= 1 )
	{
		return;
	}
	EnsureDynReachArrays();
	if( reachDisableCount.Num() == 0 )
	{
		return;
	}
	if( fluidAreaVetoed.Num() < numAreas )
	{
		fluidAreaVetoed.AssureSize( numAreas, 0 );
	}
	if( fluidAreaLastToggleMs.Num() < numAreas )
	{
		fluidAreaLastToggleMs.AssureSize( numAreas, 0 );
	}

	const idBounds& box = file->GetSettings().boundingBoxes[0];
	const float h = Max( 32.0f, box[1].z - box[0].z );
	const float depthLimit = Min( 36.0f, 0.5f * h );

	fluidCandidateAreas.SetNum( 0 );
	idList<fluidScannedBody_t, TAG_AAS> nextSleepingBodies;
	idList<uint8, TAG_AAS> nextBodyWasAlreadyScanned;
	bool refreshedBodies = false;
	if( fluidActive )
	{
		if( stampChanged || immediate )
		{
			fluidRollingScanRemaining = numAreas - 1;
			lastFluidVetoSimStamp = curSimStamp;
			fluidVetoStampValid = true;
		}
		if( stampChanged || immediate || fluidVetoNeedsRetry )
		{
			refreshedBodies = true;
			idList<sjFluidBodyInfo_t> bodies;
			SJ_FluidGetAllBodies( bodies );
			for( int b = 0; b < bodies.Num(); b++ )
			{
				if( bodies[b].worldBounds.IsCleared() )
				{
					continue;
				}
				bool alreadyScanned = false;
				if( bodies[b].activeCellCount == 0 )
				{
					for( int s = 0; s < fluidScannedSleepingBodies.Num(); s++ )
					{
						const fluidScannedBody_t& sb = fluidScannedSleepingBodies[s];
						if( sb.bodyId == bodies[b].bodyId &&
							sb.generation == bodies[b].generation &&
							sb.worldBounds.Compare( bodies[b].worldBounds, 0.05f ) )
						{
							alreadyScanned = true;
							break;
						}
					}
					fluidScannedBody_t entry;
					entry.bodyId = bodies[b].bodyId;
					entry.generation = bodies[b].generation;
					entry.worldBounds = bodies[b].worldBounds;
					nextSleepingBodies.Append( entry );
					nextBodyWasAlreadyScanned.Append( alreadyScanned ? 1 : 0 );
				}
				if( immediate || !alreadyScanned )
				{
					GetBoundsAreas_r( 1, bodies[b].worldBounds.Expand( 16.0f ), fluidCandidateAreas );
				}
			}
		}
		// Bounded rolling catch-up slice catches isolated burning/thin-film cells after fluid changes
		if( fluidRollingScanRemaining > 0 )
		{
			const int sliceCount = Min( 64, Min( numAreas - 1, fluidRollingScanRemaining ) );
			if( fluidNextScanCursor < 1 || fluidNextScanCursor >= numAreas )
			{
				fluidNextScanCursor = 1;
			}
			for( int k = 0; k < sliceCount; k++ )
			{
				fluidCandidateAreas.Append( fluidNextScanCursor );
				fluidNextScanCursor++;
				if( fluidNextScanCursor >= numAreas )
				{
					fluidNextScanCursor = 1;
				}
			}
			fluidRollingScanRemaining -= sliceCount;
		}
	}
	for( int i = 0; i < fluidActiveVetoList.Num(); i++ )
	{
		fluidCandidateAreas.Append( fluidActiveVetoList[i] );
	}
	if( fluidCandidateAreas.Num() == 0 )
	{
		if( !fluidActive )
		{
			fluidScannedSleepingBodies.SetNum( 0 );
			lastFluidVetoSimStamp = 0u;
			fluidVetoStampValid = false;
			fluidVetoNeedsRetry = false;
			fluidRollingScanRemaining = 0;
		}
		else
		{
			if( refreshedBodies )
			{
				fluidScannedSleepingBodies = nextSleepingBodies;
			}
			fluidVetoNeedsRetry = false;
		}
		return;
	}
	if( fluidCandidateAreas.Num() > 1 )
	{
		std::sort( fluidCandidateAreas.Ptr(), fluidCandidateAreas.Ptr() + fluidCandidateAreas.Num() );
		int writeIdx = 1;
		for( int i = 1; i < fluidCandidateAreas.Num(); i++ )
		{
			if( fluidCandidateAreas[i] != fluidCandidateAreas[writeIdx - 1] )
			{
				fluidCandidateAreas[writeIdx++] = fluidCandidateAreas[i];
			}
		}
		fluidCandidateAreas.SetNum( writeIdx );
	}

	const bool useFlat = file->HasFlatReach();
	const aasRevReachHot_t* const revHot = useFlat ? file->GetRevReachHotPtr() : NULL;
	const aasReachCold_t* const reachCold = useFlat ? file->GetReachColdPtr() : NULL;

	idList<int, TAG_AAS> invAreas;
	bool beganRouterBatch = false;
	int numSwitches = 0;
	int numProbes = 0;
	bool hitCap = false;
	bool skippedByDwell = false;
	const int maxFluidVetoSwitches = Max( 16, fluidCandidateAreas.Num() / 4 );
	constexpr int MAX_FLUID_PROBES_PER_SERVICE = 128;

	auto toggleIncomingReach = [&]( uint32 reachId, int fromA, int toA, bool block )
	{
		if( ( int )reachId >= reachDisableCount.Num() )
		{
			return;
		}
		if( block )
		{
			const uint16 prevCount = reachDisableCount[( int )reachId];
			if( prevCount < 65535u )
			{
				reachDisableCount[( int )reachId] = ( uint16 )( prevCount + 1u );
			}
			if( prevCount == 0u )
			{
				SetReachDynBit( reachId );
				activeBlockedReaches++;
				if( !useFlat && ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
				{
					legacyReachById[( int )reachId]->travelType |= TFL_INVALID;
				}
				if( router != NULL )
				{
					if( !beganRouterBatch )
					{
						router->BeginReachChanges();
						beganRouterBatch = true;
					}
					router->SetReachBlocked( reachId, true );
				}
				if( toA > 0 )
				{
					invAreas.Append( toA );
				}
				if( fromA > 0 && fromA != toA && ( file->GetArea( fromA ).cluster < 0 || file->GetArea( fromA ).cluster != file->GetArea( toA ).cluster ) )
				{
					invAreas.Append( fromA );
				}
			}
		}
		else
		{
			if( reachDisableCount[( int )reachId] > 0u )
			{
				reachDisableCount[( int )reachId]--;
				if( reachDisableCount[( int )reachId] == 0u )
				{
					ClearReachDynBit( reachId );
					if( activeBlockedReaches > 0 )
					{
						activeBlockedReaches--;
					}
					if( !useFlat && ( int )reachId < legacyReachById.Num() && legacyReachById[( int )reachId] != NULL )
					{
						legacyReachById[( int )reachId]->travelType &= ~TFL_INVALID;
					}
					if( router != NULL )
					{
						if( !beganRouterBatch )
						{
							router->BeginReachChanges();
							beganRouterBatch = true;
						}
						router->SetReachBlocked( reachId, false );
					}
					if( toA > 0 )
					{
						invAreas.Append( toA );
					}
					if( fromA > 0 && fromA != toA && ( file->GetArea( fromA ).cluster < 0 || file->GetArea( fromA ).cluster != file->GetArea( toA ).cluster ) )
					{
						invAreas.Append( fromA );
					}
				}
			}
		}
	};

	const int numCandidates = fluidCandidateAreas.Num();
	const int startIdx = ( !immediate && numCandidates > MAX_FLUID_PROBES_PER_SERVICE ) ? ( fluidProbeCursor % numCandidates ) : 0;
	int processedSteps = 0;

	for( int step = 0; step < numCandidates; step++ )
	{
		if( !immediate && ( numSwitches >= maxFluidVetoSwitches || numProbes >= MAX_FLUID_PROBES_PER_SERVICE ) )
		{
			hitCap = true;
			break;
		}
		processedSteps++;
		const int areaNum = fluidCandidateAreas[( startIdx + step ) % numCandidates];
		if( areaNum <= 0 || areaNum >= numAreas )
		{
			continue;
		}
		const aasArea_t& area = file->GetArea( areaNum );
		const bool currentlyVetoed = ( fluidAreaVetoed[areaNum] != 0 );
		if( ( area.flags & AREA_REACHABLE_WALK ) == 0 )
		{
			continue;
		}
		if( !currentlyVetoed && ( area.travelFlags & TFL_INVALID ) != 0 )
		{
			continue;
		}

		auto evaluateSample = [&]( const sjFluidSample_t& s ) -> bool
		{
			const bool hazardous = ( s.isBurning || s.dominantElement == SJ_ELEM_LAVA || s.dominantElement == SJ_ELEM_SLIME );
			if( hazardous )
			{
				if( currentlyVetoed )
				{
					return ( s.totalLiquidDepth >= 0.35f || s.isBurning );
				}
				return ( s.totalLiquidDepth >= 0.5f || s.isBurning );
			}
			if( currentlyVetoed )
			{
				return ( s.totalLiquidDepth > Max( 12.0f, depthLimit - 4.0f ) );
			}
			return ( s.totalLiquidDepth > depthLimit );
		};

		bool wantVeto = false;
		if( fluidActive )
		{
			sjFluidSample_t sample;
			if( SJ_FluidSamplePoint( AreaCenter( areaNum ), sample ) )
			{
				wantVeto = evaluateSample( sample );
			}
			if( !wantVeto )
			{
				constexpr int MAX_REACH_PROBES_PER_AREA = 8;
				int reachProbes = 0;
				if( useFlat )
				{
					const uint32 outBegin = file->GetAreaReachBegin( areaNum );
					const uint32 outEnd = file->GetAreaReachEnd( areaNum );
					for( uint32 rIdx = outBegin; rIdx < outEnd && reachProbes < MAX_REACH_PROBES_PER_AREA && !wantVeto; ++rIdx )
					{
						if( SJ_FluidSamplePoint( reachCold[rIdx].start + idVec3( 0.0f, 0.0f, 1.0f ), sample ) )
						{
							wantVeto = evaluateSample( sample );
						}
						reachProbes++;
					}
					const uint32 inBegin = file->GetAreaRevReachBegin( areaNum );
					const uint32 inEnd = file->GetAreaRevReachEnd( areaNum );
					for( uint32 rIdx = inBegin; rIdx < inEnd && reachProbes < MAX_REACH_PROBES_PER_AREA && !wantVeto; ++rIdx )
					{
						const uint32 rid = revHot[rIdx].reachId;
						if( SJ_FluidSamplePoint( reachCold[rid].end + idVec3( 0.0f, 0.0f, 1.0f ), sample ) )
						{
							wantVeto = evaluateSample( sample );
						}
						reachProbes++;
					}
				}
				else
				{
					for( const idReachability* reach = area.legacyReach; reach != NULL && reachProbes < MAX_REACH_PROBES_PER_AREA && !wantVeto; reach = reach->next )
					{
						if( SJ_FluidSamplePoint( reach->start + idVec3( 0.0f, 0.0f, 1.0f ), sample ) )
						{
							wantVeto = evaluateSample( sample );
						}
						reachProbes++;
					}
					for( const idReachability* rev_reach = area.legacyRevReach; rev_reach != NULL && reachProbes < MAX_REACH_PROBES_PER_AREA && !wantVeto; rev_reach = rev_reach->rev_next )
					{
						if( SJ_FluidSamplePoint( rev_reach->end + idVec3( 0.0f, 0.0f, 1.0f ), sample ) )
						{
							wantVeto = evaluateSample( sample );
						}
						reachProbes++;
					}
				}
			}
			numProbes++;
		}
		if( wantVeto == currentlyVetoed )
		{
			continue;
		}
		if( !immediate )
		{
			const int lastMs = fluidAreaLastToggleMs[areaNum];
			if( lastMs != 0 && gameTimeMs >= lastMs && ( gameTimeMs - lastMs ) < 1000 )
			{
				skippedByDwell = true;
				continue;
			}
		}

		fluidAreaVetoed[areaNum] = wantVeto ? 1 : 0;
		if( wantVeto )
		{
			fluidAreaLastToggleMs[areaNum] = ( gameTimeMs != 0 ) ? gameTimeMs : 1;
			fluidActiveVetoList.Append( areaNum );
		}
		else
		{
			fluidAreaLastToggleMs[areaNum] = immediate ? 0 : ( ( gameTimeMs != 0 ) ? gameTimeMs : 1 );
			const int listIdx = fluidActiveVetoList.FindIndex( areaNum );
			if( listIdx >= 0 )
			{
				fluidActiveVetoList.RemoveIndexFast( listIdx );
			}
		}
		numFluidVetoedAreas = fluidActiveVetoList.Num();
		numSwitches++;

		if( useFlat )
		{
			const uint32 revBegin = file->GetAreaRevReachBegin( areaNum );
			const uint32 revEnd = file->GetAreaRevReachEnd( areaNum );
			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				if( revHot[rIdx].travelType & TFL_INVALID )
				{
					continue;
				}
				toggleIncomingReach( revHot[rIdx].reachId, revHot[rIdx].fromAreaNum, areaNum, wantVeto );
			}
		}
		else if( area.legacyRevReach != NULL )
		{
			for( const idReachability* rev_reach = area.legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
			{
				uint32 reachId = AAS_REACH_NONE;
				const int fromA = rev_reach->fromAreaNum;
				if( fromA >= 0 && fromA + 1 < legacyAreaReachOffset.Num() )
				{
					const uint32 cand = legacyAreaReachOffset[fromA] + ( uint32 )rev_reach->number;
					if( cand < ( uint32 )legacyReachById.Num() && legacyReachById[( int )cand] == rev_reach )
					{
						reachId = cand;
					}
					else
					{
						const uint32 b = legacyAreaReachOffset[fromA];
						const uint32 e = legacyAreaReachOffset[fromA + 1];
						for( uint32 c = b; c < e; c++ )
						{
							if( legacyReachById[( int )c] == rev_reach )
							{
								reachId = c;
								break;
							}
						}
					}
				}
				if( reachId == AAS_REACH_NONE )
				{
					continue;
				}
				if( ( rev_reach->travelType & TFL_INVALID ) && !IsReachDynDisabled( reachId ) )
				{
					continue;
				}
				toggleIncomingReach( reachId, fromA, areaNum, wantVeto );
			}
		}
	}

	if( !immediate && numCandidates > MAX_FLUID_PROBES_PER_SERVICE )
	{
		fluidProbeCursor = ( startIdx + processedSteps ) % numCandidates;
	}
	else
	{
		fluidProbeCursor = 0;
	}

	if( !fluidActive )
	{
		fluidScannedSleepingBodies.SetNum( 0 );
		lastFluidVetoSimStamp = 0u;
		fluidVetoStampValid = false;
		fluidVetoNeedsRetry = false;
		fluidRollingScanRemaining = 0;
	}
	else if( !hitCap && !skippedByDwell )
	{
		if( refreshedBodies )
		{
			fluidScannedSleepingBodies = nextSleepingBodies;
		}
		fluidVetoNeedsRetry = false;
	}
	else
	{
		fluidVetoNeedsRetry = true;
		if( refreshedBodies )
		{
			fluidScannedSleepingBodies.SetNum( 0 );
			for( int s = 0; s < nextSleepingBodies.Num(); s++ )
			{
				if( nextBodyWasAlreadyScanned[s] != 0 )
				{
					fluidScannedSleepingBodies.Append( nextSleepingBodies[s] );
				}
			}
		}
	}

	if( beganRouterBatch && router != NULL )
	{
		router->EndReachChanges();
		if( invAreas.Num() > 0 && ++routerRev == 0u )
		{
			routerRev = 1u;
		}
	}
	if( invAreas.Num() > 0 )
	{
		InvalidateScopedAreas( invAreas );
	}
}

