//puncho - SA3-F (R-SA3-3 to R-SA3-11, R-SA3-27): the listener-rooted flood over SB3's portal graph and its loss tables
#ifndef __SND_OCCLUSION_H__
#define __SND_OCCLUSION_H__

/*
===============================================================================

	idSoundOcclusion exists only while a baked map is loaded: the begin hook makes it after SB3 has built the portal
	graph, and the end hook deletes it. A map with no bake has none, so nothing here runs or is allocated there.

	Once per gated frame BeginFrame decides whether the flood is dirty (a portal state changed, the listener moved or
	its area changed, or one of the five loss cvars changed) and, only then, starts a new one from the listener's area.
	The flood is Dijkstra on path length (R-SA3-7): ExtendTo runs it on demand until every label nearer than the range
	asked for is settled or discarded, or the pool is full; a later, larger
	range resumes it and never redoes a settled label. A clean frame keeps every settled label; a request on it for a
	larger range than the flood's extends the frontier. Every order is fixed by content: edges in SB3's order, labels
	in the order they were made, heap ties by label index.

	Main thread only (W1 and E1 of the gated bodies); nothing here is saved or sent.

===============================================================================
*/

#if defined( USE_SOUND_MIXER ) || defined( SND_OCCLUSION_PLAIN_ONLY )
//puncho start - R3b2 (R-R3-35): RoomPrepareNeighbours' walk, plain (TOOLS/conv/roomroute compiles it alone, with
// SND_OCCLUSION_PLAIN_ONLY). Breadth first over portal edges from the listener's area, in depth and then ascending edge
// order, depth at most 2 (a same-zone crossing counts). At most min( numAreas, 1024 ) areas queued and min( numEdges,
// 4096 ) directed edges visited: consuming 1,024 or 4,096 (round 3) stops it, marks truncated and keeps the prefix it
// visited, its last zone too; a smaller map walked out is not truncated. The zones
// found are kept sorted by ( depth, zone ), at most 16, the listener's own left out; nothing else is stored
#define SND_ROOMNBR_MAX_ZONES		16
#define SND_ROOMNBR_MAX_DEPTH		2
#define SND_ROOMNBR_MAX_AREAS		1024
#define SND_ROOMNBR_MAX_EDGES		4096
struct sndRoomNeighbourStats_t
{
	int				queued, visitedEdges, numZones;
	bool			truncated, pad[3];
};
// areaEdges: two ints an area, its first directed edge and its count; the other area of edge e is edgeOther[ e *
// edgeStride ]; zoneOfArea -1 none; seen numAreas bytes, cleared here; queue 2 * SND_ROOMNBR_MAX_AREAS ints
static inline int SndRoomNeighbours_Walk( const int* areaEdges, const int numAreas, const int* edgeOther, const int edgeStride,
		const int numEdges, const int* zoneOfArea, const int listenerArea, unsigned char* seen, int* queue,
		int outZones[SND_ROOMNBR_MAX_ZONES], int outDepth[SND_ROOMNBR_MAX_ZONES], sndRoomNeighbourStats_t& stats )
{
	stats.queued = 0;
	stats.visitedEdges = 0;
	stats.numZones = 0;
	stats.truncated = false;
	stats.pad[0] = stats.pad[1] = stats.pad[2] = false;
	if( areaEdges == 0 || edgeOther == 0 || zoneOfArea == 0 || seen == 0 || queue == 0 || listenerArea < 0 ||
			listenerArea >= numAreas || numEdges < 0 || edgeStride < 1 )
	{
		return 0;
	}
	for( int a = 0; a < numAreas; a++ )
	{
		seen[a] = 0;
	}
	const int maxEdges = ( numEdges < SND_ROOMNBR_MAX_EDGES ) ? numEdges : SND_ROOMNBR_MAX_EDGES;
	const int ownZone = zoneOfArea[listenerArea];
	int count = 0;
	int head = 0;
	int tail = 1;
	seen[listenerArea] = 1;
	queue[0] = listenerArea;
	queue[1] = 0;
	bool full = false;
	while( head < tail && !stats.truncated && !full )
	{
		const int area = queue[head * 2];
		const int depth = queue[head * 2 + 1];
		head++;
		if( depth >= SND_ROOMNBR_MAX_DEPTH )
		{
			continue;
		}
		const int first = areaEdges[area * 2];
		const int num = areaEdges[area * 2 + 1];
		for( int e = first; e < first + num; e++ )
		{
			if( stats.visitedEdges >= maxEdges )
			{
				stats.truncated = true;
				break;
			}
			stats.visitedEdges++;
			const int other = ( e >= 0 && e < numEdges ) ? edgeOther[e * edgeStride] : -1;
			if( other < 0 || other >= numAreas || seen[other] != 0 )
			{
				if( stats.visitedEdges >= SND_ROOMNBR_MAX_EDGES )
				{
					stats.truncated = true;		// round 3 (AXR3b2S-7): the edge bound consumed, on an edge that adds nothing
					break;
				}
				continue;
			}
			seen[other] = 1;
			queue[tail * 2] = other;
			queue[tail * 2 + 1] = depth + 1;
			tail++;
			// the zone once, at its least depth (the walk's depths never fall); a full list evicts its last
			const int z = zoneOfArea[other];
			bool listed = ( z < 0 || z == ownZone );
			for( int i = 0; i < count && !listed; i++ )
			{
				listed = ( outZones[i] == z );
			}
			int at = count;
			while( !listed && at > 0 && ( outDepth[at - 1] > depth + 1 || ( outDepth[at - 1] == depth + 1 && outZones[at - 1] > z ) ) )
			{
				at--;
			}
			if( !listed && at < SND_ROOMNBR_MAX_ZONES )
			{
				const int last = ( count < SND_ROOMNBR_MAX_ZONES ) ? count : SND_ROOMNBR_MAX_ZONES - 1;
				for( int i = last; i > at; i-- )
				{
					outZones[i] = outZones[i - 1];
					outDepth[i] = outDepth[i - 1];
				}
				outZones[at] = z;
				outDepth[at] = depth + 1;
				count = ( count < SND_ROOMNBR_MAX_ZONES ) ? count + 1 : count;
			}
			// round 2 (AXR3b2S-7): the 1,024-area bound stops the walk here, truncated, this area's zone kept. Round 3:
			// consuming either bound does, the 1,024th area queued (a map of exactly 1,024 too) or the 4,096th edge
			// visited; a map of fewer areas cannot reach the first and walks on
			if( tail >= SND_ROOMNBR_MAX_AREAS || stats.visitedEdges >= SND_ROOMNBR_MAX_EDGES )
			{
				stats.truncated = true;
				full = true;
				break;
			}
		}
	}
	stats.queued = tail;
	stats.numZones = count;
	return count;
}

//puncho - R3b2 round 1b (R-R3-35; A-R3-12): the emitter's physical-area cache, plain so that the host runs the rule
// the engine calls (UpdateRoomArea). The listener's own emitter takes listenerArea and leaves the cache unknown, so
// entering or leaving that use asks again. Any other reads the cache when it is known at this exact origin (no
// threshold, a sub-unit move asks again) in this epoch (not 0), a failure (-1) too; else the origin, then the offsets
// nearest first, until an area: at most 1 + numOffsets calls, counted in calls. No query (no render world) is -1. It
// takes nothing of the dry area block, so SSF_NO_OCCLUSION, s_useOcclusion and the dry resolver's inputs do not reach it
typedef int ( *sndRoomPointInArea_t )( void* ctx, const float* point );
static inline int SndRoomArea_Lookup( float* cacheOrigin, int& cacheArea, unsigned int& cacheEpoch, bool& cacheKnown, const float* origin,
									  const unsigned int epoch, const bool listenerOwn, const int listenerArea, const float* offsets,
									  const int numOffsets, sndRoomPointInArea_t query, void* ctx, int& calls )
{
	calls = 0;
	if( listenerOwn )
	{
		cacheKnown = false;
		return listenerArea;
	}
	// round 2 (AXR3b2S-8): no query (no render world) before any cached answer: -1, so the caller takes P, and the
	// cache left unknown, so the world's return asks again
	if( query == NULL )
	{
		cacheKnown = false;
		return -1;
	}
	if( cacheKnown && cacheEpoch != 0 && cacheEpoch == epoch && cacheOrigin[0] == origin[0] && cacheOrigin[1] == origin[1] &&
			cacheOrigin[2] == origin[2] )
	{
		return cacheArea;
	}
	cacheArea = query( ctx, origin );
	calls = 1;
	for( int i = 0; i < numOffsets && cacheArea == -1; i++ )
	{
		const float p[3] = { origin[0] + offsets[i * 3 + 0], origin[1] + offsets[i * 3 + 1], origin[2] + offsets[i * 3 + 2] };
		cacheArea = query( ctx, p );
		calls++;
	}
	cacheOrigin[0] = origin[0];
	cacheOrigin[1] = origin[1];
	cacheOrigin[2] = origin[2];
	cacheEpoch = epoch;
	cacheKnown = true;
	return cacheArea;
}

//puncho - R3b2 round 2 (AXR3b2S-1, DR-566): a room track's range through R3b2 is build 105's: the dry emitters'
// collected range (ZoneRange), else 1.1 x the last valid route's length unless snapped, at least floorUnits. Nothing
// audible may change before R3b3, so neither the sources' wet reach (ZoneWetRange) nor R3b1's eligible no-floor rule
// (R-R3-32) reaches a live track, its listing or the flood; R3b3 switches the track to that rule on the wet reach.
// Both are taken here unused, so that the host's wrong copy of round 1 (live-range-wet) is one edit
static inline float SndRoomTrack_LiveRange( const float dryCollected, const float wetReach, const bool eligible, const bool lastValid,
		const float lastLength, const bool snap, const float floorUnits )
{
	( void )wetReach;
	( void )eligible;
	const float range = ( dryCollected > 0.0f ) ? dryCollected : ( ( lastValid && !snap ) ? 1.1f * lastLength : 0.0f );
	return ( range > floorUnits ) ? range : floorUnits;
}

//puncho - R3b2 round 2 (AXR3b2S-10): the adapter's rules, plain so that the host runs what the engine calls; part B
// writes their fixtures, each named below. A channel's room gate, in the order the bodies test them (moved here from
// snd_local.h). NONE: not evaluated (an unarmed world); ELIGIBLE: estimated. The channel's first six are its body's
// own returns, in this order; the emitter's three and the two late mutes are the helpers below
#include "snd_roomsend.h"
enum
{
	SND_ROOMGATE_NONE = 0, SND_ROOMGATE_ELIGIBLE, SND_ROOMGATE_NO_LEADIN, SND_ROOMGATE_NOT_STARTED, SND_ROOMGATE_ENDED,
	SND_ROOMGATE_DEFAULT_SAMPLE, SND_ROOMGATE_PRIVATE, SND_ROOMGATE_ANTI_PRIVATE, SND_ROOMGATE_SINGLE_EMITTER,
	SND_ROOMGATE_OUTSIDE, SND_ROOMGATE_MUTED_WORLD, SND_ROOMGATE_MUSIC_MUTED, SND_ROOMGATE_AREA_FADE
};
// the emitter's gates in its body's order. Fixture (gate order): each alone gives its reason; several give the first
// (single emitter, then outside, then a muted or other world); none gives NONE
static inline int SndRoomGate_Emitter( const bool singleMismatch, const bool outside, const bool mutedWorld )
{
	return singleMismatch ? SND_ROOMGATE_SINGLE_EMITTER : ( outside ? SND_ROOMGATE_OUTSIDE :
			( mutedWorld ? SND_ROOMGATE_MUTED_WORLD : SND_ROOMGATE_NONE ) );
}
// the late hard mutes after the dry volume. Fixture (gate order): areaFade at silence first, then musicMuted on music;
// neither is NONE, so a soft fade or -60 occlusion is estimated
static inline int SndRoomGate_Late( const bool areaSilent, const bool musicMuted )
{
	return areaSilent ? SND_ROOMGATE_AREA_FADE : ( musicMuted ? SND_ROOMGATE_MUSIC_MUTED : SND_ROOMGATE_NONE );
}
// R-R3-35's reach a channel, never the emitter's: a distance or range not finite counts as beyond. Fixture (the
// emitter-wide beyond flag): at 20, a max-10 channel on an emitter a max-100 sibling keeps in range is beyond and the
// sibling is not; exactly at max is beyond; a NaN max or distance is beyond; a global or the listener's own never is
static inline bool SndRoomSource_Beyond( const bool global, const bool listenerOwn, const float distance, const float maxDistance )
{
	return SndRoomSend_BeyondReach( global, listenerOwn, distance, maxDistance ) ||
		   ( !global && !listenerOwn && !( SndRoomSend_Finite( distance ) && SndRoomSend_Finite( maxDistance ) ) );
}
// the dry the estimate freezes (AXR3b2S-4): the channel's volume, except on the emitter's max-range return (the armed
// path) where a local's dry is -60, as that return leaves it. Fixture (dry before): a NaN-max local there freezes -60,
// not its body's value; a global sibling keeps its own; in range, the volume
static inline float SndRoomDry_Frozen( const float volumeDb, const bool emitterBeyond, const bool global, const float silenceDb )
{
	return ( emitterBeyond && !global ) ? silenceDb : volumeDb;
}
// after the body on that return, whether its dry state (excess smoother and target, amplitude, volume -60) is put back
// as the return left it. Fixture (dry after): every local, never a global, nothing in range
static inline bool SndRoomDry_Restore( const bool emitterBeyond, const bool global )
{
	return emitterBeyond && !global;
}
// CollectRoomSource's rule: a zone in range of a ready map is registered whatever its reach; with search its wet reach
// rises to SndRoomWet_Reach's, the zone keeping the largest (a range not finite is no raise); else UNKNOWN and nothing
// written. Fixture (resolving before registration): a zone resolved with the reach read before this call has 0 and
// stays unresolved, after it the reach; P (search false) registers with 0
static inline void SndRoomSource_Register( const bool ready, const int zone, const int numZones, const sndRoomWetBoundIn_t& bound,
		const bool search, unsigned char* registered, float* wetRanges, sndRoomWetBoundOut_t& out )
{
	out.rangeUnits = 0.0f;
	out.upperPowerAtRange = 0.0f;
	out.reason = SND_ROOMWET_AUDIBLE;
	if( !ready || zone < 0 || zone >= numZones )
	{
		out.reason = SND_ROOMWET_UNKNOWN;
		return;
	}
	registered[zone] = 1;
	if( !search )
	{
		return;
	}
	SndRoomWet_Reach( bound, out );
	if( SndRoomSend_Finite( out.rangeUnits ) && out.rangeUnits > wetRanges[zone] )
	{
		wetRanges[zone] = out.rangeUnits;
	}
}
// dry-area reuse needs no helper: SndRoomArea_Lookup takes nothing of the dry area block (its signature is the rule)

//puncho - R3b2 round 3 (AXR3b2S2-1, DR-567): the shadow discovery's own pass, after the live tracks, wants and capture.
// Every zone the preparation did not list (not P) whose sources registered a wet reach is resolved at that reach on the
// shared flood, extended once to the largest; its route's low-band energy is kept apart from the live tracks for the
// next update's estimate. Nothing a live track, want or listing reads is written, and the flood only grows: what it
// settles below a range does not depend on the order of its calls (ExtendTo), so the live routes stay as resolved
struct sndRoomShadow_t
{
	float*					energy;			// numZones: the route energy the last pass found, 0 with no valid route
	unsigned int*			serial;			// numZones: the room serial of the pass that resolved the zone, 0 never
	int						numZones;
	unsigned int			passSerial;		// the last pass's room serial; 0 none since a reset or a new map
	int						resolved;		// the last pass's zones, of which valid had a route
	int						valid;
	float					floodRange;		// the last pass's flood range, units; 0 with no zone
};
static inline void SndRoomShadow_Clear( sndRoomShadow_t& s )
{
	s.passSerial = 0;
	s.resolved = 0;
	s.valid = 0;
	s.floodRange = 0.0f;
}
// a preparation's pass. live( z ): the live preparation listed z in this serial; prepare( range ): the shared flood
// extended to range and its snapshot taken; resolve( z, range, energy ): the zone's route at range with no held
// direction, true with its low-band energy when valid. scratch: numZones ints. Gives the zones resolved
template< class live_t, class prepare_t, class resolve_t >
static inline int SndRoomShadow_Pass( sndRoomShadow_t& s, const unsigned int serial, const float* wetRanges, const int P,
									  const live_t& live, const prepare_t& prepare, const resolve_t& resolve, int* scratch )
{
	SndRoomShadow_Clear( s );
	s.passSerial = serial;
	int count = 0;
	for( int z = 0; z < s.numZones; z++ )
	{
		if( z != P && wetRanges[z] > 0.0f && !live( z ) )
		{
			scratch[count++] = z;
			s.floodRange = ( wetRanges[z] > s.floodRange ) ? wetRanges[z] : s.floodRange;
		}
	}
	if( count == 0 )
	{
		return 0;
	}
	prepare( s.floodRange );
	for( int i = 0; i < count; i++ )
	{
		const int z = scratch[i];
		float energy = 0.0f;
		const bool valid = resolve( z, wetRanges[z], energy );
		s.energy[z] = valid ? energy : 0.0f;
		s.serial[z] = serial;
		s.valid += valid ? 1 : 0;
	}
	s.resolved = count;
	return count;
}
// the next update's estimate (UpdateRoomSource's held route): a zone the last pass resolved takes the pass's energy,
// any other its live track's (ZoneRouteEnergy, build 105's). Round 4 (AXR3b2S3-1): P, the listener's zone now, always
// takes its track's unity, also when the listener has just crossed into a zone the last pass resolved
static inline float SndRoomShadow_Energy( const sndRoomShadow_t& s, const int zone, const int P, const float trackEnergy )
{
	return ( zone != P && s.passSerial != 0 && zone >= 0 && zone < s.numZones && s.serial[zone] == s.passSerial ) ? s.energy[zone] :
		   trackEnergy;
}
//puncho - R3b2 round 4 (AXR3b2S3-2): the capture head's capability marker, the first reserved int after RSH_I_FROZEN. Bit 0:
// admission marked at H1's entry; bit 1: the source IR's terms and provenance (both round 3). 0: a log from before it
#define SND_ROOMCAP_I_CAPS				( RSH_I_FROZEN + 1 )
#define SND_ROOMCAP_CAPS_ADMISSION		1
#define SND_ROOMCAP_CAPS_PROVENANCE		2
#define SND_ROOMCAP_CAPS_ROUND3			( SND_ROOMCAP_CAPS_ADMISSION | SND_ROOMCAP_CAPS_PROVENANCE )
//puncho end
#endif
#if !defined( SND_OCCLUSION_PLAIN_ONLY )	//puncho - R3b2: the plain walk above is all the host takes

class idSoundAcoustics;
class idSoundWorldLocal;
class idSoundEmitterLocal;
class idSoundChannel;			//puncho - CR3: the route legs' reference channel (snd_local.h)
struct sndPlacedStatic_t;		//puncho - CR3: the leg memo's placed statics (snd_acoustics.h)
struct sndRouteLeg_t;			//puncho - CR3 r1 (AXCR-P-1): an emitter's route leg carry (snd_local.h)
struct sndRouteLegCarry_t;
struct sndPortalEdge_t;
struct sndOccLogSlot_t;		//puncho - SA3-E (DR-193): private 32-byte log scratch, defined in the source
#if defined( USE_SOUND_MIXER )
//puncho start - WP-R3a12 R3a2 (R-R3-11 to R-R3-16): the room route core's types, snd_roomroute.h
struct sndRouteLabel_t;
struct sndRouteEdge_t;
struct sndRouteOut_t;
struct sndRouteTrace_t;
struct sndRouteMemo_t;			//puncho - PB2b (AXPB2AP-1): ResolveZoneRoute's last resolution; snd_occlusion.cpp
struct sndRoomRouteMemo_t;		//puncho - NPB: a room's last resolution through the room flood; snd_occlusion.cpp
struct sndRoomFloodGraph_t;		//puncho - PB3: the room flood's graph and state (snd_roomflood.h)
struct sndRoomFloodState_t;
struct sndRoomFloodParms_t;		//puncho - PB3r1 (AXPB3P-2)
struct sndRoomWetBoundIn_t;		//puncho - R3b2: snd_roomsend.h
struct sndRoomWetBoundOut_t;
//puncho - CR45 (CR4, CR5; R6, R7): what RouteExit reads of a room's resolved route
struct sndRouteExit_t
{
	float			point[3];		// the exit label's point, units: W's leg ends here
	float			areaM2;			// its edge's area, the S of the share
	float			entryM;			// R6: the path from where it enters P's group to the listener, metres
	int				edge;			// R7: >= 0 the edge cache's, <= -2 the room flood's ( -2 - e ); -1 none (ExitDistanceSq)
	float			radius;			//puncho - CR45 r1 (F3, AXCR45B-O-2): the winding's farthest kept point from point, units. 28 B
};
//puncho - CR3 (DR-772 (1)): the dry route's legs take the wall loss: 1 first legs, 2 last legs; 0 is build 179 (snd_occlusion.cpp)
extern idCVar s_occlusionRouteWalls;
// a statement only the mixer build compiles, written on a line of snd_occlusion.cpp that is there already: no line may
// be added above that file's last profile event, whose line number goes into the object of both builds (DR-322)
#define SND_OCC_MIXER_ONLY( statement )	statement
#define SND_OCC_MIXER_ELSE( mixer, other )	mixer	//puncho - R3b2 round 2 (AXR3b2S-7): the same, two texts
#else
#define SND_OCC_MIXER_ONLY( statement )
#define SND_OCC_MIXER_ELSE( mixer, other )	other
#endif
//puncho end
#if defined( USE_SOUND_MIXER )
//puncho start - DL4a (R-DL-6): the energy law's baked dry, plain: double arithmetic on snd_distance.h's resolved curve
// and no engine type (impl4's probe compiles this block alone). Metres and engine dB; F = L( -60 ) = 1 / 1024. Under
// the law a positional channel's dry is G I( d ) x T( p ): d the straight distance, p its own route's metres (d when it
// is not occluded), G its source gain with fades, x its applied excess, gliding toward I( p ) / I( d ) less the route's
// loss, T the taper at p. Each sibling scores the emitter's routes under its own r and E
#include "snd_distance.h"
//puncho - NPC: (C2) 4: s_occlusionRoutes stays at most 3, the fourth is the straight way's alone (s_occlusionWays); the area flood's
// routes and every pick of 3 or fewer are as before, bit for bit (the arrays are read only below num)
#define SND_DLROUTE_MAX				4				// s_occlusionRoutes' largest, and the straight way
#define SND_DLROUTE_KEY_STRAIGHT	0				//puncho - NPC: the straight way's key, a direct path's
//puncho - NPC: the ways' counts of an update (idSoundOcclusion::PrintWays, the NPC ways line)
enum
{
	SND_WAYS_COUNT_RESOLVES,	// sounds ResolveWays resolved
	SND_WAYS_COUNT_NOFLOOD,		// of them with no room flood of this update (the gate: 0)
	SND_WAYS_COUNT_AREAFLOOD,	// area flood calls for a sound (ResolveEmitter, PickFrom) while the ways are on (the gate: 0)
	SND_WAYS_COUNT_INP,			// sounds in P (the walls' rays, unbudgeted)
	SND_WAYS_COUNT_OPENWAYS,	// ways through openings taken
	SND_WAYS_COUNT_STRAIGHT,	// straight ways taken (a held answer)
	SND_WAYS_COUNT_ASKED,		// straight legs asked for
	SND_WAYS_COUNT_GRANTED,		// the plan's grants this update
	SND_WAYS_COUNT_TRACED,		// straight legs traced
	SND_WAYS_COUNT_TRACES,		// their point traces
	SND_WAYS_COUNT_WAITING,		// straight legs that played a carry or none
	SND_WAYS_COUNT_OLDEST,		// the oldest of them, updates since its carry was traced or answered
	SND_WAYS_COUNT_NONE,		// straight legs that answered none
	SND_WAYS_COUNT_EXEMPT,		// a starting voice's new straight legs, traced outside the budget
	SND_WAYS_COUNT_INPTRACES,	// the walls' rays' traces for sounds in P
	SND_WAYS_COUNT_KEPT,		//puncho - NPC: (C6) straight ways kept past a fallen reach (their carry played, no leg asked)
	SND_WAYS_COUNT_PARTS
};
#define SND_DLROUTE_FLOOR_DB		( -60.0 )		// DB_SILENCE: F
#define SND_DLROUTE_EXCESS_MIN_DB	( -120.0f )		// E6's excess clamp
struct sndDistanceRoutes_t			// an emitter's complete routes of this update, in the flood's order
{
	float		distM[SND_DLROUTE_MAX];				// p, metres
	float		loss[SND_DLROUTE_MAX][3];			// low, mid, high dB, as the flood clamped them
	float		lastPoint[SND_DLROUTE_MAX][3];		// on the listener-adjacent portal, units
	int			key[SND_DLROUTE_MAX];				//puncho - DL4 r2 (AXDL4-3): each route's identity, 1 + its exit edge
	int			num;
	//puncho - CR3 r1 (AXCR-O-1, CR3-DESIGN D4): each route's clamped low band without its legs' wall loss, loss[ k ][0] itself
	// with no leg (build 179's value bit for bit): the coupled send's pick (ResolveChannelRoutes, idSoundChannel::routePathM)
	float		bareLowDb[SND_DLROUTE_MAX];
	//puncho - CR3 r2 (AXCR-O-6, DR-777): and its clamped mid band without them, loss[ k ][1] itself with no leg, so the pick
	// without the legs sees both bands without them: its low-pass (idSoundChannel::routePathOcclusion) is build 179's
	float		bareMidDb[SND_DLROUTE_MAX];
};
struct sndDistanceRoutePick_t		// one channel's route: what it pans, filters and attenuates by
{
	float		origin[3];		// the bearing's point, units
	float		distM;			// p of the best route
	float		lossDb;			// the combined low-band loss
	float		occlusion;		// the low-pass target, 1000 / cutoff Hz; 0 open
	int			best;			// the best route's index; -1: none under the channel's range (no path)
	int			key;			//puncho - DL4 r2 (AXDL4-3): the best route's key; -1 none
};
struct sndDistanceDry_t				// the body's distance terms; its dry dB is fade + straightDb + the glided excess
{
	float		straightDb;		// B( I( d ) ) + B( T( p ) ), not glided: E6's floor holds the taper (the -60 re-entry)
	float		taperDb;		//puncho - DL4 r2 (AXDL4-3): B( T( p ) ) alone, the part of straightDb a new route moves
	float		openTaperDb;	//puncho - DL4 r3 (AXDL4R-1): B( T( d ) ), the taper of an open path (p = d); 0 when cut
	float		excessTargetDb;	// clamp( B( I( p ) / I( d ) ) - loss, -120, 0 ); -120 with no path, 0 not occluded
	bool		cut;			// no path, p at or past E or invalid geometry: the dry is silent (D = 0)
};

static inline double SndDistanceRoute_Inverse( const sndDistanceResolved_t& c, const double dM )
{
	return ( dM <= c.nearM ) ? 1.0 : c.nearM / dM;
}

// B( T( p ) ): exactly 0 through the knee; SND_DISTANCE_ZERO_DB at or past E or for invalid geometry
static inline double SndDistanceRoute_TaperDb( const sndDistanceResolved_t& c, const double pM )
{
	sndDistanceEval_t e;
	if( !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, pM, false, e, false ) || e.exactZero )
	{
		return SND_DISTANCE_ZERO_DB;
	}
	const double taper = e.amplitude / SndDistanceRoute_Inverse( c, pM );	// I T / I: exactly 1 through the knee
	return ( taper < 1.0 ) ? 6.0 * log2( taper ) : 0.0;
}

// the channel's search range, metres: its E, or where G r / p falls to F when that is nearer (G optimistic: the source
// with fades, no cushion, add 0). A carried excess (the body would glide it down from last update's, above any new
// target) can hold the dry above F along a longer route while it glides, so the range is then E: carry decides when
// fade + B( I( d ) ) + carryDb is above -60 (or not a number). At equality the dry is exactly F, which plays as 0
//puncho - DL4 r2 (AXDL4-1): summed: the channel's routes add by power (a baked map, s_occlusionRoutes above 1), so a
// route past r G / F still lifts a best under it above F: the range is then E, unless the straight term alone is at or
// under F (no route then is heard: p >= d, the combined loss >= 0). AXDL4-7: d at or past E (its exact zero) has none
static inline double SndDistanceRoute_RangeM( const sndDistanceResolved_t& c, const double dM, const double fadeDb, const bool carry,
		const double carryDb, const bool summed )
{
	sndDistanceEval_t e;
	if( !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, dM, false, e, false ) || e.exactZero || !SndDistance_FiniteD( fadeDb ) )
	{
		return 0.0;
	}
	const double straightDb = fadeDb + 6.0 * log2( SndDistanceRoute_Inverse( c, dM ) );
	if( carry && !( straightDb + carryDb <= SND_DLROUTE_FLOOR_DB ) )
	{
		return c.reachM;
	}
	if( summed && straightDb > SND_DLROUTE_FLOOR_DB )
	{
		return c.reachM;
	}
	const double bound = c.nearM * pow( 2.0, ( fadeDb - SND_DLROUTE_FLOOR_DB ) / 6.0 );
	return ( bound < c.reachM ) ? bound : c.reachM;
}

// the body's terms for a positional channel (not global, not the listener's) under the law. occluded: E6's test;
// routed: a route under the channel's range was found. No path keeps the straight term, so that the excess falls to the
// floor the dry then re-enters from
//puncho - DL4 r2 (AXDL4-7): d at or past E is silent (its exact zero), and a path is never shorter than the straight
// line: float rounding can make p a hair under d, so p is taken as at least d
static inline void SndDistanceRoute_Dry( const sndDistanceResolved_t& c, const double dM, const double pM, const bool occluded,
		const bool routed, const double lossDb, sndDistanceDry_t& out )
{
	out.straightDb = 0.0f;
	out.taperDb = 0.0f;
	out.openTaperDb = 0.0f;
	out.excessTargetDb = occluded ? SND_DLROUTE_EXCESS_MIN_DB : 0.0f;
	out.cut = true;
	sndDistanceEval_t e;
	if( !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, dM, false, e, false ) )
	{
		return;
	}
	const double inverseDb = 6.0 * log2( SndDistanceRoute_Inverse( c, dM ) );
	out.straightDb = ( float )inverseDb;
	if( occluded && ( !routed || !SndDistance_FiniteD( pM ) || pM < 0.0 || !SndDistance_FiniteD( lossDb ) ) )
	{
		return;
	}
	const double p = ( occluded && pM > dM ) ? pM : dM;
	const double taperDb = e.exactZero ? SND_DISTANCE_ZERO_DB : SndDistanceRoute_TaperDb( c, p );
	if( !( taperDb > SND_DISTANCE_ZERO_DB ) )
	{
		return;
	}
	out.taperDb = ( float )taperDb;
	out.openTaperDb = ( p > dM ) ? ( float )SndDistanceRoute_TaperDb( c, dM ) : out.taperDb;
	out.straightDb = ( float )( inverseDb + taperDb );
	if( occluded )
	{
		const double excess = 6.0 * log2( SndDistanceRoute_Inverse( c, p ) / SndDistanceRoute_Inverse( c, dM ) ) - lossDb;
		out.excessTargetDb = ( float )( ( excess < -120.0 ) ? -120.0 : ( ( excess > 0.0 ) ? 0.0 : excess ) );
	}
	out.cut = false;
}

// Branch-only equivalent of SndDistanceRoute_Dry(...).cut (avoids log2 / taper evaluation when only cut is needed).
static inline bool SndDistanceRoute_Cut( const sndDistanceResolved_t& c, const double dM, const double pM, const bool occluded,
		const bool routed, const double lossDb )
{
	if( !SndDistance_FiniteD( dM ) || dM < 0.0 || !SndDistance_FiniteD( c.nearM ) || !( c.nearM > 0.0 ) ||
			!SndDistance_FiniteD( c.reachM ) || !( c.reachM > c.nearM ) )
	{
		return true;
	}
	if( occluded && ( !routed || !SndDistance_FiniteD( pM ) || pM < 0.0 || !SndDistance_FiniteD( lossDb ) ) )
	{
		return true;
	}
	const double p = ( occluded && pM > dM ) ? pM : dM;
	return !( dM < c.reachM ) || !( p < c.reachM );
}

// R-R3-35's per-channel reach under the law: at or past E (a straight distance not a number is beyond); never a global
// or the listener's own
static inline bool SndDistanceRoute_Beyond( const bool global, const bool listenerOwn, const double dM, const double reachM )
{
	return !global && !listenerOwn && !( SndDistance_FiniteD( dM ) && dM >= 0.0 && dM < reachM );
}

// the channel's route among the emitter's under its own curve. A route counts when p < rangeM (the channel's own range,
// under the emitter's that bounded the flood); scored B( I( p ) T( p ) ) less its low loss, the first best kept (stable
// ties). With more than one, the others add by power per band against it and weight the bearing, as SA3-E does for the
// stock reference; one alone gives its own loss and portal. muffle and minCutoff: the cvars as BeginFrame read them
//puncho - DL4 r2 (AXDL4-7, AXDL4-3): each route's p is taken as at least dM (the emitter's straight metres) before its
// range test and score; the pick gives the best route's key. DL4 r3 (AXDL4R-5): a raw length not a number or negative
// is no route, never taken as dM
static inline void SndDistanceRoute_Pick( const sndDistanceResolved_t& c, const double rangeM, const sndDistanceRoutes_t& routes,
		const double dM, const float listener[3], const float muffle, const float minCutoff, sndDistanceRoutePick_t& out )
{
	out = sndDistanceRoutePick_t();
	out.best = -1;
	out.key = -1;
	double att[SND_DLROUTE_MAX] = {};
	double pM[SND_DLROUTE_MAX] = {};
	bool counts[SND_DLROUTE_MAX] = {};
	double bestScore = 0.0;
	int numCounted = 0;
	const int num = ( routes.num < SND_DLROUTE_MAX ) ? routes.num : SND_DLROUTE_MAX;
	for( int i = 0; i < num; i++ )
	{
		sndDistanceEval_t e;
		if( !SndDistance_Finite( routes.distM[i] ) || routes.distM[i] < 0.0f )
		{
			continue;
		}
		pM[i] = ( ( double )routes.distM[i] > dM ) ? ( double )routes.distM[i] : dM;
		if( !( pM[i] < rangeM ) || !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, pM[i], false, e, false ) || e.exactZero )
		{
			continue;
		}
		counts[i] = true;
		numCounted++;
		att[i] = 6.0 * log2( e.amplitude );
		const double score = att[i] - routes.loss[i][0];
		if( out.best < 0 || score > bestScore )
		{
			out.best = i;
			bestScore = score;
		}
	}
	if( out.best < 0 )
	{
		return;
	}
	const int b0 = out.best;
	double weight[SND_DLROUTE_MAX] = {};
	weight[b0] = 1.0;
	double combined[2];
	for( int b = 0; b < 2; b++ )
	{
		double power = 1.0;
		for( int i = 0; i < num; i++ )
		{
			if( !counts[i] || i == b0 )
			{
				continue;
			}
			const double term = pow( 10.0, ( att[i] - att[b0] + routes.loss[b0][b] - routes.loss[i][b] ) * 0.1 );
			power += term;
			weight[i] = ( b == 0 ) ? term : weight[i];
		}
		const double loss = routes.loss[b0][b] - 10.0 * log10( power );
		combined[b] = loss;
	}
	for( int k = 0; k < 3; k++ )
	{
		out.origin[k] = routes.lastPoint[b0][k];
	}
	if( numCounted > 1 )
	{
		// the bearing: the best portal's distance along the weighted directions toward each portal
		double dir[3] = {};
		for( int i = 0; i < num; i++ )
		{
			double to[3];
			for( int k = 0; k < 3; k++ )
			{
				to[k] = routes.lastPoint[i][k] - listener[k];
			}
			const double length = sqrt( to[0] * to[0] + to[1] * to[1] + to[2] * to[2] );
			for( int k = 0; k < 3 && counts[i] && length > 0.0; k++ )
			{
				dir[k] += weight[i] * to[k] / length;		// a portal at the listener gives no direction
			}
		}
		const double dirLength = sqrt( dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] );
		if( dirLength * dirLength >= 1.0e-6 )
		{
			double reach = 0.0;
			for( int k = 0; k < 3; k++ )
			{
				reach += ( routes.lastPoint[b0][k] - listener[k] ) * ( routes.lastPoint[b0][k] - listener[k] );
			}
			reach = sqrt( reach );
			for( int k = 0; k < 3; k++ )
			{
				out.origin[k] = ( float )( listener[k] + dir[k] / dirLength * reach );
			}
		}
	}
	out.distM = ( float )pM[b0];
	out.key = routes.key[b0];
	out.lossDb = ( float )combined[0];
	// SA3-E's step 5: muffle scales the mid-band excess fitted at 2.5 kHz; none positive leaves the filter open
	const double delta = muffle * ( combined[1] - combined[0] );
	const double excessPower = ( delta > 0.0 ) ? pow( 10.0, delta * 0.1 ) - 1.0 : 0.0;
	if( excessPower > 0.0 )
	{
		const double cutoff = 2500.0 / sqrt( excessPower );
		out.occlusion = ( float )( 1000.0 / ( ( cutoff > minCutoff ) ? cutoff : minCutoff ) );
	}
}

// every channel of one emitter. want[ i ]: the channel takes a route (positional and occluded); curves[ i ] and
// rangesM[ i ] its own. A channel whose r, E and range equal an earlier wanting one's takes its pick: one score a
// distinct curve
static inline void SndDistanceRoute_PickChannels( const sndDistanceResolved_t* const* curves, const double* rangesM, const bool* want,
		const int count, const sndDistanceRoutes_t& routes, const double dM, const float listener[3], const float muffle,
		const float minCutoff, sndDistanceRoutePick_t* out )
{
	for( int i = 0; i < count; i++ )
	{
		out[i] = sndDistanceRoutePick_t();
		out[i].best = -1;
		out[i].key = -1;
		if( !want[i] )
		{
			continue;
		}
		int same = -1;
		for( int j = 0; j < i && same < 0; j++ )
		{
			if( want[j] && curves[j]->nearM == curves[i]->nearM && curves[j]->reachM == curves[i]->reachM && rangesM[j] == rangesM[i] )
			{
				same = j;
			}
		}
		if( same >= 0 )
		{
			out[i] = out[same];
			continue;
		}
		SndDistanceRoute_Pick( *curves[i], rangesM[i], routes, dM, listener, muffle, minCutoff, out[i] );
	}
}

//puncho - DL4 r2 (AXDL4-2, AXDL4-3): the excess a positional channel's step starts from under the law, before E6's floor
// tests (the stock law keeps its own). silentLast: the law silenced the dry last update (a cut, the excess waiting at
// its floor, the group's miss): it re-enters from this update's floor, since the excess it kept belongs to the straight
// term of then (the taper at another p). Else a change of route (keys differ) carries the composed gain: the excess
// takes up the taper's change, so fade + B( I( d ) ) + B( T( p ) ) + excess holds across the handoff and the step that
// follows bounds the move either way. One route in motion keeps its excess: its terms follow the poses at once. A last
// key SND_DLROUTE_KEY_UNSET (no update of the law's before: a start, the stock law) carries nothing
#define SND_DLROUTE_KEY_UNSET		( -2147483647 - 1 )	// no key a route takes
static inline float SndDistanceRoute_ExcessFrom( const float excessDb, const float floorDb, const bool silentLast, const int keyLast,
		const int key, const float taperLastDb, const float taperDb )
{
	if( silentLast )
	{
		return floorDb;
	}
	return ( key != keyLast && keyLast != SND_DLROUTE_KEY_UNSET ) ? excessDb + taperLastDb - taperDb : excessDb;
}

//puncho - DL4 r3 (AXDL4R-1): the law's step starts from its composed excess, the shared one (excessDB, which the stock law
// and a bypass read too, within [ -120, 0 ]) and the law's own carry above it (idSoundChannel::dryCarryDb): a handoff
// to a steeper taper carries the composed gain above 0 dB of excess. Never above the open path's level: fade + B( I( d ) )
// + B( T( p ) ) + excess at most fade + B( I( d ) ) + B( T( d ) ), so an approach along the route cannot lift the dry
// above free field with a carry the old taper set. openTaperDb: B( T( d ) )
static inline float SndDistanceRoute_ExcessStart( const float excessDb, const float carryDb, const float floorDb, const bool silentLast,
		const int keyLast, const int key, const float taperLastDb, const float taperDb, const float openTaperDb )
{
	const float x = SndDistanceRoute_ExcessFrom( excessDb + carryDb, floorDb, silentLast, keyLast, key, taperLastDb, taperDb );
	const float open = openTaperDb - taperDb;
	return ( x < open ) ? x : open;
}

//puncho - DL4 r3 (AXDL4R-1): after the step, the composed excess's part above 0 is the law's carry; the shared excess keeps
// the rest. The stock law and a bypass then clear the carry (nothing above 0 reaches them)
static inline void SndDistanceRoute_SplitCarry( float& excessDb, float& carryDb )
{
	carryDb = ( excessDb > 0.0f ) ? excessDb : 0.0f;
	excessDb -= carryDb;
}

//puncho - DL4 r5 (DR-603): a change of a channel's body kind (the law's positional body, the stock law's, a bypass, the
// stock law's group miss) is a cut in snd_emitter.cpp: the receiving body re-seeds at its own target, so no other body
// ever reads the law's excess and carry. Round 4's Rebase, ShareStart and SplitComp, which carried the level across,
// are gone (a stock update at 29.99 m stored +103.74 dB in the shared excess, AXDL4R3-1); the body splits by SplitCarry

//puncho - DL4 r3 (AXDL4R-2): a baked route's identity, its whole portal chain: the exit edge of each label from the
// source's area to the listener's (source side first), folded by 32-bit FNV-1a into 30 bits, plus 1, so that every baked
// key is 1 or more (direct 0, none -1, the walk's below -1). Two branches merging at one exit are two routes, and one
// chain keeps its key across the flood's rebuilds
static inline int SndDistanceRoute_ChainKey( const int* exitEdges, const int count )
{
	unsigned int hash = 2166136261u;
	for( int i = 0; i < count; i++ )
	{
		const unsigned int edge = ( unsigned int )exitEdges[i];
		for( int b = 0; b < 4; b++ )
		{
			hash = ( hash ^ ( ( edge >> ( 8 * b ) ) & 0xffu ) ) * 16777619u;
		}
	}
	return 1 + ( int )( hash & 0x3fffffffu );
}

//puncho - DL4 r4 (AXDL4R2-3): a hash is no identity: [ 31, 132, 331, 392, 597 ] and [ 31, 174, 328, 476, 520 ] share
// ChainKey 394721087, and a 40 to 57 m handoff between them then dropped 20.34 dB, uncompensated. A baked route's key is
// its chain interned with an equality check: ChainKey picks a window of SND_DLROUTE_CHAIN_PROBE slots, a slot keeps a
// chain (every exit edge) and the key it was given, and the same chain found there takes that key again, across the
// flood's rebuilds. A new chain takes the next key (1 to 2^30 in turn) in a slot neither this update nor the last one
// used, or with none free a key of its own, unstored: never a key another chain holds. frame: the table's update count
#define SND_DLROUTE_CHAIN_HOPS		10			// SND_OCC_MAX_HOPS
#define SND_DLROUTE_CHAIN_SLOTS		2048		// a power of two; 56 B a slot
#define SND_DLROUTE_CHAIN_PROBE		16
#define SND_DLROUTE_CHAIN_KEY_MAX	0x40000000	// 2^30, ChainKey's largest
//puncho - DL8b1 (AXDL4R3-4): with sixteen chains of this update or the last in its window, round 4's seventeenth chain
// took an unstored key each update (17, then 18): a route moving from p 58 to 59 m was carried as a handoff (-3.97 dB
// against -12.45 with its key kept). Such a chain now spills to the first slot past its window neither update used and
// keeps its key there; a window's miss searches the table's spilled slots while any is held (a spill seen idle two
// updates is released). And keys wrap at 2^30: once they have, a new key skips every key a slot holds, never reissuing a
// resident chain's. Unstored now means every slot was taken this update or the last (the flood holds 1,024 labels a
// frame: each update's chains fit the 2,048 slots); 60 B a slot
struct sndDistanceChainSlot_t
{
	int				edge[SND_DLROUTE_CHAIN_HOPS];
	int				hops;
	int				hash;		// ChainKey of the edges
	int				key;		// 0: empty
	unsigned int	frame;		// the update that last took it
	int				spilled;	//puncho - DL8b1 (AXDL4R3-4): stored past its window
};
struct sndDistanceChains_t
{
	sndDistanceChainSlot_t	slot[SND_DLROUTE_CHAIN_SLOTS];
	unsigned int			frame;		// idSoundOcclusion::BeginFrame counts it
	int						lastKey;	// the last key given; 0 none yet
	unsigned int			unstored;	// keys given with no slot free
	int						spilled;	//puncho - DL8b1 (AXDL4R3-4): slots holding a spilled chain
	int						wrapped;	//puncho - DL8b1 (AXDL4R3-4): the keys have run past 2^30 once
};
static inline bool SndDistanceRoute_ChainIs( const sndDistanceChainSlot_t& s, const int hash, const int* exitEdges, const int hops )
{
	bool same = ( s.key != 0 && s.hash == hash && s.hops == hops );
	for( int h = 0; same && h < hops; h++ )
	{
		same = ( s.edge[h] == exitEdges[h] );
	}
	return same;
}
static inline int SndDistanceRoute_InternChain( sndDistanceChains_t& chains, const int* exitEdges, const int count )
{
	const int hops = ( count < 0 ) ? 0 : ( ( count > SND_DLROUTE_CHAIN_HOPS ) ? SND_DLROUTE_CHAIN_HOPS : count );
	const int hash = SndDistanceRoute_ChainKey( exitEdges, hops );
	int vacant = -1;
	for( int i = 0; i < SND_DLROUTE_CHAIN_PROBE; i++ )
	{
		const int at = ( hash + i ) & ( SND_DLROUTE_CHAIN_SLOTS - 1 );
		sndDistanceChainSlot_t& s = chains.slot[at];
		if( SndDistanceRoute_ChainIs( s, hash, exitEdges, hops ) )
		{
			s.frame = chains.frame;
			return s.key;
		}
		if( vacant < 0 && ( s.key == 0 || chains.frame - s.frame > 1u ) )
		{
			vacant = at;
		}
	}
	//puncho start - DL8b1 (AXDL4R3-4): the spilled chains, a spill idle two updates released as it is passed
	if( chains.spilled > 0 )
	{
		int held = 0;
		for( int at = 0; at < SND_DLROUTE_CHAIN_SLOTS; at++ )
		{
			sndDistanceChainSlot_t& s = chains.slot[at];
			if( s.spilled == 0 )
			{
				continue;
			}
			if( SndDistanceRoute_ChainIs( s, hash, exitEdges, hops ) )
			{
				s.frame = chains.frame;
				return s.key;
			}
			s.spilled = ( chains.frame - s.frame > 1u ) ? 0 : 1;
			held += s.spilled;
		}
		chains.spilled = held;
	}
	// the window full: the first slot past it neither update used
	int spill = 0;
	for( int i = SND_DLROUTE_CHAIN_PROBE; vacant < 0 && i < SND_DLROUTE_CHAIN_SLOTS; i++ )
	{
		const int at = ( hash + i ) & ( SND_DLROUTE_CHAIN_SLOTS - 1 );
		if( chains.slot[at].key == 0 || chains.frame - chains.slot[at].frame > 1u )
		{
			vacant = at;
			spill = 1;
		}
	}
	// the next key; after a wrap, one no slot holds
	for( bool held = true; held; )
	{
		chains.wrapped = ( chains.lastKey >= SND_DLROUTE_CHAIN_KEY_MAX ) ? 1 : chains.wrapped;
		chains.lastKey = ( chains.lastKey > 0 && chains.lastKey < SND_DLROUTE_CHAIN_KEY_MAX ) ? chains.lastKey + 1 : 1;
		held = false;
		for( int at = 0; chains.wrapped != 0 && at < SND_DLROUTE_CHAIN_SLOTS && !held; at++ )
		{
			held = ( chains.slot[at].key == chains.lastKey );
		}
	}
	//puncho end
	if( vacant < 0 )
	{
		chains.unstored++;
		return chains.lastKey;
	}
	sndDistanceChainSlot_t& s = chains.slot[vacant];
	chains.spilled += spill - s.spilled;	//puncho - DL8b1: the slot's old spill gone, this one counted
	for( int h = 0; h < SND_DLROUTE_CHAIN_HOPS; h++ )
	{
		s.edge[h] = ( h < hops ) ? exitEdges[h] : 0;
	}
	s.hops = hops;
	s.hash = hash;
	s.key = chains.lastKey;
	s.frame = chains.frame;
	s.spilled = spill;
	return s.key;
}
//puncho end
#endif

static const int SND_OCC_MAX_LABELS = 1024;		// R-SA3-6: the label pool, 64 KB; the flood stops when it is full
static const int SND_WALL_GATHER_MAX = 128;		//puncho - TE7g (step 4): the statics one sound's wall rays gather; past it all

// R-SA3-6: a route from an area toward the listener, leaving the area through one exit edge. 64 bytes
struct sndOccLabel_t
{
	idVec3		point;				// on the exit portal
	idVec3		dirOut;				// unit vector from point toward the next point, or the listener
	idVec3		lastPoint;			// on the listener-adjacent portal
	float		dist;				// path length in units from point to the listener
	float		loss[3];			// accumulated dB, low / mid / high, each clamped to s_occlusionMaxLossDb
	int32		area;
	int32		exitEdge;			// a GetEdges() index, one of area's own edges: edges[ exitEdge ].otherArea is the next
									// area toward the listener (the listener's area at a root). It is the edge today's
									// ResolveOrigin takes out of area, the same winding
	int16		parent;				// label index; -1 at a root
	uint8		hops;				// portals from point to the listener's area: 1 at a root
	uint8		pad;
};
compile_time_assert( sizeof( sndOccLabel_t ) == 64 );

// R-SA3-6: one per area. A slot whose stamp is not the current flood's is empty. 12 bytes
struct sndOccAreaSlot_t
{
	uint32		stamp;
	int16		label[3];			// the area's settled labels, in the order they settled (least dist first)
	uint8		count;
	uint8		pad;
};
compile_time_assert( sizeof( sndOccAreaSlot_t ) == 12 );

// one heap entry: a label made and not yet popped. 8 bytes
struct sndOccHeapEntry_t
{
	float		dist;
	int32		label;
};
compile_time_assert( sizeof( sndOccHeapEntry_t ) == 8 );

// R-SA3-25: what SA3 hands to the log for each voiced channel; SB3's V row reads it
struct sndOccLogVoice_t		// 16 bytes
{
	uint8	numRoutes;		// routes kept, 0..3; 0 when direct or unreachable
	uint8	flags;			// bit 0 direct, bit 1 unreachable, bit 2 the flood in use this frame stopped at the cap, bit 3 doorway scale < 1
	uint16	pad;
	float	lossDb[3];		// combined loss, low / mid / high
};
compile_time_assert( sizeof( sndOccLogVoice_t ) == 16 );

class idSoundOcclusion
{
public:
	// creates world.occlusion (new TAG_AUDIO), allocates the label pool, the heap, one slot per area and the
	// reverse-edge table (Init)
	static void	OnMapAcousticsLoaded( idSoundWorldLocal& world, const idSoundAcoustics& acoustics );
	// zeroes portalLossDb and portalOcclusion on every emitter of world, deletes world.occlusion, sets it NULL
	static void	OnMapAcousticsFreed( idSoundWorldLocal& world );

							idSoundOcclusion();		// zeroes only
							~idSoundOcclusion();	// frees what Init allocated

	// C-SB82: the label pool, the heap, one slot per area and the reverse-edge table (F6-1: one int32 per directed edge)
	// in one TAG_AUDIO block; a fatal error when it fails. acoustics must outlive this object (the end hooks delete
	// it first)
	void					Init( const idSoundAcoustics& acoustics );

	//puncho - SA3-E (DR-195): logEmitters > 0 grows the log scratch in 64-slot steps and stamps this update,
	// even with a clean flood; 0 frees it. A failed log allocation is fatal.
	// Float NaNs or infinities use each cvar's default before comparisons and stores.
	// W1, once per gated frame: reads the eight cvars into members, then decides dirty (R-SA3-5; DR-183: a change of
	// one of the five loss cvars is dirty too). Dirty: a new stamp, the heap, the pool and the range emptied, the roots
	// planted (R-SA3-7 step 1) under SndOccFlood; none when listenerArea is -1. Clean: the flood is left as it is.
	// listenerArea is listener.area after PlaceListener. It does not run steps 2 to 6
	void					BeginFrame( const idSoundAcoustics& acoustics, const idVec3& listenerPos, int listenerArea, int logEmitters );
	// R-SA3-7 steps 2 to 6, R-SA3-8: settles or discards every label nearer than range (units), until the pool is
	// full; a range at or below the largest
	// asked for in this flood returns at once. A call with work opens SndOccFlood: SA3-E calls this before it opens its
	// own SndOccEmitter scope, so that the two scopes do not nest
	void					ExtendTo( float range );

	//puncho - SA3-E (R-SA3-12 to R-SA3-15): E1's five targets only, then a log slot when enabled. soundInArea is
	// E6's area result (-1 also disables occlusion); maxDistance is Update's range in metres, not the reference's
	void					ResolveEmitter( idSoundEmitterLocal& emitter, int soundInArea, float maxDistance );

	// the settled labels of area in the current flood (0 when its slot is stale or area is out of range), least dist first
	int						GetAreaLabels( int area, const sndOccLabel_t* out[3] ) const;
	const sndOccLabel_t&	Label( int index ) const;
	// the current flood stopped at SND_OCC_MAX_LABELS; it stays set while that flood is reused (the log's bit 2)
	bool					LabelCapHit() const;

	// today's rule (ResolveOrigin): where the line from from through toward meets q's plane, slid into q's winding;
	// q's centre, not slid, when the line is parallel to the plane, on it or off it. Reads no member
	static idVec3			SlideOntoPortal( const sndPortalEdge_t& q, const idVec3& from, const idVec3& toward );
	// R-SA3-9: 0 when q is open; a shut q gives its door record's three values, else the three shut cvars. Not clamped
	void					PortalLoss( const sndPortalEdge_t& q, float out[3] ) const;
	// R-SA3-10: adds the bend between the unit vectors in and out (0 degrees = straight) to loss. Not clamped
	void					Bend( const idVec3& in, const idVec3& out, float loss[3] ) const;
	// R-SA3-11: clamp( ( |p - x| - 8 ) / 24, 0, 1 ) for a shut q with no door record, else 1
	float					DoorwayScale( const sndPortalEdge_t& q, const idVec3& p, const idVec3& x ) const;

	// the cvars as BeginFrame read them this frame
	int						GetRoutes() const;			// s_occlusionRoutes, 1 to 3
	float					GetMinCutoff() const;		// s_occlusionMinCutoff, Hz
	float					GetMuffle() const;			//puncho - DR-206: s_occlusionMuffle, mid-band fraction, 0 to 2
	float					GetMaxLossDb() const;		// s_occlusionMaxLossDb: the clamp of every summed band (R-SA3-27)

	bool					GetLogVoice( const idSoundEmitterLocal* emitter, sndOccLogVoice_t& out ) const;

private:
	void					PushLabel( sndOccLabel_t& made, int crossedEdge );

	const idSoundAcoustics*	acoustics;			// Init's; read only while this object lives
	byte*					block;				// one Mem_Alloc16: labels, heap, slots, reverseEdge
	sndOccLabel_t*			labels;				// SND_OCC_MAX_LABELS, in the order they were made
	sndOccHeapEntry_t*		heap;				// SND_OCC_MAX_LABELS: every label made and not yet popped
	sndOccAreaSlot_t*		slots;				// numAreas
	int32*					reverseEdge;		// NumEdges(): the other directed edge of each edge's double portal; -1 none
	int						numAreas;
	int						numLabels;
	int						numHeap;
	uint32					stamp;				// the current flood's
	float					requested;			// the largest range asked for in this flood, kept across calls
	idVec3					lastListenerPos;	// the inputs of the current flood
	int						lastListenerArea;	// an area no listener has until the first BeginFrame (D-49)
	bool					capHit;				// the current flood stopped at SND_OCC_MAX_LABELS
	bool					capWarned;			// the cap has warned on this map
	// the cvars, read once per gated frame by BeginFrame; the flood and the helpers read only these
	int						routes;
	float					shutLossDb[3];
	float					bendScale;
	float					maxLossDb;
	float					minCutoff;
	float					muffleScale;		//puncho - DR-206: fills the 4-byte gap before logSlots on x64

	//puncho - SA3-E (R-SA3-25, DR-193): absent while logging is off, freed with the map's object
	sndOccLogSlot_t*			logSlots;
	int						numLogSlots;
	uint32					logFrame;			// this update, independent of the flood's stamp (a clean frame reuses it)
#if defined( USE_SOUND_MIXER )
	//puncho - W1-R: no constructor edit above the source's profile events.
	uint64					wallUpdateUs = 0;
	int						wallRays = 2;
	int						wallEdge = 2;			//puncho - NPD: s_occlusionEdge (0 legacy, 1 D1, 2 D1+D2)
	int						wallMemoEdge = -1;
	float					wallRadius = 48.0f;
	float					wallScale = 1.0f;
	bool					wallShow = false;
	bool					wallStatics = false;	//puncho - TE7g: s_acousticWallStatics and a placed static, read with the cvars
	int						wallCounts[4] = {}; // emitters, blocked centre rays, all point traces; //puncho - TE7g: those a static answered, and rule C's closing traces into one (AXTE7G-O-6)
	int						wallPointTests = 0;		//puncho - NPD: WallAir point-contents calls this update
	int						wallEdgeProbes = 0;		//puncho - NPD: D2 edge probe traces this update
	int						wallEdgeChecks = 0;		//puncho - NPD: D2 edge visibility check traces this update
	int						wallEdgeFound = 0;		//puncho - NPD: D2 legs that found a valid diffracting edge this update
	//puncho - TE7g (step 4): the placed statics near one sound's rays, gathered once for its four (ResolveWalls); -1: all
	int						wallGathered = -1;
	int						wallGather[SND_WALL_GATHER_MAX];
	//puncho start - CR3 (CR3-DESIGN D1 to D3, D6; DR-772): the dry route's legs. legCounts: legs traced, of them blocked, their
	// point traces, legs a memo entry answered (this update's, beside wallCounts); //puncho - CR3 r1: legs the budget deferred.
	// The memo (DR-772 (3), fallback b): a leg's result by its two ends; an entry counts while its stamp is wallMemoStamp, which
	// moves whenever an input of the leg rays does (the wall cvars, the loss clamp, the placed statics). 20 KB
	//puncho - CR3 r1 (AXCR-P-2): 4-way sets, 128 x 4 (the ends' hash & 127), so two live legs of one slot no longer evict each
	// other; a miss takes a way of an old stamp, else the set's least recently used. (DR-775) every leg with its side rays
	struct sndWallLegMemo_t
	{
		float				ends[6];			// near, far
		float				mean[2];			// WallLeg's, 0 when it fitted none
		uint32				stamp;				// 0: empty
		uint16				traces;				//puncho - CR3 r1 (AXCR-P-1): its point traces, a carry's estimate
		uint8				fitted;				// WallLeg's result
		uint8				rank;				//puncho - CR3 r1 (AXCR-P-2): 0 the set's most recently used way, 3 the least
	};
	static const int		SND_WALL_MEMO_SETS = 128;
	static const int		SND_WALL_MEMO_WAYS = 4;
	int						legCounts[6] = {};		//puncho - CR3 r2 (AXCR-O-8): [5] new legs: memo misses with no carry
	uint32					wallMemoStamp = 0;
	float					wallMemoInputs[4] = {};		// rays, radius, scale, the loss clamp: as the stamp was taken
	bool					wallMemoStatics = false;
	const sndPlacedStatic_t*	wallMemoPlaced = NULL;
	int						wallMemoNumPlaced = 0;
	int						wallMemoDeclReloads = 0;	//puncho - NPB: (A review, AXNPA-C-4, -N-4) c_declReloads as the stamp was taken
	sndWallLegMemo_t		wallMemo[SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS] = {};
	//puncho start - CR3 r1 (AXCR-P-1, AX-CR-PERF 3): the leg trace budget (s_occlusionRouteWallTraces) an update. A memo miss
	// traces a starting voice's leg held nowhere at once, outside the budget; a new leg (no carry) while the update's budget
	// traces are under the budget; a moved leg (its carry's ends moved) once its age reaches legGate and its last count fits
	// what is left of half the budget (or nothing was traced yet). Any other plays its carry (sndRouteLeg_t), a new one
	// nothing, until its turn. Ages count updates (legUpdate), never the clock
	uint32					legUpdate = 0;			// this update's number, from a count every occlusion object shares
	uint32					legValidFrom = 0;		// a carry holds from this update on: set when wallMemoStamp moves
	int						legBudget = 0;			// the cvar as read this update; 0 no limit
	int						legBudgetTraces = 0;	// this update's leg traces the budget counts
	int						legGate = 1;			// 1 to 1024 (CR3 r2): +1 after an update that refused a moved leg, -1 after one that did not (//puncho - CR3 r3: halved, at least 1)
	bool					legRefused = false;		// this update refused a moved leg past the gate
	//puncho - CR3 r4 (AXCR-O-12 = AXCR-P-12): the seen word's clock (sndRouteLeg_t::seen): BeginFrame's count of this object's
	// armed updates, a clean flood's too, so it runs through a silence, where legUpdate stands still
	uint32					seenClock = 0;
	//puncho end
	//puncho start - CR3 r2 (AXCR-O-7 = AXCR-P-6): the gate's top is SND_LEG_GATE_MAX 1024 (it follows the queue), and what
	// ListWallRays shows of the queue: the oldest moved leg this update deferred (updates since its carry was traced or
	// answered) and the distinct moved legs it deferred (by their ends' hash, up to SND_LEG_WAIT_MAX)
	static const int		SND_LEG_WAIT_MAX = 128;
	int						legOldest = 0;
	int						legWaiting = 0;
	uint32					legWaitHash[SND_LEG_WAIT_MAX] = {};
	//puncho end

	void					RefreshWalls( const idSoundWorldLocal& world );
	//puncho - NPC: (C2.2) kind: SND_LEG_FULL the centre ray and, when it counts a hit, the three side rays (CR3's); SND_LEG_CENTRE the
	// centre ray alone (a straight leg beside an opening way)
	bool					WallLeg( const idVec3& start, const idVec3& end, const idVec3& source, idRenderWorld* renderWorld,
									 bool& blocked, float mean[2], int kind = 0 );
	//puncho - NPC: (C2.2) three answers, SND_LEG_NONE (never traced: no carry held), SND_LEG_CLEAR (held, nothing fitted: no loss) and
	// SND_LEG_LOSS (mean written); the memo keyed by the leg's kind beside its ends. grant: -1 CR3's budget (s_occlusionRouteWallTraces),
	// else a straight leg's: 1 granted a trace this update by the plan (PlanStraightLegs), 0 not
	int						RouteLeg( const idVec3& start, const idVec3& end, idRenderWorld* renderWorld, bool starting,
									  sndRouteLeg_t& carry, float mean[2], int kind = 0, int grant = -1 );
	bool					RouteHeard( const idSoundEmitterLocal& emitter, const float gainDb[], float distance, float lowDb ) const;
	void					RouteLegs( idSoundEmitterLocal& emitter, const sndOccLabel_t& label, const idVec3& point,
									   const idVec3& lastPoint, const float bendAt[3], int mask, bool starting, int& held, float loss[3] );
	//puncho end
	//puncho start - NPC: (NP-DESIGN r2 C1 to C6) the dry's ways under s_occlusionWays. BeginWays: once a gated update after BeginFrame,
	// the switch latched (on only with the place switch on, the energy law and a room flood holding A's openings), the room flood from
	// P (C1), the straight legs' plan (C6). ResolveWays: in place of ResolveEmitter while latched on. The rest: snd_occlusion.cpp's
public:
	void					BeginWays( idSoundWorldLocal& world );
	bool					WaysOn() const { return waysOn; }
	void					ResolveWays( idSoundEmitterLocal& emitter, int soundInArea, float maxDistance );
#if !defined( ID_RETAIL )
	// the print's line (NPC ways) of this update's counts and its reach
	void					PrintWays( int soundTime ) const;
#endif
	float					WaysReachM() const { return waysReachM; }
	// fixtures (s_occlusionWaysFixture): RouteLeg's three answers and the memo's two kinds on one pair of ends; one line each
	void					WaysFixture( const idSoundWorldLocal& world );
	//puncho - NPD: (NP-DESIGN r2 section 6) F1-F6 collision + Maekawa + fade + memo-kind fixtures (s_occlusionEdgeFixture)
	void					EdgeFixture( const idSoundWorldLocal& world );
private:
	void					PlanStraightLegs( idSoundWorldLocal& world );
	void					RouteLegsRoom( idSoundEmitterLocal& emitter, const sndRouteLabel_t& label, const idVec3& point,
										   const idVec3& lastPoint, const float bendAt[3], int mask, bool starting, int& held, float loss[3] );
	//puncho - NPC: (C2.1) an opening's doorway: its door's portal (a double door's two records alike), else the opening, both directions
	int						WaysDoorway( int edge ) const;
	bool					waysOn = false;
	float					waysReachM = 16.0f;			// C6: s_occlusionDirectReach, lowered toward 8 m while straight legs wait
	int						straightBudget = 0;			// the cvar as read this update; 0 no limit
	int						straightBudgetTraces = 0;	// this update's straight leg traces the budget counts
	int						waysCounts[16] = {};		// SND_WAYS_COUNT_*: this update's, for the print
	uint32					shutSerial = 0;				// the shut doors' set, moved when it changes (the leg memo's stamp follows it)
	uint32					wallMemoShutSerial = 0;
	uint32					shutDoorsHash = 0;			// FNV-1a over ALL shut doors (no 64-door truncation)
	int						numShutDoorsLast = -1;
	static const int		SND_SHUT_DIFF_MAX = 8;
	int						shutDoorsPrev[64] = {};
	int						numShutDoorsPrev = -1;
	int						shutChangedEdges[SND_SHUT_DIFF_MAX] = {};
	int						numShutChanged = 0;
	bool					shutChangedOverflow = false;
	// F2-08: per-update snapshot of selective door changes for ResolveWalls per-emitter AABB filtering
	uint32					wallShutPrevSerial = 0;
	int						wallShutChangedEdges[SND_SHUT_DIFF_MAX] = {};
	int						wallShutNumChanged = 0;
	bool					wallShutOverflow = false;
	// P1-M6: persistent door-toggle edge list & widest gather pad so deferred carries and wide diffraction legs invalidate cleanly
	uint32					wallShutUpdate = 0;
	int						wallShutLastEdges[SND_SHUT_DIFF_MAX] = {};
	int						wallShutLastNum = 0;
	float					wallMaxGatherPad = 138.0f;
	int						waysPrevAsked = 0;			// previous update's straight-leg ask count (skip scan when 0)
	//puncho - NPC: (C3) a leg's gathered shut doors (WallLeg, as its statics): their indices into shutDoors; -1 all
	int						wallDoorsGathered = 0;
	int						wallDoorGather[16] = {};
	//puncho - NPC: (C2.2) the last WallLeg's centre ray alone: its fit (blocked and finite) and its two-band loss, and its traces, so a
	// sound in P seeds its straight carry from ResolveWalls' own rays
	bool					wallCentreFitted = false;
	float					wallCentreMean[2] = {};
	int						wallCentreTraces = 0;
	//puncho end

	struct sndWallFirstRun_t
	{
		idVec3				H;
		idVec3				n;
		idVec3				exitPt;
		idVec3				exitN;
		float				t;
		int					entrySeg;
		bool				valid;
		bool				hasExit;
		bool				endAir;
		bool				endAirKnown;
	};
	bool					ResolveWalls( idSoundEmitterLocal& emitter );
	int						WallTrace( trace_t& trace, const idVec3& start, const idVec3& end );	//puncho - TE7g: -1 model 0, else the static
	bool					WallVisible( trace_t& trace, const idVec3& start, const idVec3& end );	// skips non-acoustic surfaces (grates/undrawn)
	void					GatherWallStatics( const idVec3& start, const idVec3& end, float pad );
	void					GatherWallDoors( const idVec3& start, const idVec3& end, float pad );
	bool					WallAir( const idVec3& p );	//puncho - NPD: CONTENTS_SOLID point test on model 0 and gathered statics
	bool					WallEdgeProbe( const idVec3& start, const idVec3& end, const idVec3& source, const idVec3& direction,
								const sndWallFirstRun_t& firstRun, const float throughLoss[2], idRenderWorld* renderWorld,
								float mean[2], bool logDetail = false );
	bool					WallRay( const idVec3& start, const idVec3& end, const idVec3& source,
								idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun = NULL );
	template< bool draw >
	bool					TraceWallRay( const idVec3& start, const idVec3& end, const idVec3& source,
								idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun = NULL );
public:
	static void				ListWallRays( const idSoundWorldLocal& world );

	//puncho start - WP-R3a12 R3a2 (R-R3-11 to R-R3-16): the route tables, the label snapshot and the per-zone call, in
	// one more TAG_AUDIO block that Init makes (InitRoutes) and the destructor frees. Main thread only; nothing is saved
	// or sent
	const sndRouteEdge_t*	GetRouteEdges( int& count ) const;			// R-R3-11: one a directed edge, GetEdges()'s order
	//puncho - PB2a (PB-DESIGN D4, trap 7): the routes stay keyed by the group (the zone builder's zone, BAK_AREAS.zone),
	// the per-room sets by the room (the bake's NumZones(), its records). Group g's main room is room g, so an area's group
	// is also the room a source or the listener in it plays in until PB2b places them by position
	//puncho - PB2b: placed now (idSoundAcoustics::RoomOfPoint): P and a source of another group may be any room of it
	int						NumRouteZones() const;						// R-R3-12: //puncho - PB2a: the bake's NumGroups()
	int						NumRouteRooms() const;						//puncho - PB2a: the bake's NumZones(), its rooms
	int						RoomGroup( int room ) const;				//puncho - PB2a: -1 out of range
	int						ZoneOfArea( int area ) const;				// -1 out of range or in no zone; //puncho - PB2a: the group
	const int*				ZoneAreas( int zone, int& count ) const;	// its areas ascending; NULL and 0 out of range
	// R-R3-15, units: 0 at every BeginFrame; ResolveEmitter raises its zone's to its range while the bake is armed; 0
	// for a zone out of range or an unarmed bake
	//puncho - PB2a: by group (RaiseZoneRange raises by area); a room id past the groups reads 0: no emitter is placed in an
	// extra room before PB2b, so none is listed by range
	//puncho - PB2b (AXPB2AC-1): a room's callers read ZoneRange( RoomGroup( room ) ) (snd_reverb.cpp)
	float					ZoneRange( int zone ) const;
	// R-R3-13, R-R3-14: ExtendTo( rangeUnits ), then every label of the flood copied into the snapshot member by member,
	// stamped with the flood's generation. Once for a set of zones, with the largest of their ranges
	void					PrepareRoutes( float rangeUnits );
	// R-R3-14: SndRoute_Resolve over the zone's candidates, its areas' settled labels read through the snapshot, with
	// rangeUnits. A zone out of range, an unarmed bake, no snapshot of this flood or a range beyond the one prepared gives
	// valid 0 with every output initialised. The candidates go to a scratch of this object. trace (not retail, NULL
	// otherwise) receives the input resolved
	//puncho - PB2a: zone is a room, mapped to its group first (RoomGroup); the group's areas' labels and the core's zone
	bool					ResolveZoneRoute( int zone, float rangeUnits, const float listener[3], float aperture,
												const float heldDir[3], bool hasHeld, sndRouteOut_t& out, sndRouteTrace_t* trace ) const;
	uint32					RouteGeneration() const { return snapshotStamp; }	//puncho - R3a3 (DR-555): its stamp
	// R-R3-16 (not retail): s_listRoomRoutes [aperture], the route dump TOOLS/conv/roomroute --replay reads
	static void				ListRoomRoutes( idSoundWorldLocal& world, float aperture );
	//puncho start - R3b2 (R-R3-35): the room sources' collector, cleared with the ranges at every BeginFrame. A
	// registration marks its zone; search raises the zone's wet reach to SndRoomWet_Reach's (out), P registers without
	// one. Round 2 (AXR3b2S-1, DR-566): the wet reach is a range set of its own, ZoneWetRange, which no live track reads
	// in R3b2; ZoneRange stays the dry emitters' (ResolveEmitter's), build 105's
	bool					RoomSourcesReady() const;		// an armed bake with its route tables
	void					CollectRoomSource( int zone, const sndRoomWetBoundIn_t& bound, bool search, sndRoomWetBoundOut_t& out );
	bool					ZoneRegistered( int zone ) const;
	float					ZoneWetRange( int zone ) const;	// units; 0 for a zone out of range or not ready
	bool					RouteLossNonnegative() const;	// every door and shut loss, the bend scale and the clamp >= 0
	// R3b3's PREPARE supplement: SndRoomNeighbours_Walk from listenerArea into the map block's scratch; the zones'
	// count, at most 16; the walk's bounds and truncation in RoomNeighbourStats
	//puncho - PB2b (trap 3): then, on a map whose zones split, the rooms owning a probe in the listener's 27 cells, P left out
	//puncho - PB3 (trap 3) + PB2br1 (AXPB2BC-2, AXPB2BP-3): with openings, instead: the rooms across openings from P (depth 1),
	// the walk's depth-1 groups each with the room by place of its area at the listener, the rooms at depth 2, then the walk's
	// depth-2 groups; each once, P left out, at most 16. Without openings, PB2b's rule as it was
	int						RoomPrepareNeighbours( int listenerArea, const idVec3& listenerPos, int P, int outZones[SND_ROOMNBR_MAX_ZONES] );
	const sndRoomNeighbourStats_t&	RoomNeighbourStats() const { return neighbourStats; }
	//puncho - R3b2 round 3 (AXR3b2S2-1, DR-567): the shadow discovery's store, in the route block (8 B a zone). The
	// reverb's preparation runs SndRoomShadow_Pass on it; its ResetRooms clears it, a new map's block starts zeroed
	const float*			RoomWetRanges() const { return zoneWetRanges; }	// numRouteRooms (PB2a); NULL with no route tables
	sndRoomShadow_t&		RoomShadow() { return roomShadow; }
	float					ZoneShadowEnergy( int zone, int P, float trackEnergy ) const { return SndRoomShadow_Energy( roomShadow, zone, P, trackEnergy ); }
	// the pass's prepare: PrepareRoutes( rangeUnits ) unless this flood's snapshot already covers rangeUnits
	void					PrepareShadowRoutes( float rangeUnits );
	//puncho end
	//puncho start - PB3 (PB-DESIGN D8, trap 5): a room of P's group other than P is routed through the doorways the bake
	// measured, by a small room flood from P (snd_roomflood.h) into the route core, never folded into P. Only on a bake
	// with openings (its own block, made by InitRoutes): every other map's route block, lines and routes are as before
	int						NumRoomOpenings() const { return numRoomOpenings; }
	// once a preparation, after the area flood's BeginFrame: the room flood from P (-1 none) for the listener's position,
	// from the listener when P holds a probe in his area, else carried on from the area label of P's nearest him (trap 5);
	// the same P, flood stamp and requested range keep the last one
	void					PrepareRoomFlood( int P, int listenerArea, const float listener[3] );
	// true when room is routed by that flood: openings, a flood from P of this stamp, room in P's group and not P
	bool					RoomFloodRoutes( int room ) const;
	//puncho - CR45 (CR4, CR5; R6, R7): a room's exit and P's entry from the flood that resolved route (only right after that
	// ResolveZoneRoute); false with none. ExitDistanceSq: squared units from p to the winding of the edge it named; -1 none
	bool					RouteExit( int zone, const sndRouteOut_t& route, int P, sndRouteExit_t& out ) const;
	float					ExitDistanceSq( int edge, const float p[3] ) const;
	//puncho - PB3r1 (AXPB3M-1): the reverb's ResetRooms (s_restart, a lost device): every route memo and the room flood forgotten,
	// as a dirty BeginFrame forgets them (ClearRouteMemo)
	void					ForgetRoomRoutes() { ClearRouteMemo(); roomReachedP = -1; }
	//puncho - PB3r1 (AXPB3C-2): true when the last room flood from P settled a label in room (a sound there is heard through
	// a doorway); false for a room it left unreached, its P, a room outside its P's group, or with no flood. The last flood
	// run is kept through BeginFrame's dirty reset (roomReachedP), for the emitters, which ask before this update's
	// preparation runs the next
	//puncho - PB4r1 (AXPB4M-1): P the caller's (the reverb's PhysicalZone): false unless the reach kept is P's own
	bool					RoomFloodReached( int P, int room ) const;
	//puncho - PB4r1 (AXPB4C-3): the reach of a new P, for the emitters of the update P changed in (they run before its
	// preparation's PrepareRoomFlood, which then makes the reach exact); nothing while P is the reach's own
	void					ReachRoomFlood( int P );
	//puncho end
	//puncho start - NPB: (NP-DESIGN r2 B1 to B4) s_acousticPlace as the reverb latched it this update. SetPlace: on a change the
	// room graph is made again, with A's cross-zone openings after BAK_ROOM_OPENINGS while on (their only read), without them
	// while off; the flood and its reach are forgotten. Under it the flood is seeded at the listener, routes every room it reaches
	// (no group test; a room of another group it cannot reach keeps its group's route), and its pool's cap is 2,048
	void					SetPlace( bool on );
	bool					PlaceOn() const { return placeMode; }
	bool					RoomFloodOn() const { return roomBlock != NULL && numRoomOpenings > 0; }
	// B1 step 2: label corrected on the planes of its openings: the nearest whose plane pos lies beyond (the other room's side),
	// within 320 units of its winding for the listener, 160 for a sound; edge its graph edge, -1 none (label returned)
	//puncho - NPB r1: (AXNPB-C-2, -N-5) the openings pos lies beyond, nearest first, at most max (the listener tries the next when the
	// nearest is blocked); the listener's leave out a shut door's (a sound's plane test holds whatever the door: it takes no trace).
	// The count; the room across is PlaceFarRoom's
	int						PlaceCorrect( int label, const float pos[3], bool listener, int* edges, int max ) const;
	//puncho - NPB r1: (item 13) a sound's correction chained, with no trace: from label the nearest opening it lies beyond names the room
	// across, from that room again, at most SND_PLACE_CHAIN steps, never back to a room of the chain; the room
	int						PlaceCorrectChain( int label, const float pos[3] ) const;
	// the listener's check of that correction: one clear trace from pos to the winding's point nearest it (2 units in)
	bool					PlaceEdgeClear( int edge, const idVec3& pos ) const;
	//puncho - NPB r1: (AXNPB-O-1) B2's hysteresis on the one opening between from and to nearest pos within 320 units (an edge of from
	// into to; item 13: chainEdge, the first opening of this update's chain of corrections out of from, and crossEdge, the opening his P
	// was crossed into from by one, each when listed in from or in to): how far pos lies past its plane into to; edge -1 and 0 with none
	float					PlaceHoldPast( int from, int to, const float pos[3], int& edge, int chainEdge = -1, int crossEdge = -1 ) const;
	// B4: each room across one of P's openings (every opening measured, at most max rooms kept) with e = 1 - dist( L, winding ) / width above 0,
	// the largest of its openings; the count
	//puncho - NPB: saturated: e is 1 within hold units of the winding (B2's hysteresis), so P's change itself moves no weight
	//puncho - NPB r1: (AXNPB-C-2) a shut door's opening weighs nothing; (item 13) crossEdge, the opening his P crossed into P from
	// another room (listed in that room), weighs that room by his distance to it as P's own openings do
	int						RoomPlaceWeights( int P, const float L[3], float width, float hold, int* rooms, float* weights, int max, int crossEdge = -1 ) const;
	//puncho - NPB r1: (item 13) the room listing a graph edge (its near room) and the room it leads to; -1 out of range
	int						EdgeNearRoom( int edge ) const;
	int						EdgeFarRoom( int edge ) const;
	//puncho start - NPE: (NP-DESIGN r2 section 7) same-room spill opening selection, door loss and direct edge geometry
	float					RoomEdgeDoorLoss( int edge, float lossDb3[3] = NULL ) const;
	void					RoomSpillOpening( int P, const float L[3], float width, float hold, int crossEdge, int holdRoom, bool holdFromBand,
											  int& nearOpenRoom, int& nearOpenEdge, int& nearShutRoom, int& nearShutEdge ) const;
	int						RoomDirectEdge( int P, int targetRoom, const float L[3], int crossEdge, int preferredEdge,
											float& outAreaM2, float outNearest[3], float& outRadius, float& outDistM, float outDoorLoss3[3] ) const;
	//puncho end
	//puncho start - NPB r1: (AXNPB-C-2) and stage C's C3: the shut doors, every used BAK_DOORS record whose portal is shut, by its
	// portal edge's winding (the door's whole frame), made again each update the reverb latches the place switch (RefreshShutDoors).
	// ShutDoorCrossed: a segment crossing one of their windings, not within 2 units of either end; lossDb, when not NULL, sums the
	// doors' losses per band
	void					RefreshShutDoors();
	//puncho - NPC: (C3) gather: the indices into the list to test (a leg's gathered doors), NULL every one
	bool					ShutDoorCrossed( const idVec3& a, const idVec3& b, float lossDb[3], const int* gather = NULL, int numGather = 0,
											 bool skipNearEnds = true ) const;
	static bool				ShutDoorBlocked( const void* context, const idVec3& a, const idVec3& b );
	bool					RoomEdgeShut( int edge ) const;
	//puncho - NPC: (C3) the used BAK_DOORS record on a door record's portal: itself when used; under the place switch a shadowed one's
	// (a double door's second record, since A-r1 its own opening) is its portal's first record, so its opening is shut, charged and
	// planed as that door's; -1 none (a mismatch, or shadowed with the switch off: 187's rule)
	int						UsedDoor( int door ) const;
	int						NumShutDoors() const { return numShutDoors; }
	// the room route memo's asks and hits under the place switch, this map (item 7's print)
	unsigned int			RoomMemoAsks() const { return roomMemoAsks; }
	unsigned int			RoomMemoHits() const { return roomMemoHits; }
	//puncho end
	// the room flood's pool this map: the most labels a flood made and the floods that filled it
	int						RoomFloodMostLabels() const { return roomFloodMost; }
	int						RoomFloodFull() const { return roomFloodFull; }
	//puncho end

private:
	void					InitRoutes( const idSoundAcoustics& acoustics );
	void					ClearZoneRanges();
	void					RaiseZoneRange( int area, float range );
	int						CollectZone( int zone, int* out ) const;

	byte*					routeBlock = NULL;			// one Mem_Alloc16, the parts below in this order
	int						routeBlockBytes = 0;
	sndRouteLabel_t*		snapshot = NULL;			// SND_ROUTE_MAX_LABELS
	sndRouteEdge_t*			routeEdges = NULL;			// numRouteEdges
	int*					routeCandidates = NULL;		// SND_ROUTE_MAX_LABELS: ResolveZoneRoute's scratch
	int*					zoneOfArea = NULL;			// numAreas
	int*					zoneFirst = NULL;			// numRouteZones + 1 offsets into zoneAreas
	int*					zoneAreas = NULL;			// numAreas, of which the areas in no zone are unused
	float*					zoneRanges = NULL;			// numRouteZones, units
	int						numRouteEdges = 0;
	int						numRouteZones = 0;			//puncho - PB2a: the groups
	int						numRouteRooms = 0;			//puncho - PB2a: the rooms (records), at least the groups
	int*					roomGroup = NULL;			//puncho - PB2a: numRouteRooms, after the shadow's serials: BAK_ROOMS.zone, -1 none
	sndRouteMemo_t*			routeMemo = NULL;			//puncho - PB2b (AXPB2AP-1): after roomGroup, only where a zone split; else NULL
														//puncho - PB2br1 (AXPB2BP-1): one a group (numRouteZones)
	int						routeEdgesCut = 0;			// windings of more than SND_ROUTE_MAX_POINTS points
	int						snapshotLabels = 0;
	uint32					snapshotStamp = 0;			// the flood stamp copied; 0 none
	float					snapshotRange = 0.0f;		// the flood's requested range when copied, units
	//puncho end
	//puncho start - R3b2 (R-R3-35, C-R3-15): in the route block after zoneRanges: the queue, then seen and the flags
	int*					neighbourQueue = NULL;		// 2 * SND_ROOMNBR_MAX_AREAS: area, depth
	unsigned char*			neighbourSeen = NULL;		// numAreas
	unsigned char*			zoneRegistered = NULL;		// numRouteZones; //puncho - PB2a: numRouteRooms, a source's room
	float*					zoneWetRanges = NULL;		// numRouteZones, units, after zoneRanges (round 2, AXR3b2S-1); //puncho - PB2a: numRouteRooms
	int						neighbourDepth[SND_ROOMNBR_MAX_ZONES] = {};
	sndRoomNeighbourStats_t	neighbourStats = {};
	bool					doorLossNonnegative = false;	// InitRoutes: every door record's three losses >= 0
	sndRoomShadow_t			roomShadow = {};			// round 3 (AXR3b2S2-1): its arrays after zoneWetRanges
	//puncho end
	//puncho start - PB3: the room flood's block, NULL on a bake with no opening; the parts in InitRoomFlood's order
	void					InitRoomFlood( const idSoundAcoustics& acoustics );
	byte*					roomBlock = NULL;
	int						roomBlockBytes = 0;
	int						numRoomOpenings = 0;
	sndRoomFloodGraph_t*	roomGraph = NULL;			// 2 edges an opening
	sndRoomFloodState_t*	roomFlood = NULL;			// the last flood's labels and settled rooms
	float*					roomEdgeLoss = NULL;		// 3 an edge: its door's loss while the door's portal is shut, else 0
	int*					roomSelf = NULL;			// numRouteRooms: each room its own zone, the core's zone table
	int*					roomAreaFirst = NULL;		// numRouteRooms + 1 offsets into roomAreas
	int*					roomAreas = NULL;			// each room's areas holding a probe of it, ascending
	unsigned char*			roomSeen = NULL;			// numRouteRooms: the neighbour walk's
	unsigned char*			roomReach = NULL;			//puncho - PB3r1 (AXPB3C-2): numRouteRooms, SndRoomFlood_Reach's of the last flood
	sndRoomFloodParms_t*	roomFloodParms = NULL;		//puncho - PB3r1 (AXPB3P-2): the last flood's, for its resumption by the resolutions
	int						roomFloodP = -1;			// the last flood's P; -1 none
	int						roomReachedP = -1;			//puncho - PB3r1 (AXPB3C-2): the P of the last flood run, kept to the next run
	uint32					roomFloodStamp = 0;			// the area flood's stamp it was made on; 0 none
	float					roomFloodRequested = 0.0f;	// and that flood's requested range (the carried label's)
	int*					roomCandidates = NULL;		// 4 ints: a room's settled labels for the core
	bool					roomFloodWarned = false;	// its pool was full once on this map
	//puncho - NPB: the graph's mode (SetPlace), the edges allocated (BAK_ROOM_OPENINGS and, with A's section, its openings too),
	// the pool's use on this map (the gate's "never full")
	bool					placeMode = false;
	int						numRoomOpeningsBase = 0;
	int						roomFloodMost = 0;
	int						roomFloodFull = 0;
	//puncho - NPB: (cost) under s_acousticPlace a room's last resolution through the room flood, in the room block (one a room): the
	// same flood (roomFloodGen, up at every Begin, SetPlace and memo clear) and the same inputs give its output again, as the area
	// flood's memo does for a group, so a still listener resolves no room twice
	sndRoomRouteMemo_t*		roomRouteMemo = NULL;		// snd_occlusion.cpp's
	uint32					roomFloodGen = 1;
	//puncho - NPB r1: in the room block: each BAK_DOORS record's first portal edge (-1 none), the shut doors' portal edges (numShutDoors
	// of them)
	int*					doorEdge = NULL;
	int*					shutDoors = NULL;
	int						numShutDoors = 0;
	int						numDoorEdges = 0;
	mutable unsigned int	roomMemoAsks = 0;
	mutable unsigned int	roomMemoHits = 0;
	//puncho end
	//puncho - PB2br1 (AXPB2BP-1): in the route block after the memos: the group whose candidates routeCandidates holds,
	// for routeMemo[ that group ]; -1 none. NULL where the memos are
	int*					routeCandGroup = NULL;
	//puncho - PB2br1 (AXPB2BM-2): every memo and the room flood's key forgotten; BeginFrame's dirty reset calls it, so no
	// memo of an old stamp survives the stamp's wrap
	void					ClearRouteMemo();
	//puncho start - DL4a (R-DL-6): the energy law's own route of each channel, and the flood's counts for s_distanceRoutes
public:
	// the current flood: labels made, labels settled, edge inspections, the range it was extended to (units)
	void					FloodCounts( int& made, int& settled, unsigned int& inspections, float& requestedUnits ) const;
private:
	// SndDistanceRoute_PickChannels over the emitter's channels on ResolveEmitter's routes: each positional occluded
	// channel's own route fields; any other keeps what ShareRoute gave it
	//puncho - NPC: (C5) straightAt: the straight way's index in found (-1 none); beside an opening way the coupled send's pick leaves it out
	void					ResolveChannelRoutes( idSoundEmitterLocal& emitter, const sndDistanceRoutes_t& found, int straightAt = -1 ) const;
	//puncho end
	//puncho - DL5a r3 (AXDL5AR-1): a channel's coupled path out of area (the room lookup's verified one) when its dry fell
	// back to another area: ResolveEmitter's routes for an emitter in area on this flood, extended to rangeM, and the
	// channel's own pick among them (SndDistanceRoute_Pick); best -1 none. Writes nothing but pick and the flood
public:
	void					PickFrom( const idSoundEmitterLocal& emitter, int area, const sndDistanceResolved_t& curve, double rangeM,
									  sndDistanceRoutePick_t& pick );
	//puncho - DL4 r4 (AXDL4R2-3): the baked routes' interned chains (SndDistanceRoute_InternChain), ResolveEmitter's and
	// PickFrom's keys; BeginFrame counts its updates; a new map's object starts it empty. 120 KB (DL8b1: the spill marks)
private:
	sndDistanceChains_t		dlChains = {};
#endif
};

ID_INLINE int idSoundOcclusion::GetAreaLabels( int area, const sndOccLabel_t* out[3] ) const
{
	if( area < 0 || area >= numAreas || slots[area].stamp != stamp )
	{
		return 0;
	}
	const sndOccAreaSlot_t& slot = slots[area];
	for( int i = 0; i < slot.count; i++ )
	{
		out[i] = &labels[ slot.label[i] ];
	}
	return slot.count;
}

ID_INLINE const sndOccLabel_t& idSoundOcclusion::Label( int index ) const
{
	assert( index >= 0 && index < numLabels );
	return labels[index];
}

ID_INLINE bool idSoundOcclusion::LabelCapHit() const
{
	return capHit;
}

ID_INLINE int idSoundOcclusion::GetRoutes() const
{
	return routes;
}

ID_INLINE float idSoundOcclusion::GetMinCutoff() const
{
	return minCutoff;
}

ID_INLINE float idSoundOcclusion::GetMuffle() const
{
	return muffleScale;
}

ID_INLINE float idSoundOcclusion::GetMaxLossDb() const
{
	return maxLossDb;
}

#endif	//puncho - R3b2: SND_OCCLUSION_PLAIN_ONLY
#endif /* !__SND_OCCLUSION_H__ */
