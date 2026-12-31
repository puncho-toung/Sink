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

#ifndef __AAS_LOCAL_H__
#define __AAS_LOCAL_H__

#include "AAS.h"
#include "../Pvs.h"


class idRoutingCache
{
	friend class idAASLocal;

public:
	idRoutingCache( int size );
	~idRoutingCache();

	int							Size() const;

private:
	int							type;					// portal or area cache
	int							size;					// size of cache
	int							cluster;				// cluster of the cache
	int							areaNum;				// area of the cache
	int							travelFlags;			// combinations of the travel flags
	idRoutingCache* 			next;					// next in list
	idRoutingCache* 			prev;					// previous in list
	idRoutingCache* 			time_next;				// next in time based list
	idRoutingCache* 			time_prev;				// previous in time based list
	unsigned short				startTravelTime;		// travel time to start with
	uint32						portalRev;				// WP-AD4: portalRev snapshot when portal cache was built
	uint32						goalClusterRev;			// WP-AD4: GoalClusterRev(areaNum) snapshot when portal cache was built
	unsigned short* 			reachabilities;			// reachabilities used for routing	//puncho - R2 widening: was unsigned char; one idReachability::number per area
	unsigned short* 			travelTimes;			// travel time for every area
};


class idRoutingUpdate
{
	friend class idAASLocal;

private:
	int							cluster;				// cluster number of this update
	int							areaNum;				// area number of this update
	unsigned short				tmpTravelTime;			// temporary travel time
	const unsigned short* 		areaTravelTimes;		// travel times within the area
	idVec3						start;					// start point into area
	idRoutingUpdate* 			next;					// next in list
	idRoutingUpdate* 			prev;					// prev in list
	bool						isInList;				// true if the update is in the list
};


class idRoutingObstacle
{
	friend class idAASLocal;
	idRoutingObstacle() { }

private:
	idBounds					bounds;					// obstacle bounds
	idList<int, TAG_AAS>					areas;					// areas the bounds are in
};


//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.4, WP-A2): the wall-edge quads of an area, built on the
// first query for the area and its travel flags and kept for the map
typedef struct aasAreaWalls_s
{
	int							firstQuad;				// into wallQuads
	int							numQuads;
	int							travelFlags;			// the flags the quads were built against; 0 = not built
} aasAreaWalls_t;

typedef struct aasCachedWallQuad_s
{
	int							edgeNum;				// the signed AAS edge, the key of the per-query stamp
	idVec2						verts[4];				// the quad at zero agent width: end, start, start - dir, end + dir
	idVec2						back[2];				// added to verts[2] and verts[3] per unit of the agent's half width
} aasCachedWallQuad_t;

// (plans/ai-avoidance/00-PLAN.md §3.5, WP-A6): one direction field per ( goal area, travel flags ), a thin index over the
// routing cache (plan D5): a cell holds what RouteToGoalArea answered for its area, filled on the first ask
typedef struct aasFlowCell_s
{
	idVec3						edge[2];				// the floor edge the walk reachability out of the area crosses (both its end point when it names none)
	idVec3						cross;					// unit direction from the reachability's start to its end: into the next area
	int							toAreaNum;				// the area it leads to; -1 = no walk route from here
	uint32						stamp;					// WP-AD4: monotonic globalEpoch stamp when cell was filled
} aasFlowCell_t;

typedef struct aasFlowField_s
{
	int							goalAreaNum;			// 0 = free slot
	int							travelFlags;
	int							lastUse;				// flowUseCount at the last read, the LRU key: the AAS's own count, never game time (audit M5)
	uint32						stamp;					// WP-AD4: bumped via AdvanceGlobalEpoch on takeover/invalidation
	uint32						portalRev;				// WP-AD4: portalRev snapshot when field was validated
	uint32						goalClusterRev;			// WP-AD4: GoalClusterRev(goalAreaNum) snapshot when field was validated
	uint32						routerRev;				// WP-AD4 (Fable M1): router GoalTable generation when field was validated
	aasFlowCell_t* 				cells;					// numAreas of them, a slice of flowCells (SetupFlowFields)
} aasFlowField_t;

struct aasObstacleSlot_t
{
	aasObstacleSlot_t() : active( false ), gen( 0 ) {}
	bool						active;
	uint16						gen;
	idBounds					bounds;
	idList<int, TAG_AAS>		areas;
	idList<uint32, TAG_AAS>		blockedReachIds;
};

struct aasAreaBlocker_t
{
	aasOwnerKey_t				owner;
	idList<int, TAG_AAS>		areas;					// sorted, deduplicated
};

const int MAX_AAS_FLOW_FIELDS = 16;
const int MAX_AAS_ROUTING_FLAG_SETS = 4;	//puncho - Phase 2C AAS router (E-AR-1): the travel flag sets the routing cache budget counts
//puncho end

class idAASRouter;	//puncho - R2 router (AAS_router.h)
class idAASVis;		//puncho - Phase 2C K5.3: the AAS visualizer (AAS_vis.cpp)
class idAASLocal : public idAAS
{
public:
	idAASLocal();
	virtual						~idAASLocal();
	virtual bool				Init( const idStr& mapName, unsigned int mapFileCRC );
	virtual void				Shutdown();
	virtual void				Stats() const;
	virtual void				GetRoutingStats( int& bytes, int& evictions, int& saturated ) const;
	virtual int					FileBytes() const;
	virtual int64				RoutingBytes() const;
	virtual void				Test( const idVec3& origin );
	virtual const idAASSettings* GetSettings() const;
	virtual int					PointAreaNum( const idVec3& origin ) const;
	virtual int					PointReachableAreaNum( const idVec3& origin, const idBounds& searchBounds, const int areaFlags ) const;
	virtual int					BoundsReachableAreaNum( const idBounds& bounds, const int areaFlags ) const;
	virtual void				PushPointIntoAreaNum( int areaNum, idVec3& origin ) const;
	virtual idVec3				AreaCenter( int areaNum ) const;
	virtual int					AreaFlags( int areaNum ) const;
	virtual int					AreaTravelFlags( int areaNum ) const;
	virtual bool				Trace( aasTrace_t& trace, const idVec3& start, const idVec3& end ) const;
	virtual const idPlane& 		GetPlane( int planeNum ) const;
	virtual int					GetWallEdges( int areaNum, const idBounds& bounds, int travelFlags, int* edges, int maxEdges ) const;
	virtual void				SortWallEdges( int* edges, int numEdges ) const;
	virtual int					GetWallQuads( int areaNum, const idBounds& bounds, int travelFlags, float halfWidth, aasWallQuad_t* quads, int maxQuads ) const;	//puncho - ai-avoidance
	virtual bool				FlowFieldExit( int areaNum, const idVec3& origin, float radius, int goalAreaNum, int travelFlags, idVec3& exit, int& exitAreaNum ) const;	//puncho - ai-avoidance (WP-A6)
	virtual void				GetEdgeVertexNumbers( int edgeNum, int verts[2] ) const;
	virtual void				GetEdge( int edgeNum, idVec3& start, idVec3& end ) const;
	virtual bool				SetAreaState( const idBounds& bounds, const int areaContents, bool disabled );
	virtual bool				SetAreaStateOwned( const aasOwnerKey_t& owner, const idBounds& bounds, const int areaContents, bool disabled );
	virtual void				ReleaseAreaStateOwner( const aasOwnerKey_t& owner );
	virtual void				ReleaseAllAreaStateForEntity( int entityNumber, int spawnId );
	virtual void				BeginAreaStateBatch();
	virtual void				EndAreaStateBatch();
	virtual aasHandle_t			AddObstacle( const idBounds& bounds );
	virtual void				RemoveObstacle( const aasHandle_t handle );
	virtual void				RemoveAllObstacles();
	virtual bool				AddObstacleAtSlot( uint16 slot, uint16 gen, const idBounds& bounds );
	virtual void				RemoveObstacleAtSlot( uint16 slot, uint16 gen );
	virtual uint32				GetAreaStateRev() const;
	virtual uint32				GetPortalGraphRev() const;
	virtual int					GetNumClusters() const;
	virtual int					GetAreaCluster( int areaNum ) const;
	virtual int					GetNumPortals() const;
	virtual int					GetPortalAreaNum( int portalNum ) const;
	virtual void				GetPortalClusters( int portalNum, int& cluster0, int& cluster1 ) const;
	virtual int					GetClusterNumPortals( int clusterNum ) const;
	virtual int					GetClusterPortalNum( int clusterNum, int portalIndex ) const;
	virtual int					TravelTimeToGoalArea( int areaNum, const idVec3& origin, int goalAreaNum, int travelFlags ) const;
	virtual bool				RouteToGoalAreaId( int areaNum, const idVec3 origin, int goalAreaNum, int travelFlags, int& travelTime, uint32& reachId ) const;
	virtual bool				GetReachabilityInfo( uint32 reachId, aasReachInfo_t& out ) const;
	virtual bool				WalkPathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags ) const;
	virtual bool				WalkPathValid( int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags, idVec3& endPos, int& endAreaNum ) const;
	virtual bool				FlyPathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags ) const;
	virtual bool				FlyPathValid( int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin, int travelFlags, idVec3& endPos, int& endAreaNum ) const;
	virtual void				ShowWalkPath( const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const;
	virtual void				ShowFlyPath( const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const;
	virtual bool				FindNearestGoal( aasGoal_t& goal, int areaNum, const idVec3 origin, const idVec3& target, int travelFlags, aasObstacle_t* obstacles, int numObstacles, idAASCallback& callback ) const;
	// WP-AD8: .baas 'PROP' baked static-prop obstacle accessors
	virtual bool				HasPropObstacles() const;
	virtual uint32				GetPropBakeCRC() const;
	virtual bool				LoadedFromBinary() const;
	virtual void				SetPropBakeStale( bool stale );
	virtual bool				IsPropBakeValid() const;
	virtual int					GetNumPropRecords() const;
	virtual const baasPropRecord_t& GetPropRecord( int index ) const;
	virtual int					GetNumPropHullVerts() const;
	virtual const idVec2*		GetPropHullVerts() const;
	virtual int					GatherPropObstaclesInBounds( const idBounds& bounds, int* outPropIds, int maxProps ) const;
	// SJ4-B FL4-A2: Dynamic fluid depth/hazard veto overlay
	virtual void				ServiceFluidAreaVetoes( int gameTimeMs, bool immediate = false );
	virtual int					GetNumFluidVetoedAreas() const;

	//puncho start - Phase 2C K5.3: the AAS visualizer ( AAS_vis.cpp; nothing of it in a retail build )
	idAASFile*					GetFile() const { return file; }
#if !defined( ID_RETAIL )
	void						VisFree();				// frees the view: aasVis_mode 0, another AAS shown, the file goes or is kept
	void						VisCommand( const idCmdArgs& args );
	void						RunObstacleProbe( int areaOverride, float boxHalf ) const;	// WP-AD0 (R2-A12)
	void						RunFlatVerifyTest();		// WP-AD3: automated Gate AAS-A flat vs legacy verifier
	void						RunObstacleGateTest( const idCmdArgs& args );	// WP-AD4: automated Gates A1..A4 & om64k_bench
	bool						RunC2GateTest( const idCmdArgs& args );			// WP-AD6: automated Gate C2 connectivity verifier
	int							GetBatchCommitCount() const { return batchCommitCount; }
	uint32						GetGlobalEpoch() const { return globalEpoch; }
	uint32						GetClusterRev( int clusterNum ) const { return ( clusterNum >= 0 && clusterNum < clusterRev.Num() ) ? clusterRev[clusterNum] : 0u; }
#endif
	//puncho end

private:
	idAASFile* 					file;
	idStr						name;
	idAASRouter* 				router;					//puncho - R2 router: this file's baked router; NULL without router files or with aas_router 0
#if !defined( ID_RETAIL )
	idAASVis* 					vis;					//puncho - Phase 2C K5.3: the view, allocated when aasVis_mode is set and this AAS is aas_test's; NULL otherwise
	friend class				idAASVis;				//puncho - Phase 2C K5.3
#endif

private:	// routing data
	idRoutingCache***			areaCacheIndex;			// for each area in each cluster the travel times to all other areas in the cluster
	int							areaCacheIndexSize;		// number of area cache entries
	idRoutingCache** 			portalCacheIndex;		// for each area in the world the travel times from each portal
	int							portalCacheIndexSize;	// number of portal cache entries
	idRoutingUpdate* 			areaUpdate;				// memory used to update the area routing cache
	idRoutingUpdate* 			portalUpdate;			// memory used to update the portal routing cache
	unsigned short* 			goalAreaTravelTimes;	// travel times to goal areas
	mutable unsigned short* 	areaTravelTimes;		// travel times through the areas (NULL while lazy & unallocated)
	mutable int					numAreaTravelTimes;		// allocated count of area travel times (0 while unallocated)
	int							expectedAreaTravelTimes;// total count computed at load (for lazy allocation & stats)
	bool						lazyAreaTravelTimes;	// WP-AD3: latched from aas_routerLazyStock at CalculateAreaTravelTimes
	bool						areaTravelTimeSaturate;	// WP-AD3: latched from aas_saturateTravelTime at CalculateAreaTravelTimes
	mutable idList<uint32, TAG_AAS>	areaTravelTimeBase;	// per-area base offset into areaTravelTimes[] (AAS_REACH_NONE if unreachable)
	mutable idList<byte, TAG_AAS>	areaTravelTimesFilled;	// per-area lazy fill flag (1 = filled)
	// WP-AD4: Dynamic reach-blocking overlay (ZERO writes to flat idAASFile)
	idList<uint16, TAG_AAS>		reachDisableCount;
	idList<uint64, TAG_AAS>		disabledReachBits;
	int							activeBlockedReaches;
	// SJ4-B FL4-A2: Per-area fluid veto hysteresis state
	struct fluidScannedBody_t
	{
		uint32					bodyId;
		uint32					generation;
		idBounds				worldBounds;
	};
	idList<uint8, TAG_AAS>		fluidAreaVetoed;
	idList<int, TAG_AAS>		fluidAreaLastToggleMs;
	idList<int, TAG_AAS>		fluidCandidateAreas;
	idList<int, TAG_AAS>		fluidActiveVetoList;
	idList<fluidScannedBody_t, TAG_AAS> fluidScannedSleepingBodies;
	int							fluidNextScanCursor = 1;
	int							fluidProbeCursor = 0;
	int							fluidLastServiceMs = -1000;
	int							numFluidVetoedAreas = 0;
	uint32						lastFluidVetoSimStamp = 0u;
	bool						fluidVetoStampValid = false;
	bool						fluidVetoNeedsRetry = false;
	int							fluidRollingScanRemaining = 0;
	// WP-AD3: Legacy-mode (aas_flatReach 0) lookup tables (populated ONLY when !file->HasFlatReach())
	idList<uint32, TAG_AAS>		legacyAreaReachOffset;
	idList<idReachability*, TAG_AAS> legacyReachById;

	ID_INLINE bool				IsReachDynDisabled( uint32 reachId ) const
	{
		return disabledReachBits.Num() != 0 && ( ( disabledReachBits[( int )( reachId >> 6 )] >> ( reachId & 63u ) ) & 1ull ) != 0;
	}
	ID_INLINE int				EffectiveReachTravelType( uint32 reachId, int baseTravelType ) const
	{
		return IsReachDynDisabled( reachId ) ? ( baseTravelType | TFL_INVALID ) : baseTravelType;
	}
	ID_INLINE void				SetReachDynBit( uint32 reachId )
	{
		disabledReachBits[( int )( reachId >> 6 )] |= ( 1ull << ( reachId & 63u ) );
	}
	ID_INLINE void				ClearReachDynBit( uint32 reachId )
	{
		disabledReachBits[( int )( reachId >> 6 )] &= ~( 1ull << ( reachId & 63u ) );
	}

	// WP-AD4: Dual-stamped revisions & monotonic globalEpoch
	mutable idList<uint32, TAG_AAS> clusterRev;
	mutable uint32				portalRev;
	uint32						portalGraphRev;
	uint32						areaStateRev;
	uint32						routerRev;				// WP-AD4 (Fable M1): bumped whenever router GoalTable clears
	mutable uint32				globalEpoch;
	bool						latchedObstacleFix;		// WP-AD4: latched mode for this AAS session (forces non-keep on toggle)
	bool						latchedRuntimeFixes;	// WP-AD7: latched aas_runtimeFixes mode for this AAS session (forces non-keep on toggle)
	uint32						GoalClusterRev( int areaNum ) const;
	uint32						AdvanceGlobalEpoch() const;
	void						ValidateSettingsAgainstDefs();

	// WP-AD4: Per-owner area sets, nestable batching, generational obstacle slots & Keep reset diagnostics
	idList<uint16, TAG_AAS>		areaOwnerCount;
	idList<aasAreaBlocker_t, TAG_AAS> areaBlockers;
	idList<byte, TAG_AAS>		initiallyInvalidAreas;
	int							areaStateBatchDepth;
	idList<int, TAG_AAS>		pendingInvalidatedAreas;
	int							batchCommitCount;
	idList<aasObstacleSlot_t, TAG_AAS> obstacleSlots;
	int							activeObstacleSlotCount;
	uint16						localSlotGen;
	mutable int					portalCacheHits;
	mutable int					portalCacheRebuilds;
	bool						lastKeepResetRan;
	int							lastKeepClearedAreas;
	int							lastKeepClearedObstacles;
	uint64						lastObsLineTestsRun;
	uint64						lastObsLineTestsSkipped;
	ID_TIME_T					rejectedBaasTime;
	uint32						rejectedBaasSectionsCRC;
	bool						rejectedBaasValid;
	bool						propBakeStale;
	//puncho start - R2 widening: the start area's travel times in UpdateAreaRoutingCache were a stack array of
	// MAX_REACH_PER_AREA zeros, read past its end by an area with more reachabilities entering it
	unsigned short* 			zeroAreaTravelTimes;	// maxInReach zeros, never written after CalculateAreaTravelTimes
	int							maxInReach;				// the most reachabilities entering one area, at least 1 while routing is set up
	//puncho end - R2 widening
	mutable idRoutingCache* 	cacheListStart;			// start of list with cache sorted from oldest to newest
	mutable idRoutingCache* 	cacheListEnd;			// end of list with cache sorted from oldest to newest
	mutable int					cacheEvictions;
	mutable int					travelSaturated;
	unsigned short				ClampTravelTime( int value, bool saturate ) const;
	mutable long long			totalCacheMemory;		// total cache memory used //puncho - R2 scale guards: was int; one route query builds an area cache of the large cluster for every portal it floods (UpdatePortalRoutingCache), more than 2 GB at the target size, before the next query evicts
	//puncho start - Phase 2C AAS router: the area caches every portal of every cluster can need, set by SetupRoutingCache
	long long					routingCacheAutoBytes;
	long long					RoutingCacheBudget() const;
	// E-AR-1: the travel flag sets that have asked for a portal cache since SetupRoutingCache. A walker's and a flyer's
	// area caches differ, so each set needs routingCacheAutoBytes of its own; the first MAX_AAS_ROUTING_FLAG_SETS count
	mutable int					routingFlagSets[MAX_AAS_ROUTING_FLAG_SETS];
	mutable int					numRoutingFlagSets;
	void						NoteRoutingFlagSet( int travelFlags ) const;
	//puncho end - Phase 2C AAS router
	idList<idRoutingObstacle*, TAG_AAS>	obstacleList;			// list with obstacles

private:	// wall quads per area (ai-avoidance WP-A2), filled from const queries like the routing cache
	mutable aasAreaWalls_t* 	areaWalls;				// one per area, cleared memory until the first query
	mutable idList<aasCachedWallQuad_t, TAG_AAS>	wallQuads;	// the pool the areas index into
	mutable int* 				wallEdgeStamp;			// per signed edge (2 * numEdges), the query that last listed it
	mutable int					wallQueryStamp;			// the current query
	mutable int					wallFlushCount;			// WP-AD4: incremented by FlushWallCache() for Gate A3 verification
	//puncho start - R2 scale guards: the two work arrays of GetWallEdges and GetWallQuads. Every call took them
	// from the stack, 5 bytes an area: 401 KB of the 1 MB game stack at 80,225 areas, an overflow near 200,000
	mutable byte* 				wallAreasVisited;		// one per area, all zero between wall queries: a query clears the marks it set before it returns
	mutable int* 				wallAreaQueue;			// one per area, the areas a wall query has still to visit
	//puncho end - R2 scale guards

private:	// flow fields per goal area (ai-avoidance WP-A6), filled from const queries like the routing cache they index
	mutable aasFlowField_t		flowFields[MAX_AAS_FLOW_FIELDS];
	mutable aasFlowCell_t* 		flowCells;				// MAX_AAS_FLOW_FIELDS * numAreas cells, allocated with the file (audit M4)
	mutable int					flowUseCount;			// one per FlowFieldExit, the LRU clock: a kept AAS or a restored framenum cannot skew it (audit M5)

private:	// routing
	bool						SetupRouting();
	void						ShutdownRouting();
	unsigned short				AreaTravelTime( int areaNum, const idVec3& start, const idVec3& end ) const;
	unsigned short				AreaTravelTimeNoStat( int areaNum, const idVec3& start, const idVec3& end, bool saturate ) const;
	void						CalculateAreaTravelTimes();
	void						AllocLazyAreaTravelTimes() const;
	void						FillAreaTravelTimes( int areaNum ) const;
	const unsigned short* 		EnsureAreaTravelTimesForReach( int areaNum, uint16 reachOrd ) const;
	void						DeleteAreaTravelTimes();
	void						SetupRoutingCache();
	void						DeleteClusterCache( int clusterNum );
	void						DeletePortalCache();
	void						ShutdownRoutingCache();
	void						RoutingStats() const;
	void						LinkCache( idRoutingCache* cache ) const;
	void						UnlinkCache( idRoutingCache* cache ) const;
	void						DeleteOldestCache() const;
	uint32						GetAreaReachabilityId( int areaNum, int reachabilityNum ) const;
	int							ClusterAreaNum( int clusterNum, int areaNum ) const;
	void						UpdateAreaRoutingCache( idRoutingCache* areaCache ) const;
	idRoutingCache* 			GetAreaRoutingCache( int clusterNum, int areaNum, int travelFlags ) const;
	void						UpdatePortalRoutingCache( idRoutingCache* portalCache ) const;
	idRoutingCache* 			GetPortalRoutingCache( int clusterNum, int areaNum, int travelFlags ) const;
	void						RemoveRoutingCacheUsingArea( int areaNum );
	void						DisableArea( int areaNum );
	void						EnableArea( int areaNum );
	bool						SetAreaState_r( int nodeNum, const idBounds& bounds, const int areaContents, bool disabled );
	void						CollectAreaStateAreas_r( int nodeNum, const idBounds& bounds, const int areaContents, idList<int, TAG_AAS>& outAreas ) const;
	void						GetBoundsAreas_r( int nodeNum, const idBounds& bounds, idList<int>& areas ) const;
	void						SetObstacleState( const idRoutingObstacle* obstacle, bool enable );
	int							GetTotalReachCount() const;
	void						EnsureDynReachArrays();
	void						InvalidateScopedAreas( const idList<int, TAG_AAS>& areas );
	void						ResetForKeepReload();
	void						BumpRevisionsForLegacyKeep();
	bool						RouteToGoalAreaIdImpl( int areaNum, const idVec3& origin, int goalAreaNum, int travelFlags, int& travelTime, uint32& reachId, bool allowRouter = true ) const;

private:	// WP-AD6 Module C2: 32-bit static + dynamic portal-epoch connectivity
	static const int			AAS_CONN_NUM_PROFILES = 2;
	static const uint32			AAS_CONN_OUT_EDGE_BIT = 0x80000000u;
	static const uint32			AAS_CONN_TOPO_MASK = 0x7FFFFFFFu;
	struct aasConnNode_t
	{
		uint32					weakCompId;
		uint32					topoAndOut;	// top bit = hasOutEdge, low 31 bits = topoRank
	};
	bool						connBuilt;
	bool						connDynamicValid[AAS_CONN_NUM_PROFILES];
	idList<aasConnNode_t, TAG_AAS> connNodes[AAS_CONN_NUM_PROFILES];
	idList<int, TAG_AAS>		connDirectOff[AAS_CONN_NUM_PROFILES];
	idList<int, TAG_AAS>		connDirectAdj[AAS_CONN_NUM_PROFILES];
	mutable idList<uint32, TAG_AAS> dynClusterComp[AAS_CONN_NUM_PROFILES];
	mutable uint32				dynClusterCompRev[AAS_CONN_NUM_PROFILES];
	mutable idList<int, TAG_AAS> connBfsQueue;
	idList<int, TAG_AAS>		connClusterPortalOff;
	idList<int, TAG_AAS>		connClusterPortalIds;
	idList<uint16, TAG_AAS>		connAltDist[AAS_CONN_NUM_PROFILES];
	int							connAltNumLandmarks[AAS_CONN_NUM_PROFILES];
	mutable uint64				c2Queries;
	mutable uint64				c2Rejected;
	mutable uint64				c2VerifyConfirmed;
	mutable uint64				c2VerifyFalseNegatives;
	mutable bool				c2Verifying;

	void						SetupConnectivity();
	void						ShutdownConnectivity();
	void						EnsureDynClusterComp( int p ) const;
	bool						IsProvablyUnreachable( int areaNum, int goalAreaNum, int travelFlags ) const;
	static bool					C2DetourHook_s( void* ctx, int areaNum, int goalAreaNum, int travelFlags, int& outHeuristic );

private:	// pathing
	//puncho start - ai-avoidance (WP-A2)
	void						SetupWallCache();
	void						ShutdownWallCache();
	void						FlushWallCache();
	void						BuildAreaWalls( int areaNum, int travelFlags ) const;
	void						SetupFlowFields();		// WP-A6
	void						ShutdownFlowFields();	// WP-A6
	void						FlushFlowFields() const;	// WP-A6: with the routing cache, on a kept AAS, at the use count's wrap
	//puncho end
	//puncho start - R2 router
	void						SetupRouter();
	void						ShutdownRouter();
	//puncho end - R2 router
	int							EdgeEndsAtEdge0Reach( int areaNum, const int edgeNum ) const;
	bool						EdgeSharedWithWalkArea( int areaNum, const int absEdgeNum, const int travelFlags ) const;
	bool						EdgeSplitPoint( idVec3& split, int edgeNum, const idPlane& plane ) const;
	bool						FloorEdgeSplitPoint( idVec3& split, int areaNum, const idPlane& splitPlane, const idPlane& frontPlane, bool closest ) const;
	idVec3						SubSampleWalkPath( int areaNum, const idVec3& origin, const idVec3& start, const idVec3& end, int travelFlags, int& endAreaNum ) const;
	idVec3						SubSampleFlyPath( int areaNum, const idVec3& origin, const idVec3& start, const idVec3& end, int travelFlags, int& endAreaNum ) const;

private:	// debug
	const idBounds& 			DefaultSearchBounds() const;
	void						DrawCone( const idVec3& origin, const idVec3& dir, float radius, const idVec4& color ) const;
	void						DrawArea( int areaNum ) const;
	void						DrawFace( int faceNum, bool side ) const;
	void						DrawEdge( int edgeNum, bool arrow ) const;
	void						DrawReachability( uint32 reachId ) const;
	void						ShowArea( const idVec3& origin ) const;
	void						ShowWallEdges( const idVec3& origin ) const;
	void						ShowHideArea( const idVec3& origin, int targerAreaNum ) const;
	bool						PullPlayer( const idVec3& origin, int toAreaNum ) const;
	void						RandomPullPlayer( const idVec3& origin ) const;
	void						ShowPushIntoArea( const idVec3& origin ) const;
#if !defined( ID_RETAIL )
	void						VisFrame( const idVec3& origin );	//puncho - Phase 2C K5.3 ( Test )
#endif
};

#if !defined( ID_RETAIL )
void AASObstacleTest_Command_f( const idCmdArgs& args );
#endif


#define CACHETYPE_AREA				1
#define CACHETYPE_PORTAL			2

// Shared routing CVars (aas_runtimeFixes defined in AASFile_sample.cpp; others in AAS_routing.cpp)
extern idCVar aas_runtimeFixes;
extern idCVar aas_saturateTravelTime;
extern idCVar aas_unreachableReject;
extern idCVar aas_unreachableRejectVerify;

// Process-monotonic revision counters (defined in AAS_obstacles.cpp)
uint32 AAS_NextGlobalAreaStateRev();
uint32 AAS_NextGlobalPortalGraphRev();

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

#endif /* !__AAS_LOCAL_H__ */
