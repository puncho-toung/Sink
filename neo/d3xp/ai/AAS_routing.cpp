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
#include "../Game_local.h"		// for print and error
#include "AAS_router.h"	//puncho - R2 router

#define CACHETYPE_AREA				1
#define CACHETYPE_PORTAL			2

//puncho - R2 widening: the default was 2048. A cache entry is 4 bytes now (a 16-bit time and a 16-bit selector; it was
// 3), and 2731 KB holds the caches 2048 KB held. Measured on the open tile: with 2048 the widened build evicted
// 18,160 times in a pass in which the old build evicted 113 times; with 2731 it evicted 95 times
static idCVar aas_routingCacheKB( "aas_routingCacheKB", "2731", CVAR_GAME | CVAR_INTEGER, "the least routing cache budget in KB per AAS size class ( aas_routingCacheAuto raises it )", 1, 1048576 );
static idCVar aas_saturateTravelTime( "aas_saturateTravelTime", "1", CVAR_GAME | CVAR_BOOL, "saturate routing travel times instead of wrapping" );
extern idCVar aas_runtimeFixes;	//puncho - 2C-1 F4: aas/AASFile_sample.cpp
//puncho start - Phase 2C AAS router: the cache budget and the walk from the origin ( plans/single-map/2C/AAS-router )
static idCVar aas_routingCacheAuto( "aas_routingCacheAuto", "1", CVAR_GAME | CVAR_BOOL, "1 = the routing cache budget is at least S once for each travel flag set that has routed through a portal since the map load ( at least 1, at most 4 ) plus S / 4, up to aas_routingCacheAutoMaxKB; S = the area caches the portals of all clusters can need ( over the clusters, portals x the cluster's area cache ); 0 = aas_routingCacheKB alone, as before" );
static idCVar aas_routingCacheAutoMaxKB( "aas_routingCacheAutoMaxKB", "262144", CVAR_GAME | CVAR_INTEGER, "the most the automatic routing cache budget takes, in KB per AAS size class", 1, 4194304 );
static idCVar aas_routeOriginFree( "aas_routeOriginFree", "1", CVAR_GAME | CVAR_BOOL, "routing from an area inside a cluster: 1 = its same-cluster answer is compared with the routes through portals without the walk from the origin, which is then added once to the answer chosen; 0 = the walk is added to the same-cluster answer only, as stock ( a monster can turn back and forth )" );
//puncho end - Phase 2C AAS router

unsigned short idAASLocal::ClampTravelTime( int value, bool saturate ) const
{
	if( saturate && value > 65535 )
	{
		if( travelSaturated < INT_MAX )
		{
			travelSaturated++;
		}
		return 65535;
	}
	return ( unsigned short )value;
}

void idAASLocal::GetRoutingStats( int& bytes, int& evictions, int& saturated ) const
{
	bytes = ( totalCacheMemory > INT_MAX ) ? INT_MAX : ( int )totalCacheMemory;	//puncho - R2 scale guards: the count is 64 bits, this answer stays an int
	evictions = cacheEvictions;
	saturated = travelSaturated;
}

//puncho start - Phase 2C AAS router: the budget RouteToGoalArea evicts down to; aas_routingCacheKB is the least
long long idAASLocal::RoutingCacheBudget() const
{
	long long budget = ( long long )aas_routingCacheKB.GetInteger() * 1024;
	if( aas_routingCacheAuto.GetBool() )
	{
		// E-AR-1: the sum once for each travel flag set routing through portals ( walkers and flyers share one AAS file )
		const long long sets = Max( numRoutingFlagSets, 1 );
		budget = Max( budget, Min( routingCacheAutoBytes * sets + routingCacheAutoBytes / 4, ( long long )aas_routingCacheAutoMaxKB.GetInteger() * 1024 ) );
	}
	return budget;
}

// E-AR-1: called where a goal's portal cache is made; a set not seen since SetupRoutingCache counts from the next ask
void idAASLocal::NoteRoutingFlagSet( int travelFlags ) const
{
	for( int i = 0; i < numRoutingFlagSets; i++ )
	{
		if( routingFlagSets[i] == travelFlags )
		{
			return;
		}
	}
	if( numRoutingFlagSets < MAX_AAS_ROUTING_FLAG_SETS )
	{
		routingFlagSets[numRoutingFlagSets++] = travelFlags;
	}
}
//puncho end - Phase 2C AAS router

//puncho - R2 router: LEDGE_TRAVELTIME_PANALTY is in aas/AASFile.h now

/*
============
idRoutingCache::idRoutingCache
============
*/
idRoutingCache::idRoutingCache( int size )
{
	areaNum = 0;
	cluster = 0;
	next = prev = NULL;
	time_next = time_prev = NULL;
	travelFlags = 0;
	startTravelTime = 0;
	type = 0;
	this->size = size;
	reachabilities = new( TAG_AAS ) unsigned short[size];	//puncho - R2 widening: was byte
	memset( reachabilities, 0, size * sizeof( reachabilities[0] ) );
	travelTimes = new( TAG_AAS ) unsigned short[size];
	memset( travelTimes, 0, size * sizeof( travelTimes[0] ) );
}

/*
============
idRoutingCache::~idRoutingCache
============
*/
idRoutingCache::~idRoutingCache()
{
	delete [] reachabilities;
	delete [] travelTimes;
}

/*
============
idRoutingCache::Size
============
*/
int idRoutingCache::Size() const
{
	return sizeof( idRoutingCache ) + size * sizeof( reachabilities[0] ) + size * sizeof( travelTimes[0] );
}

/*
============
idAASLocal::AreaTravelTime
============
*/
unsigned short idAASLocal::AreaTravelTime( int areaNum, const idVec3& start, const idVec3& end ) const
{
	float dist;

	dist = ( end - start ).Length();

	if( file->GetArea( areaNum ).travelFlags & TFL_CROUCH )
	{
		dist *= 100.0f / 100.0f;
	}
	else if( file->GetArea( areaNum ).travelFlags & TFL_WATER )
	{
		dist *= 100.0f / 150.0f;
	}
	else
	{
		dist *= 100.0f / 300.0f;
	}
	if( dist < 1.0f )
	{
		return 1;
	}
	return ClampTravelTime( idMath::Ftoi( dist ), aas_saturateTravelTime.GetBool() );
}

/*
============
idAASLocal::CalculateAreaTravelTimes
============
*/
void idAASLocal::CalculateAreaTravelTimes()
{
	int n, i, j, numReach, numRevReach, t, maxt;
	byte* bytePtr;
	idReachability* reach, *rev_reach;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	//puncho start - R2 widening: the counts of every area first. The most reachabilities entering one area sizes
	// the zeros UpdateAreaRoutingCache starts from; the total below is summed in 64 bits and checked before
	// anything is allocated
	long long totalAreaTravelTimes = 0;
	int numReachabilities = 0;
	int maxOutReach = 0;
	maxInReach = 1;
	for( n = 0; n < file->GetNumAreas(); n++ )
	{
		numReach = 0;
		for( reach = file->GetArea( n ).reach; reach; reach = reach->next )
		{
			numReach++;
		}
		numRevReach = 0;
		for( rev_reach = file->GetArea( n ).rev_reach; rev_reach; rev_reach = rev_reach->rev_next )
		{
			numRevReach++;
		}
		numReachabilities += numReach;
		if( numReach > maxOutReach )
		{
			maxOutReach = numReach;
		}
		if( numRevReach > maxInReach )
		{
			maxInReach = numRevReach;
		}
	}
	//puncho end - R2 widening

	// get total memory for all area travel times
	numAreaTravelTimes = 0;
	for( n = 0; n < file->GetNumAreas(); n++ )
	{

		if( !( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		numReach = 0;
		for( reach = file->GetArea( n ).reach; reach; reach = reach->next )
		{
			numReach++;
		}

		numRevReach = 0;
		for( rev_reach = file->GetArea( n ).rev_reach; rev_reach; rev_reach = rev_reach->rev_next )
		{
			numRevReach++;
		}
		//puncho start - R2 widening: the cap is refused here, by name, before the travel times are allocated
		if( numReach > MAX_REACH_PER_AREA )
		{
			// the object goes back to no file before the error: a file left set would be kept by the next Init of
			// the same map, which sets up no routing
			const idStr refusedName = file->GetName();
			Shutdown();
			gameLocal.Error( "AAS %s: area %d has %d reachabilities, MAX_REACH_PER_AREA is %d", refusedName.c_str(), n, numReach, MAX_REACH_PER_AREA );
		}
		totalAreaTravelTimes += ( long long )numReach * numRevReach;
		//puncho end - R2 widening
	}

	//puncho start - R2 widening
	if( totalAreaTravelTimes > ( long long )MAX_AREA_TRAVEL_TIMES )	//puncho - Phase 2C P5 fix F2: the number as before, now the one the AAS compiler refuses by
	{
		const idStr refusedName = file->GetName();	// as the refusal above
		Shutdown();
		gameLocal.Error( "AAS %s: %lld area travel times are more than fit", refusedName.c_str(), totalAreaTravelTimes );
	}
	numAreaTravelTimes = ( int )totalAreaTravelTimes;
	zeroAreaTravelTimes = ( unsigned short* ) Mem_ClearedAlloc( maxInReach * sizeof( unsigned short ), TAG_AAS );
	gameLocal.Printf( "AAS %s: %d areas, %d planes, %d reachabilities, most out of one area %d, most into one area %d, %d area travel times\n",
					  file->GetName(), file->GetNumAreas(), file->GetNumPlanes(), numReachabilities, maxOutReach, maxInReach, numAreaTravelTimes );
	//puncho end - R2 widening

	areaTravelTimes = ( unsigned short* ) Mem_Alloc( numAreaTravelTimes * sizeof( unsigned short ), TAG_AAS );
	bytePtr = ( byte* ) areaTravelTimes;

	for( n = 0; n < file->GetNumAreas(); n++ )
	{

		if( !( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		// for each reachability that starts in this area calculate the travel time
		// towards all the reachabilities that lead towards this area
		for( maxt = i = 0, reach = file->GetArea( n ).reach; reach; reach = reach->next, i++ )
		{
			assert( i < MAX_REACH_PER_AREA );
			if( i >= MAX_REACH_PER_AREA )
			{
				Shutdown();	//puncho - R2 widening: as the refusals above; it also frees the travel times allocated by now
				gameLocal.Error( "i >= MAX_REACH_PER_AREA" );
			}
			reach->number = i;
			reach->disableCount = 0;
			reach->areaTravelTimes = ( unsigned short* ) bytePtr;
			for( j = 0, rev_reach = file->GetArea( n ).rev_reach; rev_reach; rev_reach = rev_reach->rev_next, j++ )
			{
				t = AreaTravelTime( n, reach->start, rev_reach->end );
				reach->areaTravelTimes[j] = t;
				if( t > maxt )
				{
					maxt = t;
				}
			}
			bytePtr += j * sizeof( unsigned short );
		}

		// if this area is a portal
		if( file->GetArea( n ).cluster < 0 )
		{
			// set the maximum travel time through this portal
			file->SetPortalMaxTravelTime( -file->GetArea( n ).cluster, maxt );
		}
	}

	// RB: 64 bit fixes, changed unsigned int to ptrdiff_t, SRS - added ptrdiff_t casts on RHS for type consistency across compare operator
	assert( ( ( ptrdiff_t ) bytePtr - ( ptrdiff_t ) areaTravelTimes ) <= ( ptrdiff_t ) numAreaTravelTimes * ( ptrdiff_t ) sizeof( unsigned short ) );
	// RB end

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.calcTravelTimesUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		g_aasLoadCensus.travelTimesBytes = ( uint64 )numAreaTravelTimes * ( uint64 )sizeof( unsigned short );
		common->Printf( "aasLoadCensus [routing]: %s calcTravelTimesUs=%llu travelTimesBytes=%llu (%.2f MB) numAreas=%d numReach=%d maxOut=%d maxIn=%d\n",
						file->GetName(),
						( unsigned long long )g_aasLoadCensus.calcTravelTimesUs,
						( unsigned long long )g_aasLoadCensus.travelTimesBytes,
						( double )g_aasLoadCensus.travelTimesBytes / ( 1024.0 * 1024.0 ),
						file->GetNumAreas(), numReachabilities, maxOutReach, maxInReach );
	}
}

/*
============
idAASLocal::DeleteAreaTravelTimes
============
*/
void idAASLocal::DeleteAreaTravelTimes()
{
	Mem_Free( areaTravelTimes );
	areaTravelTimes = NULL;
	numAreaTravelTimes = 0;
	//puncho start - R2 widening
	Mem_Free( zeroAreaTravelTimes );
	zeroAreaTravelTimes = NULL;
	maxInReach = 0;
	//puncho end - R2 widening
}

/*
============
idAASLocal::SetupRoutingCache
============
*/
void idAASLocal::SetupRoutingCache()
{
	int i;
	byte* bytePtr;

	areaCacheIndexSize = 0;
	for( i = 0; i < file->GetNumClusters(); i++ )
	{
		areaCacheIndexSize += file->GetCluster( i ).numReachableAreas;
	}
	areaCacheIndex = ( idRoutingCache*** ) Mem_ClearedAlloc( file->GetNumClusters() * sizeof( idRoutingCache** ) +
					 areaCacheIndexSize * sizeof( idRoutingCache* ), TAG_AAS );
	bytePtr = ( ( byte* )areaCacheIndex ) + file->GetNumClusters() * sizeof( idRoutingCache** );
	for( i = 0; i < file->GetNumClusters(); i++ )
	{
		areaCacheIndex[i] = ( idRoutingCache** ) bytePtr;
		bytePtr += file->GetCluster( i ).numReachableAreas * sizeof( idRoutingCache* );
	}

	portalCacheIndexSize = file->GetNumAreas();
	portalCacheIndex = ( idRoutingCache** ) Mem_ClearedAlloc( portalCacheIndexSize * sizeof( idRoutingCache* ), TAG_AAS );

	areaUpdate = ( idRoutingUpdate* ) Mem_ClearedAlloc( file->GetNumAreas() * sizeof( idRoutingUpdate ), TAG_AAS );
	portalUpdate = ( idRoutingUpdate* ) Mem_ClearedAlloc( ( file->GetNumPortals() + 1 ) * sizeof( idRoutingUpdate ), TAG_AAS );

	goalAreaTravelTimes = ( unsigned short* ) Mem_ClearedAlloc( file->GetNumAreas() * sizeof( unsigned short ), TAG_AAS );

	//puncho start - Phase 2C AAS router: apart from each goal's own cache, every area cache UpdatePortalRoutingCache and
	// RouteToGoalArea's portal loop make is one of cluster c for a portal of c, whatever the goal. Their sum is what the
	// automatic budget keeps ( k4base32 17 MB, d740 23 MB; default 2.7 MB ); the goals' caches live in its quarter more
	routingCacheAutoBytes = 0;
	numRoutingFlagSets = 0;	// E-AR-1: the sets count again from this load
	for( i = 1; i < file->GetNumClusters(); i++ )
	{
		const aasCluster_t& cluster = file->GetCluster( i );
		routingCacheAutoBytes += ( long long )cluster.numPortals * ( ( long long )sizeof( idRoutingCache ) + ( long long )cluster.numReachableAreas * ( long long )( sizeof( unsigned short ) + sizeof( unsigned short ) ) );
	}
	//puncho end - Phase 2C AAS router

	cacheListStart = cacheListEnd = NULL;
	totalCacheMemory = 0;
	cacheEvictions = 0;
	travelSaturated = 0;
}

/*
============
idAASLocal::DeleteClusterCache
============
*/
void idAASLocal::DeleteClusterCache( int clusterNum )
{
	int i;
	idRoutingCache* cache;

	for( i = 0; i < file->GetCluster( clusterNum ).numReachableAreas; i++ )
	{
		for( cache = areaCacheIndex[clusterNum][i]; cache; cache = areaCacheIndex[clusterNum][i] )
		{
			areaCacheIndex[clusterNum][i] = cache->next;
			UnlinkCache( cache );
			delete cache;
		}
	}
}

/*
============
idAASLocal::DeletePortalCache
============
*/
void idAASLocal::DeletePortalCache()
{
	int i;
	idRoutingCache* cache;

	for( i = 0; i < file->GetNumAreas(); i++ )
	{
		for( cache = portalCacheIndex[i]; cache; cache = portalCacheIndex[i] )
		{
			portalCacheIndex[i] = cache->next;
			UnlinkCache( cache );
			delete cache;
		}
	}
}

/*
============
idAASLocal::ShutdownRoutingCache
============
*/
void idAASLocal::ShutdownRoutingCache()
{
	int i;

	//puncho start - R2 widening: after a set-up that ended in an error before SetupRoutingCache there is no
	// index to walk (the constructor's NULLs); the frees below are safe on NULL
	if( areaCacheIndex != NULL )
	{
		for( i = 0; i < file->GetNumClusters(); i++ )
		{
			DeleteClusterCache( i );
		}
	}

	if( portalCacheIndex != NULL )
	{
		DeletePortalCache();
	}
	//puncho end - R2 widening

	Mem_Free( areaCacheIndex );
	areaCacheIndex = NULL;
	areaCacheIndexSize = 0;
	Mem_Free( portalCacheIndex );
	portalCacheIndex = NULL;
	portalCacheIndexSize = 0;
	Mem_Free( areaUpdate );
	areaUpdate = NULL;
	Mem_Free( portalUpdate );
	portalUpdate = NULL;
	Mem_Free( goalAreaTravelTimes );
	goalAreaTravelTimes = NULL;

	cacheListStart = cacheListEnd = NULL;
	totalCacheMemory = 0;
	cacheEvictions = 0;
	travelSaturated = 0;
	routingCacheAutoBytes = 0;	//puncho - Phase 2C AAS router
	numRoutingFlagSets = 0;		//puncho - Phase 2C AAS router (E-AR-1)
}

/*
============
idAASLocal::SetupRouting
============
*/
bool idAASLocal::SetupRouting()
{
	CalculateAreaTravelTimes();
	SetupRoutingCache();
	return true;
}

/*
============
idAASLocal::ShutdownRouting
============
*/
void idAASLocal::ShutdownRouting()
{
	DeleteAreaTravelTimes();
	ShutdownRoutingCache();
}

/*
============
idAASLocal::RoutingStats
============
*/
void idAASLocal::RoutingStats() const
{
	idRoutingCache* cache;
	int numAreaCache, numPortalCache;
	long long totalAreaCacheMemory, totalPortalCacheMemory;	//puncho - R2 scale guards: were int

	numAreaCache = numPortalCache = 0;
	totalAreaCacheMemory = totalPortalCacheMemory = 0;
	for( cache = cacheListStart; cache; cache = cache->time_next )
	{
		if( cache->type == CACHETYPE_AREA )
		{
			numAreaCache++;
			totalAreaCacheMemory += sizeof( idRoutingCache ) + cache->size * ( sizeof( unsigned short ) + sizeof( unsigned short ) );	//puncho - R2 widening: the selector is 16 bits
		}
		else
		{
			numPortalCache++;
			totalPortalCacheMemory += sizeof( idRoutingCache ) + cache->size * ( sizeof( unsigned short ) + sizeof( unsigned short ) );	//puncho - R2 widening: the selector is 16 bits
		}
	}

	//puncho - R2 scale guards: the three byte counts are 64 bits; in KB they fit the int the format takes
	gameLocal.Printf( "%6d area cache (%d KB)\n", numAreaCache, ( int )( totalAreaCacheMemory >> 10 ) );
	gameLocal.Printf( "%6d portal cache (%d KB)\n", numPortalCache, ( int )( totalPortalCacheMemory >> 10 ) );
	gameLocal.Printf( "%6d total cache (%d KB), budget %i KB, evictions %i, travel saturated %i\n", numAreaCache + numPortalCache, ( int )( totalCacheMemory >> 10 ), ( int )( RoutingCacheBudget() >> 10 ), cacheEvictions, travelSaturated );	//puncho - Phase 2C AAS router: the budget in force
	gameLocal.Printf( "%6d KB goal-independent area caches, %d travel flag sets ( aas_routingCacheKB %i, aas_routingCacheAuto %i )\n", ( int )( routingCacheAutoBytes >> 10 ), numRoutingFlagSets, aas_routingCacheKB.GetInteger(), aas_routingCacheAuto.GetInteger() );	//puncho - Phase 2C AAS router
	gameLocal.Printf( "%6d area travel times (%d KB)\n", numAreaTravelTimes, ( numAreaTravelTimes * sizeof( unsigned short ) ) >> 10 );
	gameLocal.Printf( "%6d area cache entries (%d KB)\n", areaCacheIndexSize, ( areaCacheIndexSize * sizeof( idRoutingCache* ) ) >> 10 );
	gameLocal.Printf( "%6d portal cache entries (%d KB)\n", portalCacheIndexSize, ( portalCacheIndexSize * sizeof( idRoutingCache* ) ) >> 10 );
}

/*
============
idAASLocal::RemoveRoutingCacheUsingArea
============
*/
void idAASLocal::RemoveRoutingCacheUsingArea( int areaNum )
{
	int clusterNum;

	clusterNum = file->GetArea( areaNum ).cluster;
	if( clusterNum > 0 )
	{
		// remove all the cache in the cluster the area is in
		DeleteClusterCache( clusterNum );
	}
	else
	{
		// if this is a portal remove all cache in both the front and back cluster
		DeleteClusterCache( file->GetPortal( -clusterNum ).clusters[0] );
		DeleteClusterCache( file->GetPortal( -clusterNum ).clusters[1] );
	}
	DeletePortalCache();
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
	//puncho start - R2 router: its door state follows
	if( router != NULL )
	{
		router->SetAreaEnabled( areaNum, false );
	}
	//puncho end - R2 router

	RemoveRoutingCacheUsingArea( areaNum );
	FlushWallCache();	//puncho - ai-avoidance (WP-A2)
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

	file->RemoveAreaTravelFlag( areaNum, TFL_INVALID );
	//puncho start - R2 router: its door state follows
	if( router != NULL )
	{
		router->SetAreaEnabled( areaNum, true );
	}
	//puncho end - R2 router

	RemoveRoutingCacheUsingArea( areaNum );
	FlushWallCache();	//puncho - ai-avoidance (WP-A2)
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
	//puncho start - R2 router: the areas of one call change together, as one door change of the router
	if( router != NULL )
	{
		router->BeginAreaChanges();
	}
	const bool found = SetAreaState_r( 1, expBounds, areaContents, disabled );
	if( router != NULL )
	{
		router->EndAreaChanges();
	}
	return found;
	//puncho end - R2 router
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

	for( i = 0; i < obstacle->areas.Num(); i++ )
	{

		RemoveRoutingCacheUsingArea( obstacle->areas[i] );

		area = &file->GetArea( obstacle->areas[i] );

		for( rev_reach = area->rev_reach; rev_reach; rev_reach = rev_reach->rev_next )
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
				for( reach = area->reach; reach; reach = reach->next )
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

	for( i = 0; i < obstacleList.Num(); i++ )
	{
		SetObstacleState( obstacleList[i], false );
		delete obstacleList[i];
	}
	obstacleList.Clear();
}

/*
============
idAASLocal::LinkCache

  link the cache in the cache list sorted from oldest to newest cache
============
*/
void idAASLocal::LinkCache( idRoutingCache* cache ) const
{

	// if the cache is already linked
	if( cache->time_next || cache->time_prev || cacheListStart == cache )
	{
		UnlinkCache( cache );
	}

	totalCacheMemory += cache->Size();

	// add cache to the end of the list
	cache->time_next = NULL;
	cache->time_prev = cacheListEnd;
	if( cacheListEnd )
	{
		cacheListEnd->time_next = cache;
	}
	cacheListEnd = cache;
	if( !cacheListStart )
	{
		cacheListStart = cache;
	}
}

/*
============
idAASLocal::UnlinkCache
============
*/
void idAASLocal::UnlinkCache( idRoutingCache* cache ) const
{

	totalCacheMemory -= cache->Size();

	// unlink the cache
	if( cache->time_next )
	{
		cache->time_next->time_prev = cache->time_prev;
	}
	else
	{
		cacheListEnd = cache->time_prev;
	}
	if( cache->time_prev )
	{
		cache->time_prev->time_next = cache->time_next;
	}
	else
	{
		cacheListStart = cache->time_next;
	}
	cache->time_next = cache->time_prev = NULL;
}

/*
============
idAASLocal::DeleteOldestCache
============
*/
void idAASLocal::DeleteOldestCache() const
{
	idRoutingCache* cache;

	assert( cacheListStart );

	// unlink the oldest cache
	cache = cacheListStart;
	UnlinkCache( cache );

	// unlink the oldest cache from the area or portal cache index
	if( cache->next )
	{
		cache->next->prev = cache->prev;
	}
	if( cache->prev )
	{
		cache->prev->next = cache->next;
	}
	else if( cache->type == CACHETYPE_AREA )
	{
		areaCacheIndex[cache->cluster][ClusterAreaNum( cache->cluster, cache->areaNum )] = cache->next;
	}
	else if( cache->type == CACHETYPE_PORTAL )
	{
		portalCacheIndex[cache->areaNum] = cache->next;
	}

	delete cache;
}

/*
============
idAASLocal::GetAreaReachability
============
*/
idReachability* idAASLocal::GetAreaReachability( int areaNum, int reachabilityNum ) const
{
	idReachability* reach;

	for( reach = file->GetArea( areaNum ).reach; reach; reach = reach->next )
	{
		if( --reachabilityNum < 0 )
		{
			return reach;
		}
	}
	return NULL;
}

/*
============
idAASLocal::ClusterAreaNum
============
*/
ID_INLINE int idAASLocal::ClusterAreaNum( int clusterNum, int areaNum ) const
{
	int side, areaCluster;

	areaCluster = file->GetArea( areaNum ).cluster;
	if( areaCluster > 0 )
	{
		return file->GetArea( areaNum ).clusterAreaNum;
	}
	else
	{
		side = file->GetPortal( -areaCluster ).clusters[0] != clusterNum;
		return file->GetPortal( -areaCluster ).clusterAreaNum[side];
	}
}

/*
============
idAASLocal::UpdateAreaRoutingCache
============
*/
void idAASLocal::UpdateAreaRoutingCache( idRoutingCache* areaCache ) const
{
	const bool saturate = aas_saturateTravelTime.GetBool();
	int i, nextAreaNum, cluster, badTravelFlags, clusterAreaNum, numReachableAreas;
	unsigned short t;	//puncho - R2 widening: the start area's zeros are zeroAreaTravelTimes, one per reachability entering an area
	idRoutingUpdate* updateListStart, *updateListEnd, *curUpdate, *nextUpdate;
	idReachability* reach;
	const aasArea_t* nextArea;

	// number of reachability areas within this cluster
	numReachableAreas = file->GetCluster( areaCache->cluster ).numReachableAreas;

	// number of the start area within the cluster
	clusterAreaNum = ClusterAreaNum( areaCache->cluster, areaCache->areaNum );
	if( clusterAreaNum >= numReachableAreas )
	{
		return;
	}

	areaCache->travelTimes[clusterAreaNum] = areaCache->startTravelTime;
	badTravelFlags = ~areaCache->travelFlags;

	// initialize first update
	curUpdate = &areaUpdate[clusterAreaNum];
	curUpdate->areaNum = areaCache->areaNum;
	curUpdate->areaTravelTimes = zeroAreaTravelTimes;	//puncho - R2 widening
	curUpdate->tmpTravelTime = areaCache->startTravelTime;
	curUpdate->next = NULL;
	curUpdate->prev = NULL;
	updateListStart = curUpdate;
	updateListEnd = curUpdate;

	// while there are updates in the list
	while( updateListStart )
	{

		curUpdate = updateListStart;
		if( curUpdate->next )
		{
			curUpdate->next->prev = NULL;
		}
		else
		{
			updateListEnd = NULL;
		}
		updateListStart = curUpdate->next;

		curUpdate->isInList = false;

		for( i = 0, reach = file->GetArea( curUpdate->areaNum ).rev_reach; reach; reach = reach->rev_next, i++ )
		{

			// if the reachability uses an undesired travel type
			if( reach->travelType & badTravelFlags )
			{
				continue;
			}

			// next area the reversed reachability leads to
			nextAreaNum = reach->fromAreaNum;
			nextArea = &file->GetArea( nextAreaNum );

			// if traveling through the next area requires an undesired travel flag
			if( nextArea->travelFlags & badTravelFlags )
			{
				continue;
			}

			// get the cluster number of the area
			cluster = nextArea->cluster;
			// don't leave the cluster, however do flood into cluster portals
			if( cluster > 0 && cluster != areaCache->cluster )
			{
				continue;
			}

			// get the number of the area in the cluster
			clusterAreaNum = ClusterAreaNum( areaCache->cluster, nextAreaNum );
			if( clusterAreaNum >= numReachableAreas )
			{
				continue;	// should never happen
			}

			assert( clusterAreaNum < areaCache->size );

			// time already travelled plus the traveltime through the current area
			// plus the travel time of the reachability towards the next area
			t = ClampTravelTime( curUpdate->tmpTravelTime + curUpdate->areaTravelTimes[i] + reach->travelTime, saturate );

			if( !areaCache->travelTimes[clusterAreaNum] || t < areaCache->travelTimes[clusterAreaNum] )
			{

				areaCache->travelTimes[clusterAreaNum] = t;
				areaCache->reachabilities[clusterAreaNum] = reach->number; // reversed reachability used to get into this area
				nextUpdate = &areaUpdate[clusterAreaNum];
				nextUpdate->areaNum = nextAreaNum;
				nextUpdate->tmpTravelTime = t;
				nextUpdate->areaTravelTimes = reach->areaTravelTimes;

				// if we are not allowed to fly
				if( badTravelFlags & TFL_FLY )
				{
					// avoid areas near ledges
					if( file->GetArea( nextAreaNum ).flags & AREA_LEDGE )
					{
						nextUpdate->tmpTravelTime = ClampTravelTime( nextUpdate->tmpTravelTime + LEDGE_TRAVELTIME_PANALTY, saturate );
					}
				}

				if( !nextUpdate->isInList )
				{
					nextUpdate->next = NULL;
					nextUpdate->prev = updateListEnd;
					if( updateListEnd )
					{
						updateListEnd->next = nextUpdate;
					}
					else
					{
						updateListStart = nextUpdate;
					}
					updateListEnd = nextUpdate;
					nextUpdate->isInList = true;
				}
			}
		}
	}
}

/*
============
idAASLocal::GetAreaRoutingCache
============
*/
idRoutingCache* idAASLocal::GetAreaRoutingCache( int clusterNum, int areaNum, int travelFlags ) const
{
	int clusterAreaNum;
	idRoutingCache* cache, *clusterCache;

	// number of the area in the cluster
	clusterAreaNum = ClusterAreaNum( clusterNum, areaNum );
	// pointer to the cache for the area in the cluster
	clusterCache = areaCacheIndex[clusterNum][clusterAreaNum];
	// check if cache without undesired travel flags already exists
	for( cache = clusterCache; cache; cache = cache->next )
	{
		if( cache->travelFlags == travelFlags )
		{
			break;
		}
	}
	// if no cache found
	if( !cache )
	{
		cache = new( TAG_AAS ) idRoutingCache( file->GetCluster( clusterNum ).numReachableAreas );
		cache->type = CACHETYPE_AREA;
		cache->cluster = clusterNum;
		cache->areaNum = areaNum;
		cache->startTravelTime = 1;
		cache->travelFlags = travelFlags;
		cache->prev = NULL;
		cache->next = clusterCache;
		if( clusterCache )
		{
			clusterCache->prev = cache;
		}
		areaCacheIndex[clusterNum][clusterAreaNum] = cache;
		UpdateAreaRoutingCache( cache );
	}
	LinkCache( cache );
	return cache;
}

/*
============
idAASLocal::UpdatePortalRoutingCache
============
*/
void idAASLocal::UpdatePortalRoutingCache( idRoutingCache* portalCache ) const
{
	const bool saturate = aas_saturateTravelTime.GetBool();
	int i, portalNum, clusterAreaNum;
	unsigned short t;
	const aasPortal_t* portal;
	const aasCluster_t* cluster;
	idRoutingCache* cache;
	idRoutingUpdate* updateListStart, *updateListEnd, *curUpdate, *nextUpdate;

	curUpdate = &portalUpdate[ file->GetNumPortals() ];
	curUpdate->cluster = portalCache->cluster;
	curUpdate->areaNum = portalCache->areaNum;
	curUpdate->tmpTravelTime = portalCache->startTravelTime;

	//put the area to start with in the current read list
	curUpdate->next = NULL;
	curUpdate->prev = NULL;
	updateListStart = curUpdate;
	updateListEnd = curUpdate;

	// while there are updates in the current list
	while( updateListStart )
	{

		curUpdate = updateListStart;
		// remove the current update from the list
		if( curUpdate->next )
		{
			curUpdate->next->prev = NULL;
		}
		else
		{
			updateListEnd = NULL;
		}
		updateListStart = curUpdate->next;
		// current update is removed from the list
		curUpdate->isInList = false;

		cluster = &file->GetCluster( curUpdate->cluster );
		cache = GetAreaRoutingCache( curUpdate->cluster, curUpdate->areaNum, portalCache->travelFlags );

		// take all portals of the cluster
		for( i = 0; i < cluster->numPortals; i++ )
		{
			portalNum = file->GetPortalIndex( cluster->firstPortal + i );
			assert( portalNum < portalCache->size );
			portal = &file->GetPortal( portalNum );

			clusterAreaNum = ClusterAreaNum( curUpdate->cluster, portal->areaNum );
			if( clusterAreaNum >= cluster->numReachableAreas )
			{
				continue;
			}

			t = cache->travelTimes[clusterAreaNum];
			if( t == 0 )
			{
				continue;
			}
			t = ClampTravelTime( t + curUpdate->tmpTravelTime, saturate );

			if( !portalCache->travelTimes[portalNum] || t < portalCache->travelTimes[portalNum] )
			{

				portalCache->travelTimes[portalNum] = t;
				portalCache->reachabilities[portalNum] = cache->reachabilities[clusterAreaNum];
				nextUpdate = &portalUpdate[portalNum];
				if( portal->clusters[0] == curUpdate->cluster )
				{
					nextUpdate->cluster = portal->clusters[1];
				}
				else
				{
					nextUpdate->cluster = portal->clusters[0];
				}
				nextUpdate->areaNum = portal->areaNum;
				// add travel time through the actual portal area for the next update
				nextUpdate->tmpTravelTime = ClampTravelTime( t + portal->maxAreaTravelTime, saturate );

				if( !nextUpdate->isInList )
				{

					nextUpdate->next = NULL;
					nextUpdate->prev = updateListEnd;
					if( updateListEnd )
					{
						updateListEnd->next = nextUpdate;
					}
					else
					{
						updateListStart = nextUpdate;
					}
					updateListEnd = nextUpdate;
					nextUpdate->isInList = true;
				}
			}
		}
	}
}

/*
============
idAASLocal::GetPortalRoutingCache
============
*/
idRoutingCache* idAASLocal::GetPortalRoutingCache( int clusterNum, int areaNum, int travelFlags ) const
{
	idRoutingCache* cache;

	// check if cache without undesired travel flags already exists
	for( cache = portalCacheIndex[areaNum]; cache; cache = cache->next )
	{
		if( cache->travelFlags == travelFlags )
		{
			break;
		}
	}
	// if no cache found
	if( !cache )
	{
		NoteRoutingFlagSet( travelFlags );	//puncho - Phase 2C AAS router (E-AR-1)
		cache = new( TAG_AAS ) idRoutingCache( file->GetNumPortals() );
		cache->type = CACHETYPE_PORTAL;
		cache->cluster = clusterNum;
		cache->areaNum = areaNum;
		cache->startTravelTime = 1;
		cache->travelFlags = travelFlags;
		cache->prev = NULL;
		cache->next = portalCacheIndex[areaNum];
		if( portalCacheIndex[areaNum] )
		{
			portalCacheIndex[areaNum]->prev = cache;
		}
		portalCacheIndex[areaNum] = cache;
		UpdatePortalRoutingCache( cache );
	}
	LinkCache( cache );
	return cache;
}

/*
============
idAASLocal::RouteToGoalArea
============
*/
bool idAASLocal::RouteToGoalArea( int areaNum, const idVec3 origin, int goalAreaNum, int travelFlags, int& travelTime, idReachability** reach ) const
{
	const bool saturate = aas_saturateTravelTime.GetBool();
	const bool originFree = aas_routeOriginFree.GetBool();	//puncho - Phase 2C AAS router
	int clusterNum, goalClusterNum, portalNum, i, clusterAreaNum;
	unsigned short int t, bestTime;
	const aasPortal_t* portal;
	const aasCluster_t* cluster;
	idRoutingCache* areaCache, *portalCache, *clusterCache;
	idReachability* bestReach, *r, *nextr;

	//puncho start - ai-harness: a count only, no scope: WalkPathToGoal calls this many times per request and a
	// timer here would double count Path::Requests; the LRU eviction below is untouched (00-PLAN.md §2.1)
	gameLocal.aiStats.routeQueries++;
	//puncho end

	travelTime = 0;
	*reach = NULL;

	if( !file )
	{
		return false;
	}

	if( areaNum == goalAreaNum )
	{
		return true;
	}

	if( areaNum <= 0 || areaNum >= file->GetNumAreas() )
	{
		gameLocal.Printf( "RouteToGoalArea: areaNum %d out of range\n", areaNum );
		return false;
	}
	if( goalAreaNum <= 0 || goalAreaNum >= file->GetNumAreas() )
	{
		gameLocal.Printf( "RouteToGoalArea: goalAreaNum %d out of range\n", goalAreaNum );
		return false;
	}
	//puncho start - R2 router: a map with baked router files answers from them. Routing obstacles switch single
	// reachabilities off, which the router does not model: with an obstacle in the list the stock routing answers.
	// (Nothing in the game adds an obstacle today. SetObstacleState marks reachabilities when an obstacle is
	// REMOVED and never unmarks them; if obstacles come into use, this test must count marked reachabilities.)
	if( router != NULL && obstacleList.Num() == 0 )
	{
		bool routerFound;
		if( router->Route( areaNum, goalAreaNum, travelFlags, routerFound, travelTime, reach ) )
		{
			return routerFound;
		}
	}
	//puncho end - R2 router

	//puncho start - R2 widening: an area without reachabilities has no slot in its cluster's cache rows (its
	// ClusterAreaNum is numReachableAreas or more): GetAreaRoutingCache would read and write past the row and the
	// same-cluster read below past the cache. Monsters ask from and to reachable areas; aasRoute takes any number
	if( !( file->GetArea( areaNum ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) ||
			!( file->GetArea( goalAreaNum ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
	{
		return false;
	}
	//puncho end - R2 widening

	const long long cacheBudget = RoutingCacheBudget();	//puncho - Phase 2C AAS router: was aas_routingCacheKB alone
	while( totalCacheMemory > cacheBudget && cacheListStart != NULL )	//puncho - R2 scale guards: 64 bits
	{
		DeleteOldestCache();
		if( cacheEvictions < INT_MAX )
		{
			cacheEvictions++;
		}
	}

	clusterNum = file->GetArea( areaNum ).cluster;
	goalClusterNum = file->GetArea( goalAreaNum ).cluster;

	// if the source area is a cluster portal, read directly from the portal cache
	if( clusterNum < 0 )
	{
		// if the goal area is a portal
		if( goalClusterNum < 0 )
		{
			// just assume the goal area is part of the front cluster
			portal = &file->GetPortal( -goalClusterNum );
			goalClusterNum = portal->clusters[0];
		}
		// get the portal routing cache
		portalCache = GetPortalRoutingCache( goalClusterNum, goalAreaNum, travelFlags );
		//puncho start - 2C-1 F4: W1, the portal cache never reached this portal (a time of 0): the goal cannot be
		// reached from here, and the slot's selector 0 would name the area's first reachability as the way
		if( aas_runtimeFixes.GetBool() && !portalCache->travelTimes[-clusterNum] )
		{
			return false;
		}
		*reach = GetAreaReachability( areaNum, portalCache->reachabilities[-clusterNum] );
		// W2: a portal area without that reachability (none at all) has no way to give
		if( *reach == NULL )
		{
			return false;
		}
		//puncho end - 2C-1 F4
		travelTime = portalCache->travelTimes[-clusterNum] + AreaTravelTime( areaNum, origin, ( *reach )->start );
		return true;
	}

	bestTime = 0;
	bestReach = NULL;

	// check if the goal area is a portal of the source area cluster
	if( goalClusterNum < 0 )
	{
		portal = &file->GetPortal( -goalClusterNum );
		if( portal->clusters[0] == clusterNum || portal->clusters[1] == clusterNum )
		{
			goalClusterNum = clusterNum;
		}
	}

	// if both areas are in the same cluster
	if( clusterNum > 0 && goalClusterNum > 0 && clusterNum == goalClusterNum )
	{
		clusterCache = GetAreaRoutingCache( clusterNum, goalAreaNum, travelFlags );
		clusterAreaNum = ClusterAreaNum( clusterNum, areaNum );
		if( clusterCache->travelTimes[clusterAreaNum] )
		{
			bestReach = GetAreaReachability( areaNum, clusterCache->reachabilities[clusterAreaNum] );
			//puncho - Phase 2C AAS router: the routes through portals below have no walk from the origin in their
			// times; with originFree this answer has none either, and the walk is added once at the end
			bestTime = ClampTravelTime( clusterCache->travelTimes[clusterAreaNum] + ( originFree ? 0 : AreaTravelTime( areaNum, origin, bestReach->start ) ), saturate );
		}
		else
		{
			clusterCache = NULL;
		}
	}
	else
	{
		clusterCache = NULL;
	}

	clusterNum = file->GetArea( areaNum ).cluster;
	goalClusterNum = file->GetArea( goalAreaNum ).cluster;

	// if the goal area is a portal
	if( goalClusterNum < 0 )
	{
		// just assume the goal area is part of the front cluster
		portal = &file->GetPortal( -goalClusterNum );
		goalClusterNum = portal->clusters[0];
	}
	// get the portal routing cache
	portalCache = GetPortalRoutingCache( goalClusterNum, goalAreaNum, travelFlags );

	// the cluster the area is in
	cluster = &file->GetCluster( clusterNum );
	// current area inside the current cluster
	clusterAreaNum = ClusterAreaNum( clusterNum, areaNum );
	// if the area is not a reachable area
	if( clusterAreaNum >= cluster->numReachableAreas )
	{
		return false;
	}

	// find the portal of the source area cluster leading towards the goal area
	for( i = 0; i < cluster->numPortals; i++ )
	{
		portalNum = file->GetPortalIndex( cluster->firstPortal + i );

		// if the goal area isn't reachable from the portal
		if( !portalCache->travelTimes[portalNum] )
		{
			continue;
		}

		portal = &file->GetPortal( portalNum );
		// get the cache of the portal area
		areaCache = GetAreaRoutingCache( clusterNum, portal->areaNum, travelFlags );
		// if the portal is not reachable from this area
		if( !areaCache->travelTimes[clusterAreaNum] )
		{
			continue;
		}

		r = GetAreaReachability( areaNum, areaCache->reachabilities[clusterAreaNum] );

		if( clusterCache )
		{
			// if the next reachability from the portal leads back into the cluster
			nextr = GetAreaReachability( portal->areaNum, portalCache->reachabilities[portalNum] );
			//puncho start - 2C-1 F4: W4, the goal portal itself carries selector 0; without a reachability it leads
			// nowhere, and the direct route above stands
			if( nextr == NULL )
			{
				continue;
			}
			//puncho end - 2C-1 F4
			if( file->GetArea( nextr->toAreaNum ).cluster < 0 || file->GetArea( nextr->toAreaNum ).cluster == clusterNum )
			{
				continue;
			}
		}

		// the total travel time is the travel time from the portal area to the goal area
		// plus the travel time from the source area towards the portal area
		t = ClampTravelTime( portalCache->travelTimes[portalNum] + areaCache->travelTimes[clusterAreaNum], saturate );
		// NOTE:	Should add the exact travel time through the portal area.
		//			However we add the largest travel time through the portal area.
		//			We cannot directly calculate the exact travel time through the portal area
		//			because the reachability used to travel into the portal area is not known.
		t = ClampTravelTime( t + portal->maxAreaTravelTime, saturate );

		// if the time is better than the one already found
		if( !bestTime || t < bestTime )
		{
			bestReach = r;
			bestTime = t;
		}
	}

	if( !bestReach )
	{
		return false;
	}

	*reach = bestReach;
	travelTime = bestTime;
	//puncho start - Phase 2C AAS router: the walk from the origin, added once to the answer chosen
	if( originFree )
	{
		travelTime += AreaTravelTime( areaNum, origin, bestReach->start );
	}
	//puncho end - Phase 2C AAS router

	return true;
}

/*
============
idAASLocal::TravelTimeToGoalArea
============
*/
int idAASLocal::TravelTimeToGoalArea( int areaNum, const idVec3& origin, int goalAreaNum, int travelFlags ) const
{
	int travelTime;
	idReachability* reach;

	if( !file )
	{
		return 0;
	}

	if( !RouteToGoalArea( areaNum, origin, goalAreaNum, travelFlags, travelTime, &reach ) )
	{
		return 0;
	}
	return travelTime;
}

/*
============
idAASLocal::FindNearestGoal
============
*/
bool idAASLocal::FindNearestGoal( aasGoal_t& goal, int areaNum, const idVec3 origin, const idVec3& target, int travelFlags, aasObstacle_t* obstacles, int numObstacles, idAASCallback& callback ) const
{
	const bool saturate = aas_saturateTravelTime.GetBool();
	//puncho start - ai-harness: a Path::Requests leaf, disjoint from PathToGoal by construction (00-PLAN.md §2.1)
	PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
	idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
	gameLocal.aiStats.nearestGoal++;
	//puncho end

	int i, j, k, badTravelFlags, nextAreaNum, bestAreaNum;
	unsigned short t, bestTravelTime;
	idRoutingUpdate* updateListStart, *updateListEnd, *curUpdate, *nextUpdate;
	idReachability* reach;
	const aasArea_t* nextArea;
	idVec3 v1, v2, p;
	float targetDist, dist;

	if( file == NULL || areaNum <= 0 )
	{
		goal.areaNum = areaNum;
		goal.origin = origin;
		return false;
	}

	// if the first area is valid goal, just return the origin
	if( callback.TestArea( this, areaNum ) )
	{
		goal.areaNum = areaNum;
		goal.origin = origin;
		return true;
	}

	// setup obstacles
	for( k = 0; k < numObstacles; k++ )
	{
		obstacles[k].expAbsBounds[0] = obstacles[k].absBounds[0] - file->GetSettings().boundingBoxes[0][1];
		obstacles[k].expAbsBounds[1] = obstacles[k].absBounds[1] - file->GetSettings().boundingBoxes[0][0];
	}

	badTravelFlags = ~travelFlags;
	SIMDProcessor->Memset( goalAreaTravelTimes, 0, file->GetNumAreas() * sizeof( unsigned short ) );

	targetDist = ( target - origin ).Length();

	// initialize first update
	curUpdate = &areaUpdate[areaNum];
	curUpdate->areaNum = areaNum;
	curUpdate->tmpTravelTime = 0;
	curUpdate->start = origin;
	curUpdate->next = NULL;
	curUpdate->prev = NULL;
	updateListStart = curUpdate;
	updateListEnd = curUpdate;

	bestTravelTime = 0;
	bestAreaNum = 0;

	// while there are updates in the list
	while( updateListStart )
	{

		curUpdate = updateListStart;
		if( curUpdate->next )
		{
			curUpdate->next->prev = NULL;
		}
		else
		{
			updateListEnd = NULL;
		}
		updateListStart = curUpdate->next;

		curUpdate->isInList = false;

		// if we already found a closer location
		if( bestTravelTime && curUpdate->tmpTravelTime >= bestTravelTime )
		{
			continue;
		}

		for( i = 0, reach = file->GetArea( curUpdate->areaNum ).reach; reach; reach = reach->next, i++ )
		{

			// if the reachability uses an undesired travel type
			if( reach->travelType & badTravelFlags )
			{
				continue;
			}

			// next area the reversed reachability leads to
			nextAreaNum = reach->toAreaNum;
			nextArea = &file->GetArea( nextAreaNum );

			// if traveling through the next area requires an undesired travel flag
			if( nextArea->travelFlags & badTravelFlags )
			{
				continue;
			}

			t = ClampTravelTime( curUpdate->tmpTravelTime +
				AreaTravelTime( curUpdate->areaNum, curUpdate->start, reach->start ) +
				reach->travelTime, saturate );

			// project target origin onto movement vector through the area
			v1 = reach->end - curUpdate->start;
			v1.Normalize();
			v2 = target - curUpdate->start;
			p = curUpdate->start + ( v2 * v1 ) * v1;

			// get the point on the path closest to the target
			for( j = 0; j < 3; j++ )
			{
				if( ( p[j] > curUpdate->start[j] + 0.1f && p[j] > reach->end[j] + 0.1f ) ||
						( p[j] < curUpdate->start[j] - 0.1f && p[j] < reach->end[j] - 0.1f ) )
				{
					break;
				}
			}
			if( j >= 3 )
			{
				dist = ( target - p ).Length();
			}
			else
			{
				dist = ( target - reach->end ).Length();
			}

			// avoid moving closer to the target
			if( dist < targetDist )
			{
				if( saturate )
				{
					const float penalty = ( targetDist - dist ) * 10;
					t = ClampTravelTime( t + ( int )Min( penalty, 65536.0f ), true );
				}
				else
				{
					t += ( targetDist - dist ) * 10;
				}
			}

			// if we already found a closer location
			if( bestTravelTime && t >= bestTravelTime )
			{
				continue;
			}

			// if this is not the best path towards the next area
			if( goalAreaTravelTimes[nextAreaNum] && t >= goalAreaTravelTimes[nextAreaNum] )
			{
				continue;
			}

			// path may not go through any obstacles
			for( k = 0; k < numObstacles; k++ )
			{
				// if the movement vector intersects the expanded obstacle bounds
				if( obstacles[k].expAbsBounds.LineIntersection( curUpdate->start, reach->end ) )
				{
					break;
				}
			}
			if( k < numObstacles )
			{
				continue;
			}

			goalAreaTravelTimes[nextAreaNum] = t;
			nextUpdate = &areaUpdate[nextAreaNum];
			nextUpdate->areaNum = nextAreaNum;
			nextUpdate->tmpTravelTime = t;
			nextUpdate->start = reach->end;

			// if we are not allowed to fly
			if( badTravelFlags & TFL_FLY )
			{
				// avoid areas near ledges
				if( file->GetArea( nextAreaNum ).flags & AREA_LEDGE )
				{
					nextUpdate->tmpTravelTime = ClampTravelTime( nextUpdate->tmpTravelTime + LEDGE_TRAVELTIME_PANALTY, saturate );
				}
			}

			if( !nextUpdate->isInList )
			{
				nextUpdate->next = NULL;
				nextUpdate->prev = updateListEnd;
				if( updateListEnd )
				{
					updateListEnd->next = nextUpdate;
				}
				else
				{
					updateListStart = nextUpdate;
				}
				updateListEnd = nextUpdate;
				nextUpdate->isInList = true;
			}

			// don't put goal near a ledge
			if( !( nextArea->flags & AREA_LEDGE ) )
			{

				// add travel time through the area
				t += AreaTravelTime( reach->toAreaNum, reach->end, nextArea->center );

				if( !bestTravelTime || t < bestTravelTime )
				{
					// if the area is not visible to the target
					if( callback.TestArea( this, reach->toAreaNum ) )
					{
						bestTravelTime = t;
						bestAreaNum = reach->toAreaNum;
					}
				}
			}
		}
	}

	if( bestAreaNum )
	{
		goal.areaNum = bestAreaNum;
		goal.origin = AreaCenter( bestAreaNum );
		return true;
	}

	return false;
}

#if !defined( ID_RETAIL )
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

	for( int a = 1; a < numAreas; a++ )
	{
		const aasArea_t& area = file->GetArea( a );
		if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}
		int inDeg = 0;
		for( const idReachability* rr = area.rev_reach; rr != NULL; rr = rr->rev_next )
		{
			inDeg++;
		}
		int outDeg = 0;
		for( const idReachability* r = area.reach; r != NULL; r = r->next )
		{
			outDeg++;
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
		const aasArea_t* area = &file->GetArea( touchedAreas[i] );
		for( const idReachability* rev_reach = area->rev_reach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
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
				for( const idReachability* reach = area->reach; reach != NULL; reach = reach->next )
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
	for( const idReachability* rev_reach = pArea.rev_reach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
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
			for( const idReachability* reach = pArea.reach; reach != NULL; reach = reach->next )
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
		for( const idReachability* r = area.rev_reach; r != NULL; r = r->rev_next )
		{
			inDeg++;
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
#endif // !defined( ID_RETAIL )
