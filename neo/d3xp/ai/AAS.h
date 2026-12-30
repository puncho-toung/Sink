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

#ifndef __AAS_H__
#define __AAS_H__

/*
===============================================================================

	Area Awareness System

===============================================================================
*/

enum
{
	PATHTYPE_WALK,
	PATHTYPE_WALKOFFLEDGE,
	PATHTYPE_BARRIERJUMP,
	PATHTYPE_JUMP
};

typedef struct aasPath_s
{
	int							type;			// path type
	idVec3						moveGoal;		// point the AI should move towards
	int							moveAreaNum;	// number of the area the AI should move towards
	idVec3						secondaryGoal;	// secondary move goal for complex navigation
} aasPath_t;

// WP-AD3: Value-type reachability summary returned by idAAS::GetReachabilityInfo
struct aasReachInfo_t
{
	int32						travelType;
	int32						toAreaNum;
	int32						fromAreaNum;
	idVec3						start;
	idVec3						end;
	int32						edgeNum;
	uint16						travelTime;
	uint16						number;
};


typedef struct aasGoal_s
{
	int							areaNum;		// area the goal is in
	idVec3						origin;			// position of goal
} aasGoal_t;


typedef struct aasObstacle_s
{
	idBounds					absBounds;		// absolute bounds of obstacle
	idBounds					expAbsBounds;	// expanded absolute bounds of obstacle
} aasObstacle_t;

//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.4, WP-A2): one wall-edge obstacle for the obstacle
// avoidance, the quad GetObstacles (AI_pathing.cpp) built per plan before the cache: the floor edge from verts[1] to
// verts[0] and two points half an agent width behind it, mitred where the wall chain continues
typedef struct aasWallQuad_s
{
	idVec2						verts[4];
} aasWallQuad_t;
//puncho end

class idAASCallback
{
public:
	virtual						~idAASCallback() {};
	virtual	bool				TestArea( const class idAAS* aas, int areaNum ) = 0;
};

typedef int aasHandle_t;

// WP-AD4: Dynamic obstacle & per-owner area-state overhaul toggle (defined in AAS_routing.cpp)
// Latched per map load (idGameLocal::LoadMap / InitFromSaveGame) so mid-map toggles never corrupt dual representations.
extern idCVar aas_obstacleFix;
bool AAS_ObstacleFixActive();
void AAS_LatchObstacleFix();

// WP-AD6: Latched per map load (LoadMap) so disabled C2 skips load-time graph build
bool AAS_UnreachableRejectActive();
void AAS_LatchUnreachableReject();

enum aasOwnerChannel_t
{
	AAS_OWNER_LEGACY = 0,
	AAS_OWNER_LOCK = 1,
	AAS_OWNER_PLAYERONLY = 2,
	AAS_OWNER_AAS_OBSTACLE = 3,
	AAS_OWNER_AAS_PORTAL = 4,
	AAS_OWNER_TIER2B = 5
};

struct aasOwnerKey_t
{
	int32						entityNumber;
	int32						spawnId;
	uint8						channel;

	bool IsValid() const
	{
		return entityNumber >= 0 && channel != AAS_OWNER_LEGACY;
	}
	bool operator==( const aasOwnerKey_t& o ) const
	{
		return entityNumber == o.entityNumber && spawnId == o.spawnId && channel == o.channel;
	}
};

static const int MAX_AAS_OBSTACLE_SLOTS = 65535;

ID_INLINE aasHandle_t AAS_HandleMake( uint16 slot, uint16 gen )
{
	return ( aasHandle_t )( ( ( ( uint32 )gen & 0x7FFFu ) << 16 ) | ( ( uint32 )slot & 0xFFFFu ) );
}
ID_INLINE uint16 AAS_HandleSlot( aasHandle_t h )
{
	return ( uint16 )( ( uint32 )h & 0xFFFFu );
}
ID_INLINE uint16 AAS_HandleGen( aasHandle_t h )
{
	return ( uint16 )( ( ( uint32 )h >> 16 ) & 0x7FFFu );
}

class idAAS
{
public:
	static idAAS* 				Alloc();
	virtual						~idAAS() = 0;
	// Initialize for the given map.
	virtual bool				Init( const idStr& mapName, unsigned int mapFileCRC ) = 0;
	// Print AAS stats.
	virtual void				Stats() const = 0;
	virtual void				GetRoutingStats( int& bytes, int& evictions, int& saturated ) const = 0;
	// The loaded file's bytes ( aasStats' file size ), 0 without a file.
	virtual int					FileBytes() const = 0;
	//puncho - P2b.0.2: persistent routing tables, excluding the evictable caches in GetRoutingStats.
	virtual int64				RoutingBytes() const = 0;
	// Test from the given origin.
	virtual void				Test( const idVec3& origin ) = 0;
	// Get the AAS settings.
	virtual const idAASSettings* GetSettings() const = 0;
	// Returns the number of the area the origin is in.
	virtual int					PointAreaNum( const idVec3& origin ) const = 0;
	// Returns the number of the nearest reachable area for the given point.
	virtual int					PointReachableAreaNum( const idVec3& origin, const idBounds& bounds, const int areaFlags ) const = 0;
	// Returns the number of the first reachable area in or touching the bounds.
	virtual int					BoundsReachableAreaNum( const idBounds& bounds, const int areaFlags ) const = 0;
	// Push the point into the area.
	virtual void				PushPointIntoAreaNum( int areaNum, idVec3& origin ) const = 0;
	// Returns a reachable point inside the given area.
	virtual idVec3				AreaCenter( int areaNum ) const = 0;
	// Returns the area flags.
	virtual int					AreaFlags( int areaNum ) const = 0;
	// Returns the travel flags for traveling through the area.
	virtual int					AreaTravelFlags( int areaNum ) const = 0;
	// Trace through the areas and report the first collision.
	virtual bool				Trace( aasTrace_t& trace, const idVec3& start, const idVec3& end ) const = 0;
	// Get a plane for a trace.
	virtual const idPlane& 		GetPlane( int planeNum ) const = 0;
	// Get wall edges.
	virtual int					GetWallEdges( int areaNum, const idBounds& bounds, int travelFlags, int* edges, int maxEdges ) const = 0;
	// Sort the wall edges to create continuous sequences of walls.
	virtual void				SortWallEdges( int* edges, int numEdges ) const = 0;
	//puncho start - ai-avoidance (WP-A2): the wall-edge quads of the areas reachable from areaNum whose bounds touch
	// bounds, from the per-area cache, for an agent of the given half width. Returns the number of quads found and
	// fills the first maxQuads of them.
	virtual int					GetWallQuads( int areaNum, const idBounds& bounds, int travelFlags, float halfWidth, aasWallQuad_t* quads, int maxQuads ) const = 0;
	// (WP-A6) The exit of areaNum toward goalAreaNum from the flow field of ( goalAreaNum, travelFlags ): the floor edge the walk
	// reachability the routing cache picks for the area crosses, found once per area and kept until the routing cache is
	// flushed; the point returned is the one on that edge nearest to origin, a radius in from its ends and a step into the
	// next area, so a horde spreads over the whole edge instead of filing through its middle. False when the area is the goal
	// area, the goal is not reachable from it, or the way out is not a walk.
	virtual bool				FlowFieldExit( int areaNum, const idVec3& origin, float radius, int goalAreaNum, int travelFlags, idVec3& exit, int& exitAreaNum ) const = 0;
	//puncho end
	// Get the vertex numbers for an edge.
	virtual void				GetEdgeVertexNumbers( int edgeNum, int verts[2] ) const = 0;
	// Get an edge.
	virtual void				GetEdge( int edgeNum, idVec3& start, idVec3& end ) const = 0;
	// Find all areas within or touching the bounds with the given contents and disable/enable them for routing.
	virtual bool				SetAreaState( const idBounds& bounds, const int areaContents, bool disabled ) = 0;
	// WP-AD4: Per-owner deduplicated area-state control, nestable batching, generational obstacle slots, and revision counters.
	virtual bool				SetAreaStateOwned( const aasOwnerKey_t& owner, const idBounds& bounds, const int areaContents, bool disabled ) = 0;
	virtual void				ReleaseAreaStateOwner( const aasOwnerKey_t& owner ) = 0;
	virtual void				ReleaseAllAreaStateForEntity( int entityNumber, int spawnId ) = 0;
	virtual void				BeginAreaStateBatch() = 0;
	virtual void				EndAreaStateBatch() = 0;
	// Add an obstacle to the routing system.
	virtual aasHandle_t			AddObstacle( const idBounds& bounds ) = 0;
	// Remove an obstacle from the routing system.
	virtual void				RemoveObstacle( const aasHandle_t handle ) = 0;
	// Remove all obstacles from the routing system.
	virtual void				RemoveAllObstacles() = 0;
	virtual bool				AddObstacleAtSlot( uint16 slot, uint16 gen, const idBounds& bounds ) = 0;
	virtual void				RemoveObstacleAtSlot( uint16 slot, uint16 gen ) = 0;
	virtual uint32				GetAreaStateRev() const = 0;
	virtual uint32				GetPortalGraphRev() const = 0;
	virtual int					GetNumClusters() const = 0;
	virtual int					GetAreaCluster( int areaNum ) const = 0;
	virtual int					GetNumPortals() const = 0;
	virtual int					GetPortalAreaNum( int portalNum ) const = 0;
	virtual void				GetPortalClusters( int portalNum, int& cluster0, int& cluster1 ) const = 0;
	virtual int					GetClusterNumPortals( int clusterNum ) const = 0;
	virtual int					GetClusterPortalNum( int clusterNum, int portalIndex ) const = 0;
	// Returns the travel time towards the goal area in 100th of a second.
	virtual int					TravelTimeToGoalArea( int areaNum, const idVec3& origin, int goalAreaNum, int travelFlags ) const = 0;
	// Get the travel time and first reachability ID to be used towards the goal, returns true if there is a path.
	virtual bool				RouteToGoalAreaId( int areaNum, const idVec3 origin, int goalAreaNum, int travelFlags, int& travelTime, uint32& reachId ) const = 0;
	// Look up value-type reachability info by flat/legacy reachability ID.
	virtual bool				GetReachabilityInfo( uint32 reachId, aasReachInfo_t& out ) const = 0;
	// Creates a walk path towards the goal.
	virtual bool				WalkPathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags ) const = 0;
	// Returns true if one can walk along a straight line from the origin to the goal origin.
	virtual bool				WalkPathValid( int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags, idVec3& endPos, int& endAreaNum ) const = 0;
	// Creates a fly path towards the goal.
	virtual bool				FlyPathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags ) const = 0;
	// Returns true if one can fly along a straight line from the origin to the goal origin.
	virtual bool				FlyPathValid( int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags, idVec3& endPos, int& endAreaNum ) const = 0;
	// Show the walk path from the origin towards the area.
	virtual void				ShowWalkPath( const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const = 0;
	// Show the fly path from the origin towards the area.
	virtual void				ShowFlyPath( const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const = 0;
	// Find the nearest goal which satisfies the callback.
	virtual bool				FindNearestGoal( aasGoal_t& goal, int areaNum, const idVec3 origin, const idVec3& target, int travelFlags, aasObstacle_t* obstacles, int numObstacles, idAASCallback& callback ) const = 0;
	// WP-AD8: .baas 'PROP' baked static-prop obstacle accessors
	virtual bool				HasPropObstacles() const = 0;
	virtual uint32				GetPropBakeCRC() const = 0;
	virtual bool				LoadedFromBinary() const = 0;
	virtual void				SetPropBakeStale( bool stale ) = 0;
	virtual bool				IsPropBakeValid() const = 0;
	virtual int					GetNumPropRecords() const = 0;
	virtual const baasPropRecord_t& GetPropRecord( int index ) const = 0;
	virtual int					GetNumPropHullVerts() const = 0;
	virtual const idVec2*		GetPropHullVerts() const = 0;
	virtual int					GatherPropObstaclesInBounds( const idBounds& bounds, int* outPropIds, int maxProps ) const = 0;
	// SJ4-B FL4-A2: Dynamic fluid depth/hazard veto overlay (reachDisableCount, zero SwitchOff)
	virtual void				ServiceFluidAreaVetoes( int gameTimeMs, bool immediate = false ) = 0;
	virtual int					GetNumFluidVetoedAreas() const = 0;
};

#if !defined( ID_RETAIL )
class idCmdArgs;
bool AAS_RunC2GateTest( idAAS* aas, const idCmdArgs& args );
#endif

#endif /* !__AAS_H__ */
