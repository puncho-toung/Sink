/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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

#ifndef __SHADOWCACHE_LOCAL_H__
#define __SHADOWCACHE_LOCAL_H__

// Renderer-private shared declarations for ShadowCache*.cpp.
// Never include this header from ShadowCache.h or outside neo/renderer/ShadowCache*.cpp.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.
// SMP INVARIANT: ShadowCache_backend.cpp touches NO frontend state (only R_ShadowCacheToroidalRects + CVars).

class DeviceManager;
extern DeviceManager* deviceManager;

// ---- CVars canonically defined in ShadowCache.cpp and read across sibling TUs ----
extern idCVar r_shadowCache;
extern idCVar r_shadowCacheLog;
extern idCVar r_shadowCacheReuse;
extern idCVar r_shadowCacheStaticFrames;
extern idCVar r_shadowCacheBudget;
extern idCVar r_shadowCacheDebug;
extern idCVar r_shadowCacheInstancedCopy;

// The physical texel of the window's logical texel 0 along one axis: ( origin - base ) mod res. Two's complement: the
// right residue for a negative difference too.
static ID_INLINE int R_ShadowCacheWrapCoord( int64 origin, int64 base, int res )
{
	return ( int )( ( origin - base ) & ( int64 )( res - 1 ) );
}

#define SHADOWCACHE_LONG_AGO		( -0x40000000 )		// the "last change" of what has not changed since its map began

// Static or active, for the cache: has this object held still long enough to belong in a static map? It is
// static from the frame it has not changed for 'staticFrames' frames, and active again the frame it changes,
// so the active-to-static transition is rare and the cache is touched rarely. The interval is at least 1:
// with 0, an object changed after a frame's decisions would count as already in the map. What has not
// changed since its map began ( SHADOWCACHE_LONG_AGO ) is static always. Only cacheable kinds are asked:
// geometry that is the same every frame until the game changes it ( no skinning, particles, per-frame
// callbacks or self-deforming materials ).
static ID_INLINE bool R_ShadowCacheIsStatic( int frameCount, int lastChangedFrame, int staticFrames )
{
	return lastChangedFrame == SHADOWCACHE_LONG_AGO || frameCount - lastChangedFrame >= staticFrames;
}

// Is the object in a unit's static map? Each unit records 'heldThrough', the frame its map was last brought
// up to date: that update drew every caster that was static by then. An object that turned static later, or
// has changed since ( its lastChangedFrame moved forward ), is not in the map, and is drawn with the unit's
// active casters until the unit's next update adds it. Membership is a fact about the unit, not about the
// frame, so a unit skipped for any number of frames ( out of view, out of budget, a view not drawn ) loses
// nothing. A surface that cannot be cached even on a cacheable object ( a deforming material ) is drawn with
// the active casters whatever this returns.
static ID_INLINE bool R_ShadowCacheInUnit( int lastChangedFrame, int staticFrames, int heldThrough )
{
	return lastChangedFrame == SHADOWCACHE_LONG_AGO || heldThrough - lastChangedFrame >= staticFrames;
}

// The history of changes to statics: the old bounds of every static that moved, changed or was removed, recorded where
// the engine tears an entity's derived data down ( one choke point ). A ring, read by sequence number: each unit remembers
// how many changes it had seen when it was last brought up to date ( 'changesSeen' ), and next time repairs every change
// recorded since, however many frames it was skipped. Sequence numbers, not frames: a change recorded after this frame's
// decisions ( a console command runs between the frontend and the next frame ) still counts as unseen. Recording never
// fails and never blocks.
#define SHADOWCACHE_MAX_CHANGES		1024		// a power of two

struct shadowCacheChanges_t
{
	idBounds		oldBounds[SHADOWCACHE_MAX_CHANGES];	// world space: where each static was when it was drawn into the caches
	int				total;								// changes ever recorded ( 0 at load ); change n is oldBounds[ n % SHADOWCACHE_MAX_CHANGES ]
};

#define SHADOWCACHE_MAX_LIGHTS		4096				// records are indexed by idRenderLightLocal::index; a light beyond this is drawn uncached
#define SHADOWCACHE_RETRY_FRAMES	64					// a light the atlas has no room for asks for a place again on this frame
#define SHADOWCACHE_VALUE_MARGIN_NUM	5				// S3b: a light of this view gives its place up only to one whose maps are worth
#define SHADOWCACHE_VALUE_MARGIN_DEN	4				// 5 / 4 of its own, so that two lights of nearly equal value do not take turns
#define SHADOWCACHE_DEFAULT_CASTERS		32				// S3b: the casters a turn is priced with while a light's chain has never been counted
#define SHADOWCACHE_RECOUNT_FRAMES		256				// S3b: a count at least this old, and as old as the static interval, is taken again before it refuses a light a turn
#define SHADOWCACHE_PICK_HOLD_FRAMES	30				// S3b: frames the engine's pick of a size must hold before maps of another size are built again at it
#define SHADOWCACHE_SIDE_COST			100				// S3b: what one side of a build costs before any caster, in the budget's units ( its clear, its pass, the state changes around them )
#define SHADOWCACHE_KEY_FREE			( ( int64 ) - 1 )		// S3b: the keys of R_ShadowCacheVictimKey and R_ShadowCachePlace: a block nobody holds,
#define SHADOWCACHE_KEY_KEPT			( ( int64 ) - 2 )		// a record that may not give way,
#define SHADOWCACHE_KEY_IN_USE			( ( int64 )1 << 40 )	// and the base of the keys of maps in use: above every frame stamp

static_assert( SHADOWCACHE_MAX_LIGHTS < 65536 && SHADOWCACHE_MAX_CELLS <= 32768, "shadowCacheState_t::cellOwner holds a record's index plus one, shadowCacheLightRec_t::cell a cell" );

// One per light of the map's world that has been a cache candidate, indexed by idRenderLightLocal::index.
struct shadowCacheLightRec_t
{
	int				uniqueId;		// idRenderLightLocal::uniqueId of the light the record is for; 0 = none
	unsigned int	serial;			// side i's static map is build serial + i
	int				builtFrame;		// WP-RR6 (R-15a): tr.frameCount when R_ShadowCacheBuild last built this record (0 = unbuilt/freed)
	int				heldThrough;	// tr.frameCount of the decide pass that last ordered the maps built: decides which entities they hold ( R_ShadowCacheInUnit )
	int				changesSeen;	// shadowCacheState.changes.total when a decide pass last looked at this light
	int				shapeFrame;		// tr.frameCount of the light's last change of shape ( the light hook ); SHADOWCACHE_LONG_AGO = none seen
	int				lastUsedFrame;	// tr.frameCount of the last decide pass that had the light as a cache candidate
	int				wantSince;		// tr.frameCount since which the maps wait to be built or brought up to date; 0 = they do not wait
	int				retryFrame;		// no place was free for maps of the engine's pick: no full gather and no build until this frame
	int				epoch;			// shadowCacheState.epoch the maps were built under
	unsigned int	doorSig;		// R_ShadowCacheDoorSignature when the maps were built
	int				casters;		// S3b: surfaces of the chain that were static when the light last gathered in full ( R_ShadowCacheCountStatic ): what its maps save each frame and what a build of them costs; -1 = never counted
	int				countFrame;		// S3b: tr.frameCount of that count. An old count is taken again before it can keep the light without a place: what has come to rest since is static now ( pass 4 of R_ShadowCacheEmitOps )
	int				pickFrame;		// S3b: tr.frameCount of the decide pass that first saw the engine pick the size in 'pick', or SHADOWCACHE_PICK_HOLD_FRAMES before it for a light that had been out of the main view that long: maps of another size are built again only when the pick has held ( SHADOWCACHE_PICK_HOLD_FRAMES )
	short			cell[6];		// S3b: Z-order cell of each side's block in the cache atlas; meaningful for the first numSides while size != 0
	short			size;			// side of each map in texels; 0 = no place
	byte			numSides;
	bool			valid;			// the maps hold what the record says
	bool			repair;			// a change made valid maps stale: their rebuild does not wait for the budget ( S83 )
	bool			granted;		// S3b: the decide pass gave the light a turn: its job gathers in full in the next frame
	bool			isProxy;		// WP-EMISSIVE-LIGHTS (F1 P0-4): Tier-1 emissive proxy light; never evicts active non-proxy lights
	short			pick;			// S3b: the size the engine picked for the light when it was last in a main view ( pass 1 of R_ShadowCacheEmitOps ): maps of another size are not shown, so their place saves nothing
};

// S3a: the primary sun's static maps, one per cascade. WHICH entities they hold is decided for the
// light, not per cascade ( heldThrough ): the caster bits carry one static bit per surface for all cascades,
// so every cascade map must hold the same entities. A cascade whose window moved is drawn again with that
// membership ( S4: only the strips its window gained, while it moved by less than a map, R_ShadowCacheEmitOps ).
// S5: an unseen change that touches the light is repaired where its old bounds reach, and the entities that
// turned static join the membership drawn on top of the maps; all cascades are drawn again only when the
// history of changes has run out, the epoch changed, or a map was lost.
struct shadowCacheSunCascadeRec_t
{
	int64			originX;		// the window the map was drawn with ( shadowCacheCascade_t ); not compared on a clamped axis
	int64			originY;
	double			texelWorld;
	int				res;
	int64			baseX;			// S4: the window's origin when the map was last drawn in full: world-grid texel g lives at physical
	int64			baseY;			// texel ( g - base ) mod res ( toroidal storage ); not used on a clamped axis
	unsigned int	serial;			// the build of this cascade's map ( S4: its last build in full or its last scroll )
	bool			clampedX;
	bool			clampedY;
	bool			valid;
	byte			pad;
};

struct shadowCacheSunRec_t
{
	int							uniqueId;		// the sun light's idRenderLightLocal::uniqueId; 0 = none
	int							heldThrough;	// tr.frameCount of the decide pass that last drew every cascade ( S5: or added the entities that turned static ): which entities the maps hold
	int							changesSeen;	// shadowCacheState.changes.total when a decide pass last looked
	int							epoch;			// shadowCacheState.epoch the membership was set under
	int							wantSince;		// tr.frameCount since which an entity that turned static waits to be drawn into the maps; 0 = none
	int							numCascades;
	int							pick;			// S4 ( D43 ): the size the engine picked for the cascades when the sun was last a cache candidate
	int							pickFrame;		// S4: tr.frameCount of the decide pass that first saw that pick: maps of another size are built again only when it has held ( SHADOWCACHE_PICK_HOLD_FRAMES )
	int							lastUsedFrame;	// S4: tr.frameCount of the last decide pass that had the sun as a cache candidate: a sun that comes back after an absence as long as the hold has served it
	int							addedFrom;		// S5: the membership stamp before the entities that turned static joined it ( heldThrough until then ), and
	int							addedFrame;		// the decide pass that let them join: that pass's R_ShadowCacheCasterBits marks them ( SCB_ADDED )
	bool						valid;			// every cascade holds a usable map and the membership stands
	int							gatherAskedFrame;	// S5: tr.frameCount of a decide pass that had a map to draw and no chain gathered in full: the next frame's light job, and only it, gathers in full
	// the main view the windows were last placed for: while the view is the same, so are the windows, and
	// the light job need not gather in full
	idVec3						viewOrigin;
	idMat3						viewAxis;
	float						fovX;
	float						fovY;
	idVec3						gridX;			// S5: the grid's axes in the world ( -sunAxis[1], -sunAxis[2] ), for the light job's look at
	idVec3						gridY;			// the windows ( R_ShadowCacheSunWindowsKept )
	shadowCacheSunCascadeRec_t	cascades[SHADOWCACHE_MAX_CASCADES];
};

struct shadowCacheState_t
{
	const idRenderWorldLocal*	world;				// the records belong to one map of one render world
	int							mapHash;
	ID_TIME_T					mapTimeStamp;
	int							worldSerial;		// Wave 4e: disambiguates same-map reloads on the same renderWorld pointer
	int							mapStartFrame;		// tr.frameCount of the map's first decide pass ( R_ShadowCacheLastChanged )
	int							mapStartId;			// the world's nextUniqueId at that pass: a light with a smaller id was there when the map began
	int							epoch;				// bumped when every map must be built again
	unsigned int				settings;			// R_ShadowCacheSettings at the last decide pass
	int							materialFrees;		// c_materialFrees at the last decide pass
	unsigned int				nextSerial;			// builds ordered so far; never reset. It wraps after 2^32 builds; 0 is also the empty stamp, so the backend treats an op with serial 0 as missed and the record is built again with the next serial
	unsigned int				missesPublished;	// written by R_ShadowCachePublish
	unsigned int				missesSeen;
	unsigned int				missedPublished[SHADOWCACHE_MISS_RING];	// the backend's ring of missed serials, as R_ShadowCachePublish copied it
	int							recsHigh;			// one more than the highest record index ever claimed in this map
	int							atlasCells;			// cells of the cache atlas the places were handed out in; 0 = none yet
	// for r_shadowCacheLog: this view's lights by decision, and totals since the map began
	int							reused;
	int							rebuilt;
	int							repaired;
	int							waiting;
	int							moving;
	int							sunReused;		// the sun's cascades of this view that kept their map
	int							sunRebuilt;		// the sun's cascades of this view drawn again
	int							sunScrolled;	// S4: the sun's cascades of this view that kept their map and drew the strips their window gained
	int							sunRepaired;	// S5: the sun's cascades of this view that cleared and drew again what moved or removed casters left
	int							sunAdded;		// S5: the sun's cascades of this view that drew the casters that came to rest on top of their map
	unsigned int				healsPublished;	// S4: written by R_ShadowCachePublish: scrolls the backend drew as a whole window ( the build they expected was not in the map )
	int							totalRebuilt;
	int							totalRepaired;
	int							totalSunRebuilt;	// S4: the sun's cascades drawn in full since the map began
	int							totalSunScrolled;	// S4: the sun's cascades that drew only the strips their window gained, since the map began
	int							totalSunRepaired;	// S5: the sun's cascades repaired, since the map began
	int							totalSunAdded;		// S5: the sun's cascades that drew casters that came to rest, since the map began
	int							totalSunLost;		// S5: the sun's builds in full of every cascade because the history of changes had run out, since the map began
	int							totalSunGathers;	// S5: the decide passes that had the sun as a cache candidate with its chain gathered in full, since the map began
	int							totalEvicted;
	int							evicted;		// S3b: records that gave their place up in this view's decide pass
	int							turns;			// S3b: lights given a turn for the next frame
	int							costBuilt;		// S3b: what this view's budgeted builds cost ( R_ShadowCacheCost )
	int							cellsUsed;		// S3b: cells of the cache atlas inside a record's place
	int							lost;			// S5: lights of this view ( the sun among them ) whose history of changes had run out
	int							changesShown;	// S5: changes.total when the last main view's counters were written
	shadowCacheChanges_t		changes;
	unsigned short				cellOwner[SHADOWCACHE_MAX_CELLS];	// the cache atlas, by Z-order cell: the index + 1 of the record whose map covers the cell, 0 = free
	shadowCacheLightRec_t		recs[SHADOWCACHE_MAX_LIGHTS];
	shadowCacheSunRec_t			sun;
};

// What the plan and the caster bits did, for r_shadowCacheLog. Frontend-owned ( D36 ).
struct shadowCachePlanStats_t
{
	int		demoted;			// lights the plan put one size down
	int		dropped;			// lights the plan left without a shadow
	int		casters;			// surfaces that got a byte
	int		casterSides;		// ( surface, side ) pairs the backend will draw; not the static surfaces of a
								// light that draws no static map this frame, which get no box work ( R_ShadowCacheCasterBits )
	int		casterSidesAll;		// the same without the cull
	int		ops;				// cached units of the view
	int		uncachedLights;		// lights the cache atlas had no room for
	int		staticSides;		// ( surface, side ) pairs drawn into static maps; the skipped surfaces above are not counted
	int		activeSides;		// ( surface, side ) pairs drawn on top, into the atlas
	int		staticDrawn;		// S5: static casters drawn into static maps this frame: once per side built in full, and per rectangle
								// and addition of a patched cascade ( the backend's heals not counted )
};

enum shadowCacheDecision_t
{
	SCD_UNCACHED,		// drawn without the cache this frame
	SCD_REUSE,			// its maps are copied
	SCD_REBUILD,		// its maps are drawn, then copied
	SCD_WANTS			// a build if the budget reaches it, else the pick's fallback
};

// what the decide pass settled for one local light of the view ( frame memory )
struct shadowCachePick_t
{
	viewLight_t*			vLight;
	shadowCacheLightRec_t*	rec;
	unsigned int			doorSig;
	int						casters;		// S3b: static surfaces of the chain: counted this frame where a build is possible, else the record's last count
	int						since;			// S3b: the frame its maps began to wait ( the record's wantSince ), or this frame: the order of the builds and of the turns
	short					size;			// the engine's pick ( after the atlas plan )
	byte					sides;
	byte					decision;		// shadowCacheDecision_t
	byte					fallback;		// decision when the budget does not reach it: SCD_REUSE or SCD_UNCACHED
	bool					waits;			// S3b: pass 4: it waits for a turn
};

// ---- Frontend-owned shared state (canonical definitions in ShadowCache.cpp; NEVER touched by ShadowCache_backend.cpp) ----
extern shadowCacheState_t shadowCacheState;
extern shadowCachePlanStats_t shadowCachePlan;

// ---- Cross-TU internal helper prototypes (defined in ShadowCache.cpp) ----
int R_ShadowCacheExposedRects( int dx, int dy, int res, shadowCacheRect_t rects[2] );
int R_ShadowCacheToroidalRects( int wrapX, int wrapY, int res, const shadowCacheRect_t& logical, shadowCacheToroidalRect_t out[4] );
bool R_ShadowCacheFootprint( const shadowCacheView_t& scv, const shadowCacheCascade_t& c, const idVec3d& renderOrigin, const idBounds& b, shadowCacheRect_t& out );
int R_ShadowCacheAddRect( shadowCacheRect_t* rects, int num, int max, shadowCacheRect_t r );
void R_ShadowCacheSunWindows( viewDef_t* viewDef, const viewLight_t* sun );
void R_ShadowCacheRecordChange( shadowCacheChanges_t& c, const idBounds& oldWorldBounds );
bool R_ShadowCacheChangesSince( const shadowCacheChanges_t& c, int changesSeen, int& begin, int& end );
int R_ShadowCacheLastChanged( const idRenderEntityLocal* def );
void R_ShadowCacheFreePlace( shadowCacheLightRec_t& rec );
int R_ShadowCacheValue( int casters, int size, int sides );
int R_ShadowCacheCost( int casters, int size, int sides );
bool R_ShadowCachePlace( shadowCacheLightRec_t& rec, int size, int sides, int value, bool nextFrame, bool commit );
shadowCacheLightRec_t* R_ShadowCacheClaimRec( const idRenderLightLocal* light );
unsigned int R_ShadowCacheDoorSignature( const idRenderLightLocal* light );
void R_ShadowCacheBeginView( const viewDef_t* viewDef );
bool R_ShadowCacheLightHasUnits( const viewLight_t* vLight );
int R_ShadowCacheNumSides( const viewLight_t* vLight, const shadowSkipSet_t& skipSet );
void R_ShadowCachePlanAtlas( viewDef_t* viewDef );
bool R_ShadowCacheSurfaceCacheable( const idMaterial* shader );
bool R_ShadowCacheLightCacheable( const viewDef_t* viewDef, const viewLight_t* vLight );
void R_ShadowCacheMortonDecode( int index, int& x, int& y );
int R_ShadowCacheCountStatic( const viewLight_t* vLight, int staticFrames, bool reuse );
bool R_ShadowCacheBuild( shadowCachePick_t& pick );

#endif // __SHADOWCACHE_LOCAL_H__
