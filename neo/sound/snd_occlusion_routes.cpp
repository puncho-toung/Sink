/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

#if defined( USE_SOUND_MIXER )

#include "snd_local.h"
#include "snd_acoustics.h"
#include "snd_occlusion.h"
#include "snd_occlusion_local.h"
#include "snd_wallmath.h"
#include "snd_roomroute.h"
#include "snd_roomflood.h"		//puncho - PB3: the room flood over the doorways

//puncho start - WP-R3a12 R3a2 (R-R3-11 to R-R3-17): the edge cache, the zone tables, the label snapshot, the per-zone
// call, the range collector and the route dump. Every line stays below the last profile event (DR-322); the mixer build
// only, the one that compiles snd_roomroute.cpp. Nothing here runs on a map with no bake; nothing consumes the values yet
// R-R3-13: representation checks only. The snapshot is filled member by member, never through a cast of the pool
static_assert( SND_ROUTE_MAX_LABELS == SND_OCC_MAX_LABELS, "the snapshot holds the whole pool" );
static_assert( SND_ROUTE_MAX_HOPS == SND_OCC_MAX_HOPS, "the core's chain limit is the flood's" );
static_assert( sizeof( sndRouteLabel_t ) == sizeof( sndOccLabel_t ), "a route label is a flood label's size" );
static_assert( offsetof( sndRouteLabel_t, point ) == offsetof( sndOccLabel_t, point ), "point" );
static_assert( offsetof( sndRouteLabel_t, dirOut ) == offsetof( sndOccLabel_t, dirOut ), "dirOut" );
static_assert( offsetof( sndRouteLabel_t, lastPoint ) == offsetof( sndOccLabel_t, lastPoint ), "lastPoint" );
static_assert( offsetof( sndRouteLabel_t, dist ) == offsetof( sndOccLabel_t, dist ), "dist" );
static_assert( offsetof( sndRouteLabel_t, loss ) == offsetof( sndOccLabel_t, loss ), "loss" );
static_assert( offsetof( sndRouteLabel_t, area ) == offsetof( sndOccLabel_t, area ), "area" );
static_assert( offsetof( sndRouteLabel_t, exitEdge ) == offsetof( sndOccLabel_t, exitEdge ), "exitEdge" );
static_assert( offsetof( sndRouteLabel_t, parent ) == offsetof( sndOccLabel_t, parent ), "parent" );
static_assert( offsetof( sndRouteLabel_t, hops ) == offsetof( sndOccLabel_t, hops ), "hops" );
static_assert( offsetof( sndRouteLabel_t, pad ) == offsetof( sndOccLabel_t, pad ), "pad" );

static const float	SND_ROUTE_UNITS_TO_M = 0.0254f;		// the edge cache's areas are in m^2
//puncho - PB3r1 (AXPB3P-3): the area flood's ranges PrepareRoomFlood extends it to, doubling, for a label in a lagging P's area
static const float	SND_ROOMFLOOD_SEED_STEP = 256.0f;
static const float	SND_ROOMFLOOD_SEED_RANGE = 4096.0f;

//puncho - NPB: (cost) a room's last resolution through the room flood under s_acousticPlace, one a room in the room block
struct sndRoomRouteMemo_t
{
	uint32			gen;			// roomFloodGen when made; 0 none
	int				hasHeld;
	int				result;
	float			listener[3];
	float			heldDir[3];		// 0 without hasHeld
	float			aperture;
	float			range;
	sndRouteOut_t	out;
};

//puncho - PB2br1 (AXPB2BM-2): from BeginFrame's dirty reset (a wrap of the stamp included): no memo, scratch or room flood
// key of an older flood is kept; O( groups ) stores
void idSoundOcclusion::ClearRouteMemo()
{
	for( int g = 0; routeMemo != NULL && g < 2 * numRouteZones; g++ )	//puncho - PB3r1 (AXPB3P-4): two a group
	{
		routeMemo[g].group = -1;
	}
	if( routeCandGroup != NULL )
	{
		*routeCandGroup = -1;
	}
	roomFloodStamp = 0;
	roomFloodP = -1;		//puncho - PB3r1 (AXPB3M-1): no room routes by the old flood (RoomFloodRoutes tests the stamp too)
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;	//puncho - NPB: nor any room route memo
}

/*
========================
idSoundOcclusion::InitRoutes

R-R3-11, R-R3-12, C-R3-3, C-R3-4: from Init at the begin hook, one TAG_AUDIO block, zeroed: the snapshot, the edge cache,
the candidates, each area's zone, zone to areas, the range collector. A failure is fatal like the flood's. One line
gives the block's size (A-R3-9); with developer, each area's zone and each edge (A-R3-8).
========================
*/
void idSoundOcclusion::InitRoutes( const idSoundAcoustics& acousticsIn )
{
	assert( routeBlock == NULL );
	numRouteEdges = acousticsIn.NumEdges();
	//puncho - PB2a (D4, trap 7): the route tables by group, as today; the sources' registered rooms, wet reach and shadow
	// energy by room (the records), never fewer than the groups
	numRouteZones = Max( acousticsIn.NumGroups(), 0 );
	numRouteRooms = Max( acousticsIn.NumZones(), numRouteZones );
	const size_t snapshotBytes = SND_ROUTE_MAX_LABELS * sizeof( sndRouteLabel_t );
	const size_t edgeBytes = ( size_t )numRouteEdges * sizeof( sndRouteEdge_t );
	const size_t candidateBytes = SND_ROUTE_MAX_LABELS * sizeof( int );
	const size_t areaBytes = ( size_t )numAreas * sizeof( int );
	const size_t firstBytes = ( size_t )( numRouteZones + 1 ) * sizeof( int );
	const size_t rangeBytes = ( size_t )numRouteZones * sizeof( float );
	//puncho - R3b2 (R-R3-35, C-R3-15): the neighbour walk's queue (8,192 B), its seen bytes (A) and the registered flags (Z)
	const size_t queueBytes = 2 * SND_ROOMNBR_MAX_AREAS * sizeof( int );
	//puncho - R3b2 round 2 (AXR3b2S-1): the sources' wet reach, a second range set after the dry one (4 B a zone)
	//puncho - R3b2 round 3 (AXR3b2S2-1): then the shadow pass's energy and serial (8 B a zone)
	//puncho - PB2a: the wet reach, the shadow pass's energy and serial, the room's group (4 B each) and the registered flag
	// (1 B) a room; the dry ranges stay a group's
	const size_t roomRangeBytes = ( size_t )numRouteRooms * sizeof( float );
	const size_t shadowBytes = ( size_t )numRouteRooms * ( sizeof( float ) + sizeof( unsigned int ) );
	const size_t groupBytes = ( size_t )numRouteRooms * sizeof( int );
	//puncho - PB2b (AXPB2AP-1): the route memo only where a zone split, so every other map's block is as before
	//puncho - PB2br1 (AXPB2BP-1): one a group, D4 numbering a group's extra rooms after every main room; then the int naming
	// the group whose candidates the scratch holds
	//puncho - PB3r1 (AXPB3P-4): two a group, the listed rooms' (a held direction) and the shadow pass's (none), so one does
	// not evict the other on every update
	const size_t memoBytes = ( numRouteRooms > numRouteZones ) ? 2 * ( size_t )numRouteZones * sizeof( sndRouteMemo_t ) + sizeof( int ) : 0;
	static_assert( sizeof( sndRouteMemo_t ) % sizeof( int ) == 0, "PB2b: the parts after the memo stay 4-byte aligned" );
	const size_t blockBytes = snapshotBytes + edgeBytes + candidateBytes + areaBytes + firstBytes + areaBytes + rangeBytes + roomRangeBytes +
							  shadowBytes + groupBytes + memoBytes + queueBytes + ( size_t )numAreas + ( size_t )numRouteRooms;
	routeBlock = ( byte* )Mem_Alloc16( blockBytes, TAG_AUDIO );
	if( routeBlock == NULL )
	{
		common->FatalError( "sound routes: %s: no memory for the route tables (%d bytes)", acousticsIn.GetMapName(), ( int )blockBytes );
	}
	memset( routeBlock, 0, blockBytes );
	routeBlockBytes = ( int )blockBytes;
	// the snapshot first, on the block's 16 bytes; every later part is 4-byte aligned
	byte* part = routeBlock;
	snapshot = ( sndRouteLabel_t* )part;
	part += snapshotBytes;
	routeEdges = ( sndRouteEdge_t* )part;
	part += edgeBytes;
	routeCandidates = ( int* )part;
	part += candidateBytes;
	zoneOfArea = ( int* )part;
	part += areaBytes;
	zoneFirst = ( int* )part;
	part += firstBytes;
	zoneAreas = ( int* )part;
	part += areaBytes;
	zoneRanges = ( float* )part;
	part += rangeBytes;
	zoneWetRanges = ( float* )part;
	part += roomRangeBytes;		//puncho - PB2a: a room's, as the two shadow arrays, the groups and the flags below
	roomShadow.energy = ( float* )part;
	part += roomRangeBytes;
	roomShadow.serial = ( unsigned int* )part;
	part += ( size_t )numRouteRooms * sizeof( unsigned int );
	roomShadow.numZones = numRouteRooms;
	SndRoomShadow_Clear( roomShadow );
	roomGroup = ( int* )part;
	part += groupBytes;
	//puncho - PB2b (AXPB2AP-1): no resolution kept (the block is zeroed: group 0 would read as one)
	routeMemo = ( memoBytes > 0 ) ? ( sndRouteMemo_t* )part : NULL;
	routeCandGroup = ( memoBytes > 0 ) ? ( int* )( part + 2 * ( size_t )numRouteZones * sizeof( sndRouteMemo_t ) ) : NULL;	//puncho - PB2br1 (AXPB2BP-1); PB3r1: two a group
	ClearRouteMemo();
	part += memoBytes;
	neighbourQueue = ( int* )part;
	part += queueBytes;
	neighbourSeen = ( byte* )part;
	part += numAreas;
	zoneRegistered = ( byte* )part;
	assert( part + numRouteRooms == routeBlock + blockBytes );
	//puncho - R3b2 (R-R3-40's lossNonnegative): a door record's losses replace the shut cvars; one negative (or NaN) one
	// and no source's wet search may be pruned on this map
	doorLossNonnegative = true;
	for( int d = 0; d < acousticsIn.NumDoors(); d++ )
	{
		const sndBakeDoor_t& door = acousticsIn.GetDoors()[d];
		doorLossNonnegative = doorLossNonnegative && door.lossDb[0] >= 0.0f && door.lossDb[1] >= 0.0f && door.lossDb[2] >= 0.0f;
	}

	// R-R3-11: a winding's first SND_ROUTE_MAX_POINTS points (the rest cut and counted), its whole area in float as
	// idWinding::GetArea gives it times 0.0254^2, the plane's normal (into the area that lists the edge)
	const sndPortalEdge_t* edges = acousticsIn.GetEdges();
	routeEdgesCut = 0;
	for( int e = 0; e < numRouteEdges; e++ )
	{
		const sndPortalEdge_t& q = edges[e];
		const idWinding& w = *q.w;
		sndRouteEdge_t& r = routeEdges[e];
		r.otherArea = q.otherArea;
		r.numPoints = Min( w.GetNumPoints(), SND_ROUTE_MAX_POINTS );
		routeEdgesCut += ( w.GetNumPoints() > SND_ROUTE_MAX_POINTS ) ? 1 : 0;
		r.areaM2 = w.GetArea() * SND_ROUTE_UNITS_TO_M * SND_ROUTE_UNITS_TO_M;
		r.normal[0] = q.plane.Normal().x;
		r.normal[1] = q.plane.Normal().y;
		r.normal[2] = q.plane.Normal().z;
		for( int p = 0; p < r.numPoints; p++ )
		{
			r.points[p][0] = w[p].x;
			r.points[p][1] = w[p].y;
			r.points[p][2] = w[p].z;
		}
	}

	// R-R3-12: each area's zone, -1 out of the bake's zones; then zone to areas: a count a zone, the offsets, one fill in
	// area order that leaves each offset at its zone's end, and the offsets moved back one zone
	const sndBakeArea_t* areas = acousticsIn.GetAreas();
	for( int a = 0; a < numAreas; a++ )
	{
		const int zone = areas[a].zone;
		zoneOfArea[a] = ( zone >= 0 && zone < numRouteZones ) ? zone : -1;
		if( zoneOfArea[a] != -1 )
		{
			zoneFirst[zone + 1]++;
		}
	}
	for( int z = 0; z < numRouteZones; z++ )
	{
		zoneFirst[z + 1] += zoneFirst[z];
	}
	for( int a = 0; a < numAreas; a++ )
	{
		if( zoneOfArea[a] != -1 )
		{
			zoneAreas[ zoneFirst[ zoneOfArea[a] ]++ ] = a;
		}
	}
	for( int z = numRouteZones; z > 0; z-- )
	{
		zoneFirst[z] = zoneFirst[z - 1];
	}
	zoneFirst[0] = 0;
	//puncho - PB2a: each room's group: BAK_ROOMS.zone (SndBakeStep1 proved room g < groups in group g, every group under
	// the count); a file with no room sections has one record a group, room g is group g; -1 out of the groups
	const sndBakeRoom_t* bakeRooms = ( acousticsIn.NumRooms() == numRouteRooms ) ? acousticsIn.GetRooms() : NULL;
	for( int r = 0; r < numRouteRooms; r++ )
	{
		const int group = ( bakeRooms != NULL ) ? bakeRooms[r].zone : r;
		roomGroup[r] = ( group >= 0 && group < numRouteZones ) ? group : -1;
	}

	common->Printf( "sound routes: %s: %d edges (%d windings cut to %d points), %d areas, %d zones, %d bytes\n", acousticsIn.GetMapName(),
					numRouteEdges, routeEdgesCut, SND_ROUTE_MAX_POINTS, numAreas, numRouteZones, routeBlockBytes );
	if( numRouteRooms != numRouteZones )
	{
		//puncho - PB2a: a line of its own, only on a map whose zones split, so the line above keeps its form
		common->Printf( "sound routes: %s: %d rooms over the %d zones; the extra rooms route by their zone\n", acousticsIn.GetMapName(), numRouteRooms, numRouteZones );
	}
	for( int a = 0; a < numAreas; a++ )
	{
		common->DPrintf( "sound routes: area %d zone %d\n", a, zoneOfArea[a] );
	}
	for( int e = 0; e < numRouteEdges; e++ )
	{
		common->DPrintf( "sound routes: edge %d otherArea %d points %d areaM2 %.9g\n", e, routeEdges[e].otherArea, routeEdges[e].numPoints,
						 routeEdges[e].areaM2 );
	}
	InitRoomFlood( acousticsIn );	//puncho - PB3: only with openings
}

/*
========================
idSoundOcclusion::InitRoomFlood

//puncho - PB3 (D8): from InitRoutes, only on a bake with openings and its room sections whole (one room a record): one
TAG_AUDIO block, zeroed, freed by the destructor: the graph's and the flood's heads, the flood's labels, the openings'
edges, each edge's plane, reverse, door and loss, each room's edges, the core's zone table (each room its own), each
room's areas, the core's candidates, then the bytes (each room's settled count, the walk's seen flags, the reach;
//puncho - PB4r1 (AXPB4M-2): the labels' popped flags dropped, never read). A failure is fatal like the route block's.
One line gives the openings and the bytes
========================
*/
void idSoundOcclusion::InitRoomFlood( const idSoundAcoustics& acousticsIn )
{
	assert( roomBlock == NULL );
	const int numOpenings = acousticsIn.NumOpenings();
	const int numProbes = acousticsIn.NumProbes();
	//puncho - NPB: (NP-DESIGN r2 B3) a bake with A's cross-zone openings keeps edges for them too (counted, not read: SetPlace reads
	// them while s_acousticPlace is on); a block for them alone stays dark at 0 (RoomFloodOn: no opening in the graph)
	const int numAll = acousticsIn.HasOpeningsAll() ? acousticsIn.NumOpeningsAll() : 0;
	if( ( numOpenings <= 0 || acousticsIn.GetOpenings() == NULL ) && numAll <= 0 )
	{
		return;
	}
	if( acousticsIn.NumRooms() != numRouteRooms || acousticsIn.NumProbeRooms() != numProbes || numRouteRooms <= 0 )
	{
		return;
	}
	const int numBase = ( acousticsIn.GetOpenings() != NULL ) ? Max( numOpenings, 0 ) : 0;
	const int numEdges = 2 * ( numBase + numAll );
	const int numRooms = numRouteRooms;
	const sndBakeArea_t* areas = acousticsIn.GetAreas();
	const int32* probeRooms = acousticsIn.GetProbeRooms();
	const sndBakeProbe_t* probes = acousticsIn.GetProbes();
	// each room's areas: the areas ascending, each one's own probes (its BAK_AREAS range, of its own area), a room listed
	// once an area. Counted here, filled below
	idTempArray<int> lastArea( ( unsigned int )numRooms );
	idTempArray<int> perRoom( ( unsigned int )numRooms );
	for( int r = 0; r < numRooms; r++ )
	{
		lastArea[r] = -1;
		perRoom[r] = 0;
	}
	//puncho - PB4r1 (AXPB4P-3): and an area with none of its own probes is its group's main room's (room z = group z), as
	// SndRoomOfPoint gives a point there: P is then that room with the listener in one of its areas (the seed is the listener)
	int numPairs = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		bool own = false;
		for( int p = areas[a].firstProbe, end = p + areas[a].probeCount; p < end; p++ )
		{
			const int r = probeRooms[p];
			if( probes[p].area == a && r >= 0 && r < numRooms && lastArea[r] != a )
			{
				lastArea[r] = a;
				perRoom[r]++;
				numPairs++;
			}
			own = own || ( probes[p].area == a && r >= 0 && r < numRooms );
		}
		const int mainRoom = areas[a].zone;
		if( !own && mainRoom >= 0 && mainRoom < numRooms && lastArea[mainRoom] != a )
		{
			lastArea[mainRoom] = a;
			perRoom[mainRoom]++;
			numPairs++;
		}
	}

	const size_t graphBytes = ( sizeof( sndRoomFloodGraph_t ) + 15 ) & ~( size_t )15;
	const size_t stateBytes = ( sizeof( sndRoomFloodState_t ) + 15 ) & ~( size_t )15;
	const size_t parmsBytes = ( sizeof( sndRoomFloodParms_t ) + 15 ) & ~( size_t )15;	//puncho - PB3r1 (AXPB3P-2)
	//puncho - NPB: the room routes' memo, one a room (zeroed: none), only on a bake with A's cross-zone openings (the switch's)
	const size_t memoBytes = acousticsIn.HasOpeningsAll() ? ( ( ( size_t )numRooms * sizeof( sndRoomRouteMemo_t ) + 15 ) & ~( size_t )15 ) : 0;
	const size_t labelBytes = SND_ROOMFLOOD_MAX_LABELS * sizeof( sndRouteLabel_t );
	const size_t edgeBytes = ( size_t )numEdges * ( sizeof( sndRouteEdge_t ) + 4 * sizeof( float ) + 2 * sizeof( int ) );	// edge, plane, loss, reverse, door
	const size_t roomBytes = ( size_t )numRooms * 3 * sizeof( int ) + ( size_t )( numRooms + 1 ) * sizeof( int ) + ( size_t )numPairs * sizeof( int ) +
							 4 * sizeof( int );	// edges, zone table, area offsets, areas, candidates
	const size_t settledBytes = ( ( size_t )numRooms * SND_ROOMFLOOD_SETTLED * sizeof( short ) + 3 ) & ~( size_t )3;
	const size_t flagBytes = 3 * ( size_t )numRooms;	//puncho - PB3r1 (AXPB3C-2): + the reach; PB4r1 (AXPB4M-2): no popped flags
	//puncho - NPB r1: each door's portal edge and the shut doors' list (ints, after the candidates)
	const int numDoors = Max( acousticsIn.NumDoors(), 0 );
	const size_t farBytes = 2 * ( size_t )numDoors * sizeof( int );
	const size_t blockBytes = graphBytes + stateBytes + parmsBytes + memoBytes + labelBytes + edgeBytes + roomBytes + farBytes + settledBytes + flagBytes;
	roomBlock = ( byte* )Mem_Alloc16( blockBytes, TAG_AUDIO );
	if( roomBlock == NULL )
	{
		common->FatalError( "sound routes: %s: no memory for the room flood (%d bytes)", acousticsIn.GetMapName(), ( int )blockBytes );
	}
	memset( roomBlock, 0, blockBytes );
	roomBlockBytes = ( int )blockBytes;
	byte* part = roomBlock;
	roomGraph = ( sndRoomFloodGraph_t* )part;
	part += graphBytes;
	roomFlood = ( sndRoomFloodState_t* )part;
	part += stateBytes;
	roomFloodParms = ( sndRoomFloodParms_t* )part;		//puncho - PB3r1 (AXPB3P-2)
	part += parmsBytes;
	roomRouteMemo = ( memoBytes > 0 ) ? ( sndRoomRouteMemo_t* )part : NULL;	//puncho - NPB
	part += memoBytes;
	roomFlood->labels = ( sndRouteLabel_t* )part;
	part += labelBytes;
	roomGraph->edges = ( sndRouteEdge_t* )part;
	part += ( size_t )numEdges * sizeof( sndRouteEdge_t );
	roomGraph->planeDist = ( float* )part;
	part += ( size_t )numEdges * sizeof( float );
	roomEdgeLoss = ( float* )part;
	part += ( size_t )numEdges * 3 * sizeof( float );
	roomGraph->reverse = ( int* )part;
	part += ( size_t )numEdges * sizeof( int );
	roomGraph->door = ( int* )part;
	part += ( size_t )numEdges * sizeof( int );
	roomGraph->roomEdges = ( int* )part;
	part += ( size_t )numRooms * 2 * sizeof( int );
	roomSelf = ( int* )part;
	part += ( size_t )numRooms * sizeof( int );
	roomAreaFirst = ( int* )part;
	part += ( size_t )( numRooms + 1 ) * sizeof( int );
	roomAreas = ( int* )part;
	part += ( size_t )numPairs * sizeof( int );
	roomCandidates = ( int* )part;
	part += 4 * sizeof( int );
	doorEdge = ( int* )part;		//puncho - NPB r1
	part += ( size_t )numDoors * sizeof( int );
	shutDoors = ( int* )part;
	part += ( size_t )numDoors * sizeof( int );
	roomFlood->settled = ( short* )part;
	part += settledBytes;
	roomFlood->numSettled = ( unsigned char* )part;
	part += numRooms;
	roomSeen = ( unsigned char* )part;
	part += numRooms;
	roomReach = ( unsigned char* )part;		//puncho - PB3r1 (AXPB3C-2)
	part += numRooms;
	assert( part == roomBlock + blockBytes );

	// the areas' offsets, then the fill in the count's order
	roomAreaFirst[0] = 0;
	for( int r = 0; r < numRooms; r++ )
	{
		roomAreaFirst[r + 1] = roomAreaFirst[r] + perRoom[r];
		lastArea[r] = -1;
		perRoom[r] = roomAreaFirst[r];
	}
	for( int a = 0; a < numAreas; a++ )
	{
		bool own = false;
		for( int p = areas[a].firstProbe, end = p + areas[a].probeCount; p < end; p++ )
		{
			const int r = probeRooms[p];
			if( probes[p].area == a && r >= 0 && r < numRooms && lastArea[r] != a )
			{
				lastArea[r] = a;
				roomAreas[perRoom[r]++] = a;
			}
			own = own || ( probes[p].area == a && r >= 0 && r < numRooms );
		}
		const int mainRoom = areas[a].zone;		//puncho - PB4r1 (AXPB4P-3): as counted
		if( !own && mainRoom >= 0 && mainRoom < numRooms && lastArea[mainRoom] != a )
		{
			lastArea[mainRoom] = a;
			roomAreas[perRoom[mainRoom]++] = a;
		}
	}
	for( int r = 0; r < numRooms; r++ )
	{
		roomSelf[r] = r;
	}
	//puncho - NPB: the graph of BAK_ROOM_OPENINGS alone, as before; SetPlace makes it again with A's openings while the switch is on
	SndRoomFlood_BuildGraph( acousticsIn.GetOpenings(), numBase, numRooms, *roomGraph );
	numRoomOpeningsBase = numBase;
	numRoomOpenings = numBase;
	placeMode = false;
	//puncho start - NPB r1: each door's first portal edge (the winding of its whole frame); no shut door listed
	numDoorEdges = numDoors;
	for( int d = 0; d < numDoors; d++ )
	{
		doorEdge[d] = -1;
	}
	const sndPortalEdge_t* portalEdges = acousticsIn.GetEdges();
	for( int e = 0; e < acousticsIn.NumEdges(); e++ )
	{
		const int d = portalEdges[e].door;
		if( d >= 0 && d < numDoors && doorEdge[d] < 0 && portalEdges[e].w != NULL )
		{
			doorEdge[d] = e;
		}
	}
	//puncho start - NPC: (C3) a shadowed record (a double door's second, on a portal whose first record is used) takes that portal's edge
	// too: its opening is the same doorway (UsedDoor). RefreshShutDoors still lists used records alone, one winding a portal
	for( int d = 0; d < numDoors; d++ )
	{
		if( doorEdge[d] >= 0 || acousticsIn.GetDoorUse( d ) != SND_DOOR_SHADOWED )
		{
			continue;
		}
		const int portal = acousticsIn.GetDoors()[d].portal;
		for( int e = 0; e < acousticsIn.NumEdges() && doorEdge[d] < 0; e++ )
		{
			const int u = portalEdges[e].door;
			if( portalEdges[e].portal == portal && portalEdges[e].w != NULL && u >= 0 && u < numDoors && acousticsIn.GetDoorUse( u ) == SND_DOOR_USED )
			{
				doorEdge[d] = e;
			}
		}
	}
	//puncho end
	numShutDoors = 0;
	//puncho end
	roomFlood->maxLabels = SND_ROOMFLOOD_LABELS_OFF;
	roomFlood->startRoom = -1;
	roomFloodP = -1;
	roomFloodStamp = 0;
	roomReachedP = -1;		//puncho - PB3r1 (AXPB3C-2)
	if( numBase > 0 )
	{
		common->Printf( "sound routes: %s: %d openings between rooms (%d room edges), the room flood %d bytes\n", acousticsIn.GetMapName(), numOpenings,
						2 * numBase, roomBlockBytes );
	}
	if( numAll > 0 )
	{
		common->Printf( "sound routes: %s: and %d openings across zones and doors for s_acousticPlace (%d room edges in all, %d bytes)\n",
						acousticsIn.GetMapName(), numAll, numEdges, roomBlockBytes );
	}
}

//puncho start - NPB: (NP-DESIGN r2 B1 to B4)
/*
========================
idSoundOcclusion::SetPlace

The reverb's latch of s_acousticPlace, each update before anything reads the room flood. On a change the graph is made
again: BAK_ROOM_OPENINGS then, while on, A's cross-zone openings (their only read, one an opening); every flood, reach and
key is forgotten, so the next preparation floods afresh. The pool's cap is the flood's own: 1,024 off (187's), 2,048 on
========================
*/
void idSoundOcclusion::SetPlace( const bool on )
{
	const bool want = on && roomBlock != NULL && acoustics != NULL && acoustics->HasOpeningsAll();
	if( want == placeMode )
	{
		return;
	}
	placeMode = want;
	if( roomBlock == NULL )
	{
		return;
	}
	const int numAll = want ? acoustics->NumOpeningsAll() : 0;
	const sndBakeOpening_t* more = ( numAll > 0 ) ? acoustics->GetOpeningAll( 0 ) : NULL;
	SndRoomFlood_BuildGraph( acoustics->GetOpenings(), numRoomOpeningsBase, numRouteRooms, *roomGraph, more, numAll );
	numRoomOpenings = numRoomOpeningsBase + ( ( more != NULL ) ? numAll : 0 );
	roomFlood->maxLabels = want ? SND_ROOMFLOOD_MAX_LABELS : SND_ROOMFLOOD_LABELS_OFF;
	roomFlood->numLabels = 0;
	roomFlood->numHeap = 0;
	roomFlood->capHit = false;
	roomFlood->startRoom = -1;
	roomFloodP = -1;
	roomFloodStamp = 0;
	roomReachedP = -1;
	memset( roomReach, 0, ( size_t )numRouteRooms );
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;
	//puncho start - NPB r1: (items 1, 13; stage C's C3) a door's opening takes its portal's own plane and winding, the door's whole
	// frame, its area the bake's: a double door's two records have one opening each since A-r1, from its crossings or from its plugs,
	// and the two planes need not agree (portal 34's: x -1572 and a diagonal through -1677.5 -77.5), so past one and short of the
	// other his room flickered between the two rooms through the doorway. Oriented as the edge (its normal into the room listing it)
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	for( int e = 0; want && e < roomGraph->numEdges; e++ )
	{
		const int d = roomGraph->door[e];
		if( d < 0 || d >= numDoorEdges || doorEdge[d] < 0 || UsedDoor( d ) < 0 )	//puncho - NPC: (C3) a shadowed twin's opening too
		{
			continue;
		}
		const sndPortalEdge_t& pe = portalEdges[doorEdge[d]];
		const idWinding& w = *pe.w;
		const int numPoints = Min( w.GetNumPoints(), SND_ROUTE_MAX_POINTS );
		if( numPoints < 3 )
		{
			continue;
		}
		sndRouteEdge_t& q = roomGraph->edges[e];
		const idVec3 n = pe.plane.Normal();
		const bool flip = ( n.x * q.normal[0] + n.y * q.normal[1] + n.z * q.normal[2] ) < 0.0f;
		for( int k = 0; k < 3; k++ )
		{
			q.normal[k] = flip ? -n[k] : n[k];
		}
		for( int p = 0; p < SND_ROUTE_MAX_POINTS; p++ )
		{
			const int from = flip ? numPoints - 1 - p : p;
			for( int k = 0; k < 3; k++ )
			{
				q.points[p][k] = ( p < numPoints ) ? w[from][k] : 0.0f;
			}
		}
		q.numPoints = numPoints;
		roomGraph->planeDist[e] = -( q.points[0][0] * q.normal[0] + q.points[0][1] * q.normal[1] + q.points[0][2] * q.normal[2] );
	}
	//puncho end
}

// the nearest point of edge e's winding to p and its squared distance (SndRoomFlood_Nearest)
static ID_INLINE float SndPlace_Nearest( const sndRoomFloodGraph_t& g, const int e, const float p[3], float out[3] )
{
	SndRoomFlood_Nearest( g.edges[e], g.planeDist[e], p, out );
	const float d[3] = { p[0] - out[0], p[1] - out[1], p[2] - out[2] };
	return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
}

/*
========================
idSoundOcclusion::PlaceCorrect

B1 step 2. An edge in label's list has its normal into label, so a point with normal . p + d below 0 lies on the other room's
side of that opening's plane. Of the openings it lies beyond, within 320 units of the winding for the listener (160 for a
sound), the nearest names the room; with none, label. The listener's caller then needs PlaceEdgeClear
========================
*/
//puncho - NPB r1: (AXNPB-N-5) every such opening, nearest first (a tie the one listed last, as the single best was), at most max;
// the listener's leave out a shut door's (AXNPB-C-2). The caller names the room across the first it takes, and corrects again from
// that room (item 13: PlaceCorrectChain, the listener's PlaceListener)
int idSoundOcclusion::PlaceCorrect( const int label, const float pos[3], const bool listener, int* edges, const int max ) const
{
	if( !RoomFloodOn() || label < 0 || label >= numRouteRooms || max <= 0 )
	{
		return 0;
	}
	const float reach = listener ? 320.0f : 160.0f;
	float keptSqr[4];
	const int keep = Min( max, 4 );
	int count = 0;
	for( int e = roomGraph->roomEdges[2 * label], end = e + roomGraph->roomEdges[2 * label + 1]; e < end; e++ )
	{
		const sndRouteEdge_t& q = roomGraph->edges[e];
		if( q.otherArea < 0 || q.otherArea >= numRouteRooms || q.otherArea == label || ( listener && RoomEdgeShut( e ) ) )
		{
			continue;
		}
		const float side = q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e];
		if( !( side < 0.0f ) )
		{
			continue;
		}
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( !( distSqr <= reach * reach ) )
		{
			continue;
		}
		// before every kept one at least as far (the single best's <=)
		int at = count;
		while( at > 0 && distSqr <= keptSqr[at - 1] )
		{
			at--;
		}
		if( at >= keep )
		{
			continue;
		}
		for( int k = Min( count, keep - 1 ); k > at; k-- )
		{
			edges[k] = edges[k - 1];
			keptSqr[k] = keptSqr[k - 1];
		}
		edges[at] = e;
		keptSqr[at] = distSqr;
		count = Min( count + 1, keep );
	}
	return count;
}

/*
========================
idSoundOcclusion::PlaceCorrectChain

//puncho - NPB r1: (item 13, NPA-r1's departure 3) a sound's correction, chained: the room past the planes it lies beyond, whatever
the bake kept of two openings at one doorway. Where the far side of a doorway is two rooms, the small one the doorway is cut into
and the large one past it, the bake keeps one of the two openings: past the kept one's plane a point is named its room, and from
that room the plane of the opening between the two names the right one. A step a room, at most 3, never back to a room already named
========================
*/
int idSoundOcclusion::PlaceCorrectChain( const int label, const float pos[3] ) const
{
	int room = label;
	int named[4] = { label, -1, -1, -1 };
	for( int step = 0; step < 3; step++ )
	{
		int edge = -1;
		if( PlaceCorrect( room, pos, false, &edge, 1 ) <= 0 )
		{
			break;
		}
		const int across = EdgeFarRoom( edge );
		bool seen = ( across < 0 );
		for( int k = 0; k <= step && !seen; k++ )
		{
			seen = ( named[k] == across );
		}
		if( seen )
		{
			break;
		}
		room = across;
		named[step + 1] = room;
	}
	return room;
}

/*
========================
idSoundOcclusion::PlaceEdgeClear

One trace (SndStatics_Translation: model 0 and the placed statics) from pos to the winding's point nearest it, moved 2 units
toward the winding's mean point so a jamb's own face does not end it
========================
*/
bool idSoundOcclusion::PlaceEdgeClear( const int edge, const idVec3& pos ) const
{
	if( !RoomFloodOn() || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return false;
	}
	const sndRouteEdge_t& q = roomGraph->edges[edge];
	float nearest[3];
	SndPlace_Nearest( *roomGraph, edge, pos.ToFloatPtr(), nearest );
	idVec3 mean( 0.0f, 0.0f, 0.0f );
	for( int i = 0; i < q.numPoints; i++ )
	{
		mean += idVec3( q.points[i][0], q.points[i][1], q.points[i][2] );
	}
	mean /= ( float )Max( q.numPoints, 1 );
	idVec3 to( nearest[0], nearest[1], nearest[2] );
	idVec3 in = mean - to;
	const float length = in.Normalize();
	to += in * Min( length, 2.0f );
	trace_t trace;
	SndStatics_Translation( trace, pos, to, acoustics );
	return trace.fraction >= 1.0f && !ShutDoorCrossed( pos, to, NULL );	//puncho - NPB r1: (AXNPB-C-2) nor a shut door across it
}

/*
========================
idSoundOcclusion::PlaceHoldPast

//puncho - NPB r1: (AXNPB-O-1) B2's hysteresis on one opening alone: of the openings between from and to within 320 units of pos
(an edge in from's list leading to to, its normal into from), the one whose winding is nearest pos, the one he crossed. Every
opening between the two was read before, so where two rooms share two doorways he stayed in the room he left until 8 units past the
plane of the doorway he did not take, up to 8 m in. (Item 13) crossEdge, the opening his P was crossed into from by a chain of
corrections (listed in the room it was crossed from, which is to): its plane holds too (its normal into to: past into to is its side)
========================
*/
float idSoundOcclusion::PlaceHoldPast( const int from, const int to, const float pos[3], int& edge, const int chainEdge, const int crossEdge ) const
{
	edge = -1;
	if( !RoomFloodOn() || from < 0 || from >= numRouteRooms || to < 0 || to >= numRouteRooms )
	{
		return 0.0f;
	}
	float bestSqr = 320.0f * 320.0f;
	float past = 0.0f;
	for( int e = roomGraph->roomEdges[2 * from], end = e + roomGraph->roomEdges[2 * from + 1]; e < end; e++ )
	{
		if( roomGraph->edges[e].otherArea != to )
		{
			continue;
		}
		const sndRouteEdge_t& q = roomGraph->edges[e];
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( distSqr <= bestSqr )
		{
			bestSqr = distSqr;
			edge = e;
			past = -( q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e] );
		}
	}
	// the extra openings (a chain's first, listed in from; a crossing's, listed in to): past into to is minus the side for one listed in
	// from, the side for one listed in to (the normal points into the room listing it)
	const int extras[2] = { chainEdge, crossEdge };
	for( int k = 0; k < 2; k++ )
	{
		const int e = extras[k];
		const int listedIn = EdgeNearRoom( e );
		if( e < 0 || e >= roomGraph->numEdges || ( listedIn != from && listedIn != to ) )
		{
			continue;
		}
		const sndRouteEdge_t& q = roomGraph->edges[e];
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( distSqr <= bestSqr )
		{
			bestSqr = distSqr;
			edge = e;
			const float side = q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e];
			past = ( listedIn == from ) ? -side : side;
		}
	}
	return past;
}

//puncho - NPB r1: (item 13) the room listing a graph edge (the reverse edge's far room) and the room it leads to
int idSoundOcclusion::EdgeNearRoom( const int edge ) const
{
	return ( roomGraph != NULL && edge >= 0 && edge < roomGraph->numEdges ) ? roomGraph->edges[roomGraph->reverse[edge]].otherArea : -1;
}

int idSoundOcclusion::EdgeFarRoom( const int edge ) const
{
	return ( roomGraph != NULL && edge >= 0 && edge < roomGraph->numEdges ) ? roomGraph->edges[edge].otherArea : -1;
}

/*
========================
idSoundOcclusion::RefreshShutDoors

//puncho - NPB r1: (AXNPB-C-2; stage C's C3) the shut doors as the place traces and the dry's rays read them: each used BAK_DOORS
record whose portal is shut (SND_OCC_SHUT_BITS, PrepareRoomFlood's door rule), by the first portal edge naming it. The states are
this update's (ListenerPass reads them before the reverb's update); none while the place switch is off
========================
*/
void idSoundOcclusion::RefreshShutDoors()
{
	numShutDoors = 0;
	if( !RoomFloodOn() || !placeMode || acoustics == NULL || doorEdge == NULL )
	{
		return;
	}
	const uint8* states = acoustics->GetPortalStates();
	const int numDoors = Min( numDoorEdges, acoustics->NumDoors() );
	for( int d = 0; d < numDoors; d++ )
	{
		if( doorEdge[d] >= 0 && acoustics->GetDoorUse( d ) == SND_DOOR_USED && ( states[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0 )
		{
			shutDoors[numShutDoors++] = doorEdge[d];
		}
	}
	// B8: hash ALL shut doors (FNV-1a), never truncating at 64 entries.
	uint32 h = 2166136261u;
	for( int i = 0; i < numShutDoors; i++ )
	{
		h = ( h ^ ( uint32 )shutDoors[i] ) * 16777619u;
	}
	if( numShutDoors != numShutDoorsLast || h != shutDoorsHash )
	{
		// Record up to SND_SHUT_DIFF_MAX toggled door edges so RefreshWalls can selectively invalidate intersecting memo entries.
		if( numShutDoorsPrev < 0 || numShutDoorsPrev > 64 || numShutDoors > 64 )
		{
			shutChangedOverflow = true;
		}
		else if( !shutChangedOverflow )
		{
			const auto RecordChanged = [&]( const int edge )
			{
				for( int k = 0; k < numShutChanged; k++ )
				{
					if( shutChangedEdges[k] == edge ) { return; }
				}
				if( numShutChanged < SND_SHUT_DIFF_MAX )
				{
					shutChangedEdges[numShutChanged++] = edge;
				}
				else
				{
					shutChangedOverflow = true;
				}
			};
			for( int i = 0; i < numShutDoors && !shutChangedOverflow; i++ )
			{
				bool found = false;
				for( int j = 0; j < numShutDoorsPrev; j++ )
				{
					if( shutDoorsPrev[j] == shutDoors[i] ) { found = true; break; }
				}
				if( !found ) { RecordChanged( shutDoors[i] ); }
			}
			for( int j = 0; j < numShutDoorsPrev && !shutChangedOverflow; j++ )
			{
				bool found = false;
				for( int i = 0; i < numShutDoors; i++ )
				{
					if( shutDoors[i] == shutDoorsPrev[j] ) { found = true; break; }
				}
				if( !found ) { RecordChanged( shutDoorsPrev[j] ); }
			}
		}
		if( numShutDoors <= 64 )
		{
			for( int i = 0; i < numShutDoors; i++ )
			{
				shutDoorsPrev[i] = shutDoors[i];
			}
		}
		numShutDoorsPrev = numShutDoors;
		shutSerial++;
		numShutDoorsLast = numShutDoors;
		shutDoorsHash = h;
	}
}

/*
========================
idSoundOcclusion::ShutDoorCrossed

//puncho - NPB r1: (AXNPB-C-2; C3) a and b on two sides of a shut door's plane, the crossing inside its winding (the frame's whole
aperture, no cut corners). When skipNearEnds is true (portal-anchored checks), crossings within 0.5 u of either end are ignored;
when false (WallRay / ShutDoorBlocked), crossings right up to the listener or source still block (fixes B2 2-unit leak).
========================
*/
bool idSoundOcclusion::ShutDoorCrossed( const idVec3& a, const idVec3& b, float lossDb[3], const int* gather, const int numGather,
										const bool skipNearEnds ) const
{
	if( numShutDoors <= 0 )
	{
		return false;
	}
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	idBounds segment;
	segment.Clear();
	segment.AddPoint( a );
	segment.AddPoint( b );
	bool crossed = false;
	const int count = ( gather != NULL ) ? numGather : numShutDoors;	//puncho - NPC: (C3) a leg's gathered doors, else all
	const float endSkipSqr = skipNearEnds ? 0.25f : 0.0f;
	for( int i = 0; i < count; i++ )
	{
		const sndPortalEdge_t& q = portalEdges[shutDoors[( gather != NULL ) ? gather[i] : i]];
		if( !q.bounds.Expand( 1.0f ).IntersectsBounds( segment ) )
		{
			continue;
		}
		const float da = q.plane.Distance( a );
		const float db = q.plane.Distance( b );
		if( !( ( da > 0.0f && db < 0.0f ) || ( da < 0.0f && db > 0.0f ) ) )
		{
			continue;
		}
		const idVec3 x = a + ( da / ( da - db ) ) * ( b - a );
		if( ( skipNearEnds && ( ( x - a ).LengthSqr() < endSkipSqr || ( x - b ).LengthSqr() < endSkipSqr ) ) ||
				!q.w->PointInside( q.plane.Normal(), x, 0.0f ) )
		{
			continue;
		}
		crossed = true;
		if( lossDb == NULL )
		{
			return true;
		}
		const sndBakeDoor_t& door = acoustics->GetDoors()[q.door];
		for( int k = 0; k < 3; k++ )
		{
			lossDb[k] += door.lossDb[k];
		}
	}
	return crossed;
}

bool idSoundOcclusion::ShutDoorBlocked( const void* context, const idVec3& a, const idVec3& b )
{
	return static_cast< const idSoundOcclusion* >( context )->ShutDoorCrossed( a, b, NULL, NULL, 0, false );
}

// a graph edge whose opening is a used door's, its portal shut (PrepareRoomFlood's rule)
bool idSoundOcclusion::RoomEdgeShut( const int edge ) const
{
	if( roomGraph == NULL || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return false;
	}
	const int d = UsedDoor( roomGraph->door[edge] );	//puncho - NPC: (C3) a shadowed twin's opening as its portal's door
	return d >= 0 && ( acoustics->GetPortalStates()[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0;
}

/*
========================
idSoundOcclusion::UsedDoor

//puncho - NPC: (C3) the used record on a door record's portal (snd_occlusion.h)
========================
*/
int idSoundOcclusion::UsedDoor( const int door ) const
{
	if( acoustics == NULL || door < 0 || door >= acoustics->NumDoors() )
	{
		return -1;
	}
	const sndDoorUse_t use = acoustics->GetDoorUse( door );
	if( use == SND_DOOR_USED )
	{
		return door;
	}
	if( use != SND_DOOR_SHADOWED || !placeMode || doorEdge == NULL || door >= numDoorEdges || doorEdge[door] < 0 )
	{
		return -1;
	}
	const int u = acoustics->GetEdges()[doorEdge[door]].door;
	return ( u >= 0 && u < acoustics->NumDoors() && acoustics->GetDoorUse( u ) == SND_DOOR_USED ) ? u : -1;
}

/*
========================
idSoundOcclusion::RoomPlaceWeights

B4: e_r = max over P's openings o into r of 1 - dist( L, winding_o ) / width, in 0..1; the first max edges of P read
========================
*/
int idSoundOcclusion::RoomPlaceWeights( const int P, const float L[3], const float width, const float hold, int* rooms, float* weights,
										 const int max, const int crossEdge ) const
{
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || !( width > 0.0f ) )
	{
		return 0;
	}
	//puncho - NPB: every opening of P measured (the cavern's room has 23), at most max rooms kept: those with e above 0 lie within
	// W of him, a few at most
	int count = 0;
	const int first = roomGraph->roomEdges[2 * P];
	const int end = first + roomGraph->roomEdges[2 * P + 1];
	//puncho - NPB r1: P's own openings, then (item 13) the opening his P was crossed into by (listed in the room it was crossed from:
	// that room weighs by it); a shut door's opening weighs nothing (AXNPB-C-2)
	const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
	for( int k = first; k < end + ( crossed ? 1 : 0 ) && count < max; k++ )
	{
		const bool own = ( k < end );
		const int e = own ? k : crossEdge;
		const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
		if( r < 0 || r >= numRouteRooms || r == P || RoomEdgeShut( e ) )
		{
			continue;
		}
		float nearest[3];
		const float dist = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearest ) );
		const float weight = 1.0f - Max( dist - hold, 0.0f ) / width;	//puncho - NPB: 1 inside the hysteresis' band
		if( !( weight > 0.0f ) )
		{
			continue;
		}
		int at = 0;
		while( at < count && rooms[at] != r )
		{
			at++;
		}
		if( at == count )
		{
			rooms[count] = r;
			weights[count++] = Min( weight, 1.0f );
		}
		else
		{
			weights[at] = Max( weights[at], Min( weight, 1.0f ) );
		}
	}
	return count;
}

/*
========================
idSoundOcclusion::RoomEdgeDoorLoss

//puncho - NPE: (NP-DESIGN r2 section 7) opening's current door loss read straight from GetPortalStates()
(already refreshed by ListenerPass before reverb.Update) so xC is exact on the frame a door opens or shuts.
========================
*/
float idSoundOcclusion::RoomEdgeDoorLoss( const int edge, float lossDb3[3] ) const
{
	if( lossDb3 != NULL )
	{
		lossDb3[0] = lossDb3[1] = lossDb3[2] = 0.0f;
	}
	if( roomGraph == NULL || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return 0.0f;
	}
	const int d = UsedDoor( roomGraph->door[edge] );
	if( d < 0 )
	{
		return 0.0f;
	}
	const sndBakeDoor_t& door = acoustics->GetDoors()[d];
	if( ( acoustics->GetPortalStates()[door.portal] & SND_OCC_SHUT_BITS ) == 0 )
	{
		return 0.0f;
	}
	const float maxLossRead = s_occlusionMaxLossDb.GetFloat();
	const float maxLoss = ( SndWall_Finite( maxLossRead ) && maxLossRead >= 0.0f ) ? maxLossRead : 60.0f;
	const float d0 = Min( Max( door.lossDb[0], 0.0f ), maxLoss );
	if( lossDb3 != NULL )
	{
		lossDb3[0] = d0;
		lossDb3[1] = Min( Max( door.lossDb[1], 0.0f ), maxLoss );
		lossDb3[2] = Min( Max( door.lossDb[2], 0.0f ), maxLoss );
	}
	return d0;
}

/*
========================
idSoundOcclusion::RoomSpillOpening

//puncho - NPE: finds the nearest open opening (and nearest shut opening) of P within width + hold of L.
Matches RoomPlaceWeights's exact domain so nearOpenRoom never drops while e_z > 0; applies spatial hysteresis
of `hold` units (8 u) to holdRoom so hovering on the bisector of two nearby doorways never ping-pongs.
========================
*/
void idSoundOcclusion::RoomSpillOpening( const int P, const float L[3], const float width, const float hold, const int crossEdge,
		const int holdRoom, const bool holdFromBand, int& nearOpenRoom, int& nearOpenEdge, int& nearShutRoom, int& nearShutEdge ) const
{
	nearOpenRoom = nearOpenEdge = nearShutRoom = nearShutEdge = -1;
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || !( width > 0.0f ) )
	{
		return;
	}
	float bestOpenDist = idMath::INFINITUM;
	float bestShutDist = idMath::INFINITUM;
	float holdOpenDist = idMath::INFINITUM;
	int holdOpenEdge = -1;
	bool holdOpenInBand = false;
	float holdShutDist = idMath::INFINITUM;
	int holdShutEdge = -1;
	bool holdShutInBand = false;
	const int first = roomGraph->roomEdges[2 * P];
	const int end = first + roomGraph->roomEdges[2 * P + 1];
	const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
	for( int k = first; k < end + ( crossed ? 1 : 0 ); k++ )
	{
		const bool own = ( k < end );
		const int e = own ? k : crossEdge;
		const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
		if( r < 0 || r >= numRouteRooms || r == P )
		{
			continue;
		}
		float nearest[3];
		const float dist = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearest ) );
		const bool inBand = ( 1.0f - Max( dist - hold, 0.0f ) / width ) > 0.0f;
		const bool inHoldMargin = ( r == holdRoom && holdFromBand && ( 1.0f - Max( dist - 2.0f * hold, 0.0f ) / width ) > 0.0f );
		if( !inBand && !inHoldMargin )
		{
			continue;
		}
		if( RoomEdgeShut( e ) )
		{
			if( r == holdRoom && ( ( inBand && !holdShutInBand ) || ( inBand == holdShutInBand && dist < holdShutDist ) ) )
			{
				holdShutDist = dist;
				holdShutEdge = e;
				holdShutInBand = inBand;
			}
			if( inBand && ( dist < bestShutDist || ( dist == bestShutDist && ( nearShutRoom < 0 || r < nearShutRoom ) ) ) )
			{
				bestShutDist = dist;
				nearShutRoom = r;
				nearShutEdge = e;
			}
		}
		else
		{
			if( r == holdRoom && ( ( inBand && !holdOpenInBand ) || ( inBand == holdOpenInBand && dist < holdOpenDist ) ) )
			{
				holdOpenDist = dist;
				holdOpenEdge = e;
				holdOpenInBand = inBand;
			}
			if( inBand && ( dist < bestOpenDist || ( dist == bestOpenDist && ( nearOpenRoom < 0 || r < nearOpenRoom ) ) ) )
			{
				bestOpenDist = dist;
				nearOpenRoom = r;
				nearOpenEdge = e;
			}
		}
	}
	// An out-of-band margin hold only prevents branch 1 <-> 2 ping-pong when no other opening is genuinely in-band (e > 0).
	if( holdOpenEdge >= 0 && ( nearOpenRoom < 0 || ( holdOpenInBand && bestOpenDist >= holdOpenDist - hold ) ) )
	{
		nearOpenRoom = holdRoom;
		nearOpenEdge = holdOpenEdge;
	}
	if( holdShutEdge >= 0 && ( nearShutRoom < 0 || ( holdShutInBand && bestShutDist >= holdShutDist - hold ) ) )
	{
		nearShutRoom = holdRoom;
		nearShutEdge = holdShutEdge;
	}
}

/*
========================
idSoundOcclusion::RoomDirectEdge

//puncho - NPE: resolves geometry and door loss for a direct edge between P and targetRoom (either preferredEdge
when valid, or the strongest opening P -> targetRoom maximizing (area / (area + 2*pi*d^2)) * 10^(-doorLoss/10)).
========================
*/
int idSoundOcclusion::RoomDirectEdge( const int P, const int targetRoom, const float L[3], const int crossEdge, const int preferredEdge,
									  float& outAreaM2, float outNearest[3], float& outRadius, float& outDistM, float outDoorLoss3[3] ) const
{
	outAreaM2 = 0.0f;
	outNearest[0] = outNearest[1] = outNearest[2] = 0.0f;
	outRadius = 0.0f;
	outDistM = 0.0f;
	outDoorLoss3[0] = outDoorLoss3[1] = outDoorLoss3[2] = 0.0f;
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || targetRoom < 0 || targetRoom >= numRouteRooms || targetRoom == P )
	{
		return -1;
	}
	int chosen = -1;
	if( preferredEdge >= 0 && preferredEdge < roomGraph->numEdges )
	{
		const int nearR = EdgeNearRoom( preferredEdge );
		const int farR = EdgeFarRoom( preferredEdge );
		if( ( nearR == P && farR == targetRoom ) || ( nearR == targetRoom && farR == P ) ||
				( preferredEdge == crossEdge && nearR == targetRoom ) )
		{
			chosen = preferredEdge;
		}
	}
	if( chosen < 0 )
	{
		float bestScore = -1.0f;
		const int first = roomGraph->roomEdges[2 * P];
		const int end = first + roomGraph->roomEdges[2 * P + 1];
		const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
		for( int k = first; k < end + ( crossed ? 1 : 0 ); k++ )
		{
			const bool own = ( k < end );
			const int e = own ? k : crossEdge;
			const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
			if( r != targetRoom )
			{
				continue;
			}
			const sndRouteEdge_t& q = roomGraph->edges[e];
			float nearPt[3];
			const float distM = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearPt ) ) * DOOM_TO_METERS;
			const float doorDb = RoomEdgeDoorLoss( e );
			const float area = Max( q.areaM2, 0.0f );
			const float denom = area + 6.2831853f * distM * distM;
			const float score = ( denom > 0.0f ? area / denom : 0.0f ) * ( doorDb > 0.0f ? powf( 10.0f, -0.1f * doorDb ) : 1.0f );
			if( chosen < 0 || score > bestScore )
			{
				bestScore = score;
				chosen = e;
			}
		}
	}
	if( chosen < 0 )
	{
		return -1;
	}
	const sndRouteEdge_t& q = roomGraph->edges[chosen];
	outAreaM2 = q.areaM2;
	outDistM = sqrtf( SndPlace_Nearest( *roomGraph, chosen, L, outNearest ) ) * DOOM_TO_METERS;
	float maxR2 = 0.0f;
	for( int i = 0; i < q.numPoints; i++ )
	{
		const float dx = q.points[i][0] - outNearest[0];
		const float dy = q.points[i][1] - outNearest[1];
		const float dz = q.points[i][2] - outNearest[2];
		maxR2 = Max( maxR2, dx * dx + dy * dy + dz * dz );
	}
	outRadius = sqrtf( maxR2 );
	RoomEdgeDoorLoss( chosen, outDoorLoss3 );
	return chosen;
}
//puncho end

/*
========================
idSoundOcclusion::GetRouteEdges
========================
*/
const sndRouteEdge_t* idSoundOcclusion::GetRouteEdges( int& count ) const
{
	count = numRouteEdges;
	return routeEdges;
}

/*
========================
idSoundOcclusion::NumRouteZones
========================
*/
int idSoundOcclusion::NumRouteZones() const
{
	return numRouteZones;
}

//puncho start - PB2a
int idSoundOcclusion::NumRouteRooms() const
{
	return numRouteRooms;
}

int idSoundOcclusion::RoomGroup( const int room ) const
{
	return ( room >= 0 && room < numRouteRooms ) ? roomGroup[room] : -1;
}
//puncho end

/*
========================
idSoundOcclusion::ZoneOfArea
========================
*/
int idSoundOcclusion::ZoneOfArea( const int area ) const
{
	return ( area >= 0 && area < numAreas ) ? zoneOfArea[area] : -1;
}

/*
========================
idSoundOcclusion::ZoneAreas
========================
*/
const int* idSoundOcclusion::ZoneAreas( const int zone, int& count ) const
{
	if( zone < 0 || zone >= numRouteZones )
	{
		count = 0;
		return NULL;
	}
	count = zoneFirst[zone + 1] - zoneFirst[zone];
	return zoneAreas + zoneFirst[zone];
}

/*
========================
idSoundOcclusion::ZoneRange

R-R3-15: this update's range, the largest any emitter of the zone was resolved to since BeginFrame cleared it.
========================
*/
float idSoundOcclusion::ZoneRange( const int zone ) const
{
	return ( acoustics->IsArmed() && zone >= 0 && zone < numRouteZones ) ? zoneRanges[zone] : 0.0f;
}

/*
========================
idSoundOcclusion::ClearZoneRanges

R-R3-15, from BeginFrame: one memset of 4 bytes a zone each gated frame, a clean flood's too (C-R3-2's update cost).
========================
*/
void idSoundOcclusion::ClearZoneRanges()
{
	memset( zoneRanges, 0, ( size_t )numRouteZones * sizeof( float ) );
	memset( zoneRegistered, 0, ( size_t )numRouteRooms );	//puncho - R3b2 (R-R3-35): Z bytes, with the ranges; PB2a: a room's
	memset( zoneWetRanges, 0, ( size_t )numRouteRooms * sizeof( float ) );	//puncho - R3b2 round 2 (AXR3b2S-1); PB2a: a room's
}

/*
========================
idSoundOcclusion::RaiseZoneRange

R-R3-15, from ResolveEmitter: one lookup and one compare an emitter resolved. A range not finite (IsNAN takes
infinities too, AXR3-9) or not larger is no raise; an area in no zone (or -1) raises nothing.
========================
*/
void idSoundOcclusion::RaiseZoneRange( const int area, const float range )
{
	const int zone = ZoneOfArea( area );
	if( zone != -1 && !IsNAN( range ) && range > zoneRanges[zone] )
	{
		zoneRanges[zone] = range;
	}
}

/*
========================
idSoundOcclusion::PrepareRoutes

R-R3-13, R-R3-14, C-R3-2: the flood extended to rangeUnits, then every label it holds copied into the snapshot member by
member (idVec3 to floats) and stamped with the flood's generation and its requested range. A later ExtendTo only appends
labels past the snapshot and settles only labels at or past that range, so a resolution at most that range reads the
flood as it was copied.
========================
*/
void idSoundOcclusion::PrepareRoutes( const float rangeUnits )
{
	ExtendTo( rangeUnits );
	for( int i = 0; i < numLabels; i++ )
	{
		const sndOccLabel_t& from = labels[i];
		sndRouteLabel_t& to = snapshot[i];
		to.point[0] = from.point.x;
		to.point[1] = from.point.y;
		to.point[2] = from.point.z;
		to.dirOut[0] = from.dirOut.x;
		to.dirOut[1] = from.dirOut.y;
		to.dirOut[2] = from.dirOut.z;
		to.lastPoint[0] = from.lastPoint.x;
		to.lastPoint[1] = from.lastPoint.y;
		to.lastPoint[2] = from.lastPoint.z;
		to.dist = from.dist;
		to.loss[0] = from.loss[0];
		to.loss[1] = from.loss[1];
		to.loss[2] = from.loss[2];
		to.area = from.area;
		to.exitEdge = from.exitEdge;
		to.parent = from.parent;
		to.hops = from.hops;
		to.pad = from.pad;
	}
	snapshotLabels = numLabels;
	snapshotStamp = stamp;
	snapshotRange = requested;
}

/*
========================
idSoundOcclusion::CollectZone

R-R3-14, AXP-6: the zone's candidates, its areas ascending and each area's settled labels least dist first, as
indices into the snapshot: at most 3 an area and SND_ROUTE_MAX_LABELS in all. A label made after the preparation is not
in the snapshot and is left out; one made before it but settled after lies at or past the prepared range, which the
core's range test refuses.
========================
*/
int idSoundOcclusion::CollectZone( const int zone, int* out ) const
{
	int count = 0;
	for( int i = zoneFirst[zone], end = zoneFirst[zone + 1]; i < end; i++ )
	{
		const sndOccLabel_t* areaLabels[3];
		const int settled = GetAreaLabels( zoneAreas[i], areaLabels );
		for( int k = 0; k < settled && count < SND_ROUTE_MAX_LABELS; k++ )
		{
			const int index = ( int )( areaLabels[k] - labels );
			if( index < snapshotLabels )
			{
				out[count++] = index;
			}
		}
	}
	return count;
}

/*
========================
idSoundOcclusion::ResolveZoneRoute

R-R3-14. Every way out runs the core, which writes every output first: with no candidate it gives valid 0 with the
target at the listener.
========================
*/
bool idSoundOcclusion::ResolveZoneRoute( const int zone, const float rangeUnits, const float listener[3], const float aperture,
		const float heldDir[3], const bool hasHeld, sndRouteOut_t& out, sndRouteTrace_t* trace ) const
{
	//puncho start - PB3 (D8): a room of P's group other than P: its settled labels of the room flood as the candidates, that
	// flood's labels, the openings' edges and each room its own zone, to the same core. Never the group's area labels: they
	// route the group, which holds the listener
	if( RoomFloodRoutes( zone ) )
	{
		//puncho start - NPB: (cost) under s_acousticPlace the room's last resolution on this flood with these inputs (bit for bit)
		// answers again: the core reads only labels below the range, which no later extension of one flood changes
		const float memoHeld[3] = { hasHeld && heldDir != NULL ? heldDir[0] : 0.0f, hasHeld && heldDir != NULL ? heldDir[1] : 0.0f,
									hasHeld && heldDir != NULL ? heldDir[2] : 0.0f };
		//puncho - NPB r1: (AXNPB-C-5) a trace asked (the preparation's evidence, every build but retail) no longer turns it off: a hit
		// fills the trace with the input as made (its candidates and range: the same flood and range give the same) and the result kept
		sndRoomRouteMemo_t* const memo = ( placeMode && roomRouteMemo != NULL && acoustics->IsArmed() ) ? &roomRouteMemo[zone] : NULL;
		const bool memoHit = ( memo != NULL && memo->gen == roomFloodGen && memo->hasHeld == ( hasHeld ? 1 : 0 ) && memo->aperture == aperture &&
							   memo->range == rangeUnits && memcmp( memo->listener, listener, sizeof( memo->listener ) ) == 0 &&
							   memcmp( memo->heldDir, memoHeld, sizeof( memoHeld ) ) == 0 );
		roomMemoAsks += ( memo != NULL ) ? 1u : 0u;		//puncho - NPB r1: the print's counts
		roomMemoHits += memoHit ? 1u : 0u;
		if( memoHit && trace == NULL )
		{
			out = memo->out;
			return out.valid != 0;
		}
		//puncho end
		//puncho - PB3r1 (AXPB3P-2): the flood popped as far as this range first (resumed, never redone): every label below
		// it is then what one whole flood would have settled, and the core passes only those (dist < range)
		//puncho - NPB r1: a memo hit made this extension already (the same flood and range): it returns at once
		SndRoomFlood_Extend( *roomGraph, *roomFloodParms, *roomFlood, rangeUnits, false );
		//puncho - PB4r1 (AXPB4P-1): a flood that filled its label pool settles no more rooms, so a room it has not settled is not
		// reached (RoomFloodReached: its sources fold into P, as the pool full says), whatever SndRoomFlood_Reach's topology
		// kept. Final for this flood: its settled counts only grow and a full pool takes no label
		if( roomFlood->capHit )
		{
			for( int r = 0; r < numRouteRooms; r++ )
			{
				roomReach[r] = ( roomFlood->numSettled[r] != 0 ) ? roomReach[r] : ( unsigned char )0;
			}
		}
		sndRouteIn_t in;
		const int settled = acoustics->IsArmed() ? roomFlood->numSettled[zone] : 0;
		for( int i = 0; i < settled; i++ )
		{
			roomCandidates[i] = roomFlood->settled[zone * SND_ROOMFLOOD_SETTLED + i];
		}
		in.labels = roomFlood->labels;
		in.numLabels = roomFlood->numLabels;
		in.edges = roomGraph->edges;
		in.numEdges = roomGraph->numEdges;
		in.zoneOfArea = roomSelf;
		in.numAreas = numRouteRooms;
		in.candidates = roomCandidates;
		in.numCandidates = settled;
		in.zone = zone;
		in.range = rangeUnits;
		in.aperture = aperture;
		in.hasHeld = hasHeld;
		for( int k = 0; k < 3; k++ )
		{
			in.listener[k] = listener[k];
			in.heldDir[k] = ( heldDir != NULL ) ? heldDir[k] : 0.0f;
		}
		//puncho - NPB r1: (AXNPB-C-5) the kept output for a hit (only with a trace asked reaches here)
		const int roomResult = memoHit ? memo->result : SndRoute_Resolve( in, out );
		if( memoHit )
		{
			out = memo->out;
		}
		//puncho - NPB: (cost) kept for the next ask on this flood
		if( memo != NULL && !memoHit )
		{
			memo->gen = roomFloodGen;
			memo->hasHeld = hasHeld ? 1 : 0;
			memo->result = roomResult;
			memcpy( memo->listener, listener, sizeof( memo->listener ) );
			memcpy( memo->heldDir, memoHeld, sizeof( memoHeld ) );
			memo->aperture = aperture;
			memo->range = rangeUnits;
			memo->out = out;
		}
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
		if( trace != NULL )
		{
			trace->in = in;
			trace->result = roomResult;
		}
#else
		( void )roomResult;
#endif
		return out.valid != 0;
	}
	//puncho end
	//puncho - PB2a (D4): zone is a room; the route is its group's, the group's areas and labels, as today's zone's. A main
	// room (room g < the groups) is its own group, so every route resolved today resolves the same
	const int group = RoomGroup( zone );
	const bool ready = acoustics->IsArmed() && group >= 0 && group < numRouteZones && snapshotStamp != 0 && snapshotStamp == stamp &&
					   rangeUnits <= snapshotRange;
	sndRouteIn_t in;
	in.labels = snapshot;
	in.numLabels = snapshotLabels;
	in.edges = routeEdges;
	in.numEdges = numRouteEdges;
	in.zoneOfArea = zoneOfArea;
	in.numAreas = numAreas;
	in.candidates = routeCandidates;
	in.numCandidates = 0;
	in.zone = ( group >= 0 ) ? group : zone;	// a room with no group keeps today's input: no candidate, valid 0
	in.range = rangeUnits;
	in.aperture = aperture;
	in.hasHeld = hasHeld;
	for( int k = 0; k < 3; k++ )
	{
		in.listener[k] = listener[k];
		in.heldDir[k] = ( heldDir != NULL ) ? heldDir[k] : 0.0f;
	}
	//puncho start - PB2b (AXPB2AP-1): on a map whose zones split, the last resolution's candidates for the same group and
	// flood (routeCandidates still holds them), and its output for the same inputs bit for bit; else as before, kept
	//puncho - PB2br1 (AXPB2BP-1): one memo a group, so a group's rooms reuse it whatever comes between them (D4 numbers the
	// main rooms 0..G-1, the extra rooms after). The scratch holds the candidates of *routeCandGroup's memo; an output reused
	// with no trace asked needs none
	//puncho - PB3r1 (AXPB3P-4): the group's entry for a held direction (the listed rooms) or for none (the shadow pass)
	sndRouteMemo_t* const memo = ( ready && routeMemo != NULL ) ? &routeMemo[2 * group + ( in.hasHeld ? 0 : 1 )] : NULL;
	const bool sameFlood = ( memo != NULL && memo->group == group && memo->stamp == stamp && memo->labels == snapshotLabels &&
							 memcmp( &memo->requested, &requested, sizeof( requested ) ) == 0 );
	int result;
	sndRouteMemoKey_t key;
	memset( &key, 0, sizeof( key ) );
	key.aperture = in.aperture;
	key.hasHeld = in.hasHeld ? 1 : 0;
	for( int k = 0; k < 3; k++ )
	{
		key.listener[k] = in.listener[k];
		key.heldDir[k] = in.hasHeld ? in.heldDir[k] : 0.0f;
	}
	//puncho - PB4 (AXPB2BP-1): the range inside the kept interval in place of the same range
	const bool sameOut = sameFlood && memo->hasOut != 0 && memcmp( &memo->key, &key, sizeof( key ) ) == 0 && memo->rangeLow < in.range &&
						 in.range <= memo->rangeHigh;
	if( !ready )
	{
		in.numCandidates = 0;
	}
	else if( sameFlood && ( *routeCandGroup == group || ( sameOut && trace == NULL ) ) )
	{
		in.numCandidates = memo->numCandidates;
	}
	else
	{
		in.numCandidates = CollectZone( group, routeCandidates );
		if( routeCandGroup != NULL )
		{
			*routeCandGroup = group;
		}
	}
	if( sameOut )
	{
		out = memo->out;
		result = memo->result;
	}
	else
	{
		result = SndRoute_Resolve( in, out );
		if( memo != NULL )
		{
			memo->group = group;
			memo->stamp = stamp;
			memo->requested = requested;
			memo->labels = snapshotLabels;
			memo->numCandidates = in.numCandidates;
			memo->hasOut = 1;
			memo->key = key;
			memo->result = result;
			memo->out = out;
			//puncho start - PB4 (AXPB2BP-1): the interval of ranges that pass these candidates as this one did: above the
			// largest dist below it, up to the least at or above it. A dist that is not a number passes no range; a range
			// that is not a number (none passes) keeps an empty interval
			float low = -idMath::INFINITUM;		// past them a range only misses (a bound kept tighter is safe)
			float high = idMath::INFINITUM;
			for( int i = 0; i < in.numCandidates; i++ )
			{
				const int index = in.candidates[i];
				if( index < 0 || index >= in.numLabels )
				{
					continue;
				}
				const float dist = in.labels[index].dist;
				if( dist < in.range )
				{
					low = Max( low, dist );
				}
				else if( dist >= in.range )
				{
					high = Min( high, dist );
				}
			}
			const bool rangeIsNumber = ( in.range == in.range );
			memo->rangeLow = rangeIsNumber ? low : 0.0f;
			memo->rangeHigh = rangeIsNumber ? high : 0.0f;
			//puncho end
		}
	}
	//puncho end
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
	// AXR3-9: the trace is the route dump's, which retail does not compile
	if( trace != NULL )
	{
		trace->in = in;
		trace->result = result;
	}
#else
	( void )trace;
	( void )result;
#endif
	return out.valid != 0;
}

//puncho start - CR45 (CR4, CR5; R6, R7, DR-793)
/*
========================
idSoundOcclusion::RouteExit

The exit a room's route leaves by and where it enters P, read from the flood that resolved it (the room flood where
RoomFloodRoutes( zone ), else the snapshot), so only right after its ResolveZoneRoute, while those labels are the ones it
read. The exit: the strongest group's label, its point (the doorway point nearest the listener's path, W's leg), its
edge's area and the edge itself (the winding n is measured to, R7). The entry (R6): its parents walked, at most
SND_ROUTE_MAX_HOPS, to the first label whose exit edge enters P's group (the room flood: P itself, its root), that label's
dist; a chain that never enters it (P lagging the listener's area) ends at its root. False with no valid exit
========================
*/
bool idSoundOcclusion::RouteExit( const int zone, const sndRouteOut_t& route, const int P, sndRouteExit_t& out ) const
{
	memset( &out, 0, sizeof( out ) );
	out.edge = -1;
	if( route.valid == 0 || P < 0 || P >= numRouteRooms )
	{
		return false;
	}
	const bool viaRooms = RoomFloodRoutes( zone );
	const sndRouteLabel_t* labels = viaRooms ? roomFlood->labels : snapshot;
	const int numLabels = viaRooms ? roomFlood->numLabels : snapshotLabels;
	const sndRouteEdge_t* edges = viaRooms ? roomGraph->edges : routeEdges;
	const int numEdges = viaRooms ? roomGraph->numEdges : numRouteEdges;
	const int into = viaRooms ? P : RoomGroup( P );
	if( labels == NULL || edges == NULL || route.label < 0 || route.label >= numLabels )
	{
		return false;
	}
	const sndRouteLabel_t& exit = labels[route.label];
	if( exit.exitEdge < 0 || exit.exitEdge >= numEdges )
	{
		return false;
	}
	const sndRouteLabel_t* entry = &exit;
	int at = route.label;
	for( int hop = 0; hop < SND_ROUTE_MAX_HOPS && at >= 0 && at < numLabels; hop++ )
	{
		entry = &labels[at];
		const int edge = entry->exitEdge;
		const int other = ( edge >= 0 && edge < numEdges ) ? edges[edge].otherArea : -1;
		const int group = viaRooms ? other : ( ( other >= 0 && other < numAreas ) ? zoneOfArea[other] : -1 );
		if( group == into && into >= 0 )
		{
			break;
		}
		at = entry->parent;
	}
	for( int k = 0; k < 3; k++ )
	{
		out.point[k] = exit.point[k];
	}
	out.areaM2 = edges[exit.exitEdge].areaM2;
	out.entryM = entry->dist * SND_ROUTE_UNITS_TO_M;
	out.edge = viaRooms ? -2 - exit.exitEdge : exit.exitEdge;
	//puncho - CR45 r1 (F3, AXCR45B-O-2): the winding's farthest kept point from the exit's point: a sound r from the point is at
	// least r - radius from the winding, so n's search is skipped where that bound leaves n nothing to add
	const sndRouteEdge_t& q = edges[exit.exitEdge];
	float far2 = 0.0f;
	for( int i = 0; i < q.numPoints; i++ )
	{
		const float d[3] = { q.points[i][0] - out.point[0], q.points[i][1] - out.point[1], q.points[i][2] - out.point[2] };
		far2 = Max( far2, d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
	}
	out.radius = sqrtf( far2 );
	return SndFloatsFinite( out.point, ( int )sizeof( out.point ) ) && SndRoomSend_Finite( out.areaM2 ) && SndRoomSend_Finite( out.entryM ) &&
		   out.entryM >= 0.0f && SndRoomSend_Finite( out.radius );
}

// R7: the squared units from p to the winding of the edge RouteExit named (>= 0 the edge cache's, <= -2 the room flood's,
// -2 - e), its nearest point as the room flood finds one (SndRoomFlood_Nearest, the plane from its first point); -1 for -1
// or an edge out of range
float idSoundOcclusion::ExitDistanceSq( const int edge, const float p[3] ) const
{
	const int e = -2 - edge;
	const sndRouteEdge_t* q = ( edge >= 0 ) ? ( ( routeEdges != NULL && edge < numRouteEdges ) ? &routeEdges[edge] : NULL ) :
							  ( ( roomGraph != NULL && e >= 0 && e < roomGraph->numEdges ) ? &roomGraph->edges[e] : NULL );
	if( q == NULL || q->numPoints < 3 )
	{
		return -1.0f;
	}
	//puncho - CR45 r1 (F3, AXCR45B-C-3, -N-3): the room flood's own plane distance; the edge cache's from its first point
	const float planeDist = ( edge >= 0 ) ? -( q->points[0][0] * q->normal[0] + q->points[0][1] * q->normal[1] + q->points[0][2] * q->normal[2] ) :
							roomGraph->planeDist[e];
	float nearest[3];
	SndRoomFlood_Nearest( *q, planeDist, p, nearest );
	const float d[3] = { p[0] - nearest[0], p[1] - nearest[1], p[2] - nearest[2] };
	return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
}
//puncho end

//puncho start - R3b2 (R-R3-35)
/*
========================
idSoundOcclusion::RoomSourcesReady

R-R3-34's arm, the occlusion's part: an armed bake whose route tables were made
========================
*/
bool idSoundOcclusion::RoomSourcesReady() const
{
	return acoustics != NULL && acoustics->IsArmed() && routeBlock != NULL && numRouteZones > 0 && zoneRegistered != NULL;
}

/*
========================
idSoundOcclusion::CollectRoomSource

C-R3-11: one registration a channel and update, before its estimate. The zone is marked whatever its reach, so a source
with zero reach still says its room is fed; search takes SndRoomWet_Reach's range, the zone keeping the largest. P (no
portal search, route 1) registers with search false. A zone out of range writes nothing but out's zeros
========================
*/
void idSoundOcclusion::CollectRoomSource( const int zone, const sndRoomWetBoundIn_t& bound, const bool search, sndRoomWetBoundOut_t& out )
{
	//puncho - R3b2 round 2 (AXR3b2S-1, AXR3b2S-10): snd_occlusion.h's plain rule, into the wet set, never the dry
	// ranges the live tracks resolve with; a range not finite is no raise
	//puncho - PB2a: zone is the source's room, so the sets are a room's
	SndRoomSource_Register( RoomSourcesReady(), zone, numRouteRooms, bound, search, zoneRegistered, zoneWetRanges, out );
}

bool idSoundOcclusion::ZoneRegistered( const int zone ) const
{
	return RoomSourcesReady() && zone >= 0 && zone < numRouteRooms && zoneRegistered[zone] != 0;	//puncho - PB2a: a room
}

//puncho - R3b2 round 2 (AXR3b2S-1): the largest wet reach registered in the zone since BeginFrame (the shadow set)
float idSoundOcclusion::ZoneWetRange( const int zone ) const
{
	return ( RoomSourcesReady() && zone >= 0 && zone < numRouteRooms ) ? zoneWetRanges[zone] : 0.0f;	//puncho - PB2a: a room
}

//puncho - R3b2 round 3 (AXR3b2S2-1, DR-567): the shadow pass's flood. The live preparation's snapshot of this flood
// serves when it already covers rangeUnits; else the flood grows to it and is copied again. Every live route was
// resolved before this call, and a later frame's live resolution at its own range reads what is settled below it,
// which a larger flood does not change (ExtendTo)
void idSoundOcclusion::PrepareShadowRoutes( const float rangeUnits )
{
	if( snapshotStamp == 0 || snapshotStamp != stamp || rangeUnits > snapshotRange )
	{
		PrepareRoutes( rangeUnits );
	}
}

//puncho start - PB3 (PB-DESIGN D8, trap 5)
/*
========================
idSoundOcclusion::PrepareRoomFlood

From the reverb's preparation, after BeginFrame: the room flood from P (snd_roomflood.h). Each opening's loss is its
door's while the door's portal is shut (PortalLoss's door case; no doorway scale, as a door has none), else 0. It starts
from the listener when P holds a probe in his area (or no area label of P's is settled); else, P lagging in another area
of its group, from the settled area label of P's areas nearest him, its hops carried on (trap 5). The same P on the same
flood (stamp and requested range: the listener, the portals, the loss cvars and the settled labels) keeps the last one
========================
*/
void idSoundOcclusion::PrepareRoomFlood( const int P, const int listenerArea, const float listener[3] )
{
	if( !RoomFloodOn() )	//puncho - NPB: a block for A's openings alone is dark while the switch is off
	{
		return;
	}
	//puncho - NPB: the pool's use, for the gate (the last flood's labels, a full one counted)
	roomFloodMost = Max( roomFloodMost, roomFlood->numLabels );
	roomFloodFull += roomFlood->capHit ? 1 : 0;
	//puncho - PB3r1 (AXPB3P-2): the resolutions pop the flood (ResolveZoneRoute), so a full pool is seen here, at the next one
	if( roomFlood->capHit && !roomFloodWarned )
	{
		roomFloodWarned = true;
		common->DWarning( "sound routes: %s: the room flood stopped at its %d labels", acoustics->GetMapName(),
						  ( roomFlood->maxLabels > 0 ) ? roomFlood->maxLabels : SND_ROOMFLOOD_LABELS_OFF );	//puncho - NPB: its own cap
	}
	const int start = ( P >= 0 && P < numRouteRooms && acoustics->IsArmed() ) ? P : -1;
	//puncho - PB3r1 (AXPB3P-3): whether P holds a probe in the listener's area, before the key: the seed is then the listener
	// and reads no area label, so the requested range, which grows within one flood, is left out of the key (it reran a
	// flood that could not change). One stamp is one listener's area, so inArea cannot change under the same key
	//puncho - NPB: (B3) under s_acousticPlace P is the listener's own room by place: the flood is seeded at him, never carried on
	bool inArea = placeMode;
	for( int i = ( start >= 0 ) ? roomAreaFirst[start] : 0; start >= 0 && i < roomAreaFirst[start + 1] && !inArea; i++ )
	{
		inArea = ( roomAreas[i] == listenerArea );
	}
	if( start == roomFloodP && roomFloodStamp != 0 && roomFloodStamp == stamp && ( inArea || memcmp( &roomFloodRequested, &requested, sizeof( requested ) ) == 0 ) )
	{
		return;
	}
	const uint8* states = acoustics->GetPortalStates();
	for( int e = 0; e < roomGraph->numEdges; e++ )
	{
		//puncho - NPC: (C3) a shadowed twin's opening (place on) shut and charged as its portal's used door: it leaked the whole loss
		const int d = UsedDoor( roomGraph->door[e] );
		const bool shut = d >= 0 && ( states[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0;
		for( int b = 0; b < 3; b++ )
		{
			roomEdgeLoss[e * 3 + b] = shut ? acoustics->GetDoors()[d].lossDb[b] : 0.0f;
		}
	}
	sndRoomFloodSeed_t seed;
	memset( &seed, 0, sizeof( seed ) );
	for( int k = 0; k < 3; k++ )
	{
		seed.point[k] = listener[k];
	}
	//puncho - PB4r1 (AXPB4P-3): a room with no area has no label to find: no extension out to SND_ROOMFLOOD_SEED_RANGE
	if( start >= 0 && !inArea && roomAreaFirst[start] < roomAreaFirst[start + 1] )
	{
		//puncho - PB3r1 (AXPB3P-3, AXPB3C-4): P lags the listener across an open portal. BeginFrame planted the area flood's
		// roots and settled none, and this runs before the preparation's PrepareRoutes, so P's areas had no label and the
		// seed was the listener with 0 hops. The area flood is extended first, by doubling ranges to SND_ROOMFLOOD_SEED_RANGE,
		// until one of P's areas holds a label. That flood only grows and what it settles below a range does not depend on
		// its calls' order, so every route resolved from it is as before; a label found before is found as before (a later
		// one is never nearer)
		const sndOccLabel_t* nearest = NULL;
		for( float range = SND_ROOMFLOOD_SEED_STEP; nearest == NULL; range *= 2.0f )
		{
			ExtendTo( range );
			for( int i = roomAreaFirst[start]; i < roomAreaFirst[start + 1]; i++ )
			{
				const sndOccLabel_t* areaLabels[3];
				if( GetAreaLabels( roomAreas[i], areaLabels ) > 0 && ( nearest == NULL || areaLabels[0]->dist < nearest->dist ) )
				{
					nearest = areaLabels[0];		// least dist first; the lower area on a tie
				}
			}
			if( range >= SND_ROOMFLOOD_SEED_RANGE )
			{
				break;
			}
		}
		if( nearest != NULL )
		{
			seed.fromLabel = 1;
			seed.dist = nearest->dist;
			seed.hops = nearest->hops;
			for( int k = 0; k < 3; k++ )
			{
				seed.point[k] = nearest->point[k];
				seed.dirOut[k] = nearest->dirOut[k];
				seed.lastPoint[k] = nearest->lastPoint[k];
				seed.loss[k] = nearest->loss[k];
			}
		}
	}
	roomFloodP = start;
	roomFloodStamp = stamp;
	roomFloodRequested = requested;		// after the seed's extension
	roomFloodParms->bendScale = bendScale;
	roomFloodParms->maxLossDb = maxLossDb;
	roomFloodParms->bendDeg = sndOccBendDeg;
	roomFloodParms->bendDb = &sndOccBendDb[0][0];
	roomFloodParms->bendRows = SND_OCC_BEND_ROWS;
	roomFloodParms->edgeLoss = roomEdgeLoss;
	//puncho - PB3r1 (AXPB3P-2): the roots only; each resolution pops it to its own range (SndRoomFlood_Extend), so it stops
	// at the largest range asked of P's group, and a range met already costs nothing
	SndRoomFlood_Begin( *roomGraph, *roomFloodParms, start, seed, *roomFlood );
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;	//puncho - NPB: a new flood: no room route memo holds
	//puncho - PB3r1 (AXPB3C-2): the rooms it can reach at all, kept for the emitters through the dirty resets to the next one
	SndRoomFlood_Reach( *roomGraph, start, SND_ROUTE_MAX_HOPS - seed.hops, roomReach );
	roomReachedP = start;
}

/*
========================
idSoundOcclusion::RoomFloodRoutes

A room the last preparation's room flood routes: a bake with openings, a flood from P, the room in P's group and not P.
P itself has no route; every other room routes by its group, as before
========================
*/
bool idSoundOcclusion::RoomFloodRoutes( const int room ) const
{
	//puncho - PB3r1 (AXPB3M-1): and a flood of this stamp, as the declaration says: after a dirty BeginFrame with no
	// preparation, a stamp's wrap or a reset, the old flood's labels are never the core's input
	//puncho - NPB: (B3) under s_acousticPlace no group test: every room the flood can reach; a room of another group it cannot reach
	// keeps its group's route (the bake zones stay the fold's rule and the tables' keys), one of P's group is the flood's as before
	if( !RoomFloodOn() || roomFloodP < 0 || roomFloodStamp == 0 || roomFloodStamp != stamp || room < 0 || room >= numRouteRooms || room == roomFloodP )
	{
		return false;
	}
	const bool sameGroup = roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomFloodP];
	return sameGroup || ( placeMode && roomReachedP == roomFloodP && roomReach[room] != 0 );
}

/*
========================
idSoundOcclusion::RoomFloodReached

//puncho - PB3r1 (AXPB3C-2): a room the last room flood settled a label in, so its route through the doorways exists. A room
of P's group it left unreached (sealed, a slit, a flat or capped doorway, the pool full, past 10 hops) is not, and a
source there folds into P as build 148 folded every one (snd_emitter.cpp), so its reverb is never silent
========================
*/
bool idSoundOcclusion::RoomFloodReached( const int P, const int room ) const
{
	// the last flood's reach (SndRoomFlood_Reach, whatever range it is popped to), which BeginFrame's dirty reset does not
	// forget: the emitters ask between that reset and this update's preparation, when RoomFloodRoutes is false on every
	// moving frame
	//puncho - PB4r1 (AXPB4M-1): and only a reach from the caller's P: another P's table is never read (the reverb's Update
	// makes P's reach before the emitters, ReachRoomFlood; should it not be P's, the source folds into P, as at a load)
	//puncho - NPB: (B3) under s_acousticPlace any room the flood reaches, whatever its group
	return RoomFloodOn() && roomReachedP >= 0 && roomReachedP == P && room >= 0 && room < numRouteRooms && room != roomReachedP &&
		   ( placeMode || ( roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomReachedP] ) ) && roomReach[room] != 0;
}

/*
========================
idSoundOcclusion::ReachRoomFlood

//puncho - PB4r1 (AXPB4C-3): the reverb's Update calls this once P is decided, before the emitter loop. The emitters ask
RoomFloodReached before this update's preparation floods from the new P, so with the old P's reach every source of the new
P's group folded into P for one update (the old P's own room among them) and unfolded on the next: a burst of their send
into P's reverb. The reach is topological: SndRoomFlood_Reach from the new P over the whole 10 hops, exact when P holds a
probe in the listener's area (the flood's seed is then the listener, 0 hops); else the seed's carried hops are the area
flood's, not known before BeginFrame, and a room a hop or two past them counts as reached for this one update. The
preparation's PrepareRoomFlood then floods from P and makes the reach its own; nothing while P is already the reach's
========================
*/
void idSoundOcclusion::ReachRoomFlood( const int P )
{
	if( !RoomFloodOn() || acoustics == NULL )	//puncho - NPB
	{
		return;
	}
	const int start = ( P >= 0 && P < numRouteRooms && acoustics->IsArmed() ) ? P : -1;
	if( start == roomReachedP )
	{
		return;
	}
	SndRoomFlood_Reach( *roomGraph, start, SND_ROUTE_MAX_HOPS, roomReach );
	roomReachedP = start;
}
//puncho end

/*
========================
idSoundOcclusion::RouteLossNonnegative

R-R3-40: every loss a route can carry this frame is >= 0, so each band's factor is at most 1: the door records, the shut
cvars, the bend scale (its table is >= 0) and the clamp, which a negative value would carry below 0. NaN is false
========================
*/
bool idSoundOcclusion::RouteLossNonnegative() const
{
	return doorLossNonnegative && shutLossDb[0] >= 0.0f && shutLossDb[1] >= 0.0f && shutLossDb[2] >= 0.0f && bendScale >= 0.0f &&
		   maxLossDb >= 0.0f;
}

/*
========================
idSoundOcclusion::RoomPrepareNeighbours

R3b3's PREPARE supplement (C-R3-11's neighbour walk): the plain walk over the bake's area edges and the route edges'
other areas, in the map block's scratch. No allocation; seen cleared by the walk, O(A)
========================
*/
static_assert( sizeof( sndPortalArea_t ) == 2 * sizeof( int ) && offsetof( sndPortalArea_t, numEdges ) == sizeof( int ),
			   "R3b2: the walk reads an area's edges as two ints" );
static_assert( offsetof( sndRouteEdge_t, otherArea ) == 0 && sizeof( sndRouteEdge_t ) % sizeof( int ) == 0,
			   "R3b2: the walk reads otherArea at an int stride" );
int idSoundOcclusion::RoomPrepareNeighbours( const int listenerArea, const idVec3& listenerPos, const int P, int outZones[SND_ROOMNBR_MAX_ZONES] )
{
	if( !RoomSourcesReady() || neighbourQueue == NULL )
	{
		memset( &neighbourStats, 0, sizeof( neighbourStats ) );
		return 0;
	}
	const int walked = SndRoomNeighbours_Walk( ( const int* )acoustics->GetAreaEdges(), numAreas, &routeEdges[0].otherArea,
						 ( int )( sizeof( sndRouteEdge_t ) / sizeof( int ) ), numRouteEdges, zoneOfArea, listenerArea, neighbourSeen,
						 neighbourQueue, outZones, neighbourDepth, neighbourStats );
	//puncho start - PB2b (trap 3): after the portal neighbours (the groups' main rooms), the rooms owning one of the
	// listener area's probes in its 27 cells, each once, P left out, the list still at most 16: on a map with no portal
	// between its rooms the next room is prepared before the listener takes it. Depth 0 marks them. Only where a zone split
	// (a room past the groups): elsewhere every such room is the listener's own group's, so the list is the walk's alone
	//puncho - NPB: (B6) under s_acousticPlace the rooms across P's openings are listed whatever the zones (A's openings join groups)
	if( acoustics->NumRooms() <= acoustics->NumGroups() && !placeMode )
	{
		return walked;
	}
	//puncho - PB3: a bake with no opening keeps this rule as it was (build 148's choices)
	if( !RoomFloodOn() )	//puncho - NPB: a block for A's openings alone is dark at 0
	{
		const int count = acoustics->RoomsNearPoint( listenerArea, listenerPos, P, outZones, walked, SND_ROOMNBR_MAX_ZONES );
		for( int i = walked; i < count; i++ )
		{
			neighbourDepth[i] = 0;
		}
		return count;
	}
	//puncho end
	//puncho start - PB3 (trap 3) + PB2br1 (AXPB2BC-2, AXPB2BP-3): with openings the 27 cells give way to the rooms across
	// openings from P, depth 2, found whatever area their cells lie in: depth 1 first, then the walk's depth-1 groups each
	// with the room by place of each depth-1 area of another group at the listener (the room P takes at once on crossing
	// that portal), then the rooms at depth 2, then the walk's depth-2 groups. Each once, P and -1 left out, at most 16
	int walkZones[SND_ROOMNBR_MAX_ZONES];
	int walkDepth[SND_ROOMNBR_MAX_ZONES];
	for( int i = 0; i < walked; i++ )
	{
		walkZones[i] = outZones[i];
		walkDepth[i] = neighbourDepth[i];
	}
	// the depth-1 areas of other groups, from the walk's queue before the room walk reuses it
	int places[SND_ROOMNBR_MAX_ZONES];
	int numPlaces = 0;
	const int ownGroup = ZoneOfArea( listenerArea );
	for( int i = 1; i < neighbourStats.queued && numPlaces < SND_ROOMNBR_MAX_ZONES; i++ )
	{
		const int area = neighbourQueue[i * 2];
		if( neighbourQueue[i * 2 + 1] == 1 && ZoneOfArea( area ) >= 0 && ZoneOfArea( area ) != ownGroup )
		{
			places[numPlaces++] = acoustics->RoomOfPoint( area, listenerPos );
		}
	}
	int rooms[SND_ROOMNBR_MAX_ZONES];
	int roomDepth[SND_ROOMNBR_MAX_ZONES];
	sndRoomNeighbourStats_t roomStats;
	const int numAcross = ( P >= 0 && P < numRouteRooms ) ? SndRoomNeighbours_Walk( roomGraph->roomEdges, numRouteRooms, &roomGraph->edges[0].otherArea,
						  ( int )( sizeof( sndRouteEdge_t ) / sizeof( int ) ), roomGraph->numEdges, roomSelf, P, roomSeen, neighbourQueue, rooms, roomDepth,
						  roomStats ) : 0;
	// five lists in turn: across openings at depth 1, the walk's depth 1, the places, across openings at depth 2, the walk's depth 2
	int count = 0;
	for( int pass = 0; pass < 5; pass++ )
	{
		const bool across = ( pass == 0 || pass == 3 );
		const int* list = across ? rooms : ( ( pass == 2 ) ? places : walkZones );
		const int* depths = across ? roomDepth : ( ( pass == 2 ) ? NULL : walkDepth );
		const int num = across ? numAcross : ( ( pass == 2 ) ? numPlaces : walked );
		const int depth = ( pass < 3 ) ? 1 : 2;
		for( int i = 0; i < num; i++ )
		{
			const int add = list[i];
			bool listed = ( ( depths != NULL && depths[i] != depth ) || add < 0 || add == P || add >= numRouteRooms );
			for( int k = 0; k < count && !listed; k++ )
			{
				listed = ( outZones[k] == add );
			}
			if( !listed && count < SND_ROOMNBR_MAX_ZONES )
			{
				outZones[count] = add;
				neighbourDepth[count] = depth;
				count++;
			}
		}
	}
	return count;
	//puncho end
}
//puncho end

#endif // USE_SOUND_MIXER
