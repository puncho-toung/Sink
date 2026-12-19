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

//puncho - SB4-L (R-SB4-1, R-SB4-5 step 2, R-SB4-8 to R-SB4-14, R-SB4-26, R-SB4-30, R-SB4-31, R-SB4-34): the reverb's map hooks, the arm and the probe lookup
#include "precompiled.h"
#pragma hdrstop

#include "snd_local.h"
#include "snd_acoustics.h"
#if defined( USE_SOUND_MIXER )
#include "snd_occlusion.h"
#include "snd_roomroute.h"
#endif
#include "snd_reverb_local.h"

/*
===============================================================================

	The lookup (R-SB4-8 to R-SB4-14) runs at most once per update of the playing world's gated arm, at W1: once armed,
	and only with the listener in an area the bake has. Every order in it is
	fixed by content: the flood settles entries, not areas (DR-184), popping offers by least path length, ties by area
	number, then portal index, then the order they were offered; an area settles at most two entries, through different
	portals; edges in the graph's order (SB3's, by area then GetPortal); probes read after the flood, areas in the order
	they were visited, cells x fastest. No hash table, pointer value or allocation order is read, and the blend's
	denominator is at least 0.05, so equal positions and door states give equal targets to the bit, run to run, at a cut
	or once every portal's openness has settled. Bounded per update by 16 areas, 32 settled entries and 864 cells and
	probes (C-SB66). On a map with no bake nothing here runs but the member's construction and destruction: Init's memset
	from the world's constructor, Detach from its destructor (a free of NULL and DetachReverb); W1 is inside the gated
	arm, and the hooks run only for a baked map.

===============================================================================
*/

// R-SB4-30, H1 (SB4-C's line) and R-SB4-14. SB4-Z defines the other three; none changes a bake, none is saved or sent
#if defined( USE_SOUND_MIXER )
//puncho - C4-R: the voice already includes its gain, this is the room input level.
idCVar s_acousticReverbSend( "s_acousticReverbSend", "0.35", CVAR_SOUND | CVAR_FLOAT, "room input gain" );
idCVar s_acousticReverbFadeMs( "s_acousticReverbFadeMs", "400", CVAR_SOUND | CVAR_FLOAT, "room fade in ms", 50.0f, 2000.0f );
idCVar s_acousticReverbSendDistance( "s_acousticReverbSendDistance", "0", CVAR_SOUND | CVAR_FLOAT, "room send distance share", 0.0f, 1.0f );
//puncho - R3a3 (R-R3-86): not archived
idCVar s_acousticRoomAperture( "s_acousticRoomAperture", "1", CVAR_SOUND | CVAR_FLOAT, "scale of every room route's energy", 0.0f, 16.0f );
//puncho - PB2b: the rig's line at each take of the listener's room; not archived
idCVar s_acousticRoomDebug( "s_acousticRoomDebug", "0", CVAR_SOUND | CVAR_INTEGER, "1: print each take of the listener's room (P)" );
//puncho - PB5: the early reflections by place, off by default: under the energy law the listener's place corrections are
// held at 0 dB (R-DL-8) until the owner rules. 0: no early input reaches the rooms (every sample as build PB4's); 1: the
// source's probe and the listener's shape each room's first 80 ms, under either distance law. Not archived
idCVar s_acousticEarlyPlace( "s_acousticEarlyPlace", "0", CVAR_SOUND | CVAR_BOOL, "1: the source's and the listener's place in a room shape its first 80 ms" );
//puncho - TE3: the traced echoes, off by default. 0: no set is made or published and every sample is build 154's; 1: the
// listener's room plays its probe's mirror paths, re-timed at his point, as echoes in its first 80 ms, its stored early
// part cut to keep the room's energy (a map baked with acoustic_echoes 0 or before TE2 has none). Not archived
//puncho - DR-735: on by default, the owner's word after listening to TE7 on build 171 ("make echoes on by default, smooth echoes by
// default. It sounds good."). TE7 plays them to 150 ms. 0 still gives build 160's sound; s_mixRecord refuses to run while this is 1
idCVar s_acousticEarlyEchoes( "s_acousticEarlyEchoes", "1", CVAR_SOUND | CVAR_BOOL, "1: the listener's room plays its traced echoes in its first 150 ms" );
//puncho - TE7b r1 (AXTE7A2B-O-1, DR-723): how the fill measures the taps in each bin. 1: each tap's own energy, shared across
// 1 ms of each edge (the hold and h_k continuous as he walks; each bin and the first 80 ms as heard off by the taps' cross terms,
// up to 3.9 dB a bin, 2.6 dB the span); 0: their summed response, each sample in its partition (TE7b's: exact as heard, but a
// tap's hold steps up to 42 dB and h_k 0.45 between points 0.25 units apart). The director's A/B. Not archived
idCVar s_acousticEarlyEchoesSmooth( "s_acousticEarlyEchoesSmooth", "1", CVAR_SOUND | CVAR_BOOL,
									"1: the early echoes' bins measured on each echo's own energy (smooth as the listener walks); 0: on their sum (exact)" );
idCVar s_acousticRoomGlideMs( "s_acousticRoomGlideMs", "300", CVAR_SOUND | CVAR_FLOAT, "ms a room's role takes to glide", 50.0f, 2000.0f );
//puncho - R3b1 (R-R3-38): not archived; read and validated finite by R3b2's collection
idCVar s_acousticRoomCoupled( "s_acousticRoomCoupled", "0.5", CVAR_SOUND | CVAR_FLOAT, "share of a foreign room's sound sent into the listener's room", 0.0f, 1.0f );
//puncho start - CR45 (CR4, CR5; R12, DR-793, DR-794): the doorway's share and the fall inside a room, under s_distanceLaw only,
// each latched once an update (Update's start). Law 0 and fall 0 are build 185 bit for bit. Not archived
idCVar s_acousticRoomCoupledLaw( "s_acousticRoomCoupledLaw", "1", CVAR_SOUND | CVAR_INTEGER,
								 "0: a foreign room's sound enters the listener's room at s_acousticRoomCoupled; 1: at the share its doorway lets through", 0, 1 );
idCVar s_acousticRoomCoupledScale( "s_acousticRoomCoupledScale", "1", CVAR_SOUND | CVAR_FLOAT,
								   "scale of the doorway's share (s_acousticRoomCoupledLaw 1)", 0.0f, 4.0f );
idCVar s_acousticRoomFall( "s_acousticRoomFall", "1", CVAR_SOUND | CVAR_FLOAT,
						   "0: a room's ring is as loud wherever its sound is; 1: it falls with the sound's distance (Barron); up to 4: that fall scaled", 0.0f, 4.0f );
//puncho end
//puncho start - NPB: (NP-DESIGN r2 B) his room by place, the blend, one flood; canonical default ON (falls back cleanly on bakes without cross-zone openings).
idCVar s_acousticPlace( "s_acousticPlace", "1", CVAR_SOUND | CVAR_INTEGER,
						"1: the listener's room is his room by place, changing on the doorway's plane, and the rooms blend within s_acousticPlaceWidth of it (needs a bake with acoustic_openingsAll)", 0, 1 );
idCVar s_acousticPlaceWidth( "s_acousticPlaceWidth", "1.5", CVAR_SOUND | CVAR_FLOAT,
							 "metres from a doorway over which s_acousticPlace blends the two rooms", 0.1f, 8.0f );
//puncho - NPE: (NP-DESIGN r2 section 7) same-room sounds spill their unused coupled tap into one neighbouring room
idCVar s_acousticRoomSpill( "s_acousticRoomSpill", "1", CVAR_SOUND | CVAR_INTEGER,
							"1: a sound in the listener's room spills its coupled tap into one neighbouring room (needs s_acousticPlace 1)", 0, 1 );
#else
idCVar s_acousticReverbSend( "s_acousticReverbSend", "1.0", CVAR_SOUND | CVAR_FLOAT, "level of the send to the reverb from every voice of a baked map that is not global" );
#endif
idCVar s_acousticReverbDwellMs( "s_acousticReverbDwellMs", "250", CVAR_SOUND | CVAR_INTEGER, "ms a new zone must stay the listener's before the reverb takes it" );
idCVar s_acousticReverbHysteresis( "s_acousticReverbHysteresis", "32", CVAR_SOUND | CVAR_FLOAT, "the reverb also takes a new zone once the listener is farther than this many units from every portal into the old one" );

extern idCVar s_smoothMaxDtMs;		// snd_world.cpp, R-E6-3: the clamp of every measured update time

static const int	MAX_FLOOD_AREAS = 16;				// R-SB4-10: the flood visits at most this many areas (a hit warns once per map)
static const float	REVERB_OPEN_RAMP_MS = 150.0f;		// R-SB4-10, R-SB4-17: a portal opens or shuts over this many ms
static const float	REVERB_OPEN_MIN = 0.001f;			// R-SB4-10: a portal less open than this carries no path
static const float	REVERB_ARRIVE = 1e-4f;				// R-SB4-17: arrive, in the value's unit
static const float	REVERB_FLOOR_WEIGHT = 0.05f;		// R-SB4-13: w0 at S = 0 (inferred; tuning, not output)
static const float	REVERB_FLOOR_SPAN = 0.25f;			// R-SB4-13: w0 falls to 0 as S reaches this
static const float	REVERB_DB_MIN = -100.0f;			// R-SB2-15, R-SB2-16: the bake's own clamp of earlyDb and lateDb
static const float	REVERB_DB_MAX = 40.0f;
static const float	REVERB_ENERGY_MIN = 1e-10f;			// 10^( REVERB_DB_MIN / 10 )
static const float	REVERB_ABSENT = -1.0f;				// R-SB4-12: the energies of a record the blend skips
static const float	REVERB_CELL_LIMIT = 268435456.0f;	// 2^28 cells, far past any map: every cell index and difference fits an int
static const float	REVERB_TAKE_BLOCKED_MS = 2000.0f;	//puncho - PB4 (AXPB2BC-3): a blocked wait past the dwell longer than this is counted
static const float	SND_REVERB_DOMINANCE_EPS = 0.001f;	// DR-187: units; the float rounding of the equality case of Reverb_Dominated

// R-SB4-34: a probe's or an area default's record as the blend reads it, 20 B
struct reverbBlendRecord_t
{
	float	lnDecay[ SND_NUM_BANDS ];	// ln decayTime[b]; b 0 low, 1 mid, 2 high
	float	earlyEnergy;				// 10^( earlyDb / 10 ); REVERB_ABSENT: an absent record
	float	lateEnergy;					// 10^( lateDb / 10 ); REVERB_ABSENT: an absent record
};
static_assert( sizeof( reverbBlendRecord_t ) == 20, "R-SB4-34: 20 B per record" );

// R-SB4-8: open[], one per double portal, 12 B (C-SB67)
struct reverbPortalOpen_t
{
	idSoundSmooth	open;				// 1 open, 0 shut; ramps over REVERB_OPEN_RAMP_MS, snaps on a cut, the arm or a visit after an update without one
	int32			lastVisit;			// the update (frame) in which the flood last stepped it
};
static_assert( sizeof( reverbPortalOpen_t ) == 12, "C-SB67: 12 B per double portal" );

// R-SB4-10: where a path from the listener reaches an area, how long it is and how open
struct reverbFloodEntry_t
{
	idVec3	q;							// L projected on the arrival portal's plane, clamped to its bounds; L itself for the root
	float	D;							// path length to q, units
	float	o;							// the openness of the portals along the path, multiplied
	int32	portal;						// the double portal the path came through; -1 for the root
};

// one area the flood visited in this lookup: the entries it settled, at most two, through different portals (DR-184)
struct reverbFloodArea_t
{
	int32				area;
	int32				numEntries;		// 1 or 2
	reverbFloodEntry_t	entry[ 2 ];		// in settle order, so D never decreases
};

// R-SB4-10 (DR-184): an entry offered to an area, waiting in the flood's frontier
struct reverbFloodOffer_t
{
	reverbFloodEntry_t	entry;
	int32				area;			// the area offered
	int32				order;			// the order it was pushed in (an offer dropped at the push takes none): the pop order's last key
};

// R-SB2-17's empty record: the blend's stand-in for an area default that is absent
static const sndReverb_t reverbEmptyRecord = { { 0.1f, 0.1f, 0.1f }, -100.0f, -100.0f, 0.0f, 0.0f, 1.0f };

#if defined( USE_SOUND_MIXER )
// R-R3-75: the snap decision of serial: the cut or the arm, or a zone not resolved in the serial before (never: 0)
static ID_INLINE void Reverb_RoomSnap( reverbRoomTrack_t& r, const bool snapAll, const unsigned int serial )
{
	r.snap = ( snapAll || r.lastResolvedSerial + 1 != serial ) ? 1 : 0;
}
//puncho end

// R-R3-33: process-monotonic, main thread (channels are allocated by the game's sound calls), never reset
static uint64 reverbRoomChannelIds;

uint64 idSoundReverb::NextRoomChannelId()
{
	return SndRoomId_Next( reverbRoomChannelIds );	// AXR3b1S-9: 0 at exhaustion, never a reused id
}

sndRoomChannelSlot_t::sndRoomChannelSlot_t()
{
	SndRoomRecord_Reset( record );	//puncho - DL5a r2 (AXDL5A-8): the whole record; the window is the channel's (roomWindow)
	channelId = idSoundReverb::NextRoomChannelId();
	identityEpoch = 0;
	pad = 0;
}
//puncho end
#endif

/*
========================
Reverb_BlendRecord

R-SB4-12, R-SB4-34: a record in the blend's terms. A record is absent, marked so and false returned, when a field is not
finite or a decay time is 0 or less (its ln would be -inf or NaN). The load has checked every float finite but not bounded
(D-40), so the dB fields are held to the bake's own clamp: 10^( dB / 10 ) stays finite and above 0
========================
*/
static bool Reverb_BlendRecord( const sndReverb_t& r, reverbBlendRecord_t& out )
{
	bool present = SndFloatsFinite( &r, ( int )sizeof( r ) );
	for( int b = 0; b < SND_NUM_BANDS && present; b++ )
	{
		present = ( r.decayTime[b] > 0.0f );
	}
	if( !present )
	{
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			out.lnDecay[b] = 0.0f;
		}
		out.earlyEnergy = REVERB_ABSENT;
		out.lateEnergy = REVERB_ABSENT;
		return false;
	}
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		out.lnDecay[b] = idMath::Log( r.decayTime[b] );
	}
	out.earlyEnergy = idMath::Pow( 10.0f, idMath::ClampFloat( REVERB_DB_MIN, REVERB_DB_MAX, r.earlyDb ) / 10.0f );
	out.lateEnergy = idMath::Pow( 10.0f, idMath::ClampFloat( REVERB_DB_MIN, REVERB_DB_MAX, r.lateDb ) / 10.0f );
	return true;
}

/*
========================
Reverb_PortalPoint

R-SB4-10 step 3: L projected on the portal's plane, clamped to its bounds. Inside the portal it is L itself on the
plane, so path length is continuous as the listener crosses
========================
*/
static ID_INLINE idVec3 Reverb_PortalPoint( const sndPortalEdge_t& edge, const idVec3& L )
{
	idVec3 q = L - edge.plane.Normal() * edge.plane.Distance( L );
	q.Clamp( edge.bounds[0], edge.bounds[1] );
	return q;
}

/*
========================
Reverb_Cell

R-SB1b-8: the lattice cell of q, S and Sz as float, each coordinate held inside +-REVERB_CELL_LIMIT
========================
*/
static ID_INLINE void Reverb_Cell( const idVec3& q, float S, float Sz, int c[3] )
{
	c[0] = ( int )idMath::ClampFloat( -REVERB_CELL_LIMIT, REVERB_CELL_LIMIT, idMath::Floor( q.x / S ) );
	c[1] = ( int )idMath::ClampFloat( -REVERB_CELL_LIMIT, REVERB_CELL_LIMIT, idMath::Floor( q.y / S ) );
	c[2] = ( int )idMath::ClampFloat( -REVERB_CELL_LIMIT, REVERB_CELL_LIMIT, idMath::Floor( q.z / Sz ) );
}

/*
========================
Reverb_OfferLess

R-SB4-10 step 2 (DR-184): by D, then area number, then portal (the root's -1 first), then the order offered. The last
key is unique, so the order is total: equal inputs pop the same offers in the same order
========================
*/
static ID_INLINE bool Reverb_OfferLess( const reverbFloodOffer_t& a, const reverbFloodOffer_t& b )
{
	if( a.entry.D != b.entry.D )
	{
		return a.entry.D < b.entry.D;
	}
	if( a.area != b.area )
	{
		return a.area < b.area;
	}
	if( a.entry.portal != b.entry.portal )
	{
		return a.entry.portal < b.entry.portal;
	}
	return a.order < b.order;
}

/*
========================
Reverb_Dominated

R-SB4-10 (DR-187): true when an entry the area already settled, { q, D, o }, has D + |q - q'| <= D' + eps and o >= o'
against the offer { q', D', o' }. By the triangle inequality such an offer is no nearer to any probe than the settled
entry, to within eps, and no more open, so its weight is never greater but by what eps allows (a dropped offer can weigh
a hair more); dropping it only frees the place. The arrival-portal rule (DR-186) is its cheap case. Named limit
(DR-188): the test is complete only when the two openness values are equal, which they are once every portal's
openness has settled, so an entry that never weighs more can hold a second place only during a door's 150 ms ramp
========================
*/
static ID_INLINE bool Reverb_Dominated( const reverbFloodArea_t& settled, const reverbFloodEntry_t& offer )
{
	for( int k = 0; k < settled.numEntries; k++ )
	{
		const reverbFloodEntry_t& e = settled.entry[k];
		if( e.o >= offer.o && e.D + ( e.q - offer.q ).Length() <= offer.D + SND_REVERB_DOMINANCE_EPS )
		{
			return true;
		}
	}
	return false;
}

//puncho start - PB2b (D6): the world's two tests of a take (snd_acousticfile.h's SndRoomTake_Decide), and the rig's line
struct reverbTakeWorld_t
{
	float*					lastL;			//puncho - PB2br1 (AXPB2BP-2): the reverb's last segment test: point, room, answer
	int*					lastRoom;
	bool*					lastClear;
	const idSoundAcoustics*	acoustics;
	idVec3					L;				// the listener
	int						area;			// a0
	int						group;			// the hysteresis': the group of the room taken
	int						room;			// the segment's: the candidate
	bool					asked;			// the segment traced in this update; its answer kept for the second caller
	bool					clear;
};

// R-SB4-14's hysteresis, the loop of before the rooms with the room taken's group for its zone: true once the listener is
// farther than s_acousticReverbHysteresis from every edge of a0 into an area of that group, or with no such edge
static bool Reverb_TakeHysteresis( void* ctx )
{
	const reverbTakeWorld_t& t = *( const reverbTakeWorld_t* )ctx;
	const sndBakeArea_t* areas = t.acoustics->GetAreas();
	const sndPortalEdge_t* edges = t.acoustics->GetEdges();
	const sndPortalArea_t& range = t.acoustics->GetAreaEdges()[t.area];
	const float hysteresis = s_acousticReverbHysteresis.GetFloat();
	bool take = true;
	for( int j = range.firstEdge, end = range.firstEdge + range.numEdges; j < end && take; j++ )
	{
		if( areas[edges[j].otherArea].zone == t.group )
		{
			take = ( t.L - Reverb_PortalPoint( edges[j], t.L ) ).Length() > hysteresis;
		}
	}
	return take;
}

//puncho - TE7g (TE7G-DESIGN 1): TE7f's echo trace, SndStatics_Translation, moved to snd_acoustics.h (one body with the wall rays)

//puncho - PB5: the take's trace loop made a function of its own (PB2b's, unchanged), for the listener's place too: the first of
// room's SND_ROOM_TAKE_PROBES nearest probes (RoomNearestProbes, nearest first) the segment from L reaches, by the wall
// rays' call (snd_occlusion.cpp's TraceWallRay: a point against CONTENTS_SOLID); -1 none. The caller tests the world model
//puncho - TE7f: and the statics (SndStatics_Translation), so the room take, the early place and the echoes see them
int Reverb_FirstClearProbe( const idSoundAcoustics* acoustics, const int room, const idVec3& L )
{
	int nearest[SND_ROOM_TAKE_PROBES];
	const int count = acoustics->RoomNearestProbes( room, L, nearest );
	for( int i = 0; i < count; i++ )
	{
		const sndBakeProbe_t& probe = acoustics->GetProbes()[nearest[i]];
		trace_t trace;
		SndStatics_Translation( trace, L, idVec3( probe.position[0], probe.position[1], probe.position[2] ), acoustics );
		if( trace.fraction >= 1.0f )
		{
			return nearest[i];
		}
	}
	return -1;
}

// D6: one clear segment from the listener to one of the candidate room's SND_ROOM_TAKE_PROBES nearest probes, nearest
// first, by the wall rays' call (snd_occlusion.cpp's TraceWallRay: a point against CONTENTS_SOLID); the first clear one
// ends it. At most once an update: Zc's take and P's ask of the same candidate
static bool Reverb_TakeSegment( void* ctx )
{
	reverbTakeWorld_t& t = *( reverbTakeWorld_t* )ctx;
	if( !t.asked )
	{
		t.asked = true;
		t.clear = false;
		//puncho - PB2br1 (AXPB2BM-1): no world model (dmap freed the collision models during a map transition: model 0
		// passes the stock check and reads a NULL list) or a listener not finite: no trace, no take
		if( collisionModelManager == NULL || collisionModelManager->GetNumModels() <= 0 || !SndFloatsFinite( t.L.ToFloatPtr(), ( int )sizeof( t.L ) ) )
		{
			return false;
		}
		//puncho - PB2br1 (AXPB2BP-2): the same room from the same point (bit for bit) has the last answer: model 0 is static
		if( *t.lastRoom == t.room && memcmp( t.lastL, t.L.ToFloatPtr(), 3 * sizeof( float ) ) == 0 )
		{
			t.clear = *t.lastClear;
			return t.clear;
		}
		t.clear = ( Reverb_FirstClearProbe( t.acoustics, t.room, t.L ) >= 0 );	//puncho - PB5: the loop moved, the same traces
		*t.lastRoom = t.room;
		memcpy( t.lastL, t.L.ToFloatPtr(), 3 * sizeof( float ) );
		*t.lastClear = t.clear;
	}
	return t.clear;
}

#if defined( USE_SOUND_MIXER )
static void Reverb_PrintTake( const int from, const int to, const int group, const idVec3& L, const float afterMs, const bool segment )
{
	if( s_acousticRoomDebug.GetInteger() != 0 )
	{
		common->Printf( "room take: P %d -> %d (group %d) at %.0f %.0f %.0f after %.0f ms, segment %s\n", from, to, group, L.x, L.y, L.z, afterMs,
						segment ? "clear" : "none" );
	}
}
#endif
//puncho end

/*
========================
idSoundReverb::Init

C-SB6m: the member of every sound world, zeroed by the world's constructor. Until a baked map's begin hook nothing
else of it runs but Detach, which the world's destructor calls whether or not the world ever had a bake
========================
*/
void idSoundReverb::Init( idSoundWorldLocal* soundWorld )
{
	memset( this, 0, sizeof( *this ) );		// plain members only: no constructor, no virtual
	world = soundWorld;
	area = -1;
	zone = -1;
	candidate = -1;
	takeSegmentRoom = -1;	//puncho - PB2br1 (AXPB2BP-2): no segment answer kept
#if defined( USE_SOUND_MIXER )
	physicalZone = -1;	//puncho - R3a3 (R-R3-77, AXR3a3S-5): no P before a map's first update
	roomPrepP = -1;		//puncho - R3b3 round 3 (U1): and no prepared P to carry
	roomEpoch = 1;		//puncho - R3b1 (R-R3-41): the source epoch is never 0, before the first begin hook too
	SndRoomPlace_ListenerForget( placeListener );	//puncho - PB5: no listener place, no probe, no segment answer kept
	placeSegmentRoom = -1;
	//puncho - TE3: no echo set, no segment answer, nothing printed
	echoRoom = -1;
	echoProbe = -1;
	echoSegmentRoom = -1;
	echoFallbackRoom = -1;		//puncho - TE7b r1: AXTE7A2B-P-3
	echoBorrowRoom = -1;		//puncho - TE7f r2 (AXTE7F-P-4)
	echoLegCount = echoLegNext = 0;		//puncho - TE7a3 r1: AXTE7A3-O-1
	echoLegPlayNext = 0;		//puncho - TE7d
	echoPrintRoom = -1;
	echoPrintProbe = -1;
	sourceRoom = -1;			//puncho - CR3 r5 (AXG-C-2): no source line, no room of theirs
	//puncho - NPB: no place kept, no echo room, a stamp never 0
	placeStamp = 1;
	placeLRoom = -1;
	placeLProbe = -1;
	placeLReached = true;		//puncho - NPB r1
	numPlaceLEdges = 0;
	placeLTook = -1;
	placeLChain = 0;
	placeLChainEdge = -1;
	placeCrossEdge = -1;
	echoE = -1;
	echoRise = 1.0f;
	echoELive = true;
	ClearSpillState();
	numLiveRooms = 0;
#endif
}

/*
========================
idSoundReverb::FreeTables

The one release of the per-map tables (R-SB4-26, R-SB4-31), for the end hook, the detach and a begin that finds them
held. Forgets the map without reading it: after the detach the object is already deleted (D-48)
========================
*/
void idSoundReverb::FreeTables()
{
	Mem_Free16( tables );
	tables = NULL;
	blend = NULL;
	portalOpen = NULL;
	floodSlot = NULL;
	flood = NULL;
	frontier = NULL;
	frontierCapacity = 0;
	acoustics = NULL;
	takeSegmentRoom = -1;	//puncho - PB3r1 (AXPB3M-2): no segment answer outlives the map's tables
	//puncho - PB4 (AXPB2BC-3): the map's blocked waits go with its tables
	takeBlockedWaits = 0;
	takeBlockedWaitMaxMs = 0.0f;
	takeBlockedCounted = false;
#if defined( USE_SOUND_MIXER )
	mixerCutPending = false; //puncho - C4-R
	//puncho - R3a3 (R-R3-77, C-R3-8): the end hook's reset of P, the tracks, the cache and the decisions is their free
	Mem_Free16( roomTables );
	roomTables = NULL;
	roomTracks = NULL;
	roomOuts = NULL;
	roomList = NULL;
	roomStoredValid = NULL;
	roomEarlyBins = NULL;	//puncho - TE7a2b (D8): in the same block
	roomExits = NULL;		//puncho - CR45: and the exits, A, 1 / T and the smallest exits
	roomAbsorb = NULL;
	roomInvT = NULL;
	roomExitMinM2 = NULL;
	roomExitsFrom = 0;
	roomWants = NULL;
	roomRecords = NULL;
	roomCapture = NULL;
	numRoomZones = 0;
	numRoomWants = 0;
	physicalZone = -1;
	roomPrepP = -1;		//puncho - R3b3 round 3 (U1)
	roomSerial = 0;		// AXR3a3S-5: the map's serial state too
	roomPrepSerial = 0;
	roomPrepCount = 0;
	roomSnapAll = false;
	//puncho - R3b1 (R-R3-31, R-R3-40): the levels, the sums and the portals are the map's; the epoch and the ids stay
	roomLevels = NULL;
	roomCands = NULL;
	roomCandSerial = 0;
	roomCandFrozen = false;
	memset( &roomPortal, 0, sizeof( roomPortal ) );	//puncho - R3b1 round 2b (AXR3b1S-8)
	//puncho - PB5: the listener's place and its segment answer are the map's
	SndRoomPlace_ListenerForget( placeListener );	//puncho - PB5r1 (AXPB5M-1): as one record
	placeListenerPrintDb = 0.0f;
	placeSegmentRoom = -1;
	//puncho - TE3: the echo set and its segment answer are the map's (the serial runs on, so no later set repeats one)
	ForgetEchoes();		//puncho - TE4r1: AXTE4M-3: the one forget (D and TE5's keys and verdicts with the set)
	FreeSourceEchoes();	//puncho - TE8: and the source lines (their serial runs on)
	echoSegmentRoom = -1;
	echoFallbackRoom = -1;		//puncho - TE7b r1: AXTE7A2B-P-3
	echoBorrowRoom = -1;		//puncho - TE7f r2 (AXTE7F-P-4)
	echoLegCount = echoLegNext = 0;		//puncho - TE7a3 r1: AXTE7A3-O-1
	echoLegPlayNext = 0;		//puncho - TE7d
	echoPrintRoom = -1;
	echoPrintProbe = -1;
	echoRestSets = 0;		//puncho - TE7b: the hold's counts are the map's
	echoRestBitten = 0;
	echoPrintBitten = 0;
	//puncho - NPB: the map's place and echo room go with its tables; the stamp moves, so no sound keeps a place of it
	placeStamp = ( placeStamp + 1u != 0u ) ? placeStamp + 1u : 1u;
	placeLRoom = -1;
	placeLProbe = -1;
	numPlaceLEdges = 0;			//puncho - NPB r1
	placeCrossEdge = -1;
	placeLChainEdge = -1;
	placeLChain = 0;
	numPlaceWeights = 0;
	echoE = -1;
	echoELeftMs = 0.0f;
	echoRise = 1.0f;
	echoELive = true;
	placeRelabelled = 0;
	ResetPlaceGlides();
	//puncho - NPB r1: (AXNPB-C-1) the switch as latched goes with the map: the next map's first update latches it again, and a map
	// with no bake (no update reaches the latch) never reads it as on
	placeOn = false;
	placeLatched = false;
	ClearSpillState();
	numLiveRooms = 0;
#endif
	armPending = false;
	armed = false;
	armDeferred = false;
	armThisUpdate = false;
	walkPending = false;
}

/*
========================
idSoundReverb::OnMapAcousticsLoaded

The begin hook (R-SB4-1, R-SB4-5 step 2, R-SB4-34), at step 11 of LoadMapAcoustics, on the load screen. It runs after
the load's cover has ended, so nothing here may raise an Error (D-43): a failed allocation warns and leaves the map
dry. The draining cancel of step 2 is SB4-Z's; the zombies, the lists and the owner are the back end's, last
========================
*/
void idSoundReverb::OnMapAcousticsLoaded( const idSoundAcoustics& bake )
{
	FreeTables();		// none held when the end hook and the detach have run
	acoustics = &bake;	// kept to the end hook (DR-78)
#if defined( USE_SOUND_MIXER )
	//puncho - R3b1 round 2b (AXR3b1S-9): the new epoch before any allocation can fail and return: no cache of the last
	// map is valid in this one even when its tables are missing
	RoomEpochEvent();
	//puncho - TE3r1: AXTE3C-3, AXTE3P-3: the echoes' band table (about 1 ms once a process) on the load screen of the first map
	// with echo probes, not in the first live update that makes a set
	if( bake.NumEchoProbes() > 0 )
	{
		Reverb_MakeEchoBands();
	}
#endif

	// nothing of the last map carries over
	for( int i = 0; i < REVERB_NUM_TARGETS; i++ )
	{
		target[i] = 0.0f;
	}
	area = -1;
	zone = -1;
	candidate = -1;
	takeSegmentRoom = -1;	//puncho - PB2br1 (AXPB2BP-2): a new map's world model
	dwellMs = 0.0f;
	zonePreDelay = 0.0f;
	zoneLateDelay = 0.0f;
	zoneRoomSize = 0.0f;
	areasVisited = 0;
	cellsRead = 0;
	probesWeighted = 0;
	weightSum = 0.0f;
	floorWeight = 0.0f;
	dtMs = 0.0f;
	held = false;
	lastUpdateUs = 0;
	frame = 0;
	areaCapWarned = false;

	// one block: the blend table (C-SB65), open[] (C-SB67), and the flood's scratch: a slot per area, a record per
	// visited area, and the frontier. At most 2 * MAX_FLOOD_AREAS entries settle and each offers at most one entry per
	// edge of its area, so with the root one lookup offers at most 1 + 2 * MAX_FLOOD_AREAS * MaxAreaEdges() (DR-184)
	const int numProbes = bake.NumProbes();
	const int numAreas = bake.NumAreas();
	const int numPortals = bake.NumPortals();
	const int capacity = 1 + 2 * MAX_FLOOD_AREAS * bake.MaxAreaEdges();
	const size_t blendBytes = ( size_t )( numProbes + numAreas ) * sizeof( reverbBlendRecord_t );
	const size_t openBytes = ( size_t )numPortals * sizeof( reverbPortalOpen_t );
	const size_t slotBytes = ( size_t )numAreas * sizeof( int );
	const size_t floodBytes = ( size_t )MAX_FLOOD_AREAS * sizeof( reverbFloodArea_t );
	const size_t frontierBytes = ( size_t )capacity * sizeof( reverbFloodOffer_t );
	tables = ( byte* )Mem_Alloc16( blendBytes + openBytes + slotBytes + floodBytes + frontierBytes, TAG_AUDIO );
	if( tables == NULL )
	{
		// armPending stays false: no update arms and no voice is walked; the back end still pairs the end hook
		common->Warning( "acoustics: %s no memory for the reverb's tables (%d bytes); the map plays dry", bake.GetMapName(), ( int )( blendBytes + openBytes + slotBytes + floodBytes + frontierBytes ) );
		soundSystemLocal.hardware.BeginReverbMap( this );
		return;
	}
	blend = ( reverbBlendRecord_t* )tables;
	portalOpen = ( reverbPortalOpen_t* )( tables + blendBytes );
	floodSlot = ( int* )( tables + blendBytes + openBytes );
	flood = ( reverbFloodArea_t* )( tables + blendBytes + openBytes + slotBytes );
	frontier = ( reverbFloodOffer_t* )( tables + blendBytes + openBytes + slotBytes + floodBytes );
	frontierCapacity = capacity;

	// R-SB4-34, R-SB4-12: the blend table in one pass, probes then area defaults. An absent probe is skipped by the blend;
	// an absent area default becomes the empty record, so the floor term always has a value. One warning per map
	const sndBakeProbe_t* probes = bake.GetProbes();
	const sndBakeArea_t* areas = bake.GetAreas();
	int absentProbes = 0;
	int absentDefaults = 0;
	for( int p = 0; p < numProbes; p++ )
	{
		if( !Reverb_BlendRecord( probes[p].reverb, blend[p] ) )
		{
			absentProbes++;
		}
	}
	for( int a = 0; a < numAreas; a++ )
	{
		if( !Reverb_BlendRecord( areas[a].defaultReverb, blend[numProbes + a] ) )
		{
			Reverb_BlendRecord( reverbEmptyRecord, blend[numProbes + a] );
			absentDefaults++;
		}
	}
	if( absentProbes + absentDefaults > 0 )
	{
		common->Warning( "acoustics: %s %d probe and %d area default reverb records have a field not finite or a decay time of 0 or less; such a probe is not used, such a default is the empty record",
						 bake.GetMapName(), absentProbes, absentDefaults );
	}

	// every portal snaps at its first step (valid false); no area is in a lookup
	memset( portalOpen, 0, openBytes );
	for( int a = 0; a < numAreas; a++ )
	{
		floodSlot[a] = -1;
	}

	// R-SB4-8, R-SB1b-9: the lattice, and Rmax = min( S, Sz ), every probe's radius. The load checked both in [32, 1024]
	const sndSettings_t& settings = bake.GetSettings();
	cellSize = ( float )settings.probeSpacing;
	cellSizeZ = ( float )settings.probeSpacingZ;
	rMax = ( float )Min( settings.probeSpacing, settings.probeSpacingZ );
#if defined( USE_SOUND_MIXER )
	AllocRoomTables( bake );	//puncho - R3a3 (C-R3-8)
	//puncho start - R3b1 (R-R3-31, R-R3-40, C-R3-15): under the epoch opened above, the O(Z) level pass, then Smax and
	// the union of the portals' bounds in one pass over the edges (each winding's area as the route tables take it)
	RoomLevelPass();
	const sndPortalEdge_t* roomEdges = bake.GetEdges();
	for( int e = 0; e < bake.NumEdges(); e++ )
	{
		const float areaM2 = roomEdges[e].w->GetArea() * SND_ROOM_UNITS_TO_M * SND_ROOM_UNITS_TO_M;
		const idBounds& eb = roomEdges[e].bounds;
		SndRoomWet_CollectPortal( areaM2, eb[0].ToFloatPtr(), eb[1].ToFloatPtr(), roomPortal );	// AXR3b1S-8: unknown latched
	}
	//puncho end
#endif

	armPending = true;		// this world's next update while it plays arms, or refuses with section 9's warning (D-48)

	// R-SB4-5's hardware part (SEAMS section 3): the zombies, the send lists, the owner and the carrier flag
	soundSystemLocal.hardware.BeginReverbMap( this );
}

/*
========================
idSoundReverb::OnMapAcousticsFreed

The end hook (R-SB4-26), at map shutdown inside FreeMapAcoustics, the object still alive. soundCarried is SEAMS section
3's test, the gated world still the playing one: true for a load that carries a sound, and for a live s_acoustics 0
from ListenerPass inside the playing world's update (D-48), where the drain is intended
========================
*/
void idSoundReverb::OnMapAcousticsFreed()
{
	FreeTables();
#if defined( USE_SOUND_MIXER )
	RoomEpochEvent();	//puncho - R3b1 (R-R3-41)
#endif
	const bool soundCarried = ( soundSystemLocal.currentSoundWorld == world );
	soundSystemLocal.hardware.EndReverbMap( soundCarried );
}

/*
========================
idSoundReverb::Detach

R-SB4-31, called by the world's destructor, never through FreeMapAcoustics, after the destructor has deleted the bake
object: reads nothing of it (D-48). By R-SB4-31 the back end acts only when this reverb owns the carrier
========================
*/
void idSoundReverb::Detach()
{
	FreeTables();
#if defined( USE_SOUND_MIXER )
	//puncho - R3b1 (R-R3-37, R-R3-41): a new epoch; the capture's block is the world's, freed here
	RoomEpochEvent();
	ListRoomSends( 0 );
#endif
	soundSystemLocal.hardware.DetachReverb( this );
}

/*
========================
idSoundReverb::Update

W1, in the gated arm of the world's Update, before the emitter loop (R-SB4-8 to R-SB4-14, R-SB4-30). Declares nothing
in the world's frame: W1 holds only the call (D-46)
========================
*/
void idSoundReverb::Update()
{
#if defined( USE_SOUND_MIXER )
	//puncho - R3b1 (R-R3-40): no candidate of an earlier update survives any return below
	if( roomCands != NULL )
	{
		memset( roomCands, 0, ( size_t )numRoomZones * sizeof( reverbRoomCandidate_t ) );
	}
	roomCandSerial = 0;
	roomCandFrozen = false;
	//puncho - PB5r1 (AXPB5M-1): the switch off forgets the listener's place in every update, the ones that return below
	// before UpdateListenerPlace too (another world playing, not armed, held in no area), so no stale place survives a 1 -> 0
	SndRoomPlace_ListenerHeld( placeListener, EarlyPlaceOn(), false );
	//puncho - TE3r1: AXTE3M-2, AXTE3P-1: and the echoes' set, as PB5r1 its place, in every update with the switch off
	if( !EarlyEchoesOn() )
	{
		ForgetEchoes();
	}
#endif
	// R-SB4-9: nothing while this is not the playing world (SetPlayingSoundWorld updates the old world once more)
	if( soundSystemLocal.currentSoundWorld != world )
	{
		return;
	}
	if( armPending )
	{
		// R-SB4-8, D-48: the first update after the begin hook is the one SB3 armed in, the load's cut. A later LCUT_LOAD
		// with no new begin hook (a map restart) is a cut, not an arm
		armPending = false;
		if( world->renderWorld->NumAreas() != acoustics->NumAreas() )
		{
			// section 9; the load refuses this (R-SB3-7), so only a render world changed under a published bake reaches here
			common->Warning( "acoustics: %s has %d areas, the render world %d; the reverb stays dry", acoustics->GetMapName(), acoustics->NumAreas(), world->renderWorld->NumAreas() );
			return;
		}
		armed = true;
#if defined( USE_SOUND_MIXER )
		mixerCutPending = true; //puncho - C4-R: the arm also cuts in no area.
#endif
		armDeferred = true;		// taken below in the same update when the listener is in an area
		lastUpdateUs = 0;
	}
	if( !armed )
	{
		return;
	}
	//puncho - TE7f (TE7F-DESIGN 1): the bake's statics placed on the collision map once it is up (it loads after the
	// acoustics), before anything this update traces; a map without them, or once placed, one test
	if( acoustics->StaticsPending() && world->acoustics == acoustics && collisionModelManager != NULL && collisionModelManager->GetNumModels() > 0 )
	{
		world->acoustics->PlaceStatics();
#if defined( USE_SOUND_MIXER )
		placeStamp = ( placeStamp + 1u != 0u ) ? placeStamp + 1u : 1u;	//puncho - NPB: the places' traces now see the statics
#endif
	}

	// R-SB4-7's measure: ms since the last update that reached this line, clamped; 0 in the arm's update
	const uint64 nowUs = Sys_Microseconds();
	dtMs = 0.0f;
	if( lastUpdateUs != 0 )
	{
		dtMs = idMath::ClampFloat( 0.0f, s_smoothMaxDtMs.GetFloat(), ( float )( int64 )( nowUs - lastUpdateUs ) * 0.001f );
	}
	lastUpdateUs = nowUs;
	frame++;

	// R-SB4-9: SB4's own hold applies only in no area (E6+'s held area reads as any other). An area the bake does not
	// have, which the check above leaves to a render world changed after the arm, is held the same way. An arm made in no
	// area waits for the first valid one
	area = world->listener.area;
	held = ( area < 0 || area >= acoustics->NumAreas() );
	armThisUpdate = false;
	if( armDeferred && !held )
	{
		armDeferred = false;
		armThisUpdate = true;
		walkPending = true;
	}

	// R-SB4-30: the arm walk, on the arm (a deferred one too) and once after a reacquire. A voice started before the
	// arm, at spawn or by a pacifier render, gets SetReverbSend in this update, which sets the send only when the voice's
	// list holds the bus and returns at once otherwise (R-SB4-5); at most 48 deferred calls
	if( walkPending )
	{
		walkPending = false;
		const float send = s_acousticReverbSend.GetFloat();
		for( int e = 0; e < world->emitters.Num(); e++ )
		{
			const idSoundEmitterLocal* emitter = world->emitters[e];
			for( int c = 0; c < emitter->channels.Num(); c++ )
			{
				idSoundChannel* chan = emitter->channels[c];
				if( chan->hardwareVoice != NULL && ( chan->parms.soundShaderFlags & SSF_GLOBAL ) == 0 )
				{
					chan->hardwareVoice->SetReverbSend( send );
				}
			}
		}
	}

	//puncho - PB2br1 (AXPB2BP-4): the listener's room by place, once an update: P's step below makes it, the take reuses it
	int listenerPlace = -1;
	bool listenerPlaceKnown = false;
	bool pByPlace = false;		//puncho - NPB: P made by place this update (B2): no take, Zc follows it
#if defined( USE_SOUND_MIXER )
	mixerCutPending |= world->listenerCut || armThisUpdate; //puncho - C4-R: before the no-area return.
	//puncho - R3a3 (R-R3-75): this update's serial, its cut or arm, P (held in no area) and each zone's snap decision,
	// before the emitter loop; they hold until the next update that reaches here
	roomSerial++;
	roomSnapAll = world->listenerCut || armThisUpdate;
	if( roomSnapAll )
	{
		roomPrepP = -1;	//puncho - R3b3 round 3 (U1, DR-574): a cut or an arm carries no unity (a teleport: today's rule)
	}
	//puncho start - NPB: (NP-DESIGN r2 B) s_acousticPlace latched before anything reads the room flood, P or a place: on only on a
	// bake with A's cross-zone openings, its place table and a room flood (SetPlace makes the graph again on a change). A flip moves
	// the places' stamp, clears the source lines and sets E to P with no rise, as a P change does today; a cut or the arm moves it
	const bool placeWas = placeLatched;
	placeOn = s_acousticPlace.GetInteger() == 1 && acoustics->HasOpeningsAll() && acoustics->PlaceTableBytes() > 0 && world->occlusion != NULL;
	if( world->occlusion != NULL )
	{
		world->occlusion->SetPlace( placeOn );
		placeOn = placeOn && world->occlusion->PlaceOn() && world->occlusion->RoomFloodOn();
		world->occlusion->RefreshShutDoors();	//puncho - NPB r1: (AXNPB-C-2) this update's shut doors (none while off)
	}
	placeLatched = placeOn;
	const bool placeFlip = ( placeOn != placeWas );
	//puncho - NPE: (NP-DESIGN r2 section 7) latch s_acousticRoomSpill beside placeOn (inert without cross-zone openings or under stock law)
	const bool spillWas = spillLatched;
	spillOn = s_acousticRoomSpill.GetInteger() == 1 && placeOn && world->distanceLaw != SND_DISTANCE_MODE_STOCK;
	spillLatched = spillOn;
	const bool spillFlip = ( spillOn != spillWas );
	spillFlipThisUpdate = spillFlip;
	spillSnapPending = spillSnapPending || spillFlip || ( held && roomSnapAll );
	if( spillFlip || placeFlip || roomSnapAll )
	{
		ClearSpillTarget();
		memset( spillG, 0, sizeof( spillG ) );
		if( roomSnapAll )
		{
			numLiveRooms = 0;
		}
	}
	if( placeFlip || roomSnapAll )
	{
		//puncho - NPB: (DR-808 3) his label goes at every cut (he jumped); the sounds' places (the stamp) only at a flip, the arm and a
		// load's cut. A sound's place is its origin's, read from the place table through model 0 and the placed statics, none of which
		// a teleport, a respawn, a camera or a jump moves: made again it is the same label. The rig's walks teleport every 2 frames, and
		// each such cut made every sound's place again (38 an update on alphalabs4, about 13 of them traced: 68 us an update)
		if( placeFlip || armThisUpdate || ( world->listenerCutReasons & LCUT_LOAD ) != 0 )
		{
			placeStamp = ( placeStamp + 1u != 0u ) ? placeStamp + 1u : 1u;
		}
		placeLRoom = -1;
		numPlaceLEdges = 0;		//puncho - NPB r1
		placeCrossEdge = -1;
	}
	if( placeFlip )
	{
		FreeSourceEchoes();
		echoE = -1;
		echoRise = 1.0f;
		echoELeftMs = 0.0f;
		roomPrepP = -1;		// no carried unity across the flip
		numPlaceWeights = 0;
		ResetPlaceGlides();	// until UpdatePlaceEcho snaps them: e 0, 1 - e 1 (P's own weight is 1 regardless)
	}
	placeListenerTraces = 0;
	//puncho end
	//puncho start - CR45 (R3, R12): the three switches, once an update, before the emitter loop and the preparation read them.
	// An exit made before a cut, the arm or an update with both off is never read as this P's again
	const float coupleScale = s_acousticRoomCoupledScale.GetFloat();
	const float fallScale = s_acousticRoomFall.GetFloat();
	roomCoupleLaw = ( s_acousticRoomCoupledLaw.GetInteger() == 1 ) ? 1 : 0;
	roomCoupleScale = ( SndRoomSend_Finite( coupleScale ) && coupleScale > 0.0f ) ? Min( coupleScale, 4.0f ) : 0.0f;
	roomFallScale = ( SndRoomSend_Finite( fallScale ) && fallScale > 0.0f ) ? Min( fallScale, 4.0f ) : 0.0f;
	if( roomSnapAll || placeFlip || ( roomCoupleLaw == 0 && roomFallScale == 0.0f ) )	//puncho - NPB: a flip's graph is another
	{
		roomExitsFrom = roomSerial;
	}
	//puncho end
	//puncho start - NPB: (B1, B2) under s_acousticPlace P is his room by place in the update it changes: the label (the nearest probe
	// he sees), corrected on the opening's plane, with 8 units of hysteresis; no dwell, no portal hysteresis, no area rule between
	// groups. Held in no area (listener.area -1) it keeps its 250 ms hold below. A point with no probe near takes the rule before
	if( !held && placeOn )
	{
		const int wasP = physicalZone;
		const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
		const int byPlace = PlaceListener( world->listener.pos, roomSnapAll );
		SndCost_Add( SND_COST_LISTENER, costStart );
		if( byPlace >= 0 && byPlace < numRoomZones )
		{
			physicalZone = byPlace;
			listenerPlace = byPlace;
			listenerPlaceKnown = true;
			pByPlace = true;
			//puncho - NPB r1: (item 13) a P that a chain of corrections crossed into holds the chain's first opening (listed in the room he
			// left) for its hysteresis and the weights; any other change forgets it
			if( physicalZone != wasP )
			{
				placeCrossEdge = ( placeLChain > 0 && world->occlusion->EdgeNearRoom( placeLChainEdge ) == wasP ) ? placeLChainEdge : -1;
			}
			if( physicalZone != wasP && s_acousticRoomDebug.GetInteger() != 0 )
			{
				common->Printf( "room take: P %d -> %d by place at %.1f %.1f %.1f, %.1f units past the opening's plane\n", wasP, physicalZone,
								world->listener.pos.x, world->listener.pos.y, world->listener.pos.z, placeLPlaneDist );
			}
		}
	}
	//puncho end
	if( !held && world->occlusion != NULL && !pByPlace )
	{
		//puncho start - PB2b (D6): with the room sections P is the listener's room by place. Into another group (or at a cut,
		// the arm, or with none) at once, as P followed its area's zone before the rooms; inside its group it stays here,
		// and the take at the end of this update moves it (the dwell and a clear segment). Without the sections, as before
		const int group = world->occlusion->ZoneOfArea( area );
		const int place = ( group >= 0 ) ? acoustics->RoomOfPoint( area, world->listener.pos ) : -1;
		listenerPlace = place;					//puncho - PB2br1 (AXPB2BP-4)
		listenerPlaceKnown = ( group >= 0 );
		const int wasP = physicalZone;
		if( place < 0 )
		{
			physicalZone = group;
		}
		else if( roomSnapAll || placeFlip || physicalZone < 0 || acoustics->GroupOfRoom( physicalZone ) != group )
		{
			physicalZone = place;
		}
		if( physicalZone != wasP )
		{
			Reverb_PrintTake( wasP, physicalZone, group, world->listener.pos, 0.0f, false );
		}
		//puncho end
	}
	for( int z = 0; z < numRoomZones; z++ )
	{
		Reverb_RoomSnap( roomTracks[z], roomSnapAll, roomSerial );
	}
	//puncho start - R3b1 (R-R3-37, R-R3-40): this serial's candidates open; a new snapshot, its head as far as known here
	roomCandSerial = ( roomCands != NULL && roomEpoch != 0 ) ? roomSerial : 0;
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
	//puncho - DL5a r2 (AXDL5A-5): the last snapshot whole, its fence publications too, into s_roomLaw's trace
	//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): its zone sums and whether it was truncated too
	if( roomCapEnabled && roomCapHead != NULL && roomCapHead->u[RSH_U_ROOM_SERIAL] != 0 )
	{
		Reverb_LawTraceTake( *roomCapHead, roomCapCands, roomCapCount[0], roomCapPubs, roomCapCount[2], roomCapZones, roomCapCount[1],
							 roomCapTruncated );
	}
#endif
	if( roomCapEnabled && roomCapHead != NULL )
	{
		SndRoomCap_Open( roomCapCount, roomCapTruncated, roomCapStepsPending );	// AXR3b1S-6: keeps the epoch's level steps
		memset( roomCapHead, 0, sizeof( *roomCapHead ) );
		sndRoomCapHead_t& h = *roomCapHead;
		h.u[RSH_U_SOURCE_EPOCH] = roomEpoch;
		h.u[RSH_U_LINK_EPOCH] = roomEpoch;	// AXR3b1S-3: the identity the reader holds every record to
		h.u[RSH_U_ROOM_SERIAL] = roomSerial;
		h.u[RSH_U_BUILD] = BUILD_NUMBER;
		h.u[RSH_U_TIME_MS] = ( unsigned long long )( nowUs / 1000 );
		h.i[RSH_I_SCHEMA] = SND_ROOMCAP_SCHEMA;
		//puncho - R3b2 round 2 (AXR3b2S-5): the snapshot's stage from its opening, an empty one too
		h.i[RSH_I_STAGE] = 3;	//puncho - R3b3 round 2 (AXR3b3S-7): R3b3's, with its publications, admission and merge
		h.i[SND_ROOMCAP_I_CAPS] = SND_ROOMCAP_CAPS_ROUND3;	//puncho - R3b2 round 4 (AXR3b2S3-2): round 3's fields, marked
		h.i[SND_ROOMCAP_I_CAPS] |= SND_ROOMCAP_CAPS_FED_CARRY;	//puncho - R3b3 part 1f (AXR3b3T-4, -9): and the two fields
		//puncho - DL5a r2 (AXDL5A-6): the law this update latched (LatchDistanceLaw ran first), marked
		h.i[SND_ROOMCAP_I_CAPS] |= SND_ROOMCAP_CAPS_DISTANCE_LAW;
		h.i[SND_ROOMCAP_I_DISTANCE_LAW] = world->distanceLaw;
		h.i[RSH_I_ENABLED] = 1;
		h.i[RSH_I_P] = physicalZone;
		h.i[RSH_I_OWN] = zone;
		h.i[RSH_I_CANDIDATE] = candidate;
		h.i[RSH_I_NUM_ZONES] = numRoomZones;
		h.f[RSH_F_DT_MS] = dtMs;
		h.f[RSH_F_COUPLED] = s_acousticRoomCoupled.GetFloat();
		h.f[RSH_F_SEND] = s_acousticReverbSend.GetFloat();
		h.f[RSH_F_APERTURE] = s_acousticRoomAperture.GetFloat();
		h.f[RSH_F_GLIDE_MS] = s_acousticRoomGlideMs.GetFloat();
		h.f[RSH_F_FADE_MS] = s_acousticReverbFadeMs.GetFloat();
		//puncho - CR45 (R14): the switches this update latched, only while one is on (both off: the head is build 185's)
		if( roomCoupleLaw != 0 || roomFallScale > 0.0f )
		{
			h.f[RSH_F_CR45_ON] = 1.0f;
			h.f[RSH_F_CR45_LAW] = ( float )roomCoupleLaw;
			h.f[RSH_F_CR45_SCALE] = roomCoupleScale;
			h.f[RSH_F_CR45_FALL] = roomFallScale;
		}
	}
	//puncho end
#endif
	if( held )
	{
#if defined( USE_SOUND_MIXER )
		SndRoomPlace_ListenerHeld( placeListener, EarlyPlaceOn(), roomSnapAll );	//puncho - PB5r1 (AXPB5M-1): a cut held here snaps the next
		//puncho - TE3r1: AXTE3M-2, AXTE3P-1: and a cut held here drops the echoes' set (the next is a new serial)
		if( !EarlyEchoesOn() || roomSnapAll )
		{
			ForgetEchoes();
		}
#endif
		return;		// R-SB4-9: no lookup; the last targets and zone stay
	}

	// a cut and the arm snap every reverb value (R-SB4-17, R-SB4-19): here the portals' openness and the zone; SB4-Z the rest
	const bool cut = world->listenerCut || armThisUpdate;
	const idVec3 L = world->listener.pos;			// units, whatever listener_t's comment says
	const sndBakeArea_t* areas = acoustics->GetAreas();
	const int32* cells = acoustics->GetCells();
	const sndBakeProbe_t* probes = acoustics->GetProbes();
	const sndPortalEdge_t* edges = acoustics->GetEdges();
	const sndPortalArea_t* areaEdges = acoustics->GetAreaEdges();
	const uint8* states = acoustics->GetPortalStates();

	// R-SB4-17: openness ramps over 150 ms, alpha 1; 0 when dtMs is 0
	soundSmoothParms_t openParms;
	openParms.tauMs = 0.0f;
	openParms.maxStep = dtMs / REVERB_OPEN_RAMP_MS;
	openParms.arrive = REVERB_ARRIVE;

	areasVisited = 0;
	cellsRead = 0;
	probesWeighted = 0;
	float S = 0.0f;
	float sum[ REVERB_NUM_TARGETS ] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };	// w-weighted: ln T low, mid, high, early and late energy

	// R-SB4-10 (DR-184): the flood settles entries, not areas. Offers wait in a binary heap in Reverb_OfferLess's order.
	// An area settles at most two entries, through different portals; its first makes it visited, and at most
	// MAX_FLOOD_AREAS are. Each settled entry is expanded at once by step 3. An offer already known at the push to be one
	// the pop would drop is not pushed; one that becomes droppable after its push is dropped at its pop. Every drop rule
	// only tightens as the flood runs, so the push's test removes only offers the pop would have dropped. The pops
	// are fewer, but the settlements and their order are the same; the frontier stays inside its capacity
	int numVisited = 0;
	int numOffers = 1;
	int nextOrder = 1;
	bool capHit = false;
	frontier[0].entry.q = L;		// step 1: the root, the listener's area, entry { L, 0, 1 }, no portal
	frontier[0].entry.D = 0.0f;
	frontier[0].entry.o = 1.0f;
	frontier[0].entry.portal = -1;
	frontier[0].area = area;
	frontier[0].order = 0;
	while( numOffers > 0 )
	{
		// step 2: pop the least offer; the last one sinks from the top
		const reverbFloodOffer_t popped = frontier[0];
		numOffers--;
		if( numOffers > 0 )
		{
			const reverbFloodOffer_t last = frontier[numOffers];
			int i = 0;
			for( ;; )
			{
				int child = 2 * i + 1;
				if( child >= numOffers )
				{
					break;
				}
				if( child + 1 < numOffers && Reverb_OfferLess( frontier[child + 1], frontier[child] ) )
				{
					child++;
				}
				if( !Reverb_OfferLess( frontier[child], last ) )
				{
					break;
				}
				frontier[i] = frontier[child];
				i = child;
			}
			frontier[i] = last;
		}

		// settle: a new area while fewer than MAX_FLOOD_AREAS are visited (else the cap is hit), or a second entry
		// through another portal than the first that the first does not dominate (DR-187)
		int slot = floodSlot[popped.area];
		if( slot == -1 )
		{
			if( numVisited == MAX_FLOOD_AREAS )
			{
				capHit = true;		// an area within Rmax is left out: the first 16 visited are used
				continue;
			}
			slot = numVisited++;
			floodSlot[popped.area] = slot;
			flood[slot].area = popped.area;
			flood[slot].numEntries = 0;
		}
		reverbFloodArea_t& settling = flood[slot];
		if( settling.numEntries == 2 || ( settling.numEntries == 1 && settling.entry[0].portal == popped.entry.portal ) || Reverb_Dominated( settling, popped.entry ) )
		{
			continue;
		}
		settling.entry[settling.numEntries++] = popped.entry;

		// R-SB4-10 step 3: each edge of the area but the arrival portal's offers the far area { q', D', e.o * o_pi } from
		// this entry. A portal's openness steps once per update, the first time the flood meets it
		const reverbFloodEntry_t& e = popped.entry;
		const sndPortalArea_t& range = areaEdges[popped.area];
		for( int j = range.firstEdge, end = range.firstEdge + range.numEdges; j < end; j++ )
		{
			const sndPortalEdge_t& edge = edges[j];
			assert( edge.portal >= 0 && edge.portal < acoustics->NumPortals() );
			// DR-186: nothing back through the portal this entry arrived by (the root's -1 matches no edge). That offer has
			// the same point q' and D' = e.D, both to float rounding (the reverse edge's plane is computed apart), so by the
			// triangle inequality it is never shorter to any probe than the entry it came from but by that rounding, and
			// never more open: it could only take a second place from a route that may weigh more. The portal's openness
			// already stepped this update, when the offer that settled this entry was made
			if( edge.portal == e.portal )
			{
				continue;
			}
			reverbPortalOpen_t& portal = portalOpen[edge.portal];
			if( portal.lastVisit != frame )
			{
				const float openTarget = ( ( states[edge.portal] & ( PS_BLOCK_VIEW | PS_BLOCK_AIR ) ) == 0 ) ? 1.0f : 0.0f;
				portal.open.Step( openTarget, 1.0f, openParms, cut || portal.lastVisit != frame - 1 );
				portal.lastVisit = frame;
			}
			const float openness = portal.open.value;
			if( openness < REVERB_OPEN_MIN )
			{
				continue;
			}
			const idVec3 q = Reverb_PortalPoint( edge, L );
			const float D = e.D + ( e.q - q ).Length();
			if( D >= rMax )
			{
				continue;
			}
			assert( edge.otherArea >= 0 && edge.otherArea < acoustics->NumAreas() );
			reverbFloodOffer_t offer;
			offer.entry.q = q;
			offer.entry.D = D;
			offer.entry.o = e.o * openness;
			offer.entry.portal = edge.portal;
			offer.area = edge.otherArea;
			const int otherSlot = floodSlot[edge.otherArea];
			if( otherSlot == -1 )
			{
				if( numVisited == MAX_FLOOD_AREAS )
				{
					capHit = true;
					continue;
				}
			}
			else if( flood[otherSlot].numEntries == 2 || flood[otherSlot].entry[0].portal == edge.portal || Reverb_Dominated( flood[otherSlot], offer.entry ) )
			{
				continue;		// the pop would drop it: settled entries are only added, so each rule still holds then
			}
			if( numOffers == frontierCapacity )
			{
				continue;		// cannot happen: the capacity holds every offer one lookup can make
			}
			// push: the new offer rises from the bottom
			offer.order = nextOrder++;
			int i = numOffers++;
			while( i > 0 )
			{
				const int parent = ( i - 1 ) / 2;
				if( !Reverb_OfferLess( offer, frontier[parent] ) )
				{
					break;
				}
				frontier[i] = frontier[parent];
				i = parent;
			}
			frontier[i] = offer;
		}
	}

	// R-SB4-11, R-SB4-12, after the flood (DR-184): each visited area in the order it was visited, its settled entries in
	// settle order
	for( int v = 0; v < numVisited; v++ )
	{
		const reverbFloodArea_t& visit = flood[v];

		// R-SB4-11: per entry, the 27 cells around cell( e.q ) inside the area's box, x fastest; the second entry skips
		// the cells the first one read, so each cell is read once per area and a probe counts once unless the file names
		// it in two cells (D-40 allows it). R-SB1b-9's arithmetic; the box is held to
		// the cell section by the load (dims and firstCell), cellMin is not, hence the int64 offsets
		const sndBakeArea_t& box = areas[visit.area];
		int c0[3] = { 0, 0, 0 };
		for( int k = 0; k < visit.numEntries; k++ )
		{
			int c[3];
			Reverb_Cell( visit.entry[k].q, cellSize, cellSizeZ, c );
			if( k == 0 )
			{
				c0[0] = c[0];
				c0[1] = c[1];
				c0[2] = c[2];
			}
			for( int dz = -1; dz <= 1; dz++ )
			{
				const int64 lz = ( int64 )c[2] + dz - box.cellMin[2];
				if( lz < 0 || lz >= box.dims[2] )
				{
					continue;
				}
				for( int dy = -1; dy <= 1; dy++ )
				{
					const int64 ly = ( int64 )c[1] + dy - box.cellMin[1];
					if( ly < 0 || ly >= box.dims[1] )
					{
						continue;
					}
					for( int dx = -1; dx <= 1; dx++ )
					{
						const int64 lx = ( int64 )c[0] + dx - box.cellMin[0];
						if( lx < 0 || lx >= box.dims[0] )
						{
							continue;
						}
						if( k == 1 )
						{
							const int ox = c[0] + dx - c0[0];
							const int oy = c[1] + dy - c0[1];
							const int oz = c[2] + dz - c0[2];
							if( ox >= -1 && ox <= 1 && oy >= -1 && oy <= 1 && oz >= -1 && oz <= 1 )
							{
								continue;
							}
						}
						const int cell = box.firstCell + ( int )lx + box.dims[0] * ( ( int )ly + box.dims[1] * ( int )lz );
						cellsRead++;
						const int p = cells[cell];
						if( p < 0 )
						{
							continue;
						}
						const reverbBlendRecord_t& record = blend[p];
						if( record.earlyEnergy < 0.0f )
						{
							continue;		// absent (R-SB4-12)
						}

						// R-SB4-12: w = o * ( 1 - ( d / r )^2 )^2 for d < r, d by the entry that gives the probe the most weight
						const sndBakeProbe_t& probe = probes[p];
						const idVec3 P( probe.position[0], probe.position[1], probe.position[2] );
						float w = 0.0f;
						for( int j = 0; j < visit.numEntries; j++ )
						{
							const reverbFloodEntry_t& e = visit.entry[j];
							const float d = e.D + ( e.q - P ).Length();
							if( d < probe.radius )		// so radius > 0 and d / radius < 1
							{
								const float t = d / probe.radius;
								const float u = 1.0f - t * t;
								w = Max( w, e.o * u * u );
							}
						}
						if( w <= 0.0f )
						{
							continue;
						}
						probesWeighted++;
						S += w;
						sum[0] += w * record.lnDecay[0];
						sum[1] += w * record.lnDecay[1];
						sum[2] += w * record.lnDecay[2];
						sum[3] += w * record.earlyEnergy;
						sum[4] += w * record.lateEnergy;
					}
				}
			}
		}
	}
	for( int v = 0; v < numVisited; v++ )
	{
		floodSlot[flood[v].area] = -1;
	}
	areasVisited = numVisited;
	if( capHit && !areaCapWarned )
	{
		areaCapWarned = true;
		common->Warning( "acoustics: %s more than %d areas within the reverb's reach of area %d; the first %d visited are used", acoustics->GetMapName(), MAX_FLOOD_AREAS, area, MAX_FLOOD_AREAS );
	}

	// R-SB4-13: x = ( sum w * x_i + w0 * x_d ) / ( S + w0 ), x_d the listener's area default. Every w >= 0, so S >= 0 and
	// S + w0 >= 0.05: never a zero denominator. Two log10 per update, each argument held at REVERB_ENERGY_MIN or above
	const reverbBlendRecord_t& areaDefault = blend[acoustics->NumProbes() + area];
	weightSum = S;
	floorWeight = REVERB_FLOOR_WEIGHT * Max( 0.0f, 1.0f - S / REVERB_FLOOR_SPAN );
	const float denominator = S + floorWeight;
	const float lnLow = ( sum[0] + floorWeight * areaDefault.lnDecay[0] ) / denominator;
	const float lnMid = ( sum[1] + floorWeight * areaDefault.lnDecay[1] ) / denominator;
	const float lnHigh = ( sum[2] + floorWeight * areaDefault.lnDecay[2] ) / denominator;
	const float early = ( sum[3] + floorWeight * areaDefault.earlyEnergy ) / denominator;
	const float late = ( sum[4] + floorWeight * areaDefault.lateEnergy ) / denominator;
	target[0] = lnMid;
	target[1] = lnLow - lnMid;
	target[2] = lnHigh - lnMid;
	target[3] = 10.0f * log10f( Max( early, REVERB_ENERGY_MIN ) );
	target[4] = 10.0f * log10f( Max( late, REVERB_ENERGY_MIN ) );

	// R-SB4-14: the candidate is the listener's area's zone. Zc takes it after it has been the candidate for the dwell
	// without a break, or once the listener is farther than the hysteresis from every edge of a0 into a Zc area (no such
	// edge: at once). A cut and the arm take it at once (R-SB4-19). preDelay, lateDelay and roomSize are the zone's
	//puncho start - PB2b (D6, AXPB2AC-1): with the room sections the candidate is the listener's room by place, and the
	// clock and the take are a room's (SndRoomTake_Decide): a room of another group than Zc's as above, the hysteresis
	// against Zc's group; one of Zc's own group after the dwell and one clear segment to one of its 4 nearest probes, or
	// at a cut. Without the sections a candidate and Zc are area zones, their groups themselves: the rule above, unchanged
	const int place = listenerPlaceKnown ? listenerPlace : acoustics->RoomOfPoint( area, L );	//puncho - PB2br1 (AXPB2BP-4): the same call's
	const int areaZone = ( place >= 0 ) ? place : areas[area].zone;
	if( areaZone != candidate )
	{
		candidate = areaZone;
		dwellMs = 0.0f;
		takeBlockedCounted = false;		//puncho - PB4 (AXPB2BC-3): a new candidate's wait
	}
	else
	{
		dwellMs += dtMs;
	}
	reverbTakeWorld_t takeWorld;
	takeWorld.lastL = takeSegmentL;		//puncho - PB2br1 (AXPB2BP-2)
	takeWorld.lastRoom = &takeSegmentRoom;
	takeWorld.lastClear = &takeSegmentClear;
	takeWorld.acoustics = acoustics;
	takeWorld.L = L;
	takeWorld.area = area;
	takeWorld.group = -1;
	takeWorld.room = candidate;
	takeWorld.asked = false;
	takeWorld.clear = false;
	sndRoomTakeIn_t takeIn;
	memset( &takeIn, 0, sizeof( takeIn ) );
	takeIn.candidate = candidate;
	takeIn.candidateGroup = ( place >= 0 ) ? acoustics->GroupOfRoom( candidate ) : candidate;
	takeIn.dwellMs = dwellMs;
	takeIn.dwellLimitMs = s_acousticReverbDwellMs.GetFloat();
	takeIn.cut = cut;
	if( candidate != zone && !pByPlace )	//puncho - NPB: (B2) P by place makes no take: Zc follows it below
	{
		takeIn.current = zone;
		takeIn.currentGroup = ( place >= 0 ) ? acoustics->GroupOfRoom( zone ) : zone;
		takeWorld.group = takeIn.currentGroup;
		if( SndRoomTake_Decide( takeIn, Reverb_TakeHysteresis, Reverb_TakeSegment, &takeWorld ) != SND_ROOMTAKE_STAY )
		{
			zone = candidate;
			const sndReverb_t& zoneRecord = acoustics->GetZones()[zone];
			zonePreDelay = zoneRecord.preDelay;
			zoneLateDelay = zoneRecord.lateDelay;
			zoneRoomSize = zoneRecord.roomSize;
		}
	}
#if defined( USE_SOUND_MIXER )
	// P's take inside its group (into another one Update took it above, before the emitter loop): the same candidate, clock
	// and segment as Zc's, so the two move together; the hysteresis plays no part, its group being the candidate's
	if( place >= 0 && physicalZone >= 0 && candidate != physicalZone && world->occlusion != NULL )
	{
		takeIn.current = physicalZone;
		takeIn.currentGroup = acoustics->GroupOfRoom( physicalZone );
		//puncho - PB2br1 (AXPB2BC-3): P crossed into the candidate's group before the emitter loop, so the candidate is of
		// P's group here; NULL hysteresis would take another group's at once, which is P's cross-group rule all the same
		assert( takeIn.candidateGroup == takeIn.currentGroup );
		const int taken = SndRoomTake_Decide( takeIn, NULL, Reverb_TakeSegment, &takeWorld );
		if( taken != SND_ROOMTAKE_STAY )
		{
			Reverb_PrintTake( physicalZone, candidate, takeIn.candidateGroup, L, dwellMs, taken == SND_ROOMTAKE_CLEAR );
			physicalZone = candidate;
		}
		//puncho start - PB4 (AXPB2BC-3): the dwell met and the segment traced this update and blocked: P waits behind it.
		// Counted once a candidate when the wait passes REVERB_TAKE_BLOCKED_MS, the longest kept; nothing else reads them
		else if( takeWorld.asked && !takeWorld.clear )
		{
			const float waitedMs = dwellMs - takeIn.dwellLimitMs;
			takeBlockedWaitMaxMs = Max( takeBlockedWaitMaxMs, waitedMs );
			if( waitedMs > REVERB_TAKE_BLOCKED_MS && !takeBlockedCounted )
			{
				takeBlockedCounted = true;
				takeBlockedWaits++;
				if( s_acousticRoomDebug.GetInteger() != 0 )
				{
					common->Printf( "room take: P %d waits for %d (group %d) at %.0f %.0f %.0f: segment blocked %.0f ms after the dwell (%d such waits)\n",
									physicalZone, candidate, takeIn.candidateGroup, L.x, L.y, L.z, waitedMs, takeBlockedWaits );
				}
			}
		}
		//puncho end
	}
	//puncho - PB2br1 (AXPB2BC-1): Zc follows P inside one group (SndRoomTake_OwnFollowsP), its record loaded as at its own
	// take: else Zc's segment-free take into a group could keep the room P refused behind a thin wall. One room a group
	// (every map whose zones are each one room, or with no room sections) never changes here
	//puncho - NPB: (B2) by place Zc is P, whatever the groups
	const int followed = pByPlace ? physicalZone : SndRoomTake_OwnFollowsP( zone, acoustics->GroupOfRoom( zone ), physicalZone, acoustics->GroupOfRoom( physicalZone ) );
	if( followed != zone && followed >= 0 )
	{
		zone = followed;
		const sndReverb_t& zoneRecord = acoustics->GetZones()[zone];
		zonePreDelay = zoneRecord.preDelay;
		zoneLateDelay = zoneRecord.lateDelay;
		zoneRoomSize = zoneRecord.roomSize;
	}
	//puncho - PB4r1 (AXPB4C-3): P is final for this update (both takes above): the room flood's reach from it before the
	// emitter loop asks RoomFloodReached, so no source of P's group folds into P for the one update P changed in
	const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	if( world->occlusion != NULL )
	{
		world->occlusion->ReachRoomFlood( physicalZone );
	}
	UpdatePlaceEcho( L, cut, placeFlip, spillFlip || spillSnapPending );	//puncho - NPB/NPE: P is final: weights, echo room E and spill target S
	SndCost_Add( SND_COST_WEIGHTS, costStart );
	UpdateListenerPlace( L, cut );	//puncho - PB5: P is final; the listener's place in it
	UpdateListenerEchoes( L, cut );	//puncho - TE3: and its traced echoes at his point (TE3r1: AXTE3P-1: and the cut)
#endif
	//puncho end
}

/*
========================
idSoundReverb::Tick

R-SB4-6, R-SB4-7: the back end's update, every Render while this reverb owns the carrier. SB4-Z fills it; until then a
gated map is dry and a carried drain does not end
========================
*/
void idSoundReverb::Tick( int nowMs )
{
}

/*
========================
idSoundReverb::OnCarrierReacquired

R-SB4-32, at the end of the back end's Init after a device restart. SB4-L's line: the next armed update of the playing
world walks the voices again (R-SB4-30), as walkPending says. SB4-Z adds the submixes' reset
========================
*/
void idSoundReverb::OnCarrierReacquired()
{
	walkPending = true;
#if defined( USE_SOUND_MIXER )
	RoomEpochEvent();	//puncho - R3b1 (R-R3-41)
	RoomLevelPass();
#endif
}
