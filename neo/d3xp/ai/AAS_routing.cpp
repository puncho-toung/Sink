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
#include "../FluidSystem.h"
#include "AAS_router.h"	//puncho - R2 router
#if !defined( ID_RETAIL )
#include "../../aas/AASFile_router.h"
#endif

#include <algorithm>
#include <vector>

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
static idCVar aas_routerLazyStock( "aas_routerLazyStock", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD3: defer areaTravelTimes[] allocation and per-area fill until first stock routing-cache build (0 = eager fill at load)" );
idCVar aas_obstacleFix( "aas_obstacleFix", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD4: enable fixed obstacle polarity/slots, per-owner area sets, scoped dual-stamped cache invalidation, and Consult-10 router overlay (latched per map load)" );
static idCVar aas_unreachableReject( "aas_unreachableReject", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6: 32-bit static + dynamic portal-epoch connectivity pre-check for RouteToGoalAreaId (0 = stock)" );
static idCVar aas_unreachableRejectVerify( "aas_unreachableRejectVerify", "0", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6: shadow-verify aas_unreachableReject rejections against stock/router and error on any false negative (disabled in ID_RETAIL)" );

static ID_INLINE int GetConnProfileIndex( int travelFlags )
{
	if( ( travelFlags & ~( TFL_WALK | TFL_AIR ) ) == 0 )
	{
		return 0;
	}
	if( ( travelFlags & ~( TFL_WALK | TFL_AIR | TFL_FLY ) ) == 0 )
	{
		return 1;
	}
	return -1;
}

// WP-AD4 (Carbon M1 / Fable M2): Map-boundary latch for aas_obstacleFix
static bool s_obstacleFixLatched = true;
bool AAS_ObstacleFixActive()
{
	return s_obstacleFixLatched;
}
void AAS_LatchObstacleFix()
{
	s_obstacleFixLatched = ( aas_obstacleFix.GetInteger() != 0 );
}

// WP-AD6 (Fable M5): Map-boundary latch so disabled aas_unreachableReject skips load-time connectivity build
static bool s_unreachableRejectLatched = false;
bool AAS_UnreachableRejectActive()
{
	return s_unreachableRejectLatched;
}
void AAS_LatchUnreachableReject()
{
	s_unreachableRejectLatched = ( aas_unreachableReject.GetInteger() != 0 );
}

// Process-monotonic counters for idAASLocal::areaStateRev and portalGraphRev (never repeat across map loads/keeps)
static uint32 s_nextAreaStateRev = 1u;
static ID_INLINE uint32 NextGlobalAreaStateRev()
{
	uint32 r = ++s_nextAreaStateRev;
	if( r == 0u )
	{
		r = ++s_nextAreaStateRev;
	}
	return r;
}

static uint32 s_nextPortalGraphRev = 1u;
static ID_INLINE uint32 NextGlobalPortalGraphRev()
{
	uint32 r = ++s_nextPortalGraphRev;
	if( r == 0u )
	{
		r = ++s_nextPortalGraphRev;
	}
	return r;
}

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
	portalRev = 0u;
	goalClusterRev = 0u;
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
idAASLocal::AreaTravelTimeNoStat

  WP-AD3: Same math as AreaTravelTime(), without touching travelSaturated (stock SetupRoutingCache()
  zeroes travelSaturated immediately after eager CalculateAreaTravelTimes()).
============
*/
unsigned short idAASLocal::AreaTravelTimeNoStat( int areaNum, const idVec3& start, const idVec3& end, bool saturate ) const
{
	float dist = ( end - start ).Length();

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
	const int t = idMath::Ftoi( dist );
	if( saturate && t > 65535 )
	{
		return 65535;
	}
	return ( unsigned short )t;
}

/*
============
idAASLocal::GetReachabilityInfo
============
*/
bool idAASLocal::GetReachabilityInfo( uint32 reachId, aasReachInfo_t& out ) const
{
	if( file == NULL || reachId == AAS_REACH_NONE )
	{
		return false;
	}
	if( file->HasFlatReach() )
	{
		if( reachId >= ( uint32 )file->GetNumReachabilities() )
		{
			return false;
		}
		const aasReachHot_t& hot = file->GetReachHot( reachId );
		const aasReachCold_t& cold = file->GetReachCold( reachId );
		out.travelType = EffectiveReachTravelType( reachId, hot.travelType );
		out.toAreaNum = hot.toAreaNum;
		out.fromAreaNum = hot.fromAreaNum;
		out.start = cold.start;
		out.end = cold.end;
		out.edgeNum = cold.edgeNum;
		out.travelTime = hot.travelTime;
		out.number = hot.number;
		return true;
	}
	if( reachId >= ( uint32 )legacyReachById.Num() )
	{
		return false;
	}
	const idReachability* r = legacyReachById[( int )reachId];
	if( r == NULL )
	{
		return false;
	}
	out.travelType = r->travelType;
	out.toAreaNum = r->toAreaNum;
	out.fromAreaNum = r->fromAreaNum;
	out.start = r->start;
	out.end = r->end;
	out.edgeNum = r->edgeNum;
	out.travelTime = r->travelTime;
	out.number = r->number;
	return true;
}

/*
============
idAASLocal::AllocLazyAreaTravelTimes
============
*/
void idAASLocal::AllocLazyAreaTravelTimes() const
{
	if( areaTravelTimeBase.Num() != 0 )
	{
		return;
	}
	const int numAreas = file->GetNumAreas();
	areaTravelTimeBase.SetNum( numAreas );
	areaTravelTimesFilled.SetNum( numAreas );
	if( numAreas > 0 )
	{
		memset( areaTravelTimesFilled.Ptr(), 0, ( size_t )numAreas );
	}
	uint32 cursor = 0;
	for( int n = 0; n < numAreas; n++ )
	{
		if( !( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			areaTravelTimeBase[n] = AAS_REACH_NONE;
			continue;
		}
		areaTravelTimeBase[n] = cursor;
		const uint32 outDeg = file->GetAreaReachCount( n );
		const uint32 inDeg = file->GetAreaRevReachCount( n );
		cursor += outDeg * inDeg;
	}
	assert( cursor == ( uint32 )expectedAreaTravelTimes );
	if( expectedAreaTravelTimes > 0 )
	{
		areaTravelTimes = ( unsigned short* )Mem_Alloc( ( size_t )expectedAreaTravelTimes * sizeof( unsigned short ), TAG_AAS );
		if( areaTravelTimes == NULL )
		{
			common->Warning( "idAASLocal::AllocLazyAreaTravelTimes: failed to allocate %d area travel times for %s",
							 expectedAreaTravelTimes, file->GetName() );
			numAreaTravelTimes = 0;
		}
		else
		{
			numAreaTravelTimes = expectedAreaTravelTimes;
		}
	}
	else
	{
		areaTravelTimes = NULL;
		numAreaTravelTimes = 0;
	}
}

/*
============
idAASLocal::FillAreaTravelTimes
============
*/
void idAASLocal::FillAreaTravelTimes( int areaNum ) const
{
	if( areaTravelTimeBase.Num() == 0 || areaNum < 0 || areaNum >= areaTravelTimeBase.Num() )
	{
		return;
	}
	if( areaTravelTimesFilled[areaNum] )
	{
		return;
	}
	const uint32 base = areaTravelTimeBase[areaNum];
	if( base == AAS_REACH_NONE )
	{
		areaTravelTimesFilled[areaNum] = 1;
		return;
	}
	const uint32 rBegin = file->GetAreaReachBegin( areaNum );
	const uint32 rEnd = file->GetAreaReachEnd( areaNum );
	const uint32 revBegin = file->GetAreaRevReachBegin( areaNum );
	const uint32 revEnd = file->GetAreaRevReachEnd( areaNum );
	const uint32 inDeg = revEnd - revBegin;
	if( inDeg > 0 && rEnd > rBegin && areaTravelTimes != NULL )
	{
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		unsigned short* dst = areaTravelTimes + base;
		for( uint32 rid = rBegin; rid < rEnd; rid++ )
		{
			const idVec3& rStart = reachCold[rid].start;
			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				const uint32 revReachId = revHot[rIdx].reachId;
				*dst++ = AreaTravelTimeNoStat( areaNum, rStart, reachCold[revReachId].end, areaTravelTimeSaturate );
			}
		}
#if !defined( ID_RETAIL )
		if( AAS_FlatReachVerifyEnabled() && file->HasLegacyReach() )
		{
			const aasArea_t& area = file->GetArea( areaNum );
			if( area.legacyReach != NULL && area.legacyRevReach != NULL )
			{
				const unsigned short* check = areaTravelTimes + base;
				uint32 i = 0;
				for( const idReachability* reach = area.legacyReach; reach != NULL; reach = reach->next, i++ )
				{
					uint32 j = 0;
					for( const idReachability* rev = area.legacyRevReach; rev != NULL; rev = rev->rev_next, j++ )
					{
						const unsigned short legT = AreaTravelTimeNoStat( areaNum, reach->start, rev->end, areaTravelTimeSaturate );
						if( j >= inDeg || check[ ( size_t )i * ( size_t )inDeg + ( size_t )j ] != legT )
						{
							common->Error( "aas_flatReachVerify: FillAreaTravelTimes mismatch area=%d i=%u j=%u flat=%u legacy=%u",
										   areaNum, i, j,
										   ( j < inDeg ) ? ( unsigned )check[ ( size_t )i * ( size_t )inDeg + ( size_t )j ] : 0u,
										   ( unsigned )legT );
						}
					}
					if( j != inDeg )
					{
						common->Error( "aas_flatReachVerify: FillAreaTravelTimes inDeg mismatch area=%d flat=%u legacy=%u", areaNum, inDeg, j );
					}
				}
				if( i != ( rEnd - rBegin ) )
				{
					common->Error( "aas_flatReachVerify: FillAreaTravelTimes outDeg mismatch area=%d flat=%u legacy=%u", areaNum, rEnd - rBegin, i );
				}
			}
		}
#endif
	}
	areaTravelTimesFilled[areaNum] = 1;
}

/*
============
idAASLocal::EnsureAreaTravelTimesForReach
============
*/
const unsigned short* idAASLocal::EnsureAreaTravelTimesForReach( int areaNum, uint16 reachOrd ) const
{
	const uint32 inDeg = file->GetAreaRevReachCount( areaNum );
	if( inDeg == 0 )
	{
		return zeroAreaTravelTimes;
	}
	if( areaTravelTimeBase.Num() == 0 )
	{
		AllocLazyAreaTravelTimes();
	}
	if( areaNum < 0 || areaNum >= areaTravelTimeBase.Num() )
	{
		return zeroAreaTravelTimes;
	}
	const uint32 base = areaTravelTimeBase[areaNum];
	if( base == AAS_REACH_NONE || areaTravelTimes == NULL )
	{
		return zeroAreaTravelTimes;
	}
	if( !areaTravelTimesFilled[areaNum] )
	{
		FillAreaTravelTimes( areaNum );
	}
	assert( ( uint32 )reachOrd < file->GetAreaReachCount( areaNum ) );
	return areaTravelTimes + base + ( size_t )reachOrd * ( size_t )inDeg;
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

	reachDisableCount.Clear();
	disabledReachBits.Clear();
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
	areaTravelTimeBase.Clear();
	areaTravelTimesFilled.Clear();
	legacyAreaReachOffset.Clear();
	legacyReachById.Clear();
	expectedAreaTravelTimes = 0;
	lazyAreaTravelTimes = false;
	areaTravelTimeSaturate = aas_saturateTravelTime.GetBool();

	const int numAreas = file->GetNumAreas();

	if( file->HasFlatReach() )
	{
		long long totalAreaTravelTimes = 0;
		int numReachabilities = 0;
		int maxOutReach = 0;
		maxInReach = 1;
		for( n = 0; n < numAreas; n++ )
		{
			numReach = ( int )file->GetAreaReachCount( n );
			numRevReach = ( int )file->GetAreaRevReachCount( n );
			numReachabilities += numReach;
			if( numReach > maxOutReach )
			{
				maxOutReach = numReach;
			}
			if( numRevReach > maxInReach )
			{
				maxInReach = numRevReach;
			}
			if( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
			{
				if( numReach > MAX_REACH_PER_AREA )
				{
					const idStr refusedName = file->GetName();
					Shutdown();
					gameLocal.Error( "AAS %s: area %d has %d reachabilities, MAX_REACH_PER_AREA is %d", refusedName.c_str(), n, numReach, MAX_REACH_PER_AREA );
				}
				totalAreaTravelTimes += ( long long )numReach * ( long long )numRevReach;
			}
		}

		if( totalAreaTravelTimes > ( long long )MAX_AREA_TRAVEL_TIMES )
		{
			const idStr refusedName = file->GetName();
			Shutdown();
			gameLocal.Error( "AAS %s: %lld area travel times are more than fit", refusedName.c_str(), totalAreaTravelTimes );
		}

		expectedAreaTravelTimes = ( int )totalAreaTravelTimes;
		zeroAreaTravelTimes = ( unsigned short* )Mem_ClearedAlloc( ( size_t )maxInReach * sizeof( unsigned short ), TAG_AAS );
		gameLocal.Printf( "AAS %s: %d areas, %d planes, %d reachabilities, most out of one area %d, most into one area %d, %d area travel times\n",
						  file->GetName(), numAreas, file->GetNumPlanes(), numReachabilities, maxOutReach, maxInReach, expectedAreaTravelTimes );

		// Portal loop: ALWAYS eager so portal->maxAreaTravelTime is populated before SetupRouter() / routing
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		for( n = 0; n < numAreas; n++ )
		{
			const aasArea_t& area = file->GetArea( n );
			if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
			{
				continue;
			}
			if( area.cluster >= 0 )
			{
				continue;
			}
			const uint32 rBegin = file->GetAreaReachBegin( n );
			const uint32 rEnd = file->GetAreaReachEnd( n );
			const uint32 revBegin = file->GetAreaRevReachBegin( n );
			const uint32 revEnd = file->GetAreaRevReachEnd( n );
			maxt = 0;
			for( uint32 rid = rBegin; rid < rEnd; rid++ )
			{
				const idVec3& rStart = reachCold[rid].start;
				for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
				{
					const uint32 revReachId = revHot[rIdx].reachId;
					t = AreaTravelTimeNoStat( n, rStart, reachCold[revReachId].end, areaTravelTimeSaturate );
					if( t > maxt )
					{
						maxt = t;
					}
				}
			}
			// Always set portal max travel time, even when maxt == 0
			file->SetPortalMaxTravelTime( -area.cluster, maxt );
		}

		lazyAreaTravelTimes = aas_routerLazyStock.GetBool();
		if( !lazyAreaTravelTimes )
		{
			AllocLazyAreaTravelTimes();
			for( n = 0; n < numAreas; n++ )
			{
				if( areaTravelTimeBase[n] != AAS_REACH_NONE )
				{
					FillAreaTravelTimes( n );
				}
			}
		}
		else
		{
			areaTravelTimes = NULL;
			numAreaTravelTimes = 0;
		}

#if !defined( ID_RETAIL )
		if( AAS_FlatReachVerifyEnabled() && file->HasLegacyReach() )
		{
			long long legTotalAreaTravelTimes = 0;
			int legNumReachabilities = 0;
			int legMaxOutReach = 0;
			int legMaxInReach = 1;
			for( n = 0; n < numAreas; n++ )
			{
				int lOut = 0;
				for( reach = file->GetArea( n ).legacyReach; reach != NULL; reach = reach->next )
				{
					lOut++;
				}
				int lIn = 0;
				for( rev_reach = file->GetArea( n ).legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next )
				{
					lIn++;
				}
				legNumReachabilities += lOut;
				if( lOut > legMaxOutReach )
				{
					legMaxOutReach = lOut;
				}
				if( lIn > legMaxInReach )
				{
					legMaxInReach = lIn;
				}
				if( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
				{
					legTotalAreaTravelTimes += ( long long )lOut * ( long long )lIn;
				}
			}
			if( legNumReachabilities != numReachabilities || legMaxOutReach != maxOutReach ||
					legMaxInReach != maxInReach || legTotalAreaTravelTimes != totalAreaTravelTimes )
			{
				common->Error( "aas_flatReachVerify: summary mismatch flat=(reach=%d maxOut=%d maxIn=%d tt=%lld) legacy=(reach=%d maxOut=%d maxIn=%d tt=%lld)",
							   numReachabilities, maxOutReach, maxInReach, totalAreaTravelTimes,
							   legNumReachabilities, legMaxOutReach, legMaxInReach, legTotalAreaTravelTimes );
			}

			idList<unsigned short> scratch;
			for( n = 0; n < numAreas; n++ )
			{
				const aasArea_t& area = file->GetArea( n );
				if( !( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
				{
					continue;
				}
				const uint32 rBegin = file->GetAreaReachBegin( n );
				const uint32 rEnd = file->GetAreaReachEnd( n );
				const uint32 revBegin = file->GetAreaRevReachBegin( n );
				const uint32 revEnd = file->GetAreaRevReachEnd( n );
				const uint32 outDeg = rEnd - rBegin;
				const uint32 inDeg = revEnd - revBegin;
				const int areaSlots = ( int )( outDeg * inDeg );
				scratch.SetNum( areaSlots );
				if( areaSlots > 0 )
				{
					unsigned short* dst = scratch.Ptr();
					for( uint32 rid = rBegin; rid < rEnd; rid++ )
					{
						const idVec3& rStart = reachCold[rid].start;
						for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
						{
							const uint32 revReachId = revHot[rIdx].reachId;
							*dst++ = AreaTravelTimeNoStat( n, rStart, reachCold[revReachId].end, areaTravelTimeSaturate );
						}
					}
					if( !lazyAreaTravelTimes && areaTravelTimes != NULL )
					{
						if( memcmp( scratch.Ptr(), areaTravelTimes + areaTravelTimeBase[n], ( size_t )areaSlots * sizeof( unsigned short ) ) != 0 )
						{
							common->Error( "aas_flatReachVerify: eager areaTravelTimes buffer mismatch area=%d", n );
						}
					}
				}
				int legMaxt = 0;
				uint32 outOrd = 0;
				for( reach = area.legacyReach; reach != NULL; reach = reach->next, outOrd++ )
				{
					if( outOrd >= outDeg )
					{
						common->Error( "aas_flatReachVerify: legacyReach longer than flat area=%d", n );
					}
					const aasReachHot_t& hot = file->GetReachHot( rBegin + outOrd );
					if( hot.number != ( uint16 )outOrd )
					{
						common->Error( "aas_flatReachVerify: hot.number mismatch area=%d ord=%u hot.number=%u", n, outOrd, ( unsigned )hot.number );
					}
					reach->number = ( unsigned short )outOrd;
					reach->disableCount = 0;
					uint32 inOrd = 0;
					for( rev_reach = area.legacyRevReach; rev_reach != NULL; rev_reach = rev_reach->rev_next, inOrd++ )
					{
						if( inOrd >= inDeg )
						{
							common->Error( "aas_flatReachVerify: legacyRevReach longer than flat area=%d", n );
						}
						const unsigned short legT = AreaTravelTimeNoStat( n, reach->start, rev_reach->end, areaTravelTimeSaturate );
						const unsigned short flatT = scratch[ ( int )( outOrd * inDeg + inOrd ) ];
						if( flatT != legT )
						{
							common->Error( "aas_flatReachVerify: travel time mismatch area=%d i=%u j=%u flat=%u legacy=%u",
										   n, outOrd, inOrd, ( unsigned )flatT, ( unsigned )legT );
						}
						if( ( int )legT > legMaxt )
						{
							legMaxt = ( int )legT;
						}
					}
					if( inOrd != inDeg )
					{
						common->Error( "aas_flatReachVerify: legacyRevReach shorter than flat area=%d flat=%u legacy=%u", n, inDeg, inOrd );
					}
				}
				if( outOrd != outDeg )
				{
					common->Error( "aas_flatReachVerify: legacyReach shorter than flat area=%d flat=%u legacy=%u", n, outDeg, outOrd );
				}
				if( area.cluster < 0 )
				{
					const unsigned short portalMax = file->GetPortal( -area.cluster ).maxAreaTravelTime;
					if( portalMax != ( unsigned short )legMaxt )
					{
						common->Error( "aas_flatReachVerify: portal %d maxAreaTravelTime mismatch flat=%u legacy=%d",
									   -area.cluster, ( unsigned )portalMax, legMaxt );
					}
				}
			}
		}
#endif

		if( census )
		{
			const uint64 endUs = Sys_Microseconds();
			g_aasLoadCensus.calcTravelTimesUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
			g_aasLoadCensus.travelTimesBytes = ( areaTravelTimes != NULL ) ? ( ( uint64 )numAreaTravelTimes * ( uint64 )sizeof( unsigned short ) ) : 0;
			common->Printf( "aasLoadCensus [routing]: %s calcTravelTimesUs=%llu travelTimesBytes=%llu (%.2f MB) numAreas=%d numReach=%d maxOut=%d maxIn=%d\n",
							file->GetName(),
							( unsigned long long )g_aasLoadCensus.calcTravelTimesUs,
							( unsigned long long )g_aasLoadCensus.travelTimesBytes,
							( double )g_aasLoadCensus.travelTimesBytes / ( 1024.0 * 1024.0 ),
							numAreas, numReachabilities, maxOutReach, maxInReach );
		}
		return;
	}

	// Legacy path (aas_flatReach 0): exact stock eager path on legacyReach / legacyRevReach
	//puncho start - R2 widening: the counts of every area first. The most reachabilities entering one area sizes
	// the zeros UpdateAreaRoutingCache starts from; the total below is summed in 64 bits and checked before
	// anything is allocated
	long long totalAreaTravelTimes = 0;
	int numReachabilities = 0;
	int maxOutReach = 0;
	maxInReach = 1;
	for( n = 0; n < numAreas; n++ )
	{
		numReach = 0;
		for( reach = file->GetArea( n ).legacyReach; reach; reach = reach->next )
		{
			numReach++;
		}
		numRevReach = 0;
		for( rev_reach = file->GetArea( n ).legacyRevReach; rev_reach; rev_reach = rev_reach->rev_next )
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
	for( n = 0; n < numAreas; n++ )
	{

		if( !( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		numReach = 0;
		for( reach = file->GetArea( n ).legacyReach; reach; reach = reach->next )
		{
			numReach++;
		}

		numRevReach = 0;
		for( rev_reach = file->GetArea( n ).legacyRevReach; rev_reach; rev_reach = rev_reach->rev_next )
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
	expectedAreaTravelTimes = ( int )totalAreaTravelTimes;
	numAreaTravelTimes = expectedAreaTravelTimes;
	zeroAreaTravelTimes = ( unsigned short* ) Mem_ClearedAlloc( ( size_t )maxInReach * sizeof( unsigned short ), TAG_AAS );
	gameLocal.Printf( "AAS %s: %d areas, %d planes, %d reachabilities, most out of one area %d, most into one area %d, %d area travel times\n",
					  file->GetName(), numAreas, file->GetNumPlanes(), numReachabilities, maxOutReach, maxInReach, expectedAreaTravelTimes );
	//puncho end - R2 widening

	areaTravelTimes = ( unsigned short* ) Mem_Alloc( ( size_t )numAreaTravelTimes * sizeof( unsigned short ), TAG_AAS );
	bytePtr = ( byte* ) areaTravelTimes;

	for( n = 0; n < numAreas; n++ )
	{

		if( !( file->GetArea( n ).flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		// for each reachability that starts in this area calculate the travel time
		// towards all the reachabilities that lead towards this area
		for( maxt = i = 0, reach = file->GetArea( n ).legacyReach; reach; reach = reach->next, i++ )
		{
			assert( i < MAX_REACH_PER_AREA );
			if( i >= MAX_REACH_PER_AREA )
			{
				Shutdown();	//puncho - R2 widening: as the refusals above; it also frees the travel times allocated by now
				gameLocal.Error( "i >= MAX_REACH_PER_AREA" );
			}
			reach->number = ( unsigned short )i;
			reach->disableCount = 0;
			reach->areaTravelTimes = ( unsigned short* ) bytePtr;
			for( j = 0, rev_reach = file->GetArea( n ).legacyRevReach; rev_reach; rev_reach = rev_reach->rev_next, j++ )
			{
				t = AreaTravelTime( n, reach->start, rev_reach->end );
				reach->areaTravelTimes[j] = ( unsigned short )t;
				if( t > maxt )
				{
					maxt = t;
				}
			}
			bytePtr += ( size_t )j * sizeof( unsigned short );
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

	// WP-AD3: Build legacy reachId lookup tables over ALL areas 0 .. numAreas - 1 (matching AASFile_router.cpp)
	legacyAreaReachOffset.SetNum( numAreas + 1 );
	legacyReachById.Resize( Max( 1, numReachabilities ) );
	for( n = 0; n < numAreas; n++ )
	{
		legacyAreaReachOffset[n] = ( uint32 )legacyReachById.Num();
		for( reach = file->GetArea( n ).legacyReach; reach != NULL; reach = reach->next )
		{
			legacyReachById.Append( reach );
		}
	}
	legacyAreaReachOffset[numAreas] = ( uint32 )legacyReachById.Num();

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.calcTravelTimesUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		g_aasLoadCensus.travelTimesBytes = ( areaTravelTimes != NULL ) ? ( ( uint64 )numAreaTravelTimes * ( uint64 )sizeof( unsigned short ) ) : 0;
		common->Printf( "aasLoadCensus [routing]: %s calcTravelTimesUs=%llu travelTimesBytes=%llu (%.2f MB) numAreas=%d numReach=%d maxOut=%d maxIn=%d\n",
						file->GetName(),
						( unsigned long long )g_aasLoadCensus.calcTravelTimesUs,
						( unsigned long long )g_aasLoadCensus.travelTimesBytes,
						( double )g_aasLoadCensus.travelTimesBytes / ( 1024.0 * 1024.0 ),
						numAreas, numReachabilities, maxOutReach, maxInReach );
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
	expectedAreaTravelTimes = 0;
	lazyAreaTravelTimes = false;
	areaTravelTimeSaturate = true;
	areaTravelTimeBase.Clear();
	areaTravelTimesFilled.Clear();
	reachDisableCount.Clear();
	disabledReachBits.Clear();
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
	legacyAreaReachOffset.Clear();
	legacyReachById.Clear();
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

	uint64 totalAreaCacheIdx = 0;
	for( i = 0; i < file->GetNumClusters(); i++ )
	{
		totalAreaCacheIdx += ( uint64 )file->GetCluster( i ).numReachableAreas;
	}
	if( totalAreaCacheIdx > ( uint64 )INT_MAX ||
			( uint64 )file->GetNumClusters() * ( uint64 )sizeof( idRoutingCache** ) + totalAreaCacheIdx * ( uint64 )sizeof( idRoutingCache* ) > ( uint64 )INT_MAX )
	{
		common->FatalError( "idAASLocal::SetupRoutingCache: areaCacheIndex overflow (%llu)", ( unsigned long long )totalAreaCacheIdx );
	}
	areaCacheIndexSize = ( int )totalAreaCacheIdx;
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

	// WP-AD4: Initialize dual-stamped revisions, per-owner area sets, batching, and obstacle slots
	const int numClusters = file->GetNumClusters();
	clusterRev.SetNum( numClusters );
	for( i = 0; i < numClusters; i++ )
	{
		clusterRev[i] = 1u;
	}
	portalRev = 1u;
	portalGraphRev = NextGlobalPortalGraphRev();
	routerRev = 1u;
	globalEpoch = 1u;
	areaStateRev = NextGlobalAreaStateRev();
	portalCacheHits = 0;
	portalCacheRebuilds = 0;

	const int numAreas = file->GetNumAreas();
	areaOwnerCount.SetNum( numAreas );
	initiallyInvalidAreas.SetNum( numAreas );
	if( numAreas > 0 )
	{
		memset( areaOwnerCount.Ptr(), 0, ( size_t )numAreas * sizeof( uint16 ) );
		for( i = 0; i < numAreas; i++ )
		{
			initiallyInvalidAreas[i] = ( file->GetArea( i ).travelFlags & TFL_INVALID ) ? 1 : 0;
		}
	}
	areaBlockers.Clear();
	areaStateBatchDepth = 0;
	pendingInvalidatedAreas.Clear();
	batchCommitCount = 0;
	obstacleSlots.Clear();
	activeObstacleSlotCount = 0;
	localSlotGen = 0;
	lastKeepResetRan = false;
	lastKeepClearedAreas = 0;
	lastKeepClearedObstacles = 0;
	lastObsLineTestsRun = 0;
	lastObsLineTestsSkipped = 0;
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

	clusterRev.Clear();
	portalRev = 1u;
	portalGraphRev = NextGlobalPortalGraphRev();
	globalEpoch = 1u;
	portalCacheHits = 0;
	portalCacheRebuilds = 0;
	areaOwnerCount.Clear();
	areaBlockers.Clear();
	initiallyInvalidAreas.Clear();
	areaStateBatchDepth = 0;
	pendingInvalidatedAreas.Clear();
	batchCommitCount = 0;
	obstacleSlots.Clear();
	activeObstacleSlotCount = 0;
	localSlotGen = 0;
}

struct c2TarjanFrame_t
{
	int						node;
	uint32					nextEdgeIdx;
	uint32					reachEnd;
	const idReachability*	nextLegacy;
};

struct c2AltHeapNode_t
{
	uint32	dist;
	int		cluster;
};

/*
============
idAASLocal::ShutdownConnectivity

WP-AD6 Module C2: Free 32-bit static + dynamic connectivity buffers.
============
*/
void idAASLocal::ShutdownConnectivity()
{
	connBuilt = false;
	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		connDynamicValid[p] = false;
		connNodes[p].Clear();
		connDirectOff[p].Clear();
		connDirectAdj[p].Clear();
		dynClusterComp[p].Clear();
		dynClusterCompRev[p] = 0u;
		connAltDist[p].Clear();
		connAltNumLandmarks[p] = 0;
	}
	connBfsQueue.Clear();
	connClusterPortalOff.Clear();
	connClusterPortalIds.Clear();
	c2Queries = 0;
	c2Rejected = 0;
	c2VerifyConfirmed = 0;
	c2VerifyFalseNegatives = 0;
	c2Verifying = false;
}

/*
============
idAASLocal::BumpRevisionsForLegacyKeep
============
*/
void idAASLocal::BumpRevisionsForLegacyKeep()
{
	areaStateRev = NextGlobalAreaStateRev();
	portalGraphRev = NextGlobalPortalGraphRev();
}

/*
============
idAASLocal::SetupConnectivity

WP-AD6 Module C2: Zero-copy Union-Find weak components + direct Tarjan SCC over idAASFile,
direct cluster edges, cluster->portal CSR, and optional 8-landmark cluster ALT table.
Uses dedicated scratch buffers only; zero recursion.
============
*/
void idAASLocal::SetupConnectivity()
{
	ShutdownConnectivity();
	if( file == NULL )
	{
		return;
	}

	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	const int numAreas = file->GetNumAreas();
	const int numClusters = file->GetNumClusters();
	const int numPortals = file->GetNumPortals();
	if( numAreas <= 1 )
	{
		return;
	}

	if( numClusters > 0 )
	{
		connBfsQueue.SetNum( numClusters );
		memset( connBfsQueue.Ptr(), 0, ( size_t )numClusters * sizeof( int ) );

		// Precompute flat cluster->portal CSR so EnsureDynClusterComp runs in O(V + E).
		connClusterPortalOff.SetNum( numClusters + 1 );
		memset( connClusterPortalOff.Ptr(), 0, ( size_t )( numClusters + 1 ) * sizeof( int ) );
		for( int q = 1; q < numPortals; q++ )
		{
			const aasPortal_t& portal = file->GetPortal( q );
			const int c0 = portal.clusters[0];
			const int c1 = portal.clusters[1];
			if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
			{
				connClusterPortalOff[c0 + 1]++;
				connClusterPortalOff[c1 + 1]++;
			}
		}
		for( int c = 1; c <= numClusters; c++ )
		{
			connClusterPortalOff[c] += connClusterPortalOff[c - 1];
		}
		const int totalClusterPortals = connClusterPortalOff[numClusters];
		connClusterPortalIds.SetNum( totalClusterPortals );
		if( totalClusterPortals > 0 )
		{
			idList<int, TAG_AAS> writePos;
			writePos.SetNum( numClusters );
			for( int c = 0; c < numClusters; c++ )
			{
				writePos[c] = connClusterPortalOff[c];
			}
			for( int q = 1; q < numPortals; q++ )
			{
				const aasPortal_t& portal = file->GetPortal( q );
				const int c0 = portal.clusters[0];
				const int c1 = portal.clusters[1];
				if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
				{
					connClusterPortalIds[writePos[c0]++] = q;
					connClusterPortalIds[writePos[c1]++] = q;
				}
			}
		}
	}

	const bool useFlat = file->HasFlatReach();
	const aasReachHot_t* const reachHot = useFlat ? file->GetReachHotPtr() : NULL;

	// Scratch buffers reused across both profiles (zero fwdTo/revFrom copies).
	idList<uint32, TAG_AAS> ufParent;
	idList<uint32, TAG_AAS> sccId;
	idList<uint32, TAG_AAS> disc;
	idList<uint32, TAG_AAS> low;
	idList<byte, TAG_AAS> onStack;
	idList<int, TAG_AAS> tarjanStack;
	idList<c2TarjanFrame_t, TAG_AAS> callStack;
	idList<uint16, TAG_AAS> portalMinEnter;

	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		const int mask = ( p == 0 ) ? ( TFL_WALK | TFL_AIR ) : ( TFL_WALK | TFL_AIR | TFL_FLY );

		connDynamicValid[p] = true;
		connNodes[p].SetNum( numAreas );
		memset( connNodes[p].Ptr(), 0, ( size_t )numAreas * sizeof( aasConnNode_t ) );
		connDirectOff[p].Clear();
		connDirectAdj[p].Clear();
		connAltDist[p].Clear();
		connAltNumLandmarks[p] = 0;

		if( numClusters > 0 )
		{
			dynClusterComp[p].SetNum( numClusters );
			memset( dynClusterComp[p].Ptr(), 0, ( size_t )numClusters * sizeof( uint32 ) );
		}
		dynClusterCompRev[p] = 0u;

		ufParent.SetNum( numAreas );
		for( int a = 0; a < numAreas; a++ )
		{
			ufParent[a] = ( uint32 )a;
		}
		auto ufFind = [&]( int x ) -> int
		{
			uint32 cur = ( uint32 )x;
			while( ufParent[( int )cur] != cur )
			{
				const uint32 p1 = ufParent[( int )cur];
				const uint32 p2 = ufParent[( int )p1];
				ufParent[( int )cur] = p2;
				cur = p2;
			}
			return ( int )cur;
		};
		auto ufUnion = [&]( int a, int b )
		{
			const int ra = ufFind( a );
			const int rb = ufFind( b );
			if( ra != rb )
			{
				if( ra < rb )
				{
					ufParent[rb] = ( uint32 )ra;
				}
				else
				{
					ufParent[ra] = ( uint32 )rb;
				}
			}
		};

		if( numPortals > 0 )
		{
			portalMinEnter.SetNum( numPortals );
			for( int q = 0; q < numPortals; q++ )
			{
				portalMinEnter[q] = 0xFFFFu;
			}
		}

		std::vector<uint64> directClusterEdges;
		directClusterEdges.reserve( 1024 );
		bool hasClusterZeroEdge = false;

		// Pass 1: Union-Find weak components directly over file CSR, out-edge bit,
		// direct cluster edges, portal min enter times, and file-invariant validation.
		// NOTE: Do NOT test area[v].travelFlags (preserves dry->water goals, rejects water->dry).
		for( int u = 1; u < numAreas; u++ )
		{
			const aasArea_t& areaU = file->GetArea( u );
			const int staticAreaFlags = areaU.travelFlags & ~TFL_INVALID;
			if( ( staticAreaFlags & ~mask ) != 0 )
			{
				continue;
			}

			bool hasOut = false;
			const int cu = areaU.cluster;
			auto recordStaticEdge = [&]( int v, int reachTravelType, uint16 reachTime )
			{
				if( v <= 0 || v >= numAreas || v == u )
				{
					return;
				}
				if( ( ( reachTravelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					return;
				}
				hasOut = true;
				connNodes[p][u].weakCompId = 1u;
				connNodes[p][v].weakCompId = 1u;
				ufUnion( u, v );

				const int cv = file->GetArea( v ).cluster;
				if( ( cu == 0 && cv != 0 ) || ( cu != 0 && cv == 0 ) )
				{
					hasClusterZeroEdge = true;
					connDynamicValid[p] = false;
				}
				if( cu > 0 && cv > 0 && cu != cv )
				{
					const uint64 minC = ( uint64 )( cu < cv ? cu : cv );
					const uint64 maxC = ( uint64 )( cu < cv ? cv : cu );
					directClusterEdges.push_back( ( minC << 32 ) | maxC );
				}
				else if( cv < 0 )
				{
					const int q = -cv;
					if( q > 0 && q < numPortals )
					{
						const aasPortal_t& qp = file->GetPortal( q );
						if( cu > 0 && cu != qp.clusters[0] && cu != qp.clusters[1] )
						{
							connDynamicValid[p] = false;
						}
						else if( cu < 0 && cu != cv )
						{
							const int q0 = -cu;
							if( q0 <= 0 || q0 >= numPortals )
							{
								connDynamicValid[p] = false;
							}
							else
							{
								const aasPortal_t& qp0 = file->GetPortal( q0 );
								const bool sharedPos =
									( qp.clusters[0] > 0 && ( qp.clusters[0] == qp0.clusters[0] || qp.clusters[0] == qp0.clusters[1] ) ) ||
									( qp.clusters[1] > 0 && ( qp.clusters[1] == qp0.clusters[0] || qp.clusters[1] == qp0.clusters[1] ) );
								if( !sharedPos )
								{
									connDynamicValid[p] = false;
								}
							}
						}
						const uint32 w = ( uint32 )reachTime + 1u;
						const uint16 w16 = ( w > 65534u ) ? 65534u : ( uint16 )w;
						if( w16 < portalMinEnter[q] )
						{
							portalMinEnter[q] = w16;
						}
					}
					else
					{
						connDynamicValid[p] = false;
					}
				}
				else if( cu < 0 && cv > 0 )
				{
					const int q = -cu;
					if( q <= 0 || q >= numPortals )
					{
						connDynamicValid[p] = false;
					}
					else
					{
						const aasPortal_t& qp = file->GetPortal( q );
						if( cv != qp.clusters[0] && cv != qp.clusters[1] )
						{
							connDynamicValid[p] = false;
						}
					}
				}
			};

			if( useFlat )
			{
				const uint32 rBegin = file->GetAreaReachBegin( u );
				const uint32 rEnd = file->GetAreaReachEnd( u );
				for( uint32 rId = rBegin; rId < rEnd; rId++ )
				{
					const aasReachHot_t& rh = reachHot[rId];
					recordStaticEdge( rh.toAreaNum, rh.travelType, rh.travelTime );
				}
			}
			else
			{
				for( const idReachability* r = areaU.legacyReach; r != NULL; r = r->next )
				{
					recordStaticEdge( r->toAreaNum, r->travelType, r->travelTime );
				}
			}

			if( hasOut )
			{
				connNodes[p][u].topoAndOut = AAS_CONN_OUT_EDGE_BIT;
			}
		}

		// Finalize dense weakCompId labels reusing sccId temporarily before Tarjan SCC.
		sccId.SetNum( numAreas );
		memset( sccId.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		uint32 nextComp = 0u;
		for( int a = 1; a < numAreas; a++ )
		{
			if( connNodes[p][a].weakCompId != 0u && ufParent[a] == ( uint32 )a )
			{
				sccId[a] = ++nextComp;
			}
		}
		for( int a = 1; a < numAreas; a++ )
		{
			if( connNodes[p][a].weakCompId != 0u )
			{
				connNodes[p][a].weakCompId = sccId[ufFind( a )];
			}
		}
		ufParent.Clear();

		// Deduplicate direct cluster edges and build CSR for O(deg) lookup in EnsureDynClusterComp.
		if( directClusterEdges.size() > 1 )
		{
			std::sort( directClusterEdges.begin(), directClusterEdges.end() );
			directClusterEdges.erase( std::unique( directClusterEdges.begin(), directClusterEdges.end() ), directClusterEdges.end() );
		}
		if( numClusters > 0 && !directClusterEdges.empty() )
		{
			connDirectOff[p].SetNum( numClusters + 1 );
			memset( connDirectOff[p].Ptr(), 0, ( size_t )( numClusters + 1 ) * sizeof( int ) );
			for( size_t i = 0; i < directClusterEdges.size(); i++ )
			{
				const uint64 key = directClusterEdges[i];
				const int c0 = ( int )( key >> 32 );
				const int c1 = ( int )( key & 0xFFFFFFFFull );
				if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
				{
					connDirectOff[p][c0 + 1]++;
					connDirectOff[p][c1 + 1]++;
				}
			}
			for( int c = 1; c <= numClusters; c++ )
			{
				connDirectOff[p][c] += connDirectOff[p][c - 1];
			}
			const int totalDirect = connDirectOff[p][numClusters];
			connDirectAdj[p].SetNum( totalDirect );
			if( totalDirect > 0 )
			{
				idList<int, TAG_AAS> dWritePos;
				dWritePos.SetNum( numClusters );
				for( int c = 0; c < numClusters; c++ )
				{
					dWritePos[c] = connDirectOff[p][c];
				}
				for( size_t i = 0; i < directClusterEdges.size(); i++ )
				{
					const uint64 key = directClusterEdges[i];
					const int c0 = ( int )( key >> 32 );
					const int c1 = ( int )( key & 0xFFFFFFFFull );
					if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
					{
						connDirectAdj[p][dWritePos[c0]++] = c1;
						connDirectAdj[p][dWritePos[c1]++] = c0;
					}
				}
			}
		}
		std::vector<uint64>().swap( directClusterEdges );

		// Pass 2: Iterative Tarjan SCC directly over file CSR / legacyReach -> local sccId -> connNodes[p].topoAndOut.
		disc.SetNum( numAreas );
		low.SetNum( numAreas );
		onStack.SetNum( numAreas );
		tarjanStack.SetNum( numAreas );
		callStack.SetNum( numAreas );
		memset( sccId.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( disc.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( low.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( onStack.Ptr(), 0, ( size_t )numAreas * sizeof( byte ) );
		int* const tStack = tarjanStack.Ptr();
		c2TarjanFrame_t* const cStack = callStack.Ptr();
		int tTop = 0;
		int cTop = 0;

		auto makeTarjanFrame = [&]( int u ) -> c2TarjanFrame_t
		{
			c2TarjanFrame_t fr;
			fr.node = u;
			if( useFlat )
			{
				fr.nextEdgeIdx = file->GetAreaReachBegin( u );
				fr.reachEnd = file->GetAreaReachEnd( u );
				fr.nextLegacy = NULL;
			}
			else
			{
				fr.nextEdgeIdx = 0u;
				fr.reachEnd = 0u;
				fr.nextLegacy = file->GetArea( u ).legacyReach;
			}
			return fr;
		};
		auto nextTarjanEdge = [&]( c2TarjanFrame_t& fr, int& outV ) -> bool
		{
			if( useFlat )
			{
				while( fr.nextEdgeIdx < fr.reachEnd )
				{
					const aasReachHot_t& rh = reachHot[fr.nextEdgeIdx++];
					if( ( ( rh.travelType & ~TFL_INVALID ) & ~mask ) != 0 )
					{
						continue;
					}
					const int v = rh.toAreaNum;
					if( v > 0 && v < numAreas && v != fr.node )
					{
						outV = v;
						return true;
					}
				}
				return false;
			}
			while( fr.nextLegacy != NULL )
			{
				const idReachability* r = fr.nextLegacy;
				fr.nextLegacy = r->next;
				if( ( ( r->travelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					continue;
				}
				const int v = r->toAreaNum;
				if( v > 0 && v < numAreas && v != fr.node )
				{
					outV = v;
					return true;
				}
			}
			return false;
		};

		uint32 curTime = 0u;
		uint32 numSccs = 0u;
		for( int start = 1; start < numAreas; start++ )
		{
			if( ( connNodes[p][start].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u || disc[start] != 0u )
			{
				continue;
			}
			disc[start] = low[start] = ++curTime;
			tStack[tTop++] = start;
			onStack[start] = 1;
			cStack[cTop++] = makeTarjanFrame( start );

			while( cTop > 0 )
			{
				const int topIdx = cTop - 1;
				const int u = cStack[topIdx].node;
				int v = 0;
				if( nextTarjanEdge( cStack[topIdx], v ) )
				{
					if( ( connNodes[p][v].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u )
					{
						if( disc[v] == 0u )
						{
							disc[v] = low[v] = ++curTime;
							numSccs++;
							sccId[v] = numSccs;
						}
					}
					else if( disc[v] == 0u )
					{
						disc[v] = low[v] = ++curTime;
						tStack[tTop++] = v;
						onStack[v] = 1;
						cStack[cTop++] = makeTarjanFrame( v );
					}
					else if( onStack[v] != 0 )
					{
						if( disc[v] < low[u] )
						{
							low[u] = disc[v];
						}
					}
				}
				else
				{
					if( low[u] == disc[u] )
					{
						numSccs++;
						while( tTop > 0 )
						{
							const int w = tStack[--tTop];
							onStack[w] = 0;
							sccId[w] = numSccs;
							if( w == u )
							{
								break;
							}
						}
					}
					cTop--;
					if( cTop > 0 )
					{
						const int parent = cStack[cTop - 1].node;
						if( low[u] < low[parent] )
						{
							low[parent] = low[u];
						}
					}
				}
			}
		}

		// Tarjan pops sink SCCs first (sccId == 1) and source SCCs last (sccId == numSccs).
		// Invert so source SCCs get smallest topoRank and every valid edge u->v satisfies topoRank[u] <= topoRank[v].
		for( int a = 1; a < numAreas; a++ )
		{
			if( sccId[a] > 0u )
			{
				const uint32 rank = Min( ( numSccs + 1u ) - sccId[a], AAS_CONN_TOPO_MASK );
				connNodes[p][a].topoAndOut = ( connNodes[p][a].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) | rank;
			}
		}

#if !defined( ID_RETAIL )
		if( numSccs > AAS_CONN_TOPO_MASK )
		{
			common->Error( "SetupConnectivity: numSccs %u exceeds 31-bit rank mask", numSccs );
		}
		for( int u = 1; u < numAreas; u++ )
		{
			if( ( connNodes[p][u].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u )
			{
				continue;
			}
			const uint32 wU = connNodes[p][u].weakCompId;
			const uint32 rU = connNodes[p][u].topoAndOut & AAS_CONN_TOPO_MASK;
			auto verifyEdge = [&]( int v, int reachTravelType )
			{
				if( v <= 0 || v >= numAreas || v == u || ( ( reachTravelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					return;
				}
				const uint32 wV = connNodes[p][v].weakCompId;
				const uint32 rV = connNodes[p][v].topoAndOut & AAS_CONN_TOPO_MASK;
				if( wU == 0u || wU != wV )
				{
					common->Error( "SetupConnectivity: weakComp invariant violated p=%d %d->%d (%u != %u)",
								   p, u, v, wU, wV );
				}
				if( rU == 0u || rU > rV )
				{
					common->Error( "SetupConnectivity: topoRank invariant violated p=%d %d->%d (%u > %u)",
								   p, u, v, rU, rV );
				}
			};
			if( useFlat )
			{
				const uint32 rBegin = file->GetAreaReachBegin( u );
				const uint32 rEnd = file->GetAreaReachEnd( u );
				for( uint32 rId = rBegin; rId < rEnd; rId++ )
				{
					const aasReachHot_t& rh = reachHot[rId];
					verifyEdge( rh.toAreaNum, rh.travelType );
				}
			}
			else
			{
				for( const idReachability* r = file->GetArea( u ).legacyReach; r != NULL; r = r->next )
				{
					verifyEdge( r->toAreaNum, r->travelType );
				}
			}
		}
#endif

		disc.Clear();
		low.Clear();
		onStack.Clear();
		tarjanStack.Clear();
		callStack.Clear();
		sccId.Clear();

		// Pass 3: Optional 8-landmark cluster ALT table (only when 2 < numClusters <= 4096 and no cluster-0 edges).
		if( numClusters > 2 && numClusters <= 4096 && !hasClusterZeroEdge && connDynamicValid[p] )
		{
			const int maxLandmarks = Min( 8, numClusters - 1 );
			idList<uint16, TAG_AAS> minToLandmarks;
			idList<byte, TAG_AAS> isLandmark;
			idList<uint16, TAG_AAS> dist;
			std::vector<c2AltHeapNode_t> heap;
			heap.reserve( ( size_t )Min( numClusters * 2, 8192 ) );
			minToLandmarks.SetNum( numClusters );
			isLandmark.SetNum( numClusters );
			dist.SetNum( numClusters );
			for( int c = 0; c < numClusters; c++ )
			{
				minToLandmarks[c] = 0xFFFFu;
				isLandmark[c] = 0;
			}

			auto clusterHasStaticEdge = [&]( int c ) -> bool
			{
				const int pBegin = connClusterPortalOff[c];
				const int pEnd = connClusterPortalOff[c + 1];
				for( int idx = pBegin; idx < pEnd; idx++ )
				{
					const int q = connClusterPortalIds[idx];
					if( portalMinEnter[q] == 0xFFFFu )
					{
						continue;
					}
					const int pArea = file->GetPortal( q ).areaNum;
					if( pArea > 0 && pArea < numAreas && ( ( file->GetArea( pArea ).travelFlags & ~TFL_INVALID ) & ~mask ) == 0 )
					{
						return true;
					}
				}
				return ( connDirectOff[p].Num() > c + 1 && connDirectOff[p][c + 1] > connDirectOff[p][c] );
			};

			auto heapPush = [&]( uint32 d, int cl )
			{
				size_t idx = heap.size();
				const c2AltHeapNode_t node = { d, cl };
				heap.push_back( node );
				while( idx > 0 )
				{
					const size_t parent = ( idx - 1 ) >> 1;
					if( heap[parent].dist <= heap[idx].dist )
					{
						break;
					}
					const c2AltHeapNode_t tmp = heap[parent];
					heap[parent] = heap[idx];
					heap[idx] = tmp;
					idx = parent;
				}
			};
			auto heapPop = [&]() -> c2AltHeapNode_t
			{
				const c2AltHeapNode_t top = heap[0];
				const size_t lastIdx = heap.size() - 1;
				heap[0] = heap[lastIdx];
				heap.pop_back();
				size_t idx = 0;
				for( ;; )
				{
					const size_t left = ( idx << 1 ) + 1;
					if( left >= lastIdx )
					{
						break;
					}
					size_t smallest = left;
					const size_t right = left + 1;
					if( right < lastIdx && heap[right].dist < heap[left].dist )
					{
						smallest = right;
					}
					if( heap[idx].dist <= heap[smallest].dist )
					{
						break;
					}
					const c2AltHeapNode_t tmp = heap[idx];
					heap[idx] = heap[smallest];
					heap[smallest] = tmp;
					idx = smallest;
				}
				return top;
			};

			int startCluster = -1;
			for( int c = 1; c < numClusters; c++ )
			{
				if( clusterHasStaticEdge( c ) )
				{
					startCluster = c;
					break;
				}
			}

			if( startCluster > 0 )
			{
				connAltDist[p].SetNum( maxLandmarks * numClusters );
				int numPlaced = 0;
				for( int k = 0; k < maxLandmarks && startCluster > 0; k++ )
				{
					isLandmark[startCluster] = 1;
					for( int c = 0; c < numClusters; c++ )
					{
						dist[c] = 0xFFFFu;
					}
					dist[startCluster] = 0u;
					heap.clear();
					heapPush( 0u, startCluster );

					while( !heap.empty() )
					{
						const c2AltHeapNode_t cur = heapPop();
						const int c = cur.cluster;
						if( cur.dist > ( uint32 )dist[c] )
						{
							continue;
						}

						const int pBegin = connClusterPortalOff[c];
						const int pEnd = connClusterPortalOff[c + 1];
						for( int idx = pBegin; idx < pEnd; idx++ )
						{
							const int q = connClusterPortalIds[idx];
							const uint16 edgeW = portalMinEnter[q];
							if( edgeW == 0xFFFFu )
							{
								continue;
							}
							const aasPortal_t& portal = file->GetPortal( q );
							if( portal.areaNum <= 0 || portal.areaNum >= numAreas )
							{
								continue;
							}
							if( ( ( file->GetArea( portal.areaNum ).travelFlags & ~TFL_INVALID ) & ~mask ) != 0 )
							{
								continue;
							}
							const int otherC = ( portal.clusters[0] == c ) ? portal.clusters[1] : portal.clusters[0];
							if( otherC > 0 && otherC < numClusters )
							{
								uint32 nd = cur.dist + ( uint32 )edgeW;
								if( nd > 65534u )
								{
									nd = 65534u;
								}
								if( nd < ( uint32 )dist[otherC] )
								{
									dist[otherC] = ( uint16 )nd;
									heapPush( nd, otherC );
								}
							}
						}

						if( connDirectOff[p].Num() > c + 1 )
						{
							const int dBegin = connDirectOff[p][c];
							const int dEnd = connDirectOff[p][c + 1];
							for( int idx = dBegin; idx < dEnd; idx++ )
							{
								const int otherC = connDirectAdj[p][idx];
								if( otherC > 0 && otherC < numClusters && cur.dist < ( uint32 )dist[otherC] )
								{
									dist[otherC] = ( uint16 )cur.dist;
									heapPush( cur.dist, otherC );
								}
							}
						}
					}

					uint16* const rowDst = connAltDist[p].Ptr() + k * numClusters;
					memcpy( rowDst, dist.Ptr(), ( size_t )numClusters * sizeof( uint16 ) );
					for( int c = 1; c < numClusters; c++ )
					{
						if( dist[c] < minToLandmarks[c] )
						{
							minToLandmarks[c] = dist[c];
						}
					}
					numPlaced = k + 1;

					// Farthest-point selection for next landmark (deterministic smallest-index tie break).
					int nextCluster = -1;
					uint16 bestDist = 0u;
					for( int c = 1; c < numClusters; c++ )
					{
						if( isLandmark[c] == 0 && minToLandmarks[c] != 0xFFFFu && minToLandmarks[c] > bestDist )
						{
							bestDist = minToLandmarks[c];
							nextCluster = c;
						}
					}
					if( nextCluster < 0 )
					{
						for( int c = 1; c < numClusters; c++ )
						{
							if( isLandmark[c] == 0 && minToLandmarks[c] == 0xFFFFu && clusterHasStaticEdge( c ) )
							{
								nextCluster = c;
								break;
							}
						}
					}
					startCluster = nextCluster;
				}
				connAltNumLandmarks[p] = numPlaced;
				connAltDist[p].SetNum( numPlaced * numClusters );
				connAltDist[p].Condense();
			}
		}
	}

	connBuilt = true;

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		const uint64 connUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		int64 connBytes = ( int64 )connClusterPortalOff.Allocated() + ( int64 )connClusterPortalIds.Allocated() + ( int64 )connBfsQueue.Allocated();
		for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
		{
			connBytes += ( int64 )connNodes[p].Allocated() + ( int64 )connDirectOff[p].Allocated() +
						 ( int64 )connDirectAdj[p].Allocated() + ( int64 )dynClusterComp[p].Allocated() +
						 ( int64 )connAltDist[p].Allocated();
		}
		common->Printf( "aasLoadCensus [c2]: %s setupConnectivityUs=%llu connBytes=%lld (%.2f MB) numAreas=%d\n",
						file->GetName(),
						( unsigned long long )connUs,
						( long long )connBytes,
						( double )connBytes / ( 1024.0 * 1024.0 ),
						numAreas );
	}
}

/*
============
idAASLocal::EnsureDynClusterComp

WP-AD6 Module C2: Rebuild dynamic cluster components keyed on portalGraphRev in O(V + E).
Uses dedicated connBfsQueue only (never touches areaUpdate[] or portalUpdate[]).
============
*/
void idAASLocal::EnsureDynClusterComp( int p ) const
{
	if( !connBuilt || file == NULL || p < 0 || p >= AAS_CONN_NUM_PROFILES )
	{
		return;
	}
	if( dynClusterCompRev[p] == portalGraphRev )
	{
		return;
	}

	const int numClusters = file->GetNumClusters();
	const int numAreas = file->GetNumAreas();
	if( dynClusterComp[p].Num() != numClusters )
	{
		dynClusterComp[p].SetNum( numClusters );
	}
	if( numClusters <= 1 )
	{
		if( numClusters == 1 )
		{
			dynClusterComp[p][0] = 0u;
		}
		dynClusterCompRev[p] = portalGraphRev;
		return;
	}

	memset( dynClusterComp[p].Ptr(), 0, ( size_t )numClusters * sizeof( uint32 ) );
	if( connClusterPortalOff.Num() < numClusters + 1 )
	{
		return;
	}
	if( connBfsQueue.Num() < numClusters )
	{
		connBfsQueue.SetNum( numClusters );
	}

	const int mask = ( p == 0 ) ? ( TFL_WALK | TFL_AIR ) : ( TFL_WALK | TFL_AIR | TFL_FLY );
	int* const queueBuf = connBfsQueue.Ptr();
	uint32 compId = 0u;

	for( int startC = 1; startC < numClusters; startC++ )
	{
		if( dynClusterComp[p][startC] != 0u )
		{
			continue;
		}
		compId++;
		dynClusterComp[p][startC] = compId;
		int qHead = 0;
		int qTail = 0;
		queueBuf[qTail++] = startC;
		while( qHead < qTail )
		{
			const int c = queueBuf[qHead++];
			const int pBegin = connClusterPortalOff[c];
			const int pEnd = connClusterPortalOff[c + 1];
			for( int idx = pBegin; idx < pEnd; idx++ )
			{
				const int q = connClusterPortalIds[idx];
				const aasPortal_t& portal = file->GetPortal( q );
				if( portal.areaNum <= 0 || portal.areaNum >= numAreas )
				{
					continue;
				}
				if( ( file->GetArea( portal.areaNum ).travelFlags & ~mask ) != 0 )
				{
					continue;
				}
				const int otherC = ( portal.clusters[0] == c ) ? portal.clusters[1] : portal.clusters[0];
				if( otherC > 0 && otherC < numClusters && dynClusterComp[p][otherC] == 0u )
				{
					dynClusterComp[p][otherC] = compId;
					queueBuf[qTail++] = otherC;
				}
			}
			if( connDirectOff[p].Num() > c + 1 )
			{
				const int dBegin = connDirectOff[p][c];
				const int dEnd = connDirectOff[p][c + 1];
				for( int idx = dBegin; idx < dEnd; idx++ )
				{
					const int otherC = connDirectAdj[p][idx];
					if( otherC > 0 && otherC < numClusters && dynClusterComp[p][otherC] == 0u )
					{
						dynClusterComp[p][otherC] = compId;
						queueBuf[qTail++] = otherC;
					}
				}
			}
		}
	}

	dynClusterCompRev[p] = portalGraphRev;
}

/*
============
idAASLocal::IsProvablyUnreachable

WP-AD6 Module C2: O(1) static + portal-epoch connectivity pre-check (zero false negatives).
============
*/
bool idAASLocal::IsProvablyUnreachable( int areaNum, int goalAreaNum, int travelFlags ) const
{
	if( !connBuilt || file == NULL )
	{
		return false;
	}
	const int numAreas = file->GetNumAreas();
	if( areaNum <= 0 || areaNum >= numAreas || goalAreaNum <= 0 || goalAreaNum >= numAreas || areaNum == goalAreaNum )
	{
		return false;
	}

	const int p = GetConnProfileIndex( travelFlags );
	if( p < 0 )
	{
		return false;
	}

	// Stock ignores !portalCache->travelTimes[-clusterNum] on portal starts when aas_runtimeFixes == 0.
	const int startCluster = file->GetArea( areaNum ).cluster;
	if( startCluster < 0 && !aas_runtimeFixes.GetBool() )
	{
		return false;
	}

	// Static checks (valid for ALL areas including cluster <= 0) via single 8-byte record read per endpoint.
	const aasConnNode_t nodeStart = connNodes[p][areaNum];
	if( ( nodeStart.topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u || nodeStart.weakCompId == 0u )
	{
		return true;
	}
	const aasConnNode_t nodeGoal = connNodes[p][goalAreaNum];
	if( nodeGoal.weakCompId == 0u || nodeStart.weakCompId != nodeGoal.weakCompId )
	{
		return true;
	}
	if( ( nodeStart.topoAndOut & AAS_CONN_TOPO_MASK ) > ( nodeGoal.topoAndOut & AAS_CONN_TOPO_MASK ) )
	{
		return true;
	}

	// Dynamic cluster-level check (treating BOTH start and goal endpoints as open).
	if( !connDynamicValid[p] )
	{
		return false;
	}
	const int goalCluster = file->GetArea( goalAreaNum ).cluster;
	if( startCluster == 0 || goalCluster == 0 )
	{
		return false;
	}

	const int numClusters = file->GetNumClusters();
	const int numPortals = file->GetNumPortals();
	if( numClusters <= 1 )
	{
		return false;
	}

	int startClusters[2];
	int numStartClusters = 0;
	if( startCluster > 0 )
	{
		if( startCluster < numClusters )
		{
			startClusters[numStartClusters++] = startCluster;
		}
	}
	else
	{
		const int portalNum = -startCluster;
		if( portalNum <= 0 || portalNum >= numPortals )
		{
			return false;
		}
		const aasPortal_t& pStart = file->GetPortal( portalNum );
		if( pStart.clusters[0] <= 0 || pStart.clusters[0] >= numClusters ||
			pStart.clusters[1] <= 0 || pStart.clusters[1] >= numClusters )
		{
			return false;
		}
		startClusters[numStartClusters++] = pStart.clusters[0];
		if( pStart.clusters[1] != pStart.clusters[0] )
		{
			startClusters[numStartClusters++] = pStart.clusters[1];
		}
	}

	int goalClusters[2];
	int numGoalClusters = 0;
	if( goalCluster > 0 )
	{
		if( goalCluster < numClusters )
		{
			goalClusters[numGoalClusters++] = goalCluster;
		}
	}
	else
	{
		const int portalNum = -goalCluster;
		if( portalNum <= 0 || portalNum >= numPortals )
		{
			return false;
		}
		const aasPortal_t& pGoal = file->GetPortal( portalNum );
		if( pGoal.clusters[0] <= 0 || pGoal.clusters[0] >= numClusters ||
			pGoal.clusters[1] <= 0 || pGoal.clusters[1] >= numClusters )
		{
			return false;
		}
		goalClusters[numGoalClusters++] = pGoal.clusters[0];
		if( pGoal.clusters[1] != pGoal.clusters[0] )
		{
			goalClusters[numGoalClusters++] = pGoal.clusters[1];
		}
	}

	if( numStartClusters == 0 || numGoalClusters == 0 )
	{
		return false;
	}

	for( int i = 0; i < numStartClusters; i++ )
	{
		for( int j = 0; j < numGoalClusters; j++ )
		{
			if( startClusters[i] == goalClusters[j] )
			{
				return false;
			}
		}
	}

	EnsureDynClusterComp( p );
	if( dynClusterCompRev[p] != portalGraphRev || dynClusterComp[p].Num() < numClusters )
	{
		return false;
	}

	for( int i = 0; i < numStartClusters; i++ )
	{
		const uint32 scComp = dynClusterComp[p][startClusters[i]];
		if( scComp == 0u )
		{
			return false;
		}
		for( int j = 0; j < numGoalClusters; j++ )
		{
			const uint32 gcComp = dynClusterComp[p][goalClusters[j]];
			if( gcComp == 0u || scComp == gcComp )
			{
				return false;
			}
		}
	}
	return true;
}

/*
============
idAASLocal::C2DetourHook_s

WP-AD6 Module C2: Pruning + admissible cluster ALT heuristic callback for idAASRouter LocalDetour.
============
*/
bool idAASLocal::C2DetourHook_s( void* ctx, int areaNum, int goalAreaNum, int travelFlags, int& outHeuristic )
{
	outHeuristic = 0;
	const idAASLocal* const self = static_cast<const idAASLocal*>( ctx );
	if( self == NULL || self->file == NULL || !self->connBuilt || !aas_unreachableReject.GetBool() || self->c2Verifying )
	{
		return true;
	}
	const int numAreas = self->file->GetNumAreas();
	if( areaNum <= 0 || areaNum >= numAreas || goalAreaNum <= 0 || goalAreaNum >= numAreas || areaNum == goalAreaNum )
	{
		return true;
	}
	if( self->IsProvablyUnreachable( areaNum, goalAreaNum, travelFlags ) )
	{
		return false;
	}

	const int p = GetConnProfileIndex( travelFlags );
	if( p >= 0 && self->connAltNumLandmarks[p] > 0 )
	{
		const int numClusters = self->file->GetNumClusters();
		const int numPortals = self->file->GetNumPortals();
		const int cA = self->file->GetArea( areaNum ).cluster;
		const int cG = self->file->GetArea( goalAreaNum ).cluster;

		int sC[2], numS = 0;
		if( cA > 0 && cA < numClusters )
		{
			sC[numS++] = cA;
		}
		else if( cA < 0 && -cA < numPortals )
		{
			const aasPortal_t& pA = self->file->GetPortal( -cA );
			if( pA.clusters[0] > 0 && pA.clusters[0] < numClusters ) { sC[numS++] = pA.clusters[0]; }
			if( pA.clusters[1] > 0 && pA.clusters[1] < numClusters && pA.clusters[1] != pA.clusters[0] ) { sC[numS++] = pA.clusters[1]; }
		}

		int gC[2], numG = 0;
		if( cG > 0 && cG < numClusters )
		{
			gC[numG++] = cG;
		}
		else if( cG < 0 && -cG < numPortals )
		{
			const aasPortal_t& pG = self->file->GetPortal( -cG );
			if( pG.clusters[0] > 0 && pG.clusters[0] < numClusters ) { gC[numG++] = pG.clusters[0]; }
			if( pG.clusters[1] > 0 && pG.clusters[1] < numClusters && pG.clusters[1] != pG.clusters[0] ) { gC[numG++] = pG.clusters[1]; }
		}

		if( numS > 0 && numG > 0 )
		{
			const int numL = self->connAltNumLandmarks[p];
			const uint16* const alt = self->connAltDist[p].Ptr();
			int minBound = -1;
			for( int si = 0; si < numS; si++ )
			{
				for( int gi = 0; gi < numG; gi++ )
				{
					int pairBound = 0;
					if( sC[si] != gC[gi] )
					{
						for( int k = 0; k < numL; k++ )
						{
							const uint16 dA = alt[k * numClusters + sC[si]];
							const uint16 dG = alt[k * numClusters + gC[gi]];
							if( dA != 0xFFFFu && dG != 0xFFFFu )
							{
								const int diff = ( dA > dG ) ? ( int )( dA - dG ) : ( int )( dG - dA );
								if( diff > pairBound )
								{
									pairBound = diff;
								}
							}
						}
					}
					if( minBound < 0 || pairBound < minBound )
					{
						minBound = pairBound;
					}
				}
			}
			outHeuristic = ( minBound > 0 ) ? minBound : 0;
		}
	}
	return true;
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
	if( AAS_UnreachableRejectActive() )
	{
		SetupConnectivity();
	}
	else
	{
		ShutdownConnectivity();
	}
	return true;
}

/*
============
idAASLocal::ShutdownRouting
============
*/
void idAASLocal::ShutdownRouting()
{
	ShutdownConnectivity();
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
	gameLocal.Printf( "%6d area travel times (%d KB)\n", numAreaTravelTimes, ( int )( ( ( int64 )numAreaTravelTimes * ( int64 )sizeof( unsigned short ) ) >> 10 ) );
	gameLocal.Printf( "%6d area cache entries (%d KB)\n", areaCacheIndexSize, ( int )( ( ( int64 )areaCacheIndexSize * ( int64 )sizeof( idRoutingCache* ) ) >> 10 ) );
	gameLocal.Printf( "%6d portal cache entries (%d KB)\n", portalCacheIndexSize, ( int )( ( ( int64 )portalCacheIndexSize * ( int64 )sizeof( idRoutingCache* ) ) >> 10 ) );
	gameLocal.Printf( "C2 connectivity: built=%d queries=%llu rejected=%llu verifyConfirmed=%llu verifyFalseNeg=%llu altLandmarks=(%d,%d)\n",
					  connBuilt ? 1 : 0,
					  ( unsigned long long )c2Queries,
					  ( unsigned long long )c2Rejected,
					  ( unsigned long long )c2VerifyConfirmed,
					  ( unsigned long long )c2VerifyFalseNegatives,
					  connAltNumLandmarks[0],
					  connAltNumLandmarks[1] );
}

/*
============
idAASLocal::GetAreaStateRev
============
*/
uint32 idAASLocal::GetAreaStateRev() const
{
	return areaStateRev;
}

/*
============
idAASLocal::GetPortalGraphRev
============
*/
uint32 idAASLocal::GetPortalGraphRev() const
{
	return portalGraphRev;
}

/*
============
idAASLocal::GoalClusterRev
============
*/
uint32 idAASLocal::GoalClusterRev( int areaNum ) const
{
	if( file == NULL || areaNum <= 0 || areaNum >= file->GetNumAreas() || clusterRev.Num() == 0 )
	{
		return 0u;
	}
	const int c = file->GetArea( areaNum ).cluster;
	if( c > 0 )
	{
		return ( c < clusterRev.Num() ) ? clusterRev[c] : 0u;
	}
	if( c < 0 )
	{
		const aasPortal_t& p = file->GetPortal( -c );
		const uint32 r0 = ( p.clusters[0] > 0 && p.clusters[0] < clusterRev.Num() ) ? clusterRev[p.clusters[0]] : 0u;
		const uint32 r1 = ( p.clusters[1] > 0 && p.clusters[1] < clusterRev.Num() ) ? clusterRev[p.clusters[1]] : 0u;
		return Max( r0, r1 );
	}
	return 0u;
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
			portalGraphRev = NextGlobalPortalGraphRev();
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
			portalGraphRev = NextGlobalPortalGraphRev();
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
	portalGraphRev = NextGlobalPortalGraphRev();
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

	areaStateRev = NextGlobalAreaStateRev();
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
			portalGraphRev = NextGlobalPortalGraphRev();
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
		portalGraphRev = NextGlobalPortalGraphRev();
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
	areaStateRev = NextGlobalAreaStateRev();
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
	areaStateRev = NextGlobalAreaStateRev();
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
idAASLocal::GetAreaReachabilityId
============
*/
uint32 idAASLocal::GetAreaReachabilityId( int areaNum, int reachabilityNum ) const
{
	if( file == NULL || areaNum < 0 || areaNum >= file->GetNumAreas() || reachabilityNum < 0 )
	{
		return AAS_REACH_NONE;
	}
	if( file->HasFlatReach() )
	{
		const uint32 count = file->GetAreaReachCount( areaNum );
		if( ( uint32 )reachabilityNum >= count )
		{
			return AAS_REACH_NONE;
		}
		return file->GetAreaReachBegin( areaNum ) + ( uint32 )reachabilityNum;
	}
	if( areaNum + 1 >= legacyAreaReachOffset.Num() )
	{
		return AAS_REACH_NONE;
	}
	const uint32 begin = legacyAreaReachOffset[areaNum];
	const uint32 count = legacyAreaReachOffset[areaNum + 1] - begin;
	if( ( uint32 )reachabilityNum >= count )
	{
		return AAS_REACH_NONE;
	}
	return begin + ( uint32 )reachabilityNum;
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
		if( -areaCluster >= file->GetNumPortals() )
		{
			return 0;
		}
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

	if( file->HasFlatReach() )
	{
		const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
		const uint64* const dynBits = ( activeBlockedReaches > 0 && disabledReachBits.Num() != 0 ) ? disabledReachBits.Ptr() : NULL;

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

			const uint32 revBegin = file->GetAreaRevReachBegin( curUpdate->areaNum );
			const uint32 revEnd = file->GetAreaRevReachEnd( curUpdate->areaNum );

			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				const aasRevReachHot_t& rev = revHot[rIdx];
				const int effTravelType = ( dynBits != NULL && ( ( dynBits[rev.reachId >> 6] >> ( rev.reachId & 63u ) ) & 1ull ) != 0 ) ? ( rev.travelType | TFL_INVALID ) : rev.travelType;

				// if the reachability uses an undesired travel type
				if( effTravelType & badTravelFlags )
				{
					continue;
				}

				// next area the reversed reachability leads to
				nextAreaNum = rev.fromAreaNum;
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
				t = ClampTravelTime( curUpdate->tmpTravelTime + curUpdate->areaTravelTimes[rIdx - revBegin] + rev.travelTime, saturate );

				if( !areaCache->travelTimes[clusterAreaNum] || t < areaCache->travelTimes[clusterAreaNum] )
				{
					areaCache->travelTimes[clusterAreaNum] = t;
					areaCache->reachabilities[clusterAreaNum] = rev.number; // reversed reachability used to get into this area
					nextUpdate = &areaUpdate[clusterAreaNum];
					nextUpdate->areaNum = nextAreaNum;
					nextUpdate->tmpTravelTime = t;
					nextUpdate->areaTravelTimes = EnsureAreaTravelTimesForReach( nextAreaNum, rev.number );

					// if we are not allowed to fly
					if( badTravelFlags & TFL_FLY )
					{
						// avoid areas near ledges
						if( nextArea->flags & AREA_LEDGE )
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
		return;
	}

	// Legacy path (aas_flatReach 0): unmodified stock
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

		for( i = 0, reach = file->GetArea( curUpdate->areaNum ).legacyRevReach; reach; reach = reach->rev_next, i++ )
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
	if( ( unsigned )clusterNum >= ( unsigned )file->GetNumClusters() ||
			( unsigned )clusterAreaNum >= ( unsigned )file->GetCluster( clusterNum ).numReachableAreas )
	{
		common->FatalError( "idAASLocal::GetAreaRoutingCache: invalid cluster %d / clusterAreaNum %d", clusterNum, clusterAreaNum );
	}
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
		cache->portalRev = portalRev;
		cache->goalClusterRev = GoalClusterRev( areaNum );
		cache->prev = NULL;
		cache->next = portalCacheIndex[areaNum];
		if( portalCacheIndex[areaNum] )
		{
			portalCacheIndex[areaNum]->prev = cache;
		}
		portalCacheIndex[areaNum] = cache;
		UpdatePortalRoutingCache( cache );
		portalCacheRebuilds++;
	}
	else if( AAS_ObstacleFixActive() )
	{
		const uint32 curGoalClusterRev = GoalClusterRev( areaNum );
		if( cache->portalRev != portalRev || cache->goalClusterRev != curGoalClusterRev )
		{
			memset( cache->travelTimes, 0, ( size_t )cache->size * sizeof( cache->travelTimes[0] ) );
			memset( cache->reachabilities, 0, ( size_t )cache->size * sizeof( cache->reachabilities[0] ) );
			cache->cluster = clusterNum;
			cache->startTravelTime = 1;
			cache->portalRev = portalRev;
			cache->goalClusterRev = curGoalClusterRev;
			UpdatePortalRoutingCache( cache );
			portalCacheRebuilds++;
		}
		else
		{
			portalCacheHits++;
		}
	}
	LinkCache( cache );
	return cache;
}

/*
============
idAASLocal::RouteToGoalAreaId
============
*/
bool idAASLocal::RouteToGoalAreaId( int areaNum, const idVec3 origin, int goalAreaNum, int travelFlags, int& travelTime, uint32& reachId ) const
{
	//puncho start - ai-harness: a count only, no scope: WalkPathToGoal calls this many times per request and a
	// timer here would double count Path::Requests; the LRU eviction below is untouched (00-PLAN.md §2.1)
	gameLocal.aiStats.routeQueries++;
	//puncho end

	travelTime = 0;
	reachId = AAS_REACH_NONE;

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
		gameLocal.Printf( "RouteToGoalAreaId: areaNum %d out of range\n", areaNum );
		return false;
	}
	if( goalAreaNum <= 0 || goalAreaNum >= file->GetNumAreas() )
	{
		gameLocal.Printf( "RouteToGoalAreaId: goalAreaNum %d out of range\n", goalAreaNum );
		return false;
	}

	// WP-AD6 Module C2: 32-bit static + dynamic portal-epoch instant unreachable rejection
	if( connBuilt && aas_unreachableReject.GetBool() )
	{
		c2Queries++;
		const bool c2Reject = IsProvablyUnreachable( areaNum, goalAreaNum, travelFlags );
#if !defined( ID_RETAIL )
		if( c2Reject && aas_unreachableRejectVerify.GetBool() )
		{
			struct scopedVerifyFlag_t
			{
				const bool&	flagRef;
				bool		prev;
				scopedVerifyFlag_t( const bool& f ) : flagRef( f ), prev( f ) { const_cast<bool&>( flagRef ) = true; }
				~scopedVerifyFlag_t() { const_cast<bool&>( flagRef ) = prev; }
			} verifyScope( c2Verifying );
			const bool actualFound = RouteToGoalAreaIdImpl( areaNum, origin, goalAreaNum, travelFlags, travelTime, reachId, true );
			if( actualFound )
			{
				c2VerifyFalseNegatives++;
				common->Error( "aas_unreachableRejectVerify: C2 false negative area=%d -> goal=%d flags=0x%x", areaNum, goalAreaNum, travelFlags );
			}
			c2VerifyConfirmed++;
			c2Rejected++;
			travelTime = 0;
			reachId = AAS_REACH_NONE;
			return false;
		}
#endif
		if( c2Reject )
		{
			c2Rejected++;
			return false;
		}
	}

	return RouteToGoalAreaIdImpl( areaNum, origin, goalAreaNum, travelFlags, travelTime, reachId, true );
}

/*
============
idAASLocal::RouteToGoalAreaIdImpl
============
*/
bool idAASLocal::RouteToGoalAreaIdImpl( int areaNum, const idVec3& origin, int goalAreaNum, int travelFlags, int& travelTime, uint32& reachId, bool allowRouter ) const
{
	const bool saturate = aas_saturateTravelTime.GetBool();
	const bool originFree = aas_routeOriginFree.GetBool();	//puncho - Phase 2C AAS router
	int clusterNum, goalClusterNum, portalNum, i, clusterAreaNum;
	unsigned short int t, bestTime;
	const aasPortal_t* portal;
	const aasCluster_t* cluster;
	idRoutingCache* areaCache, *portalCache, *clusterCache;
	uint32 bestReachId, rId, nextrId;

	//puncho start - R2 router: a map with baked router files answers from them. Routing obstacles switch single
	// reachabilities off, which the router does not model: with an obstacle in the list the stock routing answers.
	// (Nothing in the game adds an obstacle today. SetObstacleState marks reachabilities when an obstacle is
	// REMOVED and never unmarks them; if obstacles come into use, this test must count marked reachabilities.)
	if( allowRouter && router != NULL && ( AAS_ObstacleFixActive() || obstacleList.Num() == 0 ) )
	{
		bool routerFound;
		if( router->Route( areaNum, goalAreaNum, travelFlags, routerFound, travelTime, reachId ) )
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

	auto getReachStart = [&]( uint32 rid ) -> const idVec3&
	{
		if( file->HasFlatReach() )
		{
			return file->GetReachCold( rid ).start;
		}
		return legacyReachById[( int )rid]->start;
	};
	auto getReachToArea = [&]( uint32 rid ) -> int
	{
		if( file->HasFlatReach() )
		{
			return file->GetReachHot( rid ).toAreaNum;
		}
		return legacyReachById[( int )rid]->toAreaNum;
	};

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
		reachId = GetAreaReachabilityId( areaNum, portalCache->reachabilities[-clusterNum] );
		// W2: a portal area without that reachability (none at all) has no way to give
		if( reachId == AAS_REACH_NONE )
		{
			return false;
		}
		//puncho end - 2C-1 F4
		travelTime = portalCache->travelTimes[-clusterNum] + AreaTravelTime( areaNum, origin, getReachStart( reachId ) );
		return true;
	}

	bestTime = 0;
	bestReachId = AAS_REACH_NONE;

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
			bestReachId = GetAreaReachabilityId( areaNum, clusterCache->reachabilities[clusterAreaNum] );
			if( bestReachId != AAS_REACH_NONE )
			{
				//puncho - Phase 2C AAS router: the routes through portals below have no walk from the origin in their
				// times; with originFree this answer has none either, and the walk is added once at the end
				bestTime = ClampTravelTime( clusterCache->travelTimes[clusterAreaNum] + ( originFree ? 0 : AreaTravelTime( areaNum, origin, getReachStart( bestReachId ) ) ), saturate );
			}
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

		rId = GetAreaReachabilityId( areaNum, areaCache->reachabilities[clusterAreaNum] );

		if( clusterCache )
		{
			// if the next reachability from the portal leads back into the cluster
			nextrId = GetAreaReachabilityId( portal->areaNum, portalCache->reachabilities[portalNum] );
			//puncho start - 2C-1 F4: W4, the goal portal itself carries selector 0; without a reachability it leads
			// nowhere, and the direct route above stands
			if( nextrId == AAS_REACH_NONE )
			{
				continue;
			}
			//puncho end - 2C-1 F4
			const int nextToArea = getReachToArea( nextrId );
			if( file->GetArea( nextToArea ).cluster < 0 || file->GetArea( nextToArea ).cluster == clusterNum )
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
			bestReachId = rId;
			bestTime = t;
		}
	}

	if( bestReachId == AAS_REACH_NONE )
	{
		return false;
	}

	reachId = bestReachId;
	travelTime = bestTime;
	//puncho start - Phase 2C AAS router: the walk from the origin, added once to the answer chosen
	if( originFree )
	{
		travelTime += AreaTravelTime( areaNum, origin, getReachStart( bestReachId ) );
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
	uint32 reachId = AAS_REACH_NONE;

	if( !file )
	{
		return 0;
	}

	if( !RouteToGoalAreaId( areaNum, origin, goalAreaNum, travelFlags, travelTime, reachId ) )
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

	const bool useFlat = file->HasFlatReach();
	const aasReachHot_t* const reachHot = useFlat ? file->GetReachHotPtr() : NULL;
	const aasReachCold_t* const reachCold = useFlat ? file->GetReachColdPtr() : NULL;
	const uint64* const dynBits = ( useFlat && activeBlockedReaches > 0 && disabledReachBits.Num() != 0 ) ? disabledReachBits.Ptr() : NULL;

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

		if( useFlat )
		{
			const uint32 rBegin = file->GetAreaReachBegin( curUpdate->areaNum );
			const uint32 rEnd = file->GetAreaReachEnd( curUpdate->areaNum );
			for( uint32 rid = rBegin; rid < rEnd; rid++ )
			{
				const aasReachHot_t& hot = reachHot[rid];
				const int effType = ( dynBits != NULL && ( ( dynBits[rid >> 6] >> ( rid & 63u ) ) & 1ull ) != 0 ) ? ( hot.travelType | TFL_INVALID ) : hot.travelType;

				// if the reachability uses an undesired travel type
				if( effType & badTravelFlags )
				{
					continue;
				}

				// next area the reachability leads to
				nextAreaNum = hot.toAreaNum;
				nextArea = &file->GetArea( nextAreaNum );

				// if traveling through the next area requires an undesired travel flag
				if( nextArea->travelFlags & badTravelFlags )
				{
					continue;
				}

				const aasReachCold_t& cold = reachCold[rid];
				t = ClampTravelTime( curUpdate->tmpTravelTime +
									 AreaTravelTime( curUpdate->areaNum, curUpdate->start, cold.start ) +
									 hot.travelTime, saturate );

				// project target origin onto movement vector through the area
				v1 = cold.end - curUpdate->start;
				v1.Normalize();
				v2 = target - curUpdate->start;
				p = curUpdate->start + ( v2 * v1 ) * v1;

				// get the point on the path closest to the target
				for( j = 0; j < 3; j++ )
				{
					if( ( p[j] > curUpdate->start[j] + 0.1f && p[j] > cold.end[j] + 0.1f ) ||
							( p[j] < curUpdate->start[j] - 0.1f && p[j] < cold.end[j] - 0.1f ) )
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
					dist = ( target - cold.end ).Length();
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
						t = ( unsigned short )( ( float )t + ( targetDist - dist ) * 10 );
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
					if( obstacles[k].expAbsBounds.LineIntersection( curUpdate->start, cold.end ) )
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
				nextUpdate->start = cold.end;

				// if we are not allowed to fly
				if( badTravelFlags & TFL_FLY )
				{
					// avoid areas near ledges
					if( nextArea->flags & AREA_LEDGE )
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
					t += AreaTravelTime( nextAreaNum, cold.end, nextArea->center );

					if( !bestTravelTime || t < bestTravelTime )
					{
						// if the area is not visible to the target
						if( callback.TestArea( this, nextAreaNum ) )
						{
							bestTravelTime = t;
							bestAreaNum = nextAreaNum;
						}
					}
				}
			}
			continue;
		}

		for( i = 0, reach = file->GetArea( curUpdate->areaNum ).legacyReach; reach; reach = reach->next, i++ )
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
