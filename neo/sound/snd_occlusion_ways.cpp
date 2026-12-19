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
#include "snd_roomflood.h"

extern idCVar s_np0Trace;

//puncho start - NPC: (NP-DESIGN r2 C) the dry's ways, off by default until the owner has heard package 1. 0: build 187's dry (the
// area flood's portal routes and the same-area wall rays). 1, latched only while s_acousticPlace is on (a bake with A's openings) and
// under the energy law: every occluded positional sound's dry is the power sum of its ways through the room flood's openings and a
// straight way through the walls, its image along the way's arrival at the way's full length. Not archived
idCVar s_occlusionWays( "s_occlusionWays", "1", CVAR_SOUND | CVAR_INTEGER, "1: the dry takes its ways through the bake's openings and a straight way through the walls (needs s_acousticPlace 1)", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
idCVar s_occlusionDirectReach( "s_occlusionDirectReach", "16", CVAR_SOUND | CVAR_FLOAT, "metres within which a sound of another room takes a straight way through the walls (s_occlusionWays)", 0.0f, 64.0f );
idCVar s_occlusionStraightTraces( "s_occlusionStraightTraces", "24", CVAR_SOUND | CVAR_INTEGER, "the straight ways' leg traces an update before the rest wait on their last result (s_occlusionWays): 0 no limit", 0, 100000 );
idCVar s_occlusionWaysFixture( "s_occlusionWaysFixture", "0", CVAR_SOUND | CVAR_INTEGER, "1: run the ways' leg fixtures once at the next update and clear it (s_occlusionWays)", 0, 1 );
idCVar s_occlusionEdgeFixture( "s_occlusionEdgeFixture", "0", CVAR_SOUND | CVAR_INTEGER, "1: run Stage D2 F1-F6 collision, Maekawa, fade, and memo-kind fixtures once and clear it", 0, 1 );
static const float	SND_WAYS_SLIDE_FULL = 48.0f;	// C2.2: the straight way weighs min( 1, least slide / 48 units )
//puncho - NPC: (C4) 320, not the design's 64: past a jamb at a 70 degree slant the direction to a point 64 units along turned the whole
// bend in 64 units of his walk (3 to 5 degrees an update) and the pan swung 0.33 walking and 0.50 running inside 100 ms (the gate 0.15);
// at 256 running still swung 0.153
static const float	SND_WAYS_IMAGE_ALONG = 320.0f;	// C4: the image's direction toward the point this far along the way from him
static const float	SND_WAYS_REACH_FLOOR = 8.0f;	// C6: metres the reach falls to while straight legs wait
static const uint32	SND_WAYS_WAIT_MAX = 6;		// C6: shrink reach proactively before waits reach 12 updates
static const int	SND_WAYS_PLAN_MAX = 256;	// C6: straight legs the plan ranks an update (past it: the oldest wait on)
static_assert( SND_WAYS_COUNT_PARTS <= 16, "NPC: the counts fit the member" );
//puncho end

//puncho start - NPC: (NP-DESIGN r2 section 5, C1 to C6) the dry's ways
/*
========================
idSoundOcclusion::BeginWays

Once a gated update, after BeginFrame and before the emitters: s_occlusionWays latched, on only while the place switch is (the
graph holds A's cross-zone openings), the bake armed and the energy law latched; else 187's dry, untouched. C1: the room flood from
P made here, before the emitters ask for it (BeginFrame's dirty reset forgot it on every walking update); the preparation's own
call then returns on the same P and stamp. C6: the straight legs' plan
========================
*/
void idSoundOcclusion::BeginWays( idSoundWorldLocal& world )
{
	waysPrevAsked = waysCounts[SND_WAYS_COUNT_ASKED];
	memset( waysCounts, 0, sizeof( waysCounts ) );
	waysOn = s_occlusionWays.GetInteger() == 1 && placeMode && RoomFloodOn() && acoustics != NULL && acoustics->IsArmed() &&
			 world.distanceLaw != SND_DISTANCE_MODE_STOCK && world.reverb.PlaceOn();
	if( s_occlusionEdgeFixture.GetInteger() != 0 && acoustics != NULL && acoustics->IsArmed() )
	{
		s_occlusionEdgeFixture.SetInteger( 0 );
		EdgeFixture( world );
	}
	if( !waysOn )
	{
		waysReachM = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
		return;
	}
	RefreshWalls( world );		// this update's leg update and budgets, before the plan reads them
	const float listener[3] = { world.listener.pos.x, world.listener.pos.y, world.listener.pos.z };
	const int P = world.reverb.PhysicalZone();
	PrepareRoomFlood( ( P >= 0 && P < numRouteRooms ) ? P : -1, world.listener.area, listener );
	PlanStraightLegs( world );
	if( s_occlusionWaysFixture.GetInteger() != 0 )
	{
		s_occlusionWaysFixture.SetInteger( 0 );
		WaysFixture( world );
	}
}

/*
========================
idSoundOcclusion::PlanStraightLegs

C6: the straight legs asked for in the last update ranked, those of a room with a weight (e above 0) first, then the oldest (a leg
never traced before any held one), a tie the nearer; granted in that order while their estimates (their last count, else 5 a
centre-only leg and 16 a full one) fit s_occlusionStraightTraces. CR3's legs keep s_occlusionRouteWallTraces alone. While a leg not
granted has waited past SND_WAYS_WAIT_MAX updates the reach falls by 1 m an update toward SND_WAYS_REACH_FLOOR, and climbs back by
1 m to s_occlusionDirectReach when none has, so the count asked follows the budget; no sound loses a way it has
========================
*/
struct sndStraightPlan_t
{
	float	distSqr;
	uint32	age;
	uint32	wait;		//puncho - NPC: updates since its asks began or its carry was traced, the later (the reach's trigger)
	int		emitter;
	int		estimate;
	int		first;
};
static ID_INLINE bool SndStraight_Before( const sndStraightPlan_t& a, const sndStraightPlan_t& b )
{
	// Fair aging: an adjacent-room leg (first == 1) preempts only while the other has not waited past SND_WAYS_WAIT_MAX.
	const bool aUrgent = ( a.wait > SND_WAYS_WAIT_MAX );
	const bool bUrgent = ( b.wait > SND_WAYS_WAIT_MAX );
	if( aUrgent != bUrgent )
	{
		return aUrgent;
	}
	if( !aUrgent && a.first != b.first )
	{
		return a.first > b.first;
	}
	if( a.age != b.age )
	{
		return a.age > b.age;
	}
	return a.distSqr < b.distSqr || ( a.distSqr == b.distSqr && a.emitter < b.emitter );
}

void idSoundOcclusion::PlanStraightLegs( idSoundWorldLocal& world )
{
	const float top = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
	if( waysPrevAsked <= 0 )
	{
		waysReachM = Min( waysReachM + 1.0f, top );
		return;
	}
	sndStraightPlan_t plan[SND_WAYS_PLAN_MAX];
	int numPlan = 0;
	for( int e = 0; e < world.emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = world.emitters[e];
		if( emitter->straightAsked == 0 || emitter->straightAsked + 1u != legUpdate )
		{
			continue;
		}
		const sndRouteLeg_t& c = emitter->straightCarry;
		// B1: carry matches only when recorded kind == requested kind.
		const bool held = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == emitter->straightKind;
		sndStraightPlan_t made;
		made.distSqr = emitter->straightDistSqr;
		made.age = held ? legUpdate - c.update : 0x7fffffffu;
		made.wait = legUpdate - Max( held ? c.update : 0u, emitter->straightSince );
		made.emitter = e;
		made.estimate = held ? Max( ( int )c.traces, 1 ) : ( ( emitter->straightKind == SND_LEG_CENTRE ) ? 5 : ( ( emitter->straightKind == SND_LEG_EDGE ) ? 29 : 16 ) );
		made.first = emitter->straightFirst;
		// the list kept sorted; full, the last ranked is dropped (it waits on)
		int at = numPlan;
		while( at > 0 && SndStraight_Before( made, plan[at - 1] ) )
		{
			at--;
		}
		if( at >= SND_WAYS_PLAN_MAX )
		{
			continue;
		}
		for( int k = Min( numPlan, SND_WAYS_PLAN_MAX - 1 ); k > at; k-- )
		{
			plan[k] = plan[k - 1];
		}
		plan[at] = made;
		numPlan = Min( numPlan + 1, SND_WAYS_PLAN_MAX );
	}
	int sum = 0;
	uint32 oldestWaiting = 0;
	for( int k = 0; k < numPlan; k++ )
	{
		const bool fits = ( straightBudget <= 0 ) || ( sum == 0 ) || ( sum + plan[k].estimate <= straightBudget );
		if( fits )
		{
			world.emitters[plan[k].emitter]->straightGranted = legUpdate;
			sum += plan[k].estimate;
			waysCounts[SND_WAYS_COUNT_GRANTED]++;
		}
		else
		{
			oldestWaiting = Max( oldestWaiting, plan[k].wait );
		}
	}
	waysReachM = ( oldestWaiting > SND_WAYS_WAIT_MAX ) ? Max( Min( waysReachM, top ) - 1.0f, Min( SND_WAYS_REACH_FLOOR, top ) ) :
				 Min( waysReachM + 1.0f, top );
}

// C2.1: the root label of a room flood label's chain (its hops 1 ancestor), that label's exit edge
static int SndWays_RootEdge( const sndRoomFloodState_t& st, const int label )
{
	int at = label;
	for( int steps = 0; at >= 0 && at < st.numLabels && st.labels[at].hops > 1 && st.labels[at].parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
	{
		at = st.labels[at].parent;
	}
	return ( at >= 0 && at < st.numLabels ) ? st.labels[at].exitEdge : -1;
}

// C2.1: a graph edge's doorway: its door record's portal when it names a used door (a double door's two records share it), else the
// edge itself (no two openings of a place but a door's twins survive A-r1), apart from the portals
int idSoundOcclusion::WaysDoorway( const int edge ) const
{
	const sndRoomFloodGraph_t& g = *roomGraph;
	if( edge < 0 || edge >= g.numEdges )
	{
		return -1;
	}
	//puncho - NPC: (C3) a shadowed record's opening is its portal's doorway too (UsedDoor): before, a double door's second record
	// fell to its own opening's number, so its way was not the first's twin and played beside it
	const int d = UsedDoor( g.door[edge] );
	if( d >= 0 )
	{
		return acoustics->GetDoors()[d].portal;
	}
	return 0x40000000 + Min( g.reverse[edge], edge );		// both directions of one opening alike
}

// C4: the image of a way whose length is lengthUnits: along the direction from the listener to the point SND_WAYS_IMAGE_ALONG units
// along it (past its first bend point, toward next, when that is nearer), at the way's whole length
static idVec3 SndWays_Image( const idVec3& listener, const idVec3& bend, const idVec3& next, const float lengthUnits )
{
	idVec3 first = bend - listener;
	const float firstLength = first.Normalize();
	idVec3 toward;
	if( firstLength >= SND_WAYS_IMAGE_ALONG )
	{
		toward = first;
	}
	else
	{
		idVec3 second = next - bend;
		const float secondLength = second.Normalize();
		const idVec3 at = bend + Min( SND_WAYS_IMAGE_ALONG - firstLength, secondLength ) * second;
		toward = at - listener;
		if( toward.Normalize() < SND_OCC_MIN_SEGMENT )
		{
			toward = ( firstLength >= SND_OCC_MIN_SEGMENT ) ? first : second;
		}
	}
	return listener + toward * lengthUnits;
}

/*
========================
idSoundOcclusion::RouteLegsRoom

CR3's legs (RouteLegs) on a way through the room flood's openings: the first leg from its exit point (moved SND_LEG_MOVE toward the
sound) to the sound, the last from the listener to its lastPoint, each over SND_WALL_NEAR, through RouteLeg under CR3's budget.
The carry entries are the emitter's, keyed by the room flood's exit and root edges as -2 - e, apart from the area flood's
========================
*/
void idSoundOcclusion::RouteLegsRoom( idSoundEmitterLocal& emitter, const sndRouteLabel_t& label, const idVec3& point, const idVec3& lastPoint,
									  const float bendAt[3], const int mask, const bool starting, int& held, float loss[3] )
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_LEGS ); )		//puncho - NPC: (C's cost)
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const sndRouteLabel_t* root = &label;
	for( int steps = 0; root->hops > 1 && root->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
	{
		root = &roomFlood->labels[root->parent];
	}
	const int exitKey = -2 - label.exitEdge;
	const int rootKey = -2 - root->exitEdge;
	int slot = -1;
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		const sndRouteLegCarry_t& c = emitter.legCarry[k];
		slot = ( ( held & BIT( k ) ) == 0 && c.exitEdge == exitKey && c.rootEdge == rootKey ) ? k : slot;
	}
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		sndRouteLegCarry_t& c = emitter.legCarry[k];
		if( ( held & BIT( k ) ) == 0 && c.exitEdge == exitKey )
		{
			slot = k;
			c.rootEdge = rootKey;
			memset( &c.leg[1], 0, sizeof( c.leg[1] ) );
		}
	}
	if( slot < 0 )
	{
		uint32 oldest = 0;
		for( int k = 0; k < 3; k++ )
		{
			const sndRouteLegCarry_t& c = emitter.legCarry[k];
			const uint32 newest = Max( c.leg[0].update, c.leg[1].update );
			if( ( held & BIT( k ) ) == 0 && ( slot < 0 || newest < oldest ) )
			{
				slot = k;
				oldest = newest;
			}
		}
		if( slot < 0 )
		{
			return;		// every entry held this update: at most 3 ways through openings
		}
		memset( &emitter.legCarry[slot], 0, sizeof( emitter.legCarry[slot] ) );
		emitter.legCarry[slot].exitEdge = exitKey;
		emitter.legCarry[slot].rootEdge = rootKey;
	}
	held |= BIT( slot );
	sndRouteLegCarry_t& carry = emitter.legCarry[slot];
	float mean[2];
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	if( ( mask & 1 ) != 0 )
	{
		idVec3 toSound = emitter.origin - point;
		const float length = toSound.Normalize();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( point + SND_LEG_MOVE * toSound, emitter.origin, world.renderWorld, starting, carry.leg[0], mean, fullKind ) == SND_LEG_LOSS )
		{
			SndLeg_Add( mean, bendAt, loss );
		}
	}
	if( ( mask & 2 ) != 0 )
	{
		const float length = ( lastPoint - world.listener.pos ).Length();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( world.listener.pos, lastPoint, world.renderWorld, starting, carry.leg[1], mean, fullKind ) == SND_LEG_LOSS )
		{
			float bendLast[3] = { bendAt[0], bendAt[1], bendAt[2] };
			if( label.hops > 1 )
			{
				// the flood's own turn at lastPoint: its hop-2 label's direction from the root's
				const sndRouteLabel_t* at = &label;
				for( int steps = 0; at->hops > 2 && at->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
				{
					at = &roomFlood->labels[at->parent];
				}
				bendLast[0] = bendLast[1] = bendLast[2] = 0.0f;
				if( at->parent >= 0 )
				{
					const sndRouteLabel_t& rootLabel = roomFlood->labels[at->parent];
					const idVec3 atPoint( at->point[0], at->point[1], at->point[2] );
					const idVec3 rootPoint( rootLabel.point[0], rootLabel.point[1], rootLabel.point[2] );
					if( ( atPoint - rootPoint ).Length() >= SND_OCC_MIN_SEGMENT )
					{
						Bend( idVec3( at->dirOut[0], at->dirOut[1], at->dirOut[2] ), idVec3( rootLabel.dirOut[0], rootLabel.dirOut[1], rootLabel.dirOut[2] ),
							  bendLast );
					}
				}
			}
			SndLeg_Add( mean, bendLast, loss );
		}
	}
}

/*
========================
idSoundOcclusion::ResolveWays

In place of ResolveEmitter while the ways are latched on (C2): a sound in P (or with no room by place) is the same-area sound it
always was, ResolveWalls' rays, unbudgeted, and seeds its straight leg's carry with their centre ray. Any other: its ways through
the openings, each of its room's settled labels of this update's room flood (at most 3), taken as a portal route is (the one-hop
point, the bend, CR3's legs, the clamp), and a straight way through the walls when it lies within the reach or its room has a
weight: its power times s = min( 1, the least slide of its one-hop ways / 48 units ), its leg centre-only beside an opening way, the
full leg with none, a leg that never answered no way. Each channel then picks and sums (ResolveChannelRoutes). The coupled path is
the dry's (no area flood: the sound's dry area is SND_ROOMLAW_AREA_STRAIGHT)
========================
*/
void idSoundOcclusion::ResolveWays( idSoundEmitterLocal& emitter, const int soundInArea, const float maxDistance )
{
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const float range = maxDistance * METERS_TO_DOOM;
	const idVec3& L = world.listener.pos;
	waysCounts[SND_WAYS_COUNT_RESOLVES]++;
	const float prevPortalLossDb = emitter.portalLossDb;
	const float prevPortalOcclusion = emitter.portalOcclusion;
	emitter.spatializedOrigin = emitter.origin;
	emitter.spatializedDistance = emitter.directDistance;
	emitter.portalLossDb = 0.0f;
	emitter.portalOcclusion = 0.0f;
	emitter.noPath = false;
	const int P = world.reverb.PhysicalZone();
	const int z = emitter.roomPlace;
	const bool occluded = ( soundInArea != -1 );		// E6: -1 when occlusion is off for it (or every area retry missed)
	const bool inP = !occluded || z < 0 || z >= numRouteRooms || z == P || !acoustics->IsArmed() || emitter.emitterId == world.listener.id;
	sndDistanceRoutes_t ways = {};
	int straightAt = -1;
	extern idCVar s_np0Trace;
	const bool print = s_np0Trace.GetInteger() == 1;
	float printS = -1.0f, printSlide = -1.0f;
	int printAnswer = -9;
	if( inP )
	{
		// the same-area sound: the walls' rays from him to it, as ResolveEmitter's (none for a sound with occlusion off)
		//puncho start - NPC: (C2.2, C's cost) a sound in P outside his area (P's rooms hold several areas: 187 traced its walls for his
		// area's sounds alone) has its walls' rays only while it can be heard (RouteHeard with no loss: its dry over -60 dB); one under
		// it plays as a sound with no wall, under -60 dB either way. The unbudgeted count was 187's +13.5 % on the walk (bar +10 %)
		bool inPHeard = true;
		if( occluded && soundInArea != world.listener.area )
		{
			float gainDb[MAX_CHANNELS_PER_EMITTER];
			const int gainTime = emitter.soundWorld->GetSoundTime();
			for( int i = 0; i < emitter.channels.Num(); i++ )
			{
				const idSoundChannel* chan = emitter.channels[i];
				float fadeDB = chan->parms.volume + chan->volumeFade.GetVolume( gainTime ) + world.volumeFade.GetVolume( gainTime ) +
							   world.pauseFade.GetVolume( gainTime ) + world.areaFade.GetVolume( gainTime );
				if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
				{
					fadeDB += world.soundClassFade[chan->parms.soundClass].GetVolume( gainTime );
				}
				gainDb[i] = fadeDB;
			}
			const float dUnits = ( emitter.origin - L ).Length();
			inPHeard = !SndWall_Finite( dUnits ) || RouteHeard( emitter, gainDb, dUnits, 0.0f );
		}
		//puncho end
		if( occluded && inPHeard )
		{
			emitter.roomDryArea = SND_ROOMLAW_AREA_STRAIGHT;
			waysCounts[SND_WAYS_COUNT_INP]++;
			if( soundInArea != world.listener.area )
			{
				// Stage C cost fix: multi-area emitters inside room P go through budgeted RouteLeg (quantized memo + carry)
				// instead of unbudgeted ResolveWalls (cuts +16.2 us mean / +100 us p99 walk regression).
				RefreshWalls( world );
				if( wallRays != 0 )
				{
					bool starting = false;
					for( int i = 0; i < emitter.channels.Num() && !starting; i++ )
					{
						const idSoundChannel* chan = emitter.channels[i];
						starting = ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 &&
								   !chan->excessDB.valid && ( !world.listenerCut || ( world.listenerCutReasons & LCUT_LOAD ) != 0 );
					}
					float mean[2] = { 0.0f, 0.0f };
					const int before = wallCounts[2];
					const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
					const bool hadRecentInP = ( emitter.straightCarry.update != 0 && emitter.straightCarry.seen == ( uint16 )( seenClock - 1u ) );
					const int ans = RouteLeg( L, emitter.origin, world.renderWorld, starting, emitter.straightCarry, mean, fullKind, -1 );
					waysCounts[SND_WAYS_COUNT_INPTRACES] += wallCounts[2] - before;
					if( ans == SND_LEG_LOSS )
					{
						SndWall_Fit( mean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
					}
					else if( ans == SND_LEG_NONE && !world.listenerCut && hadRecentInP )
					{
						// Preserve prior in-room occlusion across area-boundary crossings while the new full leg waits for budget.
						emitter.portalLossDb = prevPortalLossDb;
						emitter.portalOcclusion = prevPortalOcclusion;
					}
				}
			}
			else
			{
				const int before = wallCounts[2];
				const bool wallOk = ResolveWalls( emitter );
				const int made = wallCounts[2] - before;
				waysCounts[SND_WAYS_COUNT_INPTRACES] += made;
				// C2.2: the centre ray's part seeds the straight carry (on cache hits too so area crossings never lose it).
				if( wallOk )
				{
					sndRouteLeg_t& c = emitter.straightCarry;
					c.mean[0] = wallCentreFitted ? wallCentreMean[0] : 0.0f;
					c.mean[1] = wallCentreFitted ? wallCentreMean[1] : 0.0f;
					c.update = legUpdate;
					c.traces = ( uint8 )Min( Max( wallCentreTraces, 1 ), 255 );
					c.fitted = ( uint8 )( ( wallCentreFitted ? 1 : 0 ) | ( SND_LEG_CENTRE << 1 ) );
					c.seen = ( uint16 )seenClock;
				}
			}
		}
	}
	else
	{
		emitter.roomDryArea = SND_ROOMLAW_AREA_STRAIGHT;	// the coupled path is the dry's: PickFrom (the area flood) never runs
		emitter.spatializedDistance = range * DOOM_TO_METERS;
		emitter.noPath = true;
		const float lossLimit = GetMaxLossDb();
		const bool flood = roomFloodP >= 0 && roomFloodP == P && roomFloodStamp != 0 && roomFloodStamp == stamp;
		waysCounts[SND_WAYS_COUNT_NOFLOOD] += flood ? 0 : 1;
		// CR3's legs as ResolveEmitter takes them (ResolveEmitter's block, the same rules)
		int legMask = s_occlusionRouteWalls.GetInteger() & 3;
		RefreshWalls( world );
		legMask = ( wallRays != 0 ) ? legMask : 0;
		float legGainDb[MAX_CHANNELS_PER_EMITTER];
		bool legStarting = false;
		int legHeld = 0;
		const int legTime = emitter.soundWorld->GetSoundTime();
		for( int i = 0; i < emitter.channels.Num(); i++ )
		{
			const idSoundChannel* chan = emitter.channels[i];
			float fadeDB = chan->parms.volume;
			fadeDB += chan->volumeFade.GetVolume( legTime );
			fadeDB += world.volumeFade.GetVolume( legTime );
			fadeDB += world.pauseFade.GetVolume( legTime );
			fadeDB += world.areaFade.GetVolume( legTime );
			if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
			{
				fadeDB += world.soundClassFade[chan->parms.soundClass].GetVolume( legTime );
			}
			legGainDb[i] = fadeDB;
			legStarting = legStarting || ( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 &&
										   !chan->excessDB.valid && ( !world.listenerCut || ( world.listenerCutReasons & LCUT_LOAD ) != 0 ) );
		}
		// C2.1: the ways through openings, the room's settled labels (its flood extended to this sound's range first)
		float leastSlide = idMath::INFINITUM;
		int oneHop = 0;
		int twinExits[SND_ROOMFLOOD_SETTLED], twinRoots[SND_ROOMFLOOD_SETTLED], twinWays[SND_ROOMFLOOD_SETTLED];
		float twinSlides[SND_ROOMFLOOD_SETTLED], twinDists[SND_ROOMFLOOD_SETTLED];
		int numTwins = 0;
		if( flood && roomFlood->startRoom == P )
		{
			SndRoomFlood_Extend( *roomGraph, *roomFloodParms, *roomFlood, range, false );
			const int settled = acoustics->IsArmed() ? Min( ( int )roomFlood->numSettled[z], Min( GetRoutes(), SND_ROOMFLOOD_SETTLED ) ) : 0;
			for( int i = 0; i < settled; i++ )
			{
				const int index = roomFlood->settled[z * SND_ROOMFLOOD_SETTLED + i];
				if( index < 0 || index >= roomFlood->numLabels )
				{
					continue;
				}
				const sndRouteLabel_t& l = roomFlood->labels[index];
				if( !( l.dist < range ) || l.exitEdge < 0 || l.exitEdge >= roomGraph->numEdges )
				{
					continue;
				}
				idVec3 point( l.point[0], l.point[1], l.point[2] );
				idVec3 lastPoint( l.lastPoint[0], l.lastPoint[1], l.lastPoint[2] );
				idVec3 dirOut( l.dirOut[0], l.dirOut[1], l.dirOut[2] );
				float remaining = l.dist;
				float slide = idMath::INFINITUM;
				if( l.hops == 1 )
				{
					// the one-hop point: where the line from the sound to him crosses the opening's plane, slid into its winding (its slide
					// the distance it moved); with both on one side (a U-turn) the winding's point nearest him, or the sound, slide unbounded
					const sndRouteEdge_t& q = roomGraph->edges[l.exitEdge];
					const float d = roomGraph->planeDist[l.exitEdge];
					const float sideS = q.normal[0] * emitter.origin.x + q.normal[1] * emitter.origin.y + q.normal[2] * emitter.origin.z + d;
					const float sideL = q.normal[0] * L.x + q.normal[1] * L.y + q.normal[2] * L.z + d;
					const float scale = ( sideS != sideL ) ? sideS / ( sideS - sideL ) : 2.0f;
					float at[3];
					if( scale >= 0.0f && scale <= 1.0f )
					{
						const idVec3 cross = emitter.origin + scale * ( L - emitter.origin );
						at[0] = cross.x;
						at[1] = cross.y;
						at[2] = cross.z;
						SndRoomFlood_Slide( q, at );
						slide = ( idVec3( at[0], at[1], at[2] ) - cross ).Length();
					}
					else
					{
						const float from[3] = { ( scale > 1.0f ) ? L.x : emitter.origin.x, ( scale > 1.0f ) ? L.y : emitter.origin.y,
												( scale > 1.0f ) ? L.z : emitter.origin.z };
						SndRoomFlood_Nearest( q, d, from, at );
					}
					point.Set( at[0], at[1], at[2] );
					lastPoint = point;
					const idVec3 outgoing = L - point;
					remaining = outgoing.Length();
					if( remaining >= SND_OCC_MIN_SEGMENT )
					{
						dirOut = outgoing / remaining;
					}
				}
				idVec3 incoming = point - emitter.origin;
				const float segment = incoming.Length();
				const float distance = segment + remaining;
				if( !( distance < range ) )
				{
					continue;
				}
				//puncho - NPC: (C2.1) a double door's twins (two BAK_DOORS records on one portal, each its own opening since A-r1) are one
				// doorway: a way whose exit and root openings are the doorways of an earlier way's is that way again, not a second. The one
				// kept is the less slid (one hop: its winding holds his line), else the shorter; the least slide counts both (above)
				const int twinExit = WaysDoorway( l.exitEdge );
				const int twinRoot = WaysDoorway( SndWays_RootEdge( *roomFlood, index ) );
				int twinOf = -1;
				for( int t = 0; t < numTwins && twinOf < 0; t++ )
				{
					twinOf = ( twinExits[t] == twinExit && twinRoots[t] == twinRoot ) ? t : -1;
				}
				if( twinOf >= 0 && !( slide < twinSlides[twinOf] || ( slide == twinSlides[twinOf] && distance < twinDists[twinOf] ) ) )
				{
					if( l.hops == 1 )
					{
						leastSlide = Min( leastSlide, slide );
						oneHop++;
					}
					continue;
				}
				if( twinOf < 0 && ways.num >= 3 )
				{
					continue;
				}
				// B6: count one-hop slide ONLY for in-range openings that survive the 3-way cap.
				if( l.hops == 1 )
				{
					leastSlide = Min( leastSlide, slide );
					oneHop++;
				}
				float loss[3] = { l.loss[0], l.loss[1], l.loss[2] };
				float bendAt[3] = { 0.0f, 0.0f, 0.0f };
				if( segment >= SND_OCC_MIN_SEGMENT )
				{
					incoming /= segment;
					Bend( incoming, dirOut, loss );
					Bend( incoming, dirOut, bendAt );
				}
				const float bareLowDb = Min( loss[0], lossLimit );
				const float bareMidDb = Min( loss[1], lossLimit );
				if( legMask != 0 && RouteHeard( emitter, legGainDb, distance, bareLowDb ) )
				{
					RouteLegsRoom( emitter, l, point, lastPoint, bendAt, legMask, legStarting, legHeld, loss );
				}
				// C4: the image along the way's arrival, at its whole length: past lastPoint toward the next point on the way (the sound
				// for one hop, else the hop-2 label's point)
				idVec3 next = emitter.origin;
				if( l.hops == 2 )
				{
					//puncho - NPC: (C4) a two-hop way's second point for its image as the one-hop point is made, on the line from the sound to
					// the way's first point (lastPoint) and slid into the exit opening; the flood's own point on it knows no sound. Crossing
					// into the room between (P's change, alphalabs4 d8) the way becomes that room's one-hop way and the image turned 14 degrees
					// in an update (pan 0.29) from the flood's point to the sound's. The way's loss and length stay the flood's
					const sndRouteEdge_t& q = roomGraph->edges[l.exitEdge];
					const float d = roomGraph->planeDist[l.exitEdge];
					const float sideS = q.normal[0] * emitter.origin.x + q.normal[1] * emitter.origin.y + q.normal[2] * emitter.origin.z + d;
					const float sideF = q.normal[0] * lastPoint.x + q.normal[1] * lastPoint.y + q.normal[2] * lastPoint.z + d;
					const float scale = ( sideS != sideF ) ? sideS / ( sideS - sideF ) : 2.0f;
					float at[3];
					if( scale >= 0.0f && scale <= 1.0f )
					{
						const idVec3 cross = emitter.origin + scale * ( lastPoint - emitter.origin );
						at[0] = cross.x;
						at[1] = cross.y;
						at[2] = cross.z;
						SndRoomFlood_Slide( q, at );
					}
					else
					{
						const float from[3] = { ( scale > 1.0f ) ? lastPoint.x : emitter.origin.x, ( scale > 1.0f ) ? lastPoint.y : emitter.origin.y,
												( scale > 1.0f ) ? lastPoint.z : emitter.origin.z };
						SndRoomFlood_Nearest( q, d, from, at );
					}
					next.Set( at[0], at[1], at[2] );
				}
				else if( l.hops > 2 )
				{
					const sndRouteLabel_t* hop = &l;
					for( int steps = 0; hop->hops > 2 && hop->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
					{
						hop = &roomFlood->labels[hop->parent];
					}
					next.Set( hop->point[0], hop->point[1], hop->point[2] );
				}
				const idVec3 image = SndWays_Image( L, lastPoint, next, distance );
				int chain[SND_ROUTE_MAX_HOPS];
				int hops = 0;
				for( int at = index; at >= 0 && at < roomFlood->numLabels && hops < SND_ROUTE_MAX_HOPS; at = roomFlood->labels[at].parent )
				{
					chain[hops++] = -2 - roomFlood->labels[at].exitEdge;		// apart from the area flood's chains
				}
				static_assert( SND_DLROUTE_CHAIN_HOPS == SND_ROUTE_MAX_HOPS, "NPC: the intern keeps a whole room chain" );
				assert( twinOf >= 0 || ways.num < SND_DLROUTE_MAX );
				const int k = ( twinOf >= 0 ) ? twinWays[twinOf] : ways.num++;
				if( twinOf < 0 )
				{
					twinExits[numTwins] = twinExit;
					twinRoots[numTwins] = twinRoot;
					twinWays[numTwins++] = k;
					twinOf = numTwins - 1;
				}
				twinSlides[twinOf] = slide;
				twinDists[twinOf] = distance;
				ways.distM[k] = distance * DOOM_TO_METERS;
				ways.key[k] = SndDistanceRoute_InternChain( dlChains, chain, hops );
				ways.bareLowDb[k] = bareLowDb;
				ways.bareMidDb[k] = bareMidDb;
				for( int b = 0; b < 3; b++ )
				{
					ways.loss[k][b] = Min( loss[b], lossLimit );
					ways.lastPoint[k][b] = image[b];
				}
				waysCounts[SND_WAYS_COUNT_OPENWAYS]++;
			}
		}
		// C2.2: the straight way, within the reach or in a room with a weight
		const float eZ = world.reverb.RoomPlaceWeight( z );
		const float s = ( oneHop > 0 ) ? Min( 1.0f, leastSlide / SND_WAYS_SLIDE_FULL ) : 1.0f;
		const float dUnits = ( emitter.origin - L ).Length();
		printS = s;
		printSlide = ( oneHop > 0 ) ? Min( leastSlide, 9999.0f ) : -1.0f;
		//puncho - NPC: (C6) "no sound loses a way it has, its straight term only ages": a straight way that stood the update before stays
		// past a fallen reach (within s_occlusionDirectReach), its carry played and no leg asked; before, the reach's fall by 1 m dropped it
		// for an update and the image jumped (alphalabs4 d8, 6.8 degrees and 0.24 of pan)
		const float reachTop = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
		const bool inReach = emitter.directDistance < waysReachM || eZ > 0.0f;
		// B4: bound kept grace window (<= 8 updates) and never refresh straightHeld while kept, preventing infinite stale occlusion freeze.
		const bool kept = !inReach && emitter.straightHeld != 0 && legUpdate - emitter.straightHeld <= 8u && emitter.directDistance < reachTop;
		if( ( inReach || kept ) && s > 0.0f && SndWall_Finite( dUnits ) &&
				( legMask == 0 || RouteHeard( emitter, legGainDb, dUnits, 0.0f ) || ways.num == 0 ) )
		{
			const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
			const int kind = ( ways.num > 0 ) ? SND_LEG_CENTRE : fullKind;
			float mean[2] = { 0.0f, 0.0f };
			int answer = SND_LEG_CLEAR;
			// B3: trace straight legs down to 0.1 u (never skip thin walls or shut doors inside SND_WALL_NEAR = 16 u).
			if( wallRays != 0 && dUnits > 0.1f && kept )
			{
				const sndRouteLeg_t& c = emitter.straightCarry;
				const bool held = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == ( uint8 )kind;
				mean[0] = c.mean[0];
				mean[1] = c.mean[1];
				answer = held ? ( ( ( c.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
				waysCounts[SND_WAYS_COUNT_KEPT]++;
			}
			else if( wallRays != 0 && dUnits > 0.1f )
			{
				//puncho - NPC: (C6) a wait counts from the first ask of a run of asks (straightSince), not from an old carry's trace
				emitter.straightSince = ( emitter.straightAsked != 0 && emitter.straightAsked + 1u == legUpdate ) ? emitter.straightSince : legUpdate;
				emitter.straightAsked = legUpdate;
				emitter.straightDistSqr = dUnits * dUnits;
				emitter.straightFirst = ( eZ > 0.0f ) ? 1 : 0;
				emitter.straightKind = ( uint8 )kind;
				waysCounts[SND_WAYS_COUNT_ASKED]++;
				SND_OCC_MIXER_ONLY( const double straightCost = Sys_GetClockTicks(); )		//puncho - NPC: (C's cost)
				answer = RouteLeg( L, emitter.origin, world.renderWorld, legStarting, emitter.straightCarry, mean, kind,
								   ( emitter.straightGranted == legUpdate ) ? 1 : 0 );
				SND_OCC_MIXER_ONLY( SndCost_Add( SND_COST_STRAIGHT, straightCost ); )
				if( emitter.straightCarry.update != legUpdate )
				{
					// it waited (no trace, no memo answer): since its asks began or its carry was traced, the later
					const sndRouteLeg_t& c = emitter.straightCarry;
					const bool cMatch = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == ( uint8 )kind;
					const uint32 from = Max( cMatch ? c.update : 0u, emitter.straightSince );
					waysCounts[SND_WAYS_COUNT_OLDEST] = Max( waysCounts[SND_WAYS_COUNT_OLDEST], ( int )( legUpdate - from ) );
				}
			}
			printAnswer = answer;
			if( answer == SND_LEG_NONE )
			{
				waysCounts[SND_WAYS_COUNT_NONE]++;
			}
			else
			{
				if( !kept )
				{
					emitter.straightHeld = legUpdate;		// B4: refresh only on active in-reach evaluations
				}
				// its power times s: s 1 is the leg's loss, under it the way fades with the one-hop point's slide, 0 none
				const float weightDb = ( s < 1.0f ) ? -10.0f * log10f( s ) : 0.0f;
				const float legLoss[3] = { ( answer == SND_LEG_LOSS ) ? mean[0] : 0.0f, ( answer == SND_LEG_LOSS ) ? mean[1] : 0.0f,
										   ( answer == SND_LEG_LOSS ) ? mean[1] : 0.0f };
				assert( ways.num < SND_DLROUTE_MAX );
				const int k = ways.num++;
				straightAt = k;
				ways.distM[k] = emitter.directDistance;
				ways.key[k] = SND_DLROUTE_KEY_STRAIGHT;
				for( int b = 0; b < 3; b++ )
				{
					ways.loss[k][b] = Min( legLoss[b] + weightDb, lossLimit );
					ways.lastPoint[k][b] = emitter.origin[b];
				}
				ways.bareLowDb[k] = ways.loss[k][0];
				ways.bareMidDb[k] = ways.loss[k][1];
				waysCounts[SND_WAYS_COUNT_STRAIGHT]++;
			}
		}
		if( ways.num > 0 )
		{
			emitter.noPath = false;
			emitter.spatializedOrigin.Set( ways.lastPoint[0][0], ways.lastPoint[0][1], ways.lastPoint[0][2] );
			emitter.spatializedDistance = ways.distM[0];
		}
	}
	if( print && !inP )
	{
		char line[1024];
		int used = idStr::snPrintf( line, sizeof( line ), "NPC way t %d e %d z %d P %d ez %.3f reach %.1f s %.3f slide %.1f ans %d n %d", emitter.soundWorld->GetSoundTime(),
									emitter.index, z, P, world.reverb.RoomPlaceWeight( z ), waysReachM, printS, printSlide, printAnswer, ways.num );
		for( int k = 0; k < ways.num && used < ( int )sizeof( line ) - 96; k++ )
		{
			used += idStr::snPrintf( line + used, ( int )sizeof( line ) - used, " k %d %.2f %.2f %.2f img %.1f %.1f %.1f", ways.key[k], ways.distM[k],
									 ways.loss[k][0], ways.loss[k][1], ways.lastPoint[k][0], ways.lastPoint[k][1], ways.lastPoint[k][2] );
		}
		common->Printf( "%s\n", line );
	}
	if( acoustics->IsArmed() )
	{
		RaiseZoneRange( soundInArea, range );
	}
	// under the law each channel's own pick among the ways (a sound in P: the walls' fit, as a same-area sound's)
	emitter.ShareRoute( true, inP ? 0 : -1 );
	if( !inP && ways.num > 0 )
	{
		ResolveChannelRoutes( emitter, ways, straightAt );
	}
	if( logSlots != NULL )
	{
		assert( emitter.index >= 0 && emitter.index < numLogSlots );
		sndOccLogSlot_t& slot = logSlots[emitter.index];
		slot.owner = &emitter;
		slot.record.numRoutes = ( uint8 )ways.num;
		slot.record.flags = ( uint8 )( ( inP ? BIT( 0 ) : 0 ) | ( emitter.noPath ? BIT( 1 ) : 0 ) | ( roomFlood->capHit ? BIT( 2 ) : 0 ) );
		slot.record.pad = 0;
		for( int b = 0; b < 3; b++ )
		{
			slot.record.lossDb[b] = ( ways.num > 0 ) ? ways.loss[0][b] : 0.0f;
		}
		slot.frame = logFrame;
		slot.pad = 0;
	}
}

/*
========================
idSoundOcclusion::PrintWays

The NPC ways line (s_np0Trace, at the top of the world's update: the last update's counts): the switch, the reach, the resolves and
those with no room flood, the area flood's calls for a sound, the sounds in P and their rays' traces, the ways taken, the straight
legs (asked, granted, traced, their traces, waiting, the oldest, none, exempt), CR3's legs (traced, their traces, deferred, distinct
waiting, the oldest)
========================
*/
void idSoundOcclusion::PrintWays( const int soundTime ) const
{
	const int* c = waysCounts;
	//puncho - NPC: (C6) and the straight ways kept past a fallen reach, and the traces each budget counted (bud: the straight legs', CR3's;
	// a starting voice's traces and a memo's answers cost them nothing, so traces less bud is what went outside the budgets)
	common->Printf( "NPC ways t %d on %d reach %.1f res %d noflood %d area %d inP %d inPtr %d open %d str %d asked %d granted %d traced %d traces %d "
					"waiting %d oldest %d none %d exempt %d cr3 %d %d %d %d %d shut %d walls %d %d kept %d bud %d %d\n", soundTime, waysOn ? 1 : 0, waysReachM,
					c[SND_WAYS_COUNT_RESOLVES], c[SND_WAYS_COUNT_NOFLOOD], c[SND_WAYS_COUNT_AREAFLOOD], c[SND_WAYS_COUNT_INP],
					c[SND_WAYS_COUNT_INPTRACES], c[SND_WAYS_COUNT_OPENWAYS], c[SND_WAYS_COUNT_STRAIGHT], c[SND_WAYS_COUNT_ASKED],
					c[SND_WAYS_COUNT_GRANTED], c[SND_WAYS_COUNT_TRACED], c[SND_WAYS_COUNT_TRACES], c[SND_WAYS_COUNT_WAITING],
					c[SND_WAYS_COUNT_OLDEST], c[SND_WAYS_COUNT_NONE], c[SND_WAYS_COUNT_EXEMPT], legCounts[0], legCounts[2], legCounts[4],
					legWaiting, legOldest, numShutDoors, wallCounts[0], wallCounts[2], c[SND_WAYS_COUNT_KEPT], straightBudgetTraces, legBudgetTraces );
}

/*
========================
idSoundOcclusion::WaysFixture

RouteLeg's three answers and the memo's two kinds, on two pairs of ends from the listener: 48 units ahead of him at his height
(open air in a room) and 256 units under him (through the floor). Each line: the answer (-1 none, 0 clear, 1 loss), the traces, the
mean. 1: a carry never traced, not granted: none. 2: granted, the open pair: clear. 3: granted, the floor's: loss. 4, 5: the floor's
pair centre-only then full, both traced (two memo entries); 6, 7: both again not granted: each answered from its own entry
========================
*/
void idSoundOcclusion::WaysFixture( const idSoundWorldLocal& world )
{
	if( !waysOn )
	{
		common->Printf( "NPC fixture: the ways are off\n" );
		return;
	}
	RefreshWalls( world );
	const idVec3& L = world.listener.pos;
	const idVec3 forward = world.listener.axis[0];
	const idVec3 open = L + forward * 48.0f;
	const idVec3 floor = L - idVec3( 0.0f, 0.0f, 256.0f );
	struct fixtureCase_t
	{
		const char* name;
		idVec3 end;
		int kind;
		int grant;
		bool fresh;
	};
	const fixtureCase_t cases[7] =
	{
		{ "never traced, not granted", floor, SND_LEG_CENTRE, 0, true },
		{ "open, granted", open, SND_LEG_FULL, 1, true },
		{ "floor, granted", floor, SND_LEG_FULL, 1, true },
		{ "floor centre-only, granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_CENTRE, 1, true },
		{ "floor full, granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_FULL, 1, true },
		{ "floor centre-only again, not granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_CENTRE, 0, true },
		{ "floor full again, not granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_FULL, 0, true }
	};
	for( int i = 0; i < 7; i++ )
	{
		sndRouteLeg_t carry;
		memset( &carry, 0, sizeof( carry ) );
		const int before = waysCounts[SND_WAYS_COUNT_TRACES];
		float mean[2] = { -1.0f, -1.0f };
		// the first case's ends are their own (a hash no other case shares), so no memo entry answers it
		const idVec3 end = ( i == 0 ) ? cases[i].end + idVec3( 0.5f, 0.25f, 0.0f ) : cases[i].end;
		const int answer = RouteLeg( L, end, world.renderWorld, false, carry, mean, cases[i].kind, cases[i].grant );
		common->Printf( "NPC fixture %d %s: kind %d grant %d answer %d traces %d mean %.3f %.3f held %d\n", i + 1, cases[i].name, cases[i].kind, cases[i].grant,
						answer, waysCounts[SND_WAYS_COUNT_TRACES] - before, mean[0], mean[1], ( carry.update != 0 ) ? 1 : 0 );
	}
}

/*
========================
idSoundOcclusion::EdgeFixture

//puncho - NPD: (NP-DESIGN r2 section 6) proves F1-F6 collision facts on npd_fix.map, F1 1-unit grazing sweep,
60..100 u fade sweep (<= 1 dB/u), Maekawa math unit table, and wallMemo kind=0/1/2 isolation.
========================
*/
void idSoundOcclusion::EdgeFixture( const idSoundWorldLocal& world )
{
	RefreshWalls( world );
	int savedWallCounts[4], savedWaysCounts[16];
	memcpy( savedWallCounts, wallCounts, sizeof( savedWallCounts ) );
	memcpy( savedWaysCounts, waysCounts, sizeof( savedWaysCounts ) );
	const int savedStraightTraces = straightBudgetTraces;
	const int savedPts = wallPointTests, savedProbes = wallEdgeProbes, savedChecks = wallEdgeChecks, savedFound = wallEdgeFound;
	common->Printf( "=== NPD EdgeFixture BEGIN (statics=%d wallStatics=%d edge=%d) ===\n",
		acoustics->NumPlacedStatics(), wallStatics ? 1 : 0, wallEdge );

	// 1. Pure Maekawa math fixture (N = 0, 0.05, 0.1, 1, 10, cap)
	static const float testN[6] = { 0.0f, 0.05f, 0.1f, 1.0f, 10.0f, 100.0f };
	for( int i = 0; i < 6; i++ )
	{
		const float lambda = 0.86f;
		const float deltaM = 0.5f * testN[i] * lambda;
		const float d = SndWall_MaekawaLoss( deltaM, lambda );
		common->Printf( "NPD math N=%.2f deltaM=%.4f D=%.4f dB\n", testN[i], deltaM, d );
	}
	// Negative loss floor check: 2 dB glass + grazing edge (D=0) must clamp >= 0 dB
	{
		const float glass[2] = { 2.0f, 2.0f };
		float out[2] = { -1.0f, -1.0f };
		const bool ok = SndWall_CombineEdge( glass, 0.0f, 10.0f, 60.0f, out );
		common->Printf( "NPD floor_check ok=%d loss=%.4f %.4f (>=0 PASS=%d)\n", ok ? 1 : 0, out[0], out[1], ( ok && out[0] >= 0.0f && out[1] >= 0.0f ) ? 1 : 0 );
	}

	// 2. F1-F6 live CM + SndStatics_Translation + WallAir + WallEdgeProbe cases on npd_fix.map
	struct fCase_t
	{
		const char* name;
		idVec3		L;
		idVec3		S;
	};
	const fCase_t fCases[7] =
	{
		{ "F1_free_brush",		idVec3( 256.0f, 420.0f, 64.0f ),	idVec3( 256.0f, 604.0f, 64.0f ) },
		{ "F2_abut_seam",		idVec3( 638.0f, 420.0f, 64.0f ),	idVec3( 638.0f, 604.0f, 64.0f ) },
		{ "F3_static_on_wall",	idVec3( 1216.0f, 420.0f, 160.0f ),	idVec3( 1216.0f, 620.0f, 160.0f ) },
		{ "F4_depthless_sheet",	idVec3( 1568.0f, 420.0f, 64.0f ),	idVec3( 1568.0f, 604.0f, 64.0f ) },
		{ "F5_patch_column",	idVec3( 1776.0f, 400.0f, 64.0f ),	idVec3( 1776.0f, 624.0f, 64.0f ) },
		{ "F6_outer_void_mid",	idVec3( 256.0f, 96.0f, 64.0f ),		idVec3( 256.0f, -96.0f, 64.0f ) },
		{ "F6_outer_void_low",	idVec3( 256.0f, 96.0f, 32.0f ),		idVec3( 256.0f, -96.0f, 32.0f ) },
	};
	for( int i = 0; i < 7; i++ )
	{
		const int t0 = wallCounts[2], p0 = wallPointTests, pr0 = wallEdgeProbes, ch0 = wallEdgeChecks, f0 = wallEdgeFound;
		idVec3 dir = fCases[i].S - fCases[i].L;
		dir.Normalize();
		wallDoorsGathered = 0;
		wallGathered = -1;
		float throughLoss[2] = {};
		int hits = 0;
		sndWallFirstRun_t fr;
		const bool held = WallRay( fCases[i].L, fCases[i].S, fCases[i].S, world.renderWorld, throughLoss, hits, &fr );
		const idVec3 P0 = fr.H - fr.n * Max( 1.0f, fr.t * 0.5f );
		const bool airP0 = fr.valid ? WallAir( P0 ) : true;
		// Do not count the diagnostic airP0 call in the leg's point test budget
		if( fr.valid ) { wallPointTests--; }
		float mean[2] = { 0.0f, 0.0f };
		bool fitted = false;
		common->Printf( "NPD %s: held=%d hits=%d frValid=%d hasExit=%d H(%.1f %.1f %.1f) n(%.2f %.2f %.2f) t=%.2f airP0=%d through=(%.2f %.2f)\n",
			fCases[i].name, held ? 1 : 0, hits, fr.valid ? 1 : 0, fr.hasExit ? 1 : 0,
			fr.H.x, fr.H.y, fr.H.z, fr.n.x, fr.n.y, fr.n.z, fr.t, airP0 ? 1 : 0, throughLoss[0], throughLoss[1] );
		if( held && hits > 0 && fr.valid )
		{
			fitted = WallEdgeProbe( fCases[i].L, fCases[i].S, fCases[i].S, dir, fr, throughLoss, world.renderWorld, mean, true );
		}
		common->Printf( "  => %s RESULT: fitted=%d found=%d mean=(%.3f %.3f) traces=%d pts=%d probes=%d checks=%d\n",
			fCases[i].name, fitted ? 1 : 0, wallEdgeFound - f0, mean[0], mean[1],
			wallCounts[2] - t0, wallPointTests - p0, wallEdgeProbes - pr0, wallEdgeChecks - ch0 );
	}

	// 3. F1 grazing sweep: listener rises 1 u at a time z = 112..134 across top edge z = 128 (S fixed at z = 112)
	{
		float maxStepL = 0.0f, maxStepM = 0.0f, prevL = -1.0f, prevM = -1.0f;
		bool anyNeg = false;
		for( int z = 112; z <= 134; z++ )
		{
			bool blocked = false;
			float mean[2] = { 0.0f, 0.0f };
			const bool fit = WallLeg( idVec3( 256.0f, 420.0f, ( float )z ), idVec3( 256.0f, 604.0f, 112.0f ),
				idVec3( 256.0f, 604.0f, 112.0f ), world.renderWorld, blocked, mean, SND_LEG_EDGE );
			const float l0 = fit ? mean[0] : 0.0f;
			const float l1 = fit ? mean[1] : 0.0f;
			if( l0 < 0.0f || l1 < 0.0f ) { anyNeg = true; }
			if( prevL >= 0.0f )
			{
				maxStepL = Max( maxStepL, idMath::Fabs( l0 - prevL ) );
				maxStepM = Max( maxStepM, idMath::Fabs( l1 - prevM ) );
			}
			if( z == 112 || z == 124 || z == 127 || z == 128 || z == 129 || z == 134 )
			{
				common->Printf( "NPD F1_graze z=%d blocked=%d loss=(%.3f %.3f)\n", z, blocked ? 1 : 0, l0, l1 );
			}
			prevL = l0;
			prevM = l1;
		}
		common->Printf( "NPD F1_graze summary: maxStepL=%.3f maxStepM=%.3f anyNeg=%d\n", maxStepL, maxStepM, anyNeg ? 1 : 0 );
	}

	// 4. Fade sweep 60..100 u from F1 top edge z=128 (L.z = S.z = 68 down to 28, 1 u steps -> dLine = 60..100 u)
	{
		float maxStepL = 0.0f, maxStepM = 0.0f, prevL = -1.0f, prevM = -1.0f;
		int maxTraces = 0, maxPts = 0;
		for( int d = 60; d <= 100; d++ )
		{
			const float z = 128.0f - ( float )d;
			const int t0 = wallCounts[2], p0 = wallPointTests;
			bool blocked = false;
			float mean[2] = { 0.0f, 0.0f };
			const bool fit = WallLeg( idVec3( 256.0f, 420.0f, z ), idVec3( 256.0f, 604.0f, z ),
				idVec3( 256.0f, 604.0f, z ), world.renderWorld, blocked, mean, SND_LEG_EDGE );
			maxTraces = Max( maxTraces, wallCounts[2] - t0 );
			maxPts = Max( maxPts, wallPointTests - p0 );
			const float l0 = fit ? mean[0] : 0.0f;
			const float l1 = fit ? mean[1] : 0.0f;
			if( prevL >= 0.0f )
			{
				maxStepL = Max( maxStepL, idMath::Fabs( l0 - prevL ) );
				maxStepM = Max( maxStepM, idMath::Fabs( l1 - prevM ) );
			}
			if( d == 60 || d == 72 || d == 84 || d == 95 || d == 96 || d == 100 )
			{
				common->Printf( "NPD fade d=%du loss=(%.3f %.3f) traces=%d pts=%d\n", d, l0, l1, wallCounts[2] - t0, wallPointTests - p0 );
			}
			prevL = l0;
			prevM = l1;
		}
		common->Printf( "NPD fade summary (60..100u): maxStepL=%.3f dB/u maxStepM=%.3f dB/u maxTraces=%d maxPts=%d (PASS=%d)\n",
			maxStepL, maxStepM, maxTraces, maxPts, ( maxStepL <= 1.0f && maxStepM <= 1.0f && maxTraces <= 16 && maxPts <= 12 ) ? 1 : 0 );
	}

	// 5. wallMemo kind=0 / kind=1 / kind=2 isolation on the exact same F1 endpoints
	{
		const idVec3 L( 256.0f, 420.0f, 64.0f ), S( 256.0f, 604.0f, 64.0f );
		const int savedEdge = wallEdge;
		wallEdge = 1; // so SND_LEG_FULL runs legacy 4-ray while SND_LEG_EDGE forces D2
		float mCentre[2] = {}, mFull[2] = {}, mEdge[2] = {};
		float mCentre2[2] = {}, mFull2[2] = {}, mEdge2[2] = {};
		sndRouteLeg_t c0, c1, c2;
		memset( &c0, 0, sizeof( c0 ) );
		memset( &c1, 0, sizeof( c1 ) );
		memset( &c2, 0, sizeof( c2 ) );
		const int aC = RouteLeg( L, S, world.renderWorld, true, c0, mCentre, SND_LEG_CENTRE, 1 );
		const int aF = RouteLeg( L, S, world.renderWorld, true, c1, mFull, SND_LEG_FULL, 1 );
		const int aE = RouteLeg( L, S, world.renderWorld, true, c2, mEdge, SND_LEG_EDGE, 1 );
		// Second lookups with fresh carries must hit their own memo entries with 0 new traces!
		const int trBefore = waysCounts[SND_WAYS_COUNT_TRACES];
		sndRouteLeg_t d0, d1, d2;
		memset( &d0, 0, sizeof( d0 ) );
		memset( &d1, 0, sizeof( d1 ) );
		memset( &d2, 0, sizeof( d2 ) );
		const int aC2 = RouteLeg( L, S, world.renderWorld, false, d0, mCentre2, SND_LEG_CENTRE, 0 );
		const int aF2 = RouteLeg( L, S, world.renderWorld, false, d1, mFull2, SND_LEG_FULL, 0 );
		const int aE2 = RouteLeg( L, S, world.renderWorld, false, d2, mEdge2, SND_LEG_EDGE, 0 );
		const int trDelta = waysCounts[SND_WAYS_COUNT_TRACES] - trBefore;
		wallEdge = savedEdge;
		const bool isoPass = ( aC == aC2 && aF == aF2 && aE == aE2 && trDelta == 0 &&
			idMath::Fabs( mCentre[0] - mCentre2[0] ) < 1e-4f &&
			idMath::Fabs( mFull[0] - mFull2[0] ) < 1e-4f &&
			idMath::Fabs( mEdge[0] - mEdge2[0] ) < 1e-4f &&
			idMath::Fabs( mCentre[0] - mEdge[0] ) > 0.5f );
		common->Printf( "NPD memo_iso: centre=(%.2f %.2f) full=(%.2f %.2f) edge=(%.2f %.2f) rehitTraces=%d PASS=%d\n",
			mCentre[0], mCentre[1], mFull[0], mFull[1], mEdge[0], mEdge[1], trDelta, isoPass ? 1 : 0 );
	}
	memcpy( wallCounts, savedWallCounts, sizeof( savedWallCounts ) );
	memcpy( waysCounts, savedWaysCounts, sizeof( savedWaysCounts ) );
	straightBudgetTraces = savedStraightTraces;
	wallPointTests = savedPts;
	wallEdgeProbes = savedProbes;
	wallEdgeChecks = savedChecks;
	wallEdgeFound = savedFound;
	common->Printf( "=== NPD EdgeFixture END ===\n" );
}
//puncho end

#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
static const float	SND_ROUTE_DUMP_RANGE = 512.0f;		// R-R3-15, units: a zone's range with no channel and no route
/*
========================
SndRouteDump_Add

R-R3-16: appends to one record of the route dump (a record is one console line, at most 4,095 characters).
========================
*/
static void SndRouteDump_Add( char* line, const int size, VERIFY_FORMAT_STRING const char* fmt, ... )
{
	const int length = idStr::Length( line );
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( line + length, size - length, fmt, args );
	va_end( args );
}

/*
========================
SndRouteDump_Floats

Each float as its decimal, which nine digits bring back to the same float, then its bits: the replay holds the one to
the other (SR3a2-8). A NULL name continues the field before.
========================
*/
static void SndRouteDump_Floats( char* line, const int size, const char* name, const float* values, const int count )
{
	if( name != NULL )
	{
		SndRouteDump_Add( line, size, " %s", name );
	}
	for( int i = 0; i < count; i++ )
	{
		unsigned int bits;
		memcpy( &bits, &values[i], sizeof( bits ) );
		SndRouteDump_Add( line, size, " %.9g %08x", values[i], bits );
	}
}

/*
========================
SndRouteDump_Zone

One zone's records: zone, in (every input scalar), cand (the candidates in order, 64 a record), label (each label the
core can read: every candidate's chain up to SND_ROUTE_MAX_HOPS parents, the last one's dist included), edge (those
labels' exit edges), areazone (their areas and the edges' other areas), out (every output), coef (inputs and result).
The snapshot holds SND_ROUTE_MAX_LABELS labels with one exit edge each, so no zone needs more than 1,024 labels or 1,024
edges and the dump never prints R-R3-16's truncated record.
========================
*/
static void SndRouteDump_Zone( const sndRouteTrace_t& trace, const sndRouteOut_t& out, const float collected, const float muffle,
							   const float minCutoff )
{
	const sndRouteIn_t& in = trace.in;
	char line[2048];
	line[0] = '\0';
	SndRouteDump_Add( line, sizeof( line ), "zone %d", in.zone );
	SndRouteDump_Floats( line, sizeof( line ), "collected", &collected, 1 );
	common->Printf( "%s\n", line );

	line[0] = '\0';
	SndRouteDump_Add( line, sizeof( line ), "in zone %d numLabels %d numEdges %d numAreas %d numCandidates %d", in.zone, in.numLabels,
					  in.numEdges, in.numAreas, in.numCandidates );
	SndRouteDump_Floats( line, sizeof( line ), "range", &in.range, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "listener", in.listener, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "aperture", &in.aperture, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "heldDir", in.heldDir, 3 );
	SndRouteDump_Add( line, sizeof( line ), " hasHeld %d", in.hasHeld ? 1 : 0 );
	common->Printf( "%s\n", line );
	for( int i = 0; i < in.numCandidates; i += 64 )
	{
		idStr::Copynz( line, "cand", sizeof( line ) );
		for( int k = i; k < in.numCandidates && k < i + 64; k++ )
		{
			SndRouteDump_Add( line, sizeof( line ), " %d", in.candidates[k] );
		}
		common->Printf( "%s\n", line );
	}

	// the labels the core can read, ascending: each candidate, its parents as far as the core walks them, and the parent
	// whose dist the last one's opening reads
	const int maxLabels = Min( in.numLabels, SND_ROUTE_CORE_MAX_LABELS );
	bool marked[SND_ROUTE_CORE_MAX_LABELS];
	memset( marked, 0, sizeof( marked ) );
	for( int i = 0; i < in.numCandidates; i++ )
	{
		for( int at = in.candidates[i], steps = 0; at >= 0 && at < maxLabels && steps <= SND_ROUTE_MAX_HOPS; at = in.labels[at].parent, steps++ )
		{
			marked[at] = true;
		}
	}
	int edgeList[SND_ROUTE_CORE_MAX_LABELS];
	int numEdgeList = 0;
	int areaList[2 * SND_ROUTE_CORE_MAX_LABELS];
	int numAreaList = 0;
	for( int l = 0; l < maxLabels; l++ )
	{
		if( !marked[l] )
		{
			continue;
		}
		const sndRouteLabel_t& c = in.labels[l];
		idStr::snPrintf( line, sizeof( line ), "label %d", l );
		SndRouteDump_Floats( line, sizeof( line ), "point", c.point, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "dirOut", c.dirOut, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "lastPoint", c.lastPoint, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "dist", &c.dist, 1 );
		SndRouteDump_Floats( line, sizeof( line ), "loss", c.loss, 3 );
		SndRouteDump_Add( line, sizeof( line ), " area %d exitEdge %d parent %d hops %d pad %d", c.area, c.exitEdge, c.parent, c.hops, c.pad );
		common->Printf( "%s\n", line );
		if( c.exitEdge >= 0 && c.exitEdge < in.numEdges && numEdgeList < SND_ROUTE_CORE_MAX_LABELS )
		{
			edgeList[numEdgeList++] = c.exitEdge;
		}
		if( c.area >= 0 && c.area < in.numAreas && numAreaList < 2 * SND_ROUTE_CORE_MAX_LABELS )
		{
			areaList[numAreaList++] = c.area;
		}
	}
	idSort_QuickDefault< int >().Sort( edgeList, numEdgeList );
	for( int i = 0; i < numEdgeList; i++ )
	{
		if( i > 0 && edgeList[i] == edgeList[i - 1] )
		{
			continue;
		}
		const sndRouteEdge_t& e = in.edges[ edgeList[i] ];
		idStr::snPrintf( line, sizeof( line ), "edge %d otherArea %d numPoints %d", edgeList[i], e.otherArea, e.numPoints );
		SndRouteDump_Floats( line, sizeof( line ), "areaM2", &e.areaM2, 1 );
		SndRouteDump_Floats( line, sizeof( line ), "normal", e.normal, 3 );
		// AXR3-7: point by point, each its three components, all SND_ROUTE_MAX_POINTS of them in the record
		SndRouteDump_Add( line, sizeof( line ), " points" );
		for( int p = 0; p < SND_ROUTE_MAX_POINTS; p++ )
		{
			SndRouteDump_Floats( line, sizeof( line ), NULL, e.points[p], 3 );
		}
		common->Printf( "%s\n", line );
		if( e.otherArea >= 0 && e.otherArea < in.numAreas && numAreaList < 2 * SND_ROUTE_CORE_MAX_LABELS )
		{
			areaList[numAreaList++] = e.otherArea;
		}
	}
	idSort_QuickDefault< int >().Sort( areaList, numAreaList );
	for( int i = 0; i < numAreaList; i++ )
	{
		if( i == 0 || areaList[i] != areaList[i - 1] )
		{
			common->Printf( "areazone %d %d\n", areaList[i], in.zoneOfArea[ areaList[i] ] );
		}
	}

	idStr::snPrintf( line, sizeof( line ), "out zone %d return %d valid %d numGroups %d label %d", in.zone, trace.result, out.valid,
					 out.numGroups, out.label );
	SndRouteDump_Floats( line, sizeof( line ), "length", &out.length, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "energy", out.energy, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "target", out.target, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "alpha", &out.alpha, 1 );
	SndRouteDump_Add( line, sizeof( line ), " rootEdge %d", out.rootEdge );
	common->Printf( "%s\n", line );

	const float coefficient = SndRoute_Coefficient( out.energy, muffle, minCutoff, false );
	idStr::Copynz( line, "coef", sizeof( line ) );
	SndRouteDump_Floats( line, sizeof( line ), "energy", out.energy, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "muffle", &muffle, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "minCutoff", &minCutoff, 1 );
	SndRouteDump_Add( line, sizeof( line ), " suit 0" );
	SndRouteDump_Floats( line, sizeof( line ), "result", &coefficient, 1 );
	common->Printf( "%s\n", line );
}

/*
========================
idSoundOcclusion::ListRoomRoutes

R-R3-16, s_listRoomRoutes [aperture], between updates on the main thread: prepares to the largest range collected (at
least 512 units), resolves each zone with its own range (its collected one, at least 512) and prints one versioned
snapshot for TOOLS/conv/roomroute --replay: a header, each zone's records, an end record. The listener is the flood's,
the one its labels were made for. The dump captures nothing: it prints from the snapshot. After the snapshot one cost
record (DR-479), which the replay skips, in microseconds of Sys_GetClockTicks: the preparation's wall time; then every
zone's call as production makes it (trace NULL), one after another right after the preparation, total and largest;
then the candidate collection alone, each zone once more. Only then are the zones traced and printed (AXR3-6).
========================
*/
void idSoundOcclusion::ListRoomRoutes( idSoundWorldLocal& world, const float aperture )
{
	idSoundOcclusion* occ = world.occlusion;
	if( occ == NULL || !occ->acoustics->IsArmed() )
	{
		common->Printf( "s_listRoomRoutes: %s\n", ( occ == NULL ) ? "no baked map" : "the bake is not armed" );
		return;
	}
	float prepared = SND_ROUTE_DUMP_RANGE;
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		prepared = Max( prepared, occ->ZoneRange( z ) );
	}
	const float listener[3] = { occ->lastListenerPos.x, occ->lastListenerPos.y, occ->lastListenerPos.z };
	const float noHeld[3] = { 0.0f, 0.0f, 0.0f };
	const double toUs = 1.0e6 / Sys_ClockTicksPerSecond();
	const double prepareStart = Sys_GetClockTicks();
	occ->PrepareRoutes( prepared );
	const double prepareUs = ( Sys_GetClockTicks() - prepareStart ) * toUs;
	double resolveTotal = 0.0;
	double resolveLargest = 0.0;
	//puncho - PB4r1 (AXPB4P-4): the route memos forgotten first, so each call timed is a resolution, not a memo's hit; the
	// room flood is kept (ClearRouteMemo would forget it too, and the rooms it routes with it)
	for( int g = 0; occ->routeMemo != NULL && g < 2 * occ->numRouteZones; g++ )
	{
		occ->routeMemo[g].group = -1;
	}
	if( occ->routeCandGroup != NULL )
	{
		*occ->routeCandGroup = -1;
	}
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		sndRouteOut_t out;
		const double start = Sys_GetClockTicks();
		occ->ResolveZoneRoute( z, Max( occ->ZoneRange( z ), SND_ROUTE_DUMP_RANGE ), listener, aperture, noHeld, false, out, NULL );
		const double us = ( Sys_GetClockTicks() - start ) * toUs;
		resolveTotal += us;
		resolveLargest = Max( resolveLargest, us );
	}
	// AXP-6: the candidate collection alone
	double collectTotal = 0.0;
	double collectLargest = 0.0;
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		const double start = Sys_GetClockTicks();
		occ->CollectZone( z, occ->routeCandidates );
		const double us = ( Sys_GetClockTicks() - start ) * toUs;
		collectTotal += us;
		collectLargest = Max( collectLargest, us );
	}
	//puncho - PB2b (AXPB2AP-1): the scratch was written past the memo, so it keeps no candidates
	//puncho - PB2br1 (AXPB2BP-1): the memos' outputs stay theirs; only the scratch's group is forgotten
	if( occ->routeCandGroup != NULL )
	{
		*occ->routeCandGroup = -1;
	}

	char line[2048];
	idStr::snPrintf( line, sizeof( line ), "roomroutes 1 standalone 1 frame %d", common->GetGameFrame() );
	SndRouteDump_Floats( line, sizeof( line ), "listener", listener, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "aperture", &aperture, 1 );
	SndRouteDump_Add( line, sizeof( line ), " area %d generation %u snapshot %u labels %d capHit %d", occ->lastListenerArea, occ->stamp,
					  occ->snapshotStamp, occ->snapshotLabels, occ->capHit ? 1 : 0 );
	SndRouteDump_Floats( line, sizeof( line ), "prepared", &prepared, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "requested", &occ->snapshotRange, 1 );
	SndRouteDump_Add( line, sizeof( line ), " zones %d edges %d areas %d", occ->numRouteZones, occ->numRouteEdges, occ->numAreas );
	common->Printf( "%s\n", line );

	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		// each zone's call again, for its record: the candidates and every input it read
		const float collected = occ->ZoneRange( z );
		sndRouteOut_t out;
		sndRouteTrace_t trace;
		occ->ResolveZoneRoute( z, Max( collected, SND_ROUTE_DUMP_RANGE ), listener, aperture, noHeld, false, out, &trace );
		SndRouteDump_Zone( trace, out, collected, occ->GetMuffle(), occ->GetMinCutoff() );
	}
	common->Printf( "roomroutes end zones %d\n", occ->numRouteZones );
	common->Printf( "cost prepare_us %.3f resolve_us_total %.3f resolve_us_largest %.3f collect_us_total %.3f collect_us_largest %.3f "
					"zones %d labels %d\n", prepareUs, resolveTotal, resolveLargest, collectTotal, collectLargest, occ->numRouteZones,
					occ->snapshotLabels );
}

CONSOLE_COMMAND( s_listRoomRoutes, "prints the baked map's room routes for TOOLS/conv/roomroute --replay: s_listRoomRoutes [aperture]", NULL )
{
	if( soundSystemLocal.currentSoundWorld == NULL )
	{
		common->Printf( "s_listRoomRoutes: no sound world\n" );
		return;
	}
	const float aperture = ( args.Argc() > 1 ) ? ( float )atof( args.Argv( 1 ) ) : 1.0f;
	idSoundOcclusion::ListRoomRoutes( *soundSystemLocal.currentSoundWorld, aperture );
}
#endif

#endif // USE_SOUND_MIXER
