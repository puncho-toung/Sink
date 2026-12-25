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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "ShadowCache_local.h"

/*
=====================
R_ShadowCacheEmitOps

Gives every cached unit of this view its place in the cache and emits its op ( D74 ). The sun
keeps one map per cascade, drawn again when its window moved or its membership must be brought
up to date ( S4: in toroidal storage, so a window that moved by less than a map draws only the
strips it gained; S5: a change is repaired where it reaches, and entities that turned static are
drawn on top ). A local light is drawn through the cache when its record's maps are usable or may be
built this frame ( S3a ): the place stays with the record; a light whose maps cannot be built is
drawn uncached. S3b: a place is blocks of the cell map, one per side ( R_ShadowCachePlace ),
and when the atlas is full the records worth least give theirs up ( D77 ); the budget rations
the builds of lights that wait, in a-priori units, the longest wait first ( repairs and the sun
do not count against it ); a light that waits gathers in full only in the turn pass 4 gives
it; maps are shown only at the size the engine picks, and are built again at another size
only when the pick has held ( D43 ).
=====================
*/
static void R_ShadowCacheEmitOps( viewDef_t* viewDef )
{
	shadowCacheState_t& s = shadowCacheState;
	const shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
	const bool reuse = r_shadowCacheReuse.GetBool();
	const int staticFrames = r_shadowCacheStaticFrames.GetInteger();

	// S4: no contacted-light cap any more ( F1 removed it, D78 as amended ): a chain gathered in full holds every
	// caster of the light, so S3b's walk over the view's entities, which looked for an entity past the cap, is gone

	if( shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS - 1] != SHADOWCACHE_CELL )
	{
		return;		// the cells and the backend's stamps are laid out for that size: no light is cached
	}

	int maxOps = 0;
	int numLights = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( R_ShadowCacheLightHasUnits( vLight ) )
		{
			maxOps += R_ShadowCacheNumSides( vLight, skipSet );
			numLights++;
		}
	}
	if( maxOps == 0 )
	{
		return;
	}
	shadowCacheOp_t* ops = ( shadowCacheOp_t* )R_FrameAlloc( maxOps * sizeof( shadowCacheOp_t ) );
	shadowCachePick_t* picks = ( shadowCachePick_t* )R_FrameAlloc( numLights * sizeof( shadowCachePick_t ) );
	int numEmitted = 0;
	int numPicks = 0;

	// 1. every local light that could be cached: what its record says
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( !R_ShadowCacheLightHasUnits( vLight ) || vLight->parallel )
		{
			continue;
		}
		if( vLight->pointLight && skipSet.shadowMapSingleSide != -1 )
		{
			continue;		// a point light restricted to one face is drawn uncached
		}
		const idRenderLightLocal* light = vLight->lightDef;
		if( r_shadowCacheTransientBypass.GetBool() && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
		{
			if( s.world != NULL && light->world == s.world && light->index >= 0 && light->index < SHADOWCACHE_MAX_LIGHTS && light->uniqueId != 0 )
			{
				shadowCacheLightRec_t& slot = s.recs[light->index];
				if( slot.uniqueId == light->uniqueId )
				{
					R_ShadowCacheFreePlace( slot );
					memset( &slot, 0, sizeof( slot ) );
				}
			}
			continue;
		}
		shadowCacheLightRec_t* rec = R_ShadowCacheClaimRec( light );
		if( rec == NULL )
		{
			continue;
		}
		if( reuse && light->transitionInteractionPending )
		{
			continue;		// its interactions are still being made, past every hook: drawn uncached until they are
		}
		const bool wasRecent = rec->lastUsedFrame > tr.frameCount - SHADOWCACHE_PICK_HOLD_FRAMES;		// S3b: in the main view within the hold
		rec->lastUsedFrame = tr.frameCount;
		rec->granted = false;		// S3b: a turn lasts one frame; pass 4 gives the next ones
		if( reuse && tr.frameCount - rec->shapeFrame < staticFrames )
		{
			// its maps are stale and it is drawn uncached while it keeps changing: the place is free for
			// another light ( frames in flight copy from it before any later frame draws into it )
			R_ShadowCacheFreePlace( *rec );
			s.moving++;
			continue;		// changing shape: uncached (skip DoorSignature and picks[])
		}

		shadowCachePick_t& pick = picks[numPicks++];
		pick.vLight = vLight;
		pick.rec = rec;
		pick.doorSig = reuse ? R_ShadowCacheDoorSignature( light ) : 0;
		pick.casters = rec->casters;
		pick.since = tr.frameCount;
		pick.size = ( short )shadowMapResolutions[vLight->shadowLOD];
		if( rec->pick != pick.size )
		{
			rec->pick = pick.size;		// what its place must hold to be of use ( R_ShadowCacheVictimKey )
			// the hold is for a pick that hovers while the light is in view, or goes in and out of it: only
			// a light that comes back at another size after an absence as long as the hold has served it
			rec->pickFrame = wasRecent ? tr.frameCount : tr.frameCount - SHADOWCACHE_PICK_HOLD_FRAMES;
		}
		pick.sides = ( byte )R_ShadowCacheNumSides( vLight, skipSet );
		pick.decision = SCD_UNCACHED;
		pick.fallback = SCD_UNCACHED;
		pick.waits = false;

		if( !reuse )
		{
			// S2's behaviour: every map again, every frame. S3b: a light the atlas had no room for asks
			// again in a while, and a light that needs a place is counted: what its maps would be worth
			if( vLight->shadowFullGather && tr.frameCount >= rec->retryFrame )
			{
				pick.decision = SCD_REBUILD;
				if( rec->size != pick.size || rec->numSides != pick.sides )
				{
					pick.casters = R_ShadowCacheCountStatic( vLight, staticFrames, false );
				}
			}
			continue;
		}

		// the changes this record has not seen: one whose old bounds touch the light makes its maps stale
		int begin, end;
		const bool lostHistory = !R_ShadowCacheChangesSince( s.changes, rec->changesSeen, begin, end );
		bool touched = false;
		if( lostHistory && rec->valid && rec->epoch == s.epoch && rec->size != 0 )
		{
			s.lost++;		// S5: what changed is not known: the maps are drawn again ( a record without maps lost nothing )
		}
		for( int n = begin; n < end && !lostHistory && !touched; n++ )
		{
			touched = light->globalLightBounds.IntersectsBounds( s.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )] );
		}
		rec->changesSeen = end;

		// do the record's maps hold what it says? ( S3b: at whatever size they were built )
		const bool built = rec->valid && rec->epoch == s.epoch && rec->size != 0 && rec->numSides == pick.sides;
		if( built && ( touched || rec->doorSig != pick.doorSig ) )
		{
			rec->valid = false;
			rec->repair = true;
		}
		else if( built && lostHistory )
		{
			// WP-RR3 (F-18): lost ring history invalidates cached maps without bypassing r_shadowCacheBudget
			rec->valid = false;
		}
		const bool good = built && rec->valid;
		if( !good && !rec->repair )
		{
			rec->valid = false;		// latch it: the light jobs read this flag
		}
		// S3b ( D43 ): maps are shown only at the size the engine picks. A smaller map would lower the
		// shadow's resolution; a larger one copied reduced keeps the polygon offset of its own texels and
		// shows acne on surfaces the light grazes. With maps of another size the light is drawn without
		// the cache. The maps keep their place meanwhile ( the pick may come back to them ), and maps of the
		// new size are built only when the pick has held for a while, so a pick that hovers between two
		// sizes costs no build ( a light that was out of the main view for as long has served the hold )
		const bool usable = good && rec->size == pick.size;
		const bool held = good && rec->size != pick.size && tr.frameCount - rec->pickFrame < SHADOWCACHE_PICK_HOLD_FRAMES;

		// can a map of this light be drawn this frame? Only from a chain gathered in full, not while the
		// light waits for a place, and not while its pick has yet to hold
		const bool mayBuild = vLight->shadowFullGather && tr.frameCount >= rec->retryFrame && !held;
		if( usable && rec->wantSince == 0 )
		{
			pick.decision = SCD_REUSE;
		}
		else if( !mayBuild )
		{
			pick.decision = usable ? SCD_REUSE : SCD_UNCACHED;
		}
		else if( !good && rec->repair )
		{
			pick.decision = SCD_REBUILD;		// a repair does not wait for the budget
		}
		else
		{
			pick.decision = SCD_WANTS;
			pick.fallback = usable ? SCD_REUSE : SCD_UNCACHED;
		}
		// good maps of another size wait without a stamp: they queue behind every light that has none
		if( !good && rec->wantSince == 0 )
		{
			rec->wantSince = tr.frameCount;
		}
		if( rec->wantSince != 0 )
		{
			pick.since = rec->wantSince;
		}
		// S3b: a build is priced, and its maps are valued, by the static casters of the chain gathered in full
		if( pick.decision == SCD_REBUILD || pick.decision == SCD_WANTS )
		{
			pick.casters = R_ShadowCacheCountStatic( vLight, staticFrames, true );
			rec->casters = pick.casters;
			rec->countFrame = tr.frameCount;
		}
	}

	// 2. the builds. First the maps that do not wait for the budget ( a repair; without reuse, every map ),
	// the largest first and then in the view's order ( on an empty cache atlas this places the maps exactly
	// as S2's per-frame assignment did ). Then the lights that wait, the longest wait first,
	// then the view's order, while the frame's budget lasts ( S3b: in a-priori units, R_ShadowCacheCost ). A
	// build that finds no place costs nothing. Every place is settled here, before any op is emitted: a
	// record of this view that gives its place up in this pass gets no op in pass 3, so no copy of this
	// frame reads a place another light's map is drawn into ( S84 )
	for( int size = shadowMapResolutions[0]; size >= SHADOWCACHE_CELL; size >>= 1 )
	{
		for( int p = 0; p < numPicks; p++ )
		{
			if( picks[p].size == size && picks[p].decision == SCD_REBUILD && !R_ShadowCacheBuild( picks[p] ) )
			{
				picks[p].decision = SCD_UNCACHED;
			}
		}
	}
	int budget = r_shadowCacheBudget.GetInteger();
	bool spent = false;
	for( ;; )
	{
		shadowCachePick_t* oldest = NULL;
		for( int i = 0; i < numPicks; i++ )
		{
			if( picks[i].decision == SCD_WANTS && ( oldest == NULL || picks[i].since < oldest->since ) )
			{
				oldest = &picks[i];
			}
		}
		if( oldest == NULL )
		{
			break;
		}
		// the first build of a frame is never refused, so a light dearer than the whole budget cannot starve
		if( spent && R_ShadowCacheCost( oldest->casters, oldest->size, oldest->sides ) > budget )
		{
			break;
		}
		if( R_ShadowCacheBuild( *oldest ) )
		{
			const int cost = R_ShadowCacheCost( oldest->casters, oldest->rec->size, oldest->rec->numSides );
			budget -= cost;
			s.costBuilt += cost;
			spent = true;
			oldest->decision = SCD_REBUILD;
		}
		else
		{
			oldest->decision = oldest->fallback;
		}
	}
	for( int i = 0; i < numPicks; i++ )
	{
		if( picks[i].decision == SCD_WANTS )
		{
			picks[i].decision = picks[i].fallback;
		}
	}

	// 3. the ops: the primary sun's, then the local lights' in the view's order

	// the primary sun: cascade i lives in cascade map i, kept while its window is the one its map was drawn with.
	// S4: in toroidal storage. A window that moved by less than a map keeps its map and draws the strips it gained; a
	// map is drawn in full when its grid changed ( size, texel, clamps ), when its window jumped by a map or more, or
	// when the membership must be brought up to date
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( !vLight->parallel || !R_ShadowCacheLightHasUnits( vLight ) || !R_ShadowCacheLightCacheable( viewDef, vLight )
				|| ( reuse && vLight->lightDef->transitionInteractionPending ) )		// its interactions are still being made, past every hook: drawn uncached until they are
		{
			continue;
		}
		const int size = shadowMapResolutions[vLight->shadowLOD];
		const int sides = R_ShadowCacheNumSides( vLight, skipSet );
		const idRenderLightLocal* light = vLight->lightDef;
		const shadowCacheView_t* scv = viewDef->shadowCacheView;
		shadowCacheSunRec_t& sun = s.sun;
		if( sun.uniqueId != light->uniqueId )
		{
			memset( &sun, 0, sizeof( sun ) );
			sun.uniqueId = light->uniqueId;
		}
		// S4 ( D43 ): the cascades are the size the engine picks ( shadowLOD, after the atlas plan ). Maps of another
		// size are not shown, and maps of a new size are built only when the pick has held, so a pick that hovers
		// between two sizes ( the atlas plan near its capacity, r_shadowMapLodBias ) costs no build
		const bool wasRecent = sun.lastUsedFrame > tr.frameCount - SHADOWCACHE_PICK_HOLD_FRAMES;		// a cache candidate within the hold
		sun.lastUsedFrame = tr.frameCount;
		if( vLight->shadowFullGather )
		{
			s.totalSunGathers++;		// S5: for r_shadowCacheLog
		}
		if( sun.pick != size )
		{
			sun.pick = size;
			// as a local light's: the hold is for a pick that hovers while the sun is a candidate; a sun that comes back
			// at another size after an absence as long as the hold has served it
			sun.pickFrame = wasRecent ? tr.frameCount : tr.frameCount - SHADOWCACHE_PICK_HOLD_FRAMES;
		}

		// the membership: must every cascade be drawn again? S5: not for a change. Each unseen change whose old bounds touch
		// the light is repaired, below, in every cascade its bounds reach; only a history that has run out ( what changed is
		// not known ) draws every cascade again. The changes count as seen only once this frame's ops are emitted: a frame
		// that cannot draw leaves them for the next
		int begin, end;
		const bool lost = !R_ShadowCacheChangesSince( s.changes, sun.changesSeen, begin, end );
		// A door needs no more than its footprint: a parallel light has no area ( R_CreateLightRefs sets its areaNum to -1 ),
		// so the connected-area culls of R_AddSingleLight never apply to the sun, and a portal that opens or closes
		// changes no caster of its chain ( a local light's record keeps a door signature for that, the sun needs none )
		const bool all = !reuse || lost || !sun.valid || sun.epoch != s.epoch || sun.numCascades != sides;
		// S5: entities that turned static since the membership was set ( R_ShadowCacheCasterBits saw them wait ) join it
		// this frame and are drawn on top of every map that is not drawn in full ( SCOP_ADD )
		const bool adds = !all && sun.wantSince != 0;

		// S4 ( D43 ): good maps of another size wait while the pick has yet to hold. The sun is drawn without the
		// cache meanwhile and keeps its maps and its stored view: should the pick come back to their size, they
		// scroll on to the window of the moment; once it has held, they are drawn in full at the new size
		if( !all && sun.cascades[0].valid && sun.cascades[0].res != size && tr.frameCount - sun.pickFrame < SHADOWCACHE_PICK_HOLD_FRAMES )
		{
			continue;
		}

		// S4: what each cascade needs: its map as it is, the strips its window gained, or a build in full. S5: a patch is a
		// map kept, moved or not, with the strips its window gained, its repairs and the entities that turned static
		enum { SUN_REUSE, SUN_PATCH, SUN_REBUILD };
		int need[SHADOWCACHE_MAX_CASCADES];
		int scrollX[SHADOWCACHE_MAX_CASCADES];
		int scrollY[SHADOWCACHE_MAX_CASCADES];
		for( int i = 0; i < sides; i++ )
		{
			const shadowCacheCascade_t& c = scv->cascades[i];
			const shadowCacheSunCascadeRec_t& crec = sun.cascades[i];
			// a clamped axis shows the light's own box, which does not move: nothing scrolls along it
			const int64 dx = c.clampedX ? 0 : c.originX - crec.originX;
			const int64 dy = c.clampedY ? 0 : c.originY - crec.originY;
			const bool sameGrid = !all && crec.valid && crec.res == c.res && crec.texelWorld == c.texelWorld
								  && crec.clampedX == c.clampedX && crec.clampedY == c.clampedY;
			scrollX[i] = 0;
			scrollY[i] = 0;
			if( !sameGrid || dx <= -c.res || dx >= c.res || dy <= -c.res || dy >= c.res )
			{
				need[i] = SUN_REBUILD;
			}
			else if( dx == 0 && dy == 0 )
			{
				need[i] = SUN_REUSE;
			}
			else if( 2 * ( ( int64 )c.res - ( ( dx < 0 ) ? -dx : dx ) ) * ( ( int64 )c.res - ( ( dy < 0 ) ? -dy : dy ) ) < ( int64 )c.res * c.res )
			{
				// more than half the map would be strips: one build in full costs less ( one clear and one pass over the
				// chain, where a scroll draws each strip in up to four pieces and sends a caster once per piece )
				need[i] = SUN_REBUILD;
			}
			else
			{
				need[i] = SUN_PATCH;
				scrollX[i] = ( int )dx;
				scrollY[i] = ( int )dy;
			}
		}

		// S5: the rectangles each patched cascade clears and draws again: the strips its window gained, then the repairs. A
		// change whose old bounds touch the light is repaired in every cascade that is not drawn in full and that its bounds
		// reach, in this frame's window ( after the move: the backend repairs the map as this frame's copy reads it ); every
		// static caster that reaches a rectangle is drawn into it again ( the strip rule, R_ShadowCacheCasterBits ). Merged
		// where they overlap, at most SHADOWCACHE_MAX_RECTS a cascade; a cascade they would cover more than half of is drawn
		// in full instead, as a scroll is
		shadowCacheRect_t rects[SHADOWCACHE_MAX_CASCADES][SHADOWCACHE_MAX_RECTS];
		int numRects[SHADOWCACHE_MAX_CASCADES];
		bool repaired[SHADOWCACHE_MAX_CASCADES];
		shadowCacheRect_t strips[SHADOWCACHE_MAX_CASCADES][2];		// S5: the strips alone, for the ops' repairs bits
		int numStrips[SHADOWCACHE_MAX_CASCADES];
		for( int i = 0; i < sides; i++ )
		{
			numRects[i] = ( need[i] == SUN_PATCH ) ? R_ShadowCacheExposedRects( scrollX[i], scrollY[i], scv->cascades[i].res, rects[i] ) : 0;
			repaired[i] = false;
			numStrips[i] = numRects[i];
			for( int r = 0; r < numRects[i]; r++ )
			{
				strips[i][r] = rects[i][r];
			}
		}
		for( int n = begin; n < end && !all; n++ )
		{
			const idBounds& oldBounds = s.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )];
			if( !light->globalLightBounds.IntersectsBounds( oldBounds ) )
			{
				continue;
			}
			for( int i = 0; i < sides; i++ )
			{
				shadowCacheRect_t r;
				if( need[i] != SUN_REBUILD && R_ShadowCacheFootprint( *scv, scv->cascades[i], viewDef->renderOrigin, oldBounds, r ) )
				{
					numRects[i] = R_ShadowCacheAddRect( rects[i], numRects[i], SHADOWCACHE_MAX_RECTS, r );
					repaired[i] = true;
				}
			}
		}
		bool anyDraw = false;
		for( int i = 0; i < sides; i++ )
		{
			if( need[i] != SUN_REBUILD )
			{
				int64 area = 0;
				for( int r = 0; r < numRects[i]; r++ )
				{
					area += ( int64 )( rects[i][r].x1 - rects[i][r].x0 ) * ( rects[i][r].y1 - rects[i][r].y0 );
				}
				const int64 res = scv->cascades[i].res;
				if( 2 * area > res * res )
				{
					need[i] = SUN_REBUILD;		// more than half the map: one build in full costs less
				}
				else if( need[i] == SUN_REUSE && ( numRects[i] > 0 || adds ) )
				{
					need[i] = SUN_PATCH;		// kept in place: its repairs, or the entities that turned static
				}
			}
			anyDraw = anyDraw || need[i] != SUN_REUSE;
		}
		if( anyDraw && !vLight->shadowFullGather )
		{
			// the chain does not hold every static caster, so no map can be drawn this frame: the sun is drawn without the
			// cache ( S1's path ). Nothing counts as done: the changes stay unseen, the entities that turned static still
			// wait, the cascades' records stay, and the next frame's light job gathers in full because it is asked to
			// ( S5; until S5 a map to be built in full was marked invalid for that, which would now draw every cascade
			// again for one repair grown past half a map )
			// the ask holds for the next frame only ( the local lights' lastUsedFrame rule ): a sun that then leaves the
			// cache, waits in the hold or keeps an unusable view stops asking; one that still has a map to draw asks again
			sun.gatherAskedFrame = tr.frameCount;
			continue;
		}
		sun.gatherAskedFrame = 0;
		sun.changesSeen = end;
		if( all )
		{
			sun.heldThrough = tr.frameCount;
			sun.epoch = s.epoch;
			sun.wantSince = 0;
			sun.numCascades = sides;
			if( lost && sun.valid )		// sun.valid is still the old record's here: a sun without maps lost nothing
			{
				s.totalSunLost++;
				s.lost++;
			}
		}
		else if( adds )
		{
			// S5: the membership grows to every entity that is static now. R_ShadowCacheCasterBits tells the casters that join
			// it ( in the maps by the new stamp, not by the old one ) and marks them in each patched cascade's strip bits
			sun.addedFrom = sun.heldThrough;
			sun.addedFrame = tr.frameCount;
			sun.heldThrough = tr.frameCount;
			sun.wantSince = 0;
		}
		sun.valid = true;
		sun.viewOrigin = viewDef->renderView.vieworg;
		sun.viewAxis = viewDef->renderView.viewaxis;
		sun.fovX = viewDef->renderView.fov_x;
		sun.fovY = viewDef->renderView.fov_y;
		sun.gridX = -scv->sunAxis[1];		// S5: as R_ShadowCacheLightFrame has them
		sun.gridY = -scv->sunAxis[2];

		vLight->shadowOp = numEmitted + 1;
		for( int i = 0; i < sides; i++ )
		{
			shadowCacheSunCascadeRec_t& crec = sun.cascades[i];
			const shadowCacheCascade_t& c = scv->cascades[i];
			shadowCacheOp_t& op = ops[numEmitted++];
			memset( &op, 0, sizeof( op ) );
			if( need[i] == SUN_REBUILD )
			{
				crec.originX = c.originX;
				crec.originY = c.originY;
				crec.texelWorld = c.texelWorld;
				crec.res = c.res;
				crec.clampedX = c.clampedX;
				crec.clampedY = c.clampedY;
				crec.baseX = c.originX;		// S4: a map drawn in full has no wrap
				crec.baseY = c.originY;
				crec.serial = ++s.nextSerial;
				crec.valid = true;
				op.flags = SCOP_REBUILD;
				s.sunRebuilt++;
				s.totalSunRebuilt++;
			}
			else if( need[i] == SUN_PATCH )
			{
				// S4: the strips the window gained, S5: and the repairs, cleared and drawn on top of the map's last build ( the
				// backend checks that it is there, and draws the whole window when it is not ); S5: then the entities that
				// turned static, on top of the whole window
				op.baseSerial = crec.serial;
				op.numRects = numRects[i];
				for( int r = 0; r < numRects[i]; r++ )
				{
					op.rects[r] = rects[i][r];
					// S5: a rectangle that is not one of the strips holds a repair ( merged into a strip or not ): for the
					// debug view's colours only
					bool strip = false;
					for( int k = 0; k < numStrips[i]; k++ )
					{
						strip = strip || ( rects[i][r].x0 == strips[i][k].x0 && rects[i][r].y0 == strips[i][k].y0
										   && rects[i][r].x1 == strips[i][k].x1 && rects[i][r].y1 == strips[i][k].y1 );
					}
					op.repairs |= strip ? 0 : ( 1 << r );
				}
				crec.originX = c.originX;
				crec.originY = c.originY;
				crec.serial = ++s.nextSerial;
				op.flags = ( short )( SCOP_SCROLL | ( adds ? SCOP_ADD : 0 ) );
				if( scrollX[i] != 0 || scrollY[i] != 0 )
				{
					s.sunScrolled++;
					s.totalSunScrolled++;
				}
				if( repaired[i] )
				{
					s.sunRepaired++;
					s.totalSunRepaired++;
				}
				if( adds )
				{
					s.sunAdded++;
					s.totalSunAdded++;
				}
			}
			else
			{
				s.sunReused++;
			}
			op.serial = crec.serial;
			op.target = ( short )i;
			op.size = ( short )size;
			op.x = 0;
			op.y = 0;
			// S4: where the window's logical texel ( 0, 0 ) lives in the map; a clamped axis shows the light's box and never wraps
			op.wrap[0] = ( short )( crec.clampedX ? 0 : R_ShadowCacheWrapCoord( crec.originX, crec.baseX, size ) );
			op.wrap[1] = ( short )( crec.clampedY ? 0 : R_ShadowCacheWrapCoord( crec.originY, crec.baseY, size ) );
		}
	}

	for( int p = 0; p < numPicks; p++ )
	{
		shadowCachePick_t& pick = picks[p];
		shadowCacheLightRec_t& rec = *pick.rec;
		if( ( pick.decision != SCD_REBUILD && pick.decision != SCD_REUSE ) || rec.size == 0 )
		{
			// WP-EMISSIVE-LIGHTS (P1-3): when the shadow cache atlas has no room for a proxy (retry backoff),
			// degrade the proxy to unshadowed instead of burning uncached per-frame shadow draws.
			if( rec.isProxy && tr.frameCount < rec.retryFrame )
			{
				if( pick.vLight != NULL )
				{
					pick.vLight->shadowLOD = -1;
				}
			}
			// drawn without the cache ( also a light of this view that gave its place up in pass 2 ). A light
			// that is changing shape was counted as moving in pass 1: do not count a light twice
			if( !reuse || tr.frameCount - rec.shapeFrame >= staticFrames )
			{
				s.waiting++;
			}
			continue;
		}
		if( pick.decision == SCD_REUSE )
		{
			s.reused++;
		}
		assert( rec.size == pick.size );		// the backend's copy loop refuses a map of any other size

		// S3b: the maps are the size the engine picked, which is the tile's ( shadowLOD )
		pick.vLight->shadowOp = numEmitted + 1;
		for( int i = 0; i < rec.numSides; i++ )
		{
			int cellX, cellY;
			R_ShadowCacheMortonDecode( rec.cell[i], cellX, cellY );

			shadowCacheOp_t& op = ops[numEmitted++];
			memset( &op, 0, sizeof( op ) );		// S4: no wrap, no strips ( not left to the frame allocator's zero fill )
			op.serial = rec.serial + i;
			op.target = -1;
			op.size = rec.size;
			op.x = ( short )( cellX * SHADOWCACHE_CELL );
			op.y = ( short )( cellY * SHADOWCACHE_CELL );
			op.flags = ( short )( ( pick.decision == SCD_REBUILD ) ? SCOP_REBUILD : 0 );
			op.pad = 0;
		}
	}

	// 4. S3b: the turns of the next frame. A light whose maps wait to be built gathers in full only in its
	// turn ( R_ShadowCacheWantsGather ), so the lights that wait do not all pay for a full gather every
	// frame. The longest wait first, as many as the budget would pay for, each priced by what its last full
	// gather counted ( a light never counted is priced with a default, and its first turn counts it ). A
	// light that needs a place and by its last count could find none gets no turn and asks again in a
	// while. An old count is not trusted with that: entities that have come to rest since it was taken
	// are static now, and only a full gather counts them, so the light gets a turn like one never counted
	if( reuse )
	{
		for( int p = 0; p < numPicks; p++ )
		{
			shadowCachePick_t& pick = picks[p];
			const shadowCacheLightRec_t& rec = *pick.rec;
			if( tr.frameCount - rec.shapeFrame < staticFrames || pick.decision == SCD_REBUILD || tr.frameCount + 1 < rec.retryFrame )
			{
				pick.waits = false;		// changing shape, built this frame, or waiting out a retry
			}
			else if( rec.size == 0 || !rec.valid )
			{
				pick.waits = !rec.repair;		// no good maps; a repair needs no turn: its light job gathers in full by itself
			}
			else if( rec.size == pick.size )
			{
				pick.waits = rec.wantSince != 0;		// an addition waits
			}
			else
			{
				pick.waits = tr.frameCount + 1 - rec.pickFrame >= SHADOWCACHE_PICK_HOLD_FRAMES;		// maps of another size: once the pick has held
			}
		}
		int budgetAhead = r_shadowCacheBudget.GetInteger();
		bool any = false;
		for( ;; )
		{
			shadowCachePick_t* oldest = NULL;
			for( int i = 0; i < numPicks; i++ )
			{
				if( picks[i].waits && ( oldest == NULL || picks[i].since < oldest->since ) )
				{
					oldest = &picks[i];
				}
			}
			if( oldest == NULL )
			{
				break;
			}
			oldest->waits = false;
			shadowCacheLightRec_t& rec = *oldest->rec;
			const bool counted = rec.casters >= 0 && tr.frameCount - rec.countFrame < Max( staticFrames, SHADOWCACHE_RECOUNT_FRAMES );
			if( rec.size != oldest->size && counted
					&& !R_ShadowCachePlace( rec, oldest->size, oldest->sides, R_ShadowCacheValue( rec.casters, oldest->size, oldest->sides ), true, false ) )
			{
				// by its last count its maps would find no place. The placement itself is asked, about the
				// next frame, and changes nothing: a count of cells would let through a light whose blocks
				// do not exist, which then gathers in full and fails to place every time it asks. The lights
				// refused in one frame ask again spread over sixteen
				rec.retryFrame = tr.frameCount + SHADOWCACHE_RETRY_FRAMES + ( int )( ( &rec - s.recs ) & 15 );
				continue;
			}
			const int cost = R_ShadowCacheCost( ( rec.casters >= 0 ) ? rec.casters : SHADOWCACHE_DEFAULT_CASTERS, oldest->size, oldest->sides );
			if( any && cost > budgetAhead )
			{
				break;
			}
			rec.granted = true;
			budgetAhead -= cost;
			any = true;
			s.turns++;
		}
	}

	if( r_shadowCacheLog.GetInteger() >= 2 && ( tr.frameCount & 63 ) == 0 )
	{
		for( int p = 0; p < numPicks; p++ )
		{
			const shadowCachePick_t& pick = picks[p];
			const shadowCacheLightRec_t& rec = *pick.rec;
			common->Printf( "shadowCache: frame %d light %d pick %d cached %d sides %d casters %d value %d decision %d turn %d\n",
							tr.frameCount, pick.vLight->lightDef->index, ( int )pick.size, ( int )rec.size, ( int )pick.sides, rec.casters,
							R_ShadowCacheValue( rec.casters, ( rec.size != 0 ) ? rec.size : pick.size, pick.sides ), ( int )pick.decision, ( int )rec.granted );
		}
	}

	viewDef->shadowOps = ops;
	viewDef->numShadowOps = numEmitted;
	shadowCachePlan.ops = numEmitted;
}

/*
=====================
R_ShadowCacheCasterBits

One byte per surface of the light's globalShadows chain, in chain order: the sides the
surface's bounds can reach ( the per-face caster cull of D77 ). Conservative: a surface is
left out of a side only when its box cannot touch that side's frustum. A point light's
faces look down the world axes from the light's origin with r_shadowMapFrustumFOV ( the
point-light branch of SetupShadowMapMatrices: side 0 is +x, 1 is -x, 2 is +y, 3 is -y,
4 is +z, 5 is -z ); a cascade of the primary sun is its window in the sun's light view
( shadowCacheCascade_t ).
S2c: a cached light's chain is walked too, and a surface that may be cached gains the
static bit: it is drawn into the unit's static map instead of into the atlas. The sides an
ACTIVE caster of a cached light reaches are also ORed into vLight->shadowActiveSides, so
the backend draws no active pass into a side none of them reaches.
S3a: with reuse, a local light's entity is static only when it is in the record's maps:
unchanged for the static interval when the maps were last built ( R_ShadowCacheInUnit against
the heldThrough stamp: the light's own record, or for the primary sun its one stamp, the same
for every cascade ). An entity reaches the chain only through the light's own area walk, so no
separate area test is needed. One that turned static since is an active caster this frame and
marks the record as wanting an update.
S4: for each cascade of the sun that scrolls this frame, one more byte per surface ( the op's
stripBits ): bit r = a static caster of the cascade whose box reaches the op's strip r, two
texels wider on every side as the cascade's own test is ( the strip rule, 01 section 5: every
static that overlaps the strip, not only those new to the window ). S5: the same for the repairs,
the other rectangles of a patched cascade's op; and with SCOP_ADD, SCB_ADDED marks the casters
of entities that join the sun's maps this frame ( in them by the new membership stamp, not by
the old one ), drawn on top of the whole window.
=====================
*/
static void R_ShadowCacheCasterBits( viewDef_t* viewDef, viewLight_t* vLight )
{
	const shadowCacheView_t* scv = viewDef->shadowCacheView;
	const bool sun = vLight->parallel && vLight->isPrimarySun && scv != NULL;
	const bool cube = !vLight->parallel && vLight->pointLight && viewDef->shadowSkipSet.shadowMapSingleSide == -1;
	const bool cached = vLight->shadowOp != 0;
	if( !sun && !cube && !cached )
	{
		return;		// one side and no cache, or a crop only the backend knows: every surface is drawn
	}

	int numSurfs = 0;
	for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight )
	{
		numSurfs++;
	}
	if( numSurfs == 0 )
	{
		return;
	}
	byte* bits = ( byte* )R_FrameAlloc( numSurfs );

	// one percent wider than the faces the backend draws ( it draws them with the same snapshot value )
	const float faceTan = idMath::Tan( viewDef->shadowSkipSet.shadowMapFrustumFOV * idMath::PI / 360.0f ) * 1.01f;

	byte activeSides = 0;
	const viewEntity_t* lastSpace = NULL;		// the surfaces of one entity follow one another in the chain:
	bool lastSpaceCacheable = false;			// its test runs once
	bool lastSpaceIdentity3x3 = false;
	bool ax1Pos[3] = {};
	bool ax2Pos[3] = {};
	if( sun )
	{
		for( int k = 0; k < 3; k++ )
		{
			ax1Pos[k] = ( scv->sunAxis[1][k] >= 0.0f );
			ax2Pos[k] = ( scv->sunAxis[2][k] >= 0.0f );
		}
	}
	// S3a: which entities the static maps hold is decided by a stamp ( the frame the maps were last built ):
	// a local light's own record, the sun one stamp for all its cascades ( the caster bits carry a single
	// static bit per surface ); without reuse, the maps are built this frame from every cacheable caster
	const idRenderLightLocal* light = vLight->lightDef;
	shadowCacheLightRec_t* rec = NULL;
	bool byRecord = false;			// the static maps hold what a record says, not every cacheable caster
	int heldThrough = tr.frameCount;
	int* wantSince = NULL;
	if( cached && r_shadowCacheReuse.GetBool() )
	{
		if( vLight->parallel )
		{
			byRecord = true;
			heldThrough = shadowCacheState.sun.heldThrough;
			wantSince = &shadowCacheState.sun.wantSince;
		}
		else
		{
			rec = R_ShadowCacheClaimRec( light );
			if( rec != NULL )
			{
				byRecord = true;
				heldThrough = rec->heldThrough;
				wantSince = &rec->wantSince;
			}
		}
	}
	const int staticFrames = r_shadowCacheStaticFrames.GetInteger();

	// does the backend draw a static map of this light this frame? ( any of its ops is a rebuild, or S4 a scroll )
	bool rebuilds = false;
	byte builtSides = 0;		// S5: the sides drawn in full, for the HUD's count of static casters drawn
	// S4: the strips of the sun's cascades that scroll this frame, in the sun's light view: x0, x1, y0, y1, two texels
	// wider on every side, as the cascade's own test below is. Columns run along the light view's x from 'left'; rows
	// run DOWN its y from 'top'. S5: every rectangle of a patched cascade's op, strips and repairs
	byte* stripBits[SHADOWCACHE_MAX_CASCADES] = {};
	int stripRects[SHADOWCACHE_MAX_CASCADES] = {};
	double stripBox[SHADOWCACHE_MAX_CASCADES][SHADOWCACHE_MAX_RECTS][4];
	// S5: the casters that join the sun's maps this frame ( R_ShadowCacheEmitOps moved the membership stamp and kept the old
	// one ): in the maps by the new stamp and not by the old; marked SCB_ADDED for each cascade whose op adds
	const bool sunAdds = sun && byRecord && shadowCacheState.sun.addedFrame == tr.frameCount;
	const int addedFrom = shadowCacheState.sun.addedFrom;
	bool stripAdds[SHADOWCACHE_MAX_CASCADES] = {};
	if( cached )
	{
		shadowCacheOp_t* ops = &viewDef->shadowOps[vLight->shadowOp - 1];
		const int numSides = R_ShadowCacheNumSides( vLight, viewDef->shadowSkipSet );
		for( int i = 0; i < numSides; i++ )
		{
			rebuilds = rebuilds || ( ops[i].flags & ( SCOP_REBUILD | SCOP_SCROLL ) ) != 0;
			if( ( ops[i].flags & SCOP_REBUILD ) != 0 )
			{
				builtSides |= ( byte )( 1 << i );
			}
			if( sun && ( ops[i].flags & SCOP_SCROLL ) != 0 && i < scv->numCascades )
			{
				stripBits[i] = ( byte* )R_FrameAlloc( numSurfs );		// zero-filled: a surface that reaches no strip
				stripRects[i] = ops[i].numRects;
				stripAdds[i] = sunAdds && ( ops[i].flags & SCOP_ADD ) != 0;
				assert( ops[i].numRects >= 0 && ops[i].numRects <= SHADOWCACHE_MAX_RECTS );
				ops[i].stripBits = stripBits[i];
				const shadowCacheCascade_t& cascade = scv->cascades[i];
				const double texelX = ( cascade.right - cascade.left ) / ( double )cascade.res;
				const double texelY = ( cascade.top - cascade.bottom ) / ( double )cascade.res;
				for( int r = 0; r < ops[i].numRects; r++ )
				{
					const shadowCacheRect_t& rect = ops[i].rects[r];
					stripBox[i][r][0] = cascade.left + ( double )( rect.x0 - 2 ) * texelX;
					stripBox[i][r][1] = cascade.left + ( double )( rect.x1 + 2 ) * texelX;
					stripBox[i][r][2] = cascade.top - ( double )( rect.y1 + 2 ) * texelY;
					stripBox[i][r][3] = cascade.top - ( double )( rect.y0 - 2 ) * texelY;
				}
			}
		}
	}

	bool waits = false;				// a caster turned static after the maps were built: they want an update
	bool lastSpaceWaits = false;
	bool lastSpaceAdded = false;	// S5: its entity joins the sun's maps this frame
	int index = 0;
	for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight, index++ )
	{
		const srfTriangles_t* tri = surf->frontEndGeo;
		if( tri == NULL || surf->space == NULL )
		{
			bits[index] = SCB_SIDE_MASK;
			activeSides |= SCB_SIDE_MASK;
			continue;
		}

		const idRenderEntityLocal* def = surf->space->entityDef;
		if( surf->space != lastSpace )
		{
			lastSpace = surf->space;
			const float* m = surf->space->modelMatrixRel;
			lastSpaceIdentity3x3 = ( m[0] == 1.0f && m[5] == 1.0f && m[10] == 1.0f
								  && m[1] == 0.0f && m[2] == 0.0f && m[4] == 0.0f
								  && m[6] == 0.0f && m[8] == 0.0f && m[9] == 0.0f );
			lastSpaceCacheable = cached && def != NULL && R_ShadowCacheEntityCacheable( def );
			lastSpaceWaits = false;
			lastSpaceAdded = false;
			if( lastSpaceCacheable && byRecord )
			{
				// in the maps: unchanged for the static interval when the maps were last built
				const int lastChanged = R_ShadowCacheLastChanged( def );
				lastSpaceCacheable = R_ShadowCacheInUnit( lastChanged, staticFrames, heldThrough );
				lastSpaceWaits = !lastSpaceCacheable && R_ShadowCacheIsStatic( tr.frameCount, lastChanged, staticFrames );
				lastSpaceAdded = sunAdds && lastSpaceCacheable && !R_ShadowCacheInUnit( lastChanged, staticFrames, addedFrom );
			}
		}
		const bool isStatic = lastSpaceCacheable && surf->material != NULL && R_ShadowCacheSurfaceCacheable( surf->material );
		if( lastSpaceWaits && surf->material != NULL && R_ShadowCacheSurfaceCacheable( surf->material ) )
		{
			waits = true;
		}

		// A static surface of a light that draws no static map this frame is drawn by nobody: its map is
		// copied. Its side bits are read only if the backend misses the copy and draws the chain without
		// the cache, and then it is drawn into every side, as the engine does without the bits. So the
		// box work is left out for it
		if( isStatic && !rebuilds )
		{
			bits[index] = SCB_STATIC | SCB_SIDE_MASK;
			shadowCachePlan.casters++;
			continue;
		}

		// the surface's box in the frame relative to the render origin, and in the sun's light view
		// ( idRenderMatrix::CreateViewMatrix: view x runs along -axis[1], view y along axis[2] )
		idBounds box;
		float viewMin[2] = { idMath::INFINITUM, idMath::INFINITUM };
		float viewMax[2] = { -idMath::INFINITUM, -idMath::INFINITUM };
		if( lastSpaceIdentity3x3 && !tri->bounds.IsCleared() )
		{
			const float* m = surf->space->modelMatrixRel;
			const idVec3 t( m[12], m[13], m[14] );
			box[0] = tri->bounds[0] + t;
			box[1] = tri->bounds[1] + t;
			if( sun )
			{
				const idVec3 pMax1( ax1Pos[0] ? box[1].x : box[0].x, ax1Pos[1] ? box[1].y : box[0].y, ax1Pos[2] ? box[1].z : box[0].z );
				const idVec3 pMin1( ax1Pos[0] ? box[0].x : box[1].x, ax1Pos[1] ? box[0].y : box[1].y, ax1Pos[2] ? box[0].z : box[1].z );
				viewMin[0] = -( ( pMax1 - scv->sunViewOrigin ) * scv->sunAxis[1] );
				viewMax[0] = -( ( pMin1 - scv->sunViewOrigin ) * scv->sunAxis[1] );

				const idVec3 pMin2( ax2Pos[0] ? box[0].x : box[1].x, ax2Pos[1] ? box[0].y : box[1].y, ax2Pos[2] ? box[0].z : box[1].z );
				const idVec3 pMax2( ax2Pos[0] ? box[1].x : box[0].x, ax2Pos[1] ? box[1].y : box[0].y, ax2Pos[2] ? box[1].z : box[0].z );
				viewMin[1] = ( pMin2 - scv->sunViewOrigin ) * scv->sunAxis[2];
				viewMax[1] = ( pMax2 - scv->sunViewOrigin ) * scv->sunAxis[2];
			}
		}
		else
		{
			idVec3 corners[8];
			tri->bounds.ToPoints( corners );
			box.Clear();
			for( int j = 0; j < 8; j++ )
			{
				idVec3 p;
				R_LocalPointToGlobal( surf->space->modelMatrixRel, corners[j], p );
				box.AddPoint( p );
				if( sun )
				{
					const idVec3 d = p - scv->sunViewOrigin;	// the sun's light view sits at the relative eye
					const float v[2] = { -( d * scv->sunAxis[1] ), d * scv->sunAxis[2] };
					for( int k = 0; k < 2; k++ )
					{
						viewMin[k] = Min( viewMin[k], v[k] );
						viewMax[k] = Max( viewMax[k], v[k] );
					}
				}
			}
		}

		byte reach = 0;
		if( sun )
		{
			for( int c = 0; c < scv->numCascades; c++ )
			{
				const shadowCacheCascade_t& cascade = scv->cascades[c];
				const double padX = 2.0 * ( cascade.right - cascade.left ) / ( double )cascade.res;	// two texels
				const double padY = 2.0 * ( cascade.top - cascade.bottom ) / ( double )cascade.res;
				if( viewMax[0] >= cascade.left - padX && viewMin[0] <= cascade.right + padX
						&& viewMax[1] >= cascade.bottom - padY && viewMin[1] <= cascade.top + padY )
				{
					reach |= ( byte )( 1 << c );
				}
			}
		}
		else if( cube )
		{
			const idVec3 lo = box[0] - vLight->globalLightOrigin;
			const idVec3 hi = box[1] - vLight->globalLightOrigin;
			for( int axis = 0; axis < 3; axis++ )
			{
				const int u = ( axis + 1 ) % 3;
				const int v = ( axis + 2 ) % 3;
				// faces 2 * axis ( +axis ) and 2 * axis + 1 ( -axis ): how far the box reaches along the face's direction
				const float along[2] = { hi[axis], -lo[axis] };
				for( int s = 0; s < 2; s++ )
				{
					const float halfWidth = along[s] * faceTan;	// the frustum's half width where the box reaches farthest
					if( along[s] > 0.0f && lo[u] <= halfWidth && hi[u] >= -halfWidth && lo[v] <= halfWidth && hi[v] >= -halfWidth )
					{
						reach |= ( byte )( 1 << ( axis * 2 + s ) );
					}
				}
			}
		}
		else
		{
			reach = 1;		// a spot light's one map
		}

		// S2c: the surface belongs to the static maps of the sides it reaches when its entity and its
		// material may be cached; everything else is an active caster, drawn every frame on top
		if( isStatic )
		{
			reach |= SCB_STATIC;
		}
		if( !isStatic )
		{
			activeSides |= ( byte )( reach & SCB_SIDE_MASK );		// reach may carry SCB_STATIC: the mask removes it
		}
		bits[index] = reach;

		// S4: a static caster of a scrolling cascade is drawn into each of its strips that its box reaches. S5: and into each
		// repair; one whose entity joins the maps this frame is also drawn over the whole window ( SCB_ADDED )
		if( sun && isStatic )
		{
			for( int c = 0; c < scv->numCascades; c++ )
			{
				if( stripBits[c] == NULL || ( ( reach >> c ) & 1 ) == 0 )
				{
					continue;
				}
				byte strips = 0;
				for( int r = 0; r < stripRects[c]; r++ )
				{
					const double* strip = stripBox[c][r];
					if( viewMax[0] >= strip[0] && viewMin[0] <= strip[1] && viewMax[1] >= strip[2] && viewMin[1] <= strip[3] )
					{
						strips |= ( byte )( 1 << r );
					}
				}
				if( lastSpaceAdded && stripAdds[c] )
				{
					strips |= ( byte )SCB_ADDED;
				}
				// with SCB_STATIC, as the pass's masks ask: a caster past the end of the chain's bits, which the pass reads
				// as SCB_SIDE_MASK ( no static bit ), then reaches no strip, as it reaches no static map in a build in full
				stripBits[c][index] = ( strips != 0 ) ? ( byte )( SCB_STATIC | strips ) : 0;
				// S5: one draw per rectangle it reaches and one for an addition
				for( int k = 0; k < 8; k++ )
				{
					shadowCachePlan.staticDrawn += ( k != 6 && ( ( strips >> k ) & 1 ) != 0 ) ? 1 : 0;
				}
			}
		}
		if( isStatic )
		{
			// S5: the sides it is drawn into in full ( reach's static bit is not a side: the mask removes it )
			const byte built = ( byte )( reach & builtSides & SCB_SIDE_MASK );
			for( int k = 0; k < 6; k++ )
			{
				shadowCachePlan.staticDrawn += ( built >> k ) & 1;
			}
		}

		shadowCachePlan.casters++;
		shadowCachePlan.casterSidesAll += sun ? scv->numCascades : ( cube ? 6 : 1 );
		for( int k = 0; k < 6; k++ )
		{
			const int hit = ( reach >> k ) & 1;
			shadowCachePlan.casterSides += hit;
			if( cached )
			{
				shadowCachePlan.staticSides += isStatic ? hit : 0;
				shadowCachePlan.activeSides += isStatic ? 0 : hit;
			}
		}
	}

	if( waits && wantSince != NULL && *wantSince == 0 )
	{
		*wantSince = tr.frameCount;
	}

	vLight->shadowCasterBits = bits;
	vLight->numShadowCasterBits = numSurfs;
	vLight->shadowActiveSides = activeSides;
}

/*
==========================================================================================

The shadow cache hooks. R_ShadowCacheDecide fills the atlas pass's cvar snapshot, places
the primary sun's cascade windows, plans the atlas, emits the ops and the caster bits;
S3a fills the two notify hooks ( the change history and the light's change of shape ) and
the publish ( the backend's miss count ); the debug overlay is still a no-op.

==========================================================================================
*/

/*
=====================
R_ShadowCacheReuseReadOnly

WP-J25 ( Wave 4C ): strict read-only shadow-cache lookup for isRefractMirror subviews.
Populates viewDef->shadowSkipSet, emits SCOP_REUSE ops for eligible local lights that already
have valid static maps in shadowCacheState, and fills caster bits against rec.heldThrough.
Never mutates shadowCacheState, shadowCachePlan, rec->*, or tr.pc.c_shadowCache*.
=====================
*/
static void R_ShadowCacheReuseReadOnly( viewDef_t* viewDef )
{
	shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
	int numSplits = 0;
	while( numSplits < SHADOWCACHE_MAX_CASCADES - 1 && viewDef->frustumSplitDistances[numSplits] != idMath::INFINITUM )
	{
		numSplits++;
	}
	skipSet.shadowMapSplits = numSplits;
	skipSet.shadowMapSplitFar = r_shadowMapSplitFar.GetFloat();
	skipSet.shadowMapSingleSide = r_shadowMapSingleSide.GetInteger();
	skipSet.shadowMapFrustumFOV = r_shadowMapFrustumFOV.GetFloat();
	skipSet.skipShadows = r_skipShadows.GetBool();
	skipSet.useShadowAtlas = r_useShadowAtlas.GetBool();
	skipSet.valid = true;

	if( skipSet.skipShadows || !skipSet.useShadowAtlas
			|| !globalImages->shadowCacheAtlasImage->IsLoaded()
			|| shadowCacheState.world != viewDef->renderWorld
			|| shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS - 1] != SHADOWCACHE_CELL )
	{
		return;
	}

	const int staticFrames = r_shadowCacheStaticFrames.GetInteger();
	const bool transientBypass = r_shadowCacheTransientBypass.GetBool();
	const float faceTan = idMath::Tan( skipSet.shadowMapFrustumFOV * idMath::PI / 360.0f ) * 1.01f;

	int maxOps = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->parallel || !R_ShadowCacheLightHasUnits( vLight )
				|| vLight->shadowLOD < 0 || vLight->shadowLOD >= MAX_SHADOWMAP_RESOLUTIONS )
		{
			continue;
		}
		const idRenderLightLocal* light = vLight->lightDef;
		if( light == NULL || light->index < 0 || light->index >= SHADOWCACHE_MAX_LIGHTS || light->uniqueId == 0 )
		{
			continue;
		}
		if( ( transientBypass && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
				|| light->transitionInteractionPending )
		{
			continue;
		}
		const shadowCacheLightRec_t& rec = shadowCacheState.recs[light->index];
		const int sides = R_ShadowCacheNumSides( vLight, skipSet );
		if( rec.uniqueId != light->uniqueId || !rec.valid || rec.repair
				|| rec.epoch != shadowCacheState.epoch || rec.size <= 0 || rec.wantSince != 0
				|| rec.numSides != sides || rec.size != shadowMapResolutions[vLight->shadowLOD]
				|| tr.frameCount - rec.shapeFrame < staticFrames )
		{
			continue;
		}
		int begin = 0, end = 0;
		bool touched = !R_ShadowCacheChangesSince( shadowCacheState.changes, rec.changesSeen, begin, end );
		for( int n = begin; n < end && !touched; n++ )
		{
			touched = light->globalLightBounds.IntersectsBounds( shadowCacheState.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )] );
		}
		if( touched || R_ShadowCacheDoorSignature( light ) != rec.doorSig )
		{
			continue;
		}
		maxOps += sides;
	}

	if( maxOps == 0 )
	{
		return;
	}

	shadowCacheOp_t* ops = ( shadowCacheOp_t* )R_FrameAlloc( maxOps * sizeof( ops[0] ) );
	int numEmitted = 0;

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->parallel || !R_ShadowCacheLightHasUnits( vLight )
				|| vLight->shadowLOD < 0 || vLight->shadowLOD >= MAX_SHADOWMAP_RESOLUTIONS )
		{
			continue;
		}
		const idRenderLightLocal* light = vLight->lightDef;
		if( light == NULL || light->index < 0 || light->index >= SHADOWCACHE_MAX_LIGHTS || light->uniqueId == 0 )
		{
			continue;
		}
		if( ( transientBypass && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
				|| light->transitionInteractionPending )
		{
			continue;
		}
		const shadowCacheLightRec_t& rec = shadowCacheState.recs[light->index];
		const int sides = R_ShadowCacheNumSides( vLight, skipSet );
		if( rec.uniqueId != light->uniqueId || !rec.valid || rec.repair
				|| rec.epoch != shadowCacheState.epoch || rec.size <= 0 || rec.wantSince != 0
				|| rec.numSides != sides || rec.size != shadowMapResolutions[vLight->shadowLOD]
				|| tr.frameCount - rec.shapeFrame < staticFrames )
		{
			continue;
		}
		int begin = 0, end = 0;
		bool touched = !R_ShadowCacheChangesSince( shadowCacheState.changes, rec.changesSeen, begin, end );
		for( int n = begin; n < end && !touched; n++ )
		{
			touched = light->globalLightBounds.IntersectsBounds( shadowCacheState.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )] );
		}
		if( touched || R_ShadowCacheDoorSignature( light ) != rec.doorSig )
		{
			continue;
		}

		vLight->shadowOp = numEmitted + 1;
		for( int i = 0; i < rec.numSides; i++ )
		{
			int cellX = 0, cellY = 0;
			R_ShadowCacheMortonDecode( rec.cell[i], cellX, cellY );

			shadowCacheOp_t& op = ops[numEmitted++];
			memset( &op, 0, sizeof( op ) );
			op.serial = rec.serial + i;
			op.target = -1;
			op.size = rec.size;
			op.x = ( short )( cellX * SHADOWCACHE_CELL );
			op.y = ( short )( cellY * SHADOWCACHE_CELL );
			op.flags = 0;
			op.pad = 0;
		}

		// Compute read-only caster bits for this reused local light against rec.heldThrough
		vLight->shadowCasterBits = NULL;
		vLight->numShadowCasterBits = 0;
		int numSurfs = 0;
		for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight )
		{
			numSurfs++;
		}
		if( numSurfs == 0 )
		{
			continue;
		}
		byte* bits = ( byte* )R_FrameAlloc( numSurfs );
		const bool cube = vLight->pointLight && skipSet.shadowMapSingleSide == -1;
		const int heldThrough = rec.heldThrough;
		byte activeSides = 0;
		const viewEntity_t* lastSpace = NULL;
		bool lastSpaceCacheable = false;
		bool lastSpaceIdentity3x3 = false;
		int index = 0;
		for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight, index++ )
		{
			const srfTriangles_t* tri = surf->frontEndGeo;
			if( tri == NULL || surf->space == NULL )
			{
				bits[index] = SCB_SIDE_MASK;
				activeSides |= SCB_SIDE_MASK;
				continue;
			}
			const idRenderEntityLocal* def = surf->space->entityDef;
			if( surf->space != lastSpace )
			{
				lastSpace = surf->space;
				const float* m = surf->space->modelMatrixRel;
				lastSpaceIdentity3x3 = ( m[0] == 1.0f && m[5] == 1.0f && m[10] == 1.0f
									  && m[1] == 0.0f && m[2] == 0.0f && m[4] == 0.0f
									  && m[6] == 0.0f && m[8] == 0.0f && m[9] == 0.0f );
				lastSpaceCacheable = ( def != NULL ) && R_ShadowCacheEntityCacheable( def )
									 && R_ShadowCacheInUnit( R_ShadowCacheLastChanged( def ), staticFrames, heldThrough );
			}
			const bool isStatic = lastSpaceCacheable && surf->material != NULL && R_ShadowCacheSurfaceCacheable( surf->material );
			if( isStatic )
			{
				bits[index] = SCB_STATIC | SCB_SIDE_MASK;
				continue;
			}

			byte reach = 1;
			if( cube )
			{
				reach = 0;
				idBounds box;
				if( lastSpaceIdentity3x3 && !tri->bounds.IsCleared() )
				{
					const float* m = surf->space->modelMatrixRel;
					const idVec3 t( m[12], m[13], m[14] );
					box[0] = tri->bounds[0] + t;
					box[1] = tri->bounds[1] + t;
				}
				else
				{
					idVec3 corners[8];
					tri->bounds.ToPoints( corners );
					box.Clear();
					for( int j = 0; j < 8; j++ )
					{
						idVec3 p;
						R_LocalPointToGlobal( surf->space->modelMatrixRel, corners[j], p );
						box.AddPoint( p );
					}
				}
				const idVec3 lo = box[0] - vLight->globalLightOrigin;
				const idVec3 hi = box[1] - vLight->globalLightOrigin;
				for( int axis = 0; axis < 3; axis++ )
				{
					const int u = ( axis + 1 ) % 3;
					const int v = ( axis + 2 ) % 3;
					const float along[2] = { hi[axis], -lo[axis] };
					for( int s = 0; s < 2; s++ )
					{
						const float halfWidth = along[s] * faceTan;
						if( along[s] > 0.0f && lo[u] <= halfWidth && hi[u] >= -halfWidth && lo[v] <= halfWidth && hi[v] >= -halfWidth )
						{
							reach |= ( byte )( 1 << ( axis * 2 + s ) );
						}
					}
				}
			}
			bits[index] = reach;
			activeSides |= ( byte )( reach & SCB_SIDE_MASK );
		}
		vLight->shadowCasterBits = bits;
		vLight->numShadowCasterBits = numSurfs;
		vLight->shadowActiveSides = activeSides;
	}

	viewDef->shadowOps = ops;
	viewDef->numShadowOps = numEmitted;
}

void R_ShadowCacheDecide()
{
	viewDef_t* viewDef = tr.viewDef;
	const int mode = r_shadowCache.GetInteger();

	// S3a: below mode 2 nothing is cached. The records are dropped ( the next mode-2 frame starts as a new map
	// does ), so the notify hooks return at once in modes 0 and 1
	if( mode < 2 && viewDef->isMainView && shadowCacheState.world != NULL )
	{
		shadowCacheState.world = NULL;
	}

	// only the main view places windows, plans and caches; WP-J25 hero mirror subviews reuse valid
	// local static maps strictly read-only when r_shadowCache >= 2 && r_shadowCacheReuse 1
	if( mode < 1 || !viewDef->isMainView || ( viewDef->renderView.rdflags & RDF_NOSHADOWS ) != 0 )
	{
		if( viewDef->isRefractMirror && mode >= 2 && r_shadowCacheReuse.GetBool()
				&& ( viewDef->renderView.rdflags & RDF_NOSHADOWS ) == 0 )
		{
			R_ShadowCacheReuseReadOnly( viewDef );
		}
		return;
	}

	// S2a: the snapshot the atlas pass obeys ( D36 ), then the plan ( it may change a light's shadowLOD )
	bool planned = false;
	if( mode >= 2 )
	{
		shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
		// the cascade count is the one R_SetupSplitFrustums gave this view ( frame data ), not a second read of the cvar
		int numSplits = 0;
		while( numSplits < SHADOWCACHE_MAX_CASCADES - 1 && viewDef->frustumSplitDistances[numSplits] != idMath::INFINITUM )
		{
			numSplits++;
		}
		skipSet.shadowMapSplits = numSplits;
		skipSet.shadowMapSplitFar = r_shadowMapSplitFar.GetFloat();
		skipSet.shadowMapSingleSide = r_shadowMapSingleSide.GetInteger();
		skipSet.shadowMapFrustumFOV = r_shadowMapFrustumFOV.GetFloat();
		skipSet.skipShadows = r_skipShadows.GetBool();
		skipSet.useShadowAtlas = r_useShadowAtlas.GetBool();
		skipSet.valid = true;

		// with shadows or the atlas off there is nothing to plan. The atlas pass itself reads these two cvars
		// live, like every other backend reader of them, so a toggle between the frontend and the backend cannot make
		// the backend disagree with itself; without a plan and bits it then simply draws as it did before S2a.
		// Nor is there anything to plan without the cache images: they get their textures only at mode 2
		// ( Image_intrinsic.cpp ), from R_ShadowCachePublish, between two frames. A view that finds none ( the
		// mode was raised inside this frame, after the publish ) is drawn without the cache; the next has them
		if( !skipSet.skipShadows && skipSet.useShadowAtlas && globalImages->shadowCacheAtlasImage->IsLoaded() )
		{
			R_ShadowCacheBeginView( viewDef );
			memset( &shadowCachePlan, 0, sizeof( shadowCachePlan ) );
			R_ShadowCachePlanAtlas( viewDef );
			planned = true;
		}
	}

	// S1: the primary sun's cascade windows
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->isPrimarySun && vLight->parallel && vLight->shadowLOD >= 0 )
		{
			R_ShadowCacheSunWindows( viewDef, vLight );
			break;
		}
	}

	if( !planned )
	{
		return;
	}

	// S2c: which units are cached this frame, and where their static maps live ( after the windows:
	// the sun is cached only with them; before the bits: they mark the static casters of cached lights )
	R_ShadowCacheEmitOps( viewDef );

	// S2a: the per-side bits of every caster ( after the windows: the sun's bits test them )
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( R_ShadowCacheLightHasUnits( vLight ) )
		{
			R_ShadowCacheCasterBits( viewDef, vLight );
		}
	}

	// S3b: the HUD's capacity line ( the TRACK S rows of Console.cpp )
	tr.pc.c_shadowCacheUnits = shadowCachePlan.ops;
	tr.pc.c_shadowCacheLightsBuilt = shadowCacheState.rebuilt + shadowCacheState.repaired;
	tr.pc.c_shadowCacheLightsWaiting = shadowCacheState.waiting;
	tr.pc.c_shadowCacheEvicted = shadowCacheState.evicted;
	tr.pc.c_shadowCacheCellsUsed = shadowCacheState.cellsUsed;
	tr.pc.c_shadowCacheCells = shadowCacheState.atlasCells;

	// S5: the HUD's decision line. Each cached unit of the view by its op, and the units of the lights drawn without the cache
	// ( N15: counted for the main view; reused + patched + rebuilt = the cached units above )
	int unitsReused = 0;
	int unitsPatched = 0;
	int unitsRebuilt = 0;
	int unitsUncached = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( !R_ShadowCacheLightHasUnits( vLight ) )
		{
			continue;
		}
		const int sides = R_ShadowCacheNumSides( vLight, viewDef->shadowSkipSet );
		if( vLight->shadowOp == 0 )
		{
			unitsUncached += sides;
			continue;
		}
		const shadowCacheOp_t* ops = &viewDef->shadowOps[vLight->shadowOp - 1];
		for( int i = 0; i < sides; i++ )
		{
			if( ( ops[i].flags & SCOP_REBUILD ) != 0 )
			{
				unitsRebuilt++;
			}
			else if( ( ops[i].flags & SCOP_SCROLL ) != 0 )
			{
				unitsPatched++;
			}
			else
			{
				unitsReused++;
			}
		}
	}
	tr.pc.c_shadowCacheUnitsReused = unitsReused;
	tr.pc.c_shadowCacheUnitsPatched = unitsPatched;
	tr.pc.c_shadowCacheUnitsRebuilt = unitsRebuilt;
	tr.pc.c_shadowCacheUnitsUncached = unitsUncached;
	tr.pc.c_shadowCacheCastersDrawn = shadowCachePlan.staticDrawn;
	tr.pc.c_shadowCacheChanges = shadowCacheState.changes.total - shadowCacheState.changesShown;
	tr.pc.c_shadowCacheLost = shadowCacheState.lost;
	tr.pc.c_shadowCacheBudgetUsed = shadowCacheState.costBuilt;
	tr.pc.c_shadowCacheBudget = r_shadowCacheBudget.GetInteger();
	shadowCacheState.changesShown = shadowCacheState.changes.total;

	if( r_shadowCacheLog.GetBool() && ( tr.frameCount & 63 ) == 0 )
	{
		common->Printf( "shadowCache: frame %d plan demoted %d dropped %d casters %d sides %d of %d ops %d uncached %d static %d active %d\n",
						tr.frameCount, shadowCachePlan.demoted, shadowCachePlan.dropped, shadowCachePlan.casters, shadowCachePlan.casterSides, shadowCachePlan.casterSidesAll,
						shadowCachePlan.ops, shadowCachePlan.uncachedLights, shadowCachePlan.staticSides, shadowCachePlan.activeSides );
		common->Printf( "shadowCache: frame %d lights reused %d rebuilt %d repaired %d waiting %d moving %d sun reused %d rebuilt %d scrolled %d | totals rebuilt %d repaired %d evicted %d changes %d epoch %d misses %d heals %d sun rebuilt %d scrolled %d\n",
						tr.frameCount, shadowCacheState.reused, shadowCacheState.rebuilt, shadowCacheState.repaired, shadowCacheState.waiting, shadowCacheState.moving,
						shadowCacheState.sunReused, shadowCacheState.sunRebuilt, shadowCacheState.sunScrolled,
						shadowCacheState.totalRebuilt, shadowCacheState.totalRepaired, shadowCacheState.totalEvicted, shadowCacheState.changes.total,
						shadowCacheState.epoch, ( int )shadowCacheState.missesSeen, ( int )shadowCacheState.healsPublished,
						shadowCacheState.totalSunRebuilt, shadowCacheState.totalSunScrolled );
		common->Printf( "shadowCache: frame %d places evicted %d turns %d cost %d cells %d of %d\n",
						tr.frameCount, shadowCacheState.evicted, shadowCacheState.turns, shadowCacheState.costBuilt, shadowCacheState.cellsUsed, shadowCacheState.atlasCells );
		// S5: the sun's repairs and additions; the totals since the map began
		common->Printf( "shadowCache: frame %d sun repaired %d added %d gather asked %d | totals sun repaired %d added %d lost %d gathers %d\n",
						tr.frameCount, shadowCacheState.sunRepaired, shadowCacheState.sunAdded, ( int )( shadowCacheState.sun.gatherAskedFrame == tr.frameCount ),
						shadowCacheState.totalSunRepaired, shadowCacheState.totalSunAdded, shadowCacheState.totalSunLost, shadowCacheState.totalSunGathers );
	}
}

void R_ShadowCachePublish()
{
	// called by the thread that executed the frame's commands, while the frontend's thread is idle ( D74 ):
	// the miss count and the ring of missed serials, so that the decide pass rebuilds only the maps that
	// were missed
	if( shadowCacheState.missesPublished != backEnd.shadowCacheMisses )
	{
		shadowCacheState.missesPublished = backEnd.shadowCacheMisses;
		memcpy( shadowCacheState.missedPublished, backEnd.shadowCacheMissed, sizeof( shadowCacheState.missedPublished ) );
	}
	shadowCacheState.healsPublished = backEnd.shadowCacheHeals;		// S4: for r_shadowCacheLog only
	// The cache images get their textures here when the mode is 2 and they have none ( the mode was raised, or
	// a reloadImages below mode 2 had given them back ): on the thread that makes every texture and between two
	// frames, so the frontend never reads an image while it is written. A render target is allocated without a
	// command list. Each of the six is asked: a debug bind ( testImage ) can have made one alone. The backend's
	// build stamps need no clearing: they are zero at the engine's start, and the reload that gives the images
	// back clears them ( ClearCaches )
	if( r_shadowCache.GetInteger() >= 2 )
	{
		int made = 0;
		const uint64 start = Sys_Microseconds();
		for( int i = -1; i < 5; i++ )
		{
			idImage* image = ( i < 0 ) ? globalImages->shadowCacheAtlasImage : globalImages->shadowCacheCascadeImage[i];
			if( !image->IsLoaded() )
			{
				image->ActuallyLoadImage( false, NULL );
				made++;
			}
		}
		if( made > 0 && r_shadowCacheLog.GetInteger() > 0 )
		{
			common->Printf( "shadowCache: cache images made ( %d of 6; an atlas of %d, cascade maps of %d ) in %d microseconds\n", made,
							globalImages->shadowCacheAtlasImage->GetUploadWidth(), globalImages->shadowCacheCascadeImage[0]->GetUploadWidth(), ( int )( Sys_Microseconds() - start ) );
		}
	}
}

void R_ShadowCacheNotifyEntity( const idRenderEntityLocal* def, const renderEntity_t* re, shadowCacheNotify_t op )
{
	shadowCacheState_t& s = shadowCacheState;
	if( s.world == NULL || def->world != s.world )
	{
		return;
	}
	// What the entity was until now ( def->parms is still the old description ): one that casts no shadow,
	// or is skinned, is in no static map. Only fields are read, never the model. An entity with a callback
	// is NOT left out: one that gained its callback on the fast path of UpdateEntityDef ( which reaches no
	// hook ) may still be in a map, and this call is then the first to know
	if( def->parms.noShadow || def->parms.joints != NULL ||
		( def->parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
	{
		return;
	}
	// An entity that was not static is in no static map: nothing to repair. Whether it could be cached at all
	// is NOT asked here: that test calls into the entity's model, which a FreeModel may already have deleted
	// ( R_CheckForEntityDefsUsingModel leaves the pointer ). EVERY update of an entity that was static is
	// recorded, also one that changes only a colour or a shader parameter: the engine moves
	// lastModifiedFrameNum on any update, and membership in a map is read from that stamp, so an update this
	// hook let pass would make the entity's next change invisible to it ( and every update frees the entity's
	// interactions, which alone can drop a noDynamicInteractions entity from the light's walk ). The history
	// cannot flood: after a recorded change the entity is not static again for the static interval
	if( !R_ShadowCacheIsStatic( tr.frameCount, R_ShadowCacheLastChanged( def ), r_shadowCacheStaticFrames.GetInteger() ) )
	{
		return;
	}
	// the bounds it was drawn into the maps with: after this call the engine forgets them
	R_ShadowCacheRecordChange( s.changes, def->globalReferenceBounds );
}

void R_ShadowCacheNotifyLight( const idRenderLightLocal* light, const renderLight_t* rl, shadowCacheNotify_t op )
{
	// the primary sun changed shape or is freed: none of its cascade maps stands
	if( shadowCacheState.world != NULL && light->world == shadowCacheState.world && shadowCacheState.sun.uniqueId != 0
			&& shadowCacheState.sun.uniqueId == light->uniqueId )
	{
		memset( &shadowCacheState.sun, 0, sizeof( shadowCacheState.sun ) );
	}
	shadowCacheState_t& s = shadowCacheState;
	if( s.world == NULL || light->world != s.world || light->index < 0 || light->index >= SHADOWCACHE_MAX_LIGHTS || light->uniqueId == 0 )
	{
		return;
	}
	shadowCacheLightRec_t& slot = s.recs[light->index];
	if( op == SC_FREE )
	{
		if( slot.uniqueId == light->uniqueId )
		{
			// the place is free at once: the frames in flight copy from it before any later frame draws into it
			// ( one queue, frames executed in order: S84 )
			R_ShadowCacheFreePlace( slot );
			memset( &slot, 0, sizeof( slot ) );
		}
		return;
	}
	if( r_shadowCacheTransientBypass.GetBool() && rl != NULL && ( rl->dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
	{
		if( slot.uniqueId == light->uniqueId )
		{
			R_ShadowCacheFreePlace( slot );
			memset( &slot, 0, sizeof( slot ) );
		}
		return;
	}
	shadowCacheLightRec_t* rec = R_ShadowCacheClaimRec( light );
	if( rec == NULL )
	{
		return;
	}
	// a change of shape ( the engine's own test sits above this call ): the maps are stale, and a light that
	// keeps changing is drawn uncached
	if( rec->valid )
	{
		rec->repair = true;
	}
	rec->valid = false;
	rec->shapeFrame = tr.frameCount;
}

void R_ShadowCacheInvalidateAll()
{
	// runs wherever R_FreeDerivedData and R_CheckForEntityDefsUsingModel run: a console command, a level load,
	// and game code freeing a model during a tic ( FreeModel ), always on the frontend's thread or while it is
	// stopped: one int, compared by every record and by the light jobs of the next frame
	shadowCacheState.epoch++;
}

// The shadow cache's debug-tools overlay; X0 lands it as a no-op and track S fills the body. S5: r_shadowCacheDebug, drawn by
// the backend's member, which holds the marks ( this runs on the backend's thread, inside its debug tools )
void R_ShadowCacheDebugTools( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( r_shadowCacheDebug.GetInteger() > 0 )
	{
		backEnd.ShadowCacheDebugDraw();
	}
}

