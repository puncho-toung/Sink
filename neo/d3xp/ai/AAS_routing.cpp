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


//puncho - R2 widening: the default was 2048. A cache entry is 4 bytes now (a 16-bit time and a 16-bit selector; it was
// 3), and 2731 KB holds the caches 2048 KB held. Measured on the open tile: with 2048 the widened build evicted
// 18,160 times in a pass in which the old build evicted 113 times; with 2731 it evicted 95 times
static idCVar aas_routingCacheKB( "aas_routingCacheKB", "2731", CVAR_GAME | CVAR_INTEGER, "the least routing cache budget in KB per AAS size class ( aas_routingCacheAuto raises it )", 1, 1048576 );
idCVar aas_saturateTravelTime( "aas_saturateTravelTime", "1", CVAR_GAME | CVAR_BOOL, "saturate routing travel times instead of wrapping" );
//puncho start - Phase 2C AAS router: the cache budget and the walk from the origin ( plans/single-map/2C/AAS-router )
static idCVar aas_routingCacheAuto( "aas_routingCacheAuto", "1", CVAR_GAME | CVAR_BOOL, "1 = the routing cache budget is at least S once for each travel flag set that has routed through a portal since the map load ( at least 1, at most 4 ) plus S / 4, up to aas_routingCacheAutoMaxKB; S = the area caches the portals of all clusters can need ( over the clusters, portals x the cluster's area cache ); 0 = aas_routingCacheKB alone, as before" );
static idCVar aas_routingCacheAutoMaxKB( "aas_routingCacheAutoMaxKB", "262144", CVAR_GAME | CVAR_INTEGER, "the most the automatic routing cache budget takes, in KB per AAS size class", 1, 4194304 );
static idCVar aas_routeOriginFree( "aas_routeOriginFree", "1", CVAR_GAME | CVAR_BOOL, "routing from an area inside a cluster: 1 = its same-cluster answer is compared with the routes through portals without the walk from the origin, which is then added once to the answer chosen; 0 = the walk is added to the same-cluster answer only, as stock ( a monster can turn back and forth )" );
//puncho end - Phase 2C AAS router
static idCVar aas_routerLazyStock( "aas_routerLazyStock", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD3: defer areaTravelTimes[] allocation and per-area fill until first stock routing-cache build (0 = eager fill at load)" );
idCVar aas_obstacleFix( "aas_obstacleFix", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD4: enable fixed obstacle polarity/slots, per-owner area sets, scoped dual-stamped cache invalidation, and Consult-10 router overlay (latched per map load)" );
idCVar aas_unreachableReject( "aas_unreachableReject", "1", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6: 32-bit static + dynamic portal-epoch connectivity pre-check for RouteToGoalAreaId (0 = stock)" );
idCVar aas_unreachableRejectVerify( "aas_unreachableRejectVerify", "0", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6: shadow-verify aas_unreachableReject rejections against stock/router and error on any false negative (disabled in ID_RETAIL)" );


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
	portalGraphRev = AAS_NextGlobalPortalGraphRev();
	routerRev = 1u;
	globalEpoch = 1u;
	areaStateRev = AAS_NextGlobalAreaStateRev();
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
	portalGraphRev = AAS_NextGlobalPortalGraphRev();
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
