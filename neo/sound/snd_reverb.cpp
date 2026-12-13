//puncho - SB4-L (R-SB4-1, R-SB4-5 step 2, R-SB4-8 to R-SB4-14, R-SB4-26, R-SB4-30, R-SB4-31, R-SB4-34): the reverb's map hooks, the arm and the probe lookup
#include "precompiled.h"
#pragma hdrstop

#include "snd_local.h"
#include "snd_acoustics.h"
#if defined( USE_SOUND_MIXER )
#include "snd_wallmath.h"
#endif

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
//puncho - TE3r1 (the director's, DR-708): the taps' share of a room's first 80 ms held to this (TE3's fixed 0.5; played
// shares in a hard room are 0.95 to 1.04, so 0.5 takes 2.4 to 3.2 dB off every tap). Not archived
idCVar s_acousticEarlyEchoesShare( "s_acousticEarlyEchoesShare", "0.5", CVAR_SOUND | CVAR_FLOAT,
								   "the traced echoes' share of a room's first 80 ms held to this", 0.2f, 0.9f );
//puncho - TE5 (trap 4): an order-1 tap whose reflection point at the listener's point he cannot see, or which is off its
// wall (the wall has ended there), is silent: 1 drops it (its energy to the noise), 0 keeps it (the rig compares; with
// s_acousticRoomDebug 1 the count is printed either way). Not archived
idCVar s_acousticEarlyEchoesSeen( "s_acousticEarlyEchoesSeen", "1", CVAR_SOUND | CVAR_BOOL,
								  "1: an order-1 echo off a wall the listener cannot see there, or that has ended there, is dropped" );
//puncho - TE7b (TE7-DESIGN D9, trap 1): each 10 ms bin's target the listener's probe's traced curve, scaled so the first 80 ms
// carry the room's (1), or the room's mean bin as TE7a2b had it (0: held against the mean, a far wall's slap plays low; the A/B).
// A version 1 bake has no curve and plays 0's law either way. Not archived
//puncho - TE7b r2: AXTE7B-O-4: 0 (and a bad curve) gives TE7a2b's targets, M_k, not build 163's sound: the one scale after the
// hold's passes is gone, and under s_acousticEarlyEchoesSmooth 1 the bins count each tap's own energy, so this A/B compares the
// targets alone (a version 2 bake; a version 1 bake plays build 161's one cut bit for bit)
//puncho - TE7e (DR-736): a version 1 bake plays no echoes now (it loads as none until rebaked); both laws here stay
idCVar s_acousticEarlyEchoesRest( "s_acousticEarlyEchoesRest", "1", CVAR_SOUND | CVAR_BOOL,
								  "1: each 10 ms bin of the echoes' first 160 ms sounds as the listener's probe traced it; 0: the room's mean bin as the target (TE7a2b's targets)" );
//puncho - TE7b r1 (AXTE7A2B-O-1, DR-723): how the fill measures the taps in each bin. 1: each tap's own energy, shared across
// 1 ms of each edge (the hold and h_k continuous as he walks; each bin and the first 80 ms as heard off by the taps' cross terms,
// up to 3.9 dB a bin, 2.6 dB the span); 0: their summed response, each sample in its partition (TE7b's: exact as heard, but a
// tap's hold steps up to 42 dB and h_k 0.45 between points 0.25 units apart). The director's A/B. Not archived
idCVar s_acousticEarlyEchoesSmooth( "s_acousticEarlyEchoesSmooth", "1", CVAR_SOUND | CVAR_BOOL,
									"1: the early echoes' bins measured on each echo's own energy (smooth as the listener walks); 0: on their sum (exact)" );
//puncho - TE7f (TE7F-DESIGN 2 and 3, DR-738): the floor under him. 1: an order-1 echo off the floor he stands over is proved by
// the floor ring (snd_mixer.h: it plays off the tread under him), of two that land on one surface the stronger plays, and a set
// with no seen floor echo borrows one from P's nearest probes; 0: build 172's ring, nothing borrowed. Kept until the owner has
// heard stairs (switch 1 against 0). Not archived
idCVar s_acousticEarlyEchoesFloor( "s_acousticEarlyEchoesFloor", "1", CVAR_SOUND | CVAR_BOOL,
								   "1: the floor echo plays off the floor under the listener (stairs), borrowed from a nearby probe where his has none; 0: as baked" );
//puncho - TE8 (TE8-DESIGN 5, TE8-DESIGN-R1 1; DR-762): source-side echoes, off by default until the owner has heard them. 1: up to
// four sounds of his room a wall muffles each play their own order-1 echoes off his room's walls, from the sound's own point (it
// needs s_acousticEarlyEchoes 1 and a set of his); 0: no note, no trace, every line free: every sample is build 176's. Read
// once an update. Not archived
idCVar s_acousticSourceEchoes( "s_acousticSourceEchoes", "0", CVAR_SOUND | CVAR_BOOL,
							   "1: sounds a wall muffles in the listener's room also play their own echoes off the room's walls (needs s_acousticEarlyEchoes 1)" );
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
static const float	REVERB_PLACE_HOLD = 8.0f;			// B2: units past an opening's plane before P changes
static const float	REVERB_PLACE_LISTENER_MOVE = 8.0f;	// B1: the listener's label kept while he moves under this
static const float	REVERB_ECHO_LEFT_MS = 1500.0f;		// B5: E at most this long after he left it, its last 500 ms gliding to 0
static const float	REVERB_ECHO_FADE_MS = 500.0f;
static const float	REVERB_ECHO_RISE_MS = 200.0f;		// B5: the new E's rise
//puncho - NPB r1: (AXNPB-C-4, -N-3, -O-5) a place glide's rise starts no further than this under its target, never from -120 dB; the
// new echo room's at the gain set's own step (0.75 dB an update), not the place blends' 0.5
static const float	REVERB_PLACE_RISE_DB = 40.0f;
static const float	REVERB_ECHO_RISE_STEP_DB = 0.75f;
//puncho end
//puncho - R3a3 (R-R3-79, AXR3a3S-3): the room level's own rate bound, as the world's gain set has it before a cut ramp
extern idCVar s_smoothGainRateDBs;		// snd_world.cpp
extern idCVar s_smoothGainMaxStepDB;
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
//puncho start - R3a3 (R-R3-79, C-R3-8): a zone's engine track: the route's smoothed point, width and level, the plain
// track, the last valid route, the serial it was last resolved in (0 never) and the decision of the current serial
#include "snd_occlusion.h"
#include "snd_roomroute.h"
struct reverbRoomTrack_t
{
	idSoundSmooth		point[3];			// the route's target, units, by panParms
	idSoundSmooth		alpha;				// its width, radians: tau 40 ms, arrive 0.01, no cap
	idSoundSmooth		levelDb;			// 10 log10 energy[0], at least -120, by gainParms
	sndRoomTrack_t		track;
	sndRouteOut_t		lastRoute;			// valid 0 until the first valid route
	float				coef;				// AXR3a3S-2: lastRoute's coefficient, kept through a route loss
	unsigned int		lastResolvedSerial;
	unsigned char		snap;				// R-R3-75: written by Update, read until the next
	unsigned char		pad[3];
	//puncho - R3b3 round 2 (AXR3b3S-4): the serial of the last FED-only visit (0 never). lastResolvedSerial is the
	// R-R3-78 list's own history only, as on build 109, so that a zone entering that list snaps as it did there
	unsigned int		fedSerial;
	//puncho - NPB: (B5) s_acousticPlace's blended level lerp( route, 1, e ) in dB, glided at the gain set's rate (at most 0.5 dB an
	// update): the level the track plays under the switch
	idSoundSmooth		placeLevelDb;
	float				routeEnergy;		// cached 10^(levelDb/10) updated only when levelDb changes in PrepareRooms
};
static const int	SND_ROOM_MAX_RECORDS = 72;		// R-R3-87: the evidence's zones a preparation
static const float	SND_ROOM_MIN_RANGE = 512.0f;	// R-R3-78: units, the range of a zone with no channel and no route
static const float	SND_ROOM_WIDTH_TAU_MS = 40.0f;	// R-R3-79: the width's smoother
static const float	SND_ROOM_WIDTH_ARRIVE = 0.01f;
static const float	SND_ROOM_SILENT_DB = -120.0f;

// R-R3-75: the snap decision of serial: the cut or the arm, or a zone not resolved in the serial before (never: 0)
static ID_INLINE void Reverb_RoomSnap( reverbRoomTrack_t& r, const bool snapAll, const unsigned int serial )
{
	r.snap = ( snapAll || r.lastResolvedSerial + 1 != serial ) ? 1 : 0;
}
//puncho end
//puncho start - R3b1 (R-R3-40, C-R3-15): one zone's source sums of one serial, beside its level cache in the map's block
struct reverbRoomCandidate_t
{
	double				sumW2;
	unsigned int		serial;
	int					count;
	unsigned char		hasEligibleSource, pad[7];
};
static_assert( sizeof( reverbRoomCandidate_t ) + sizeof( sndRoomLevelCache_t ) <= 64, "C-R3-15: at most 64 B a zone" );
//puncho start - CR45 (R3, R13): a room's exit as the last preparation that made one left it. 36 B a room
struct reverbRoomExit_t
{
	sndRouteExit_t		exit;			// RouteExit's: the exit point, S, the entry's metres, the edge (CR45 r1: and the winding's radius)
	float				share;			// s, held (SndRoomCouple_Own); 0 the fixed share (R9)
	int					P;				// the P it was made for
	unsigned int		serial;			// the preparation's serial; 0 never made (a zeroed entry is never read as made)
};
static_assert( sizeof( reverbRoomExit_t ) == 40, "CR45: 40 B a room" );	//puncho - CR45 r1 (F3): 36 + the winding's radius
//puncho end
static_assert( sizeof( sndRoomChannelSlot_t ) <= 160, "C-R3-15: the channel's room record is at most 160 B" );
static_assert( SND_ROOMLEVEL_SILENT_DB == SND_IR_SILENT_DB, "R-R3-31: the plain header's silence threshold is R1b's" );
static_assert( SND_ROOMLEVEL_B1 == SND_IR_BAKE_B1 && SND_ROOMLEVEL_NONE == SND_IR_BAKE_NONE && SND_ROOMLEVEL_B2 == SND_IR_BAKE_B2,
			   "R-R3-31: the plain header's bake kinds are sndIRBakeKind_t's" );
static_assert( SND_ROOMMERGE_HOLD == SND_ROOM_WANT_HOLD && SND_ROOMMERGE_FED == SND_ROOM_WANT_FED && SND_ROOMMERGE_RING == SND_ROOM_WANT_RING &&
			   SND_ROOMMERGE_PREPARE == SND_ROOM_WANT_PREPARE, "R-R3-41: the merge's kinds are the pool's" );
static_assert( SND_ROOM_PUB_IDENTITIES == SND_MIX_MAX_ROOMS, "R-R3-41: one publication identity a room slot" );
static_assert( SND_ROOMMERGE_MAX_WANTS == SND_ROOM_MAX_WANTS, "AXR3b1S-10: the merge's cap is R2's want count" );
static_assert( sizeof( sndRoomPubIdentity_t::firstSequence ) == sizeof( sndReverbMixIn_t::published ) &&
			   sizeof( sndRoomPubIdentity_t::lastSequence ) == sizeof( sndReverbMixIn_t::statusSequence ),
			   "AXR3b1S-4: the publication identity keeps R2's 64-bit sequences" );

static const float SND_ROOM_UNITS_TO_M = 0.0254f;	// snd_occlusion.cpp's SND_ROUTE_UNITS_TO_M: the route tables' areas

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
static int Reverb_FirstClearProbe( const idSoundAcoustics* acoustics, const int room, const idVec3& L )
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
#if defined( USE_SOUND_MIXER )
static void Reverb_MakeEchoBands();	//puncho - TE3r1: AXTE3P-3 (with UpdateListenerEchoes, below)
#endif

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

#if defined( USE_SOUND_MIXER ) && ( !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL ) )
//puncho - DL5a r2 (AXDL5A-5, AXDL5A-6): s_roomLaw's snapshot print and its trace's take (below, with the command)
//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): with the snapshot's zone records and its truncation
static void Reverb_LawPrintSnapshot( const sndRoomCapHead_t* h, const sndRoomCapCand_t* cands, int numCands, const sndRoomCapPub_t* pubs,
									 int numPubs, const sndRoomCapZone_t* zones, int numZones, bool truncated );
static void Reverb_LawTraceTake( const sndRoomCapHead_t& h, const sndRoomCapCand_t* cands, int numCands, const sndRoomCapPub_t* pubs,
								 int numPubs, const sndRoomCapZone_t* zones, int numZones, bool truncated );
#endif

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

#if defined( USE_SOUND_MIXER )
//puncho start - R3a3 (R-R3-76 to R-R3-88): the room tracks, their wants and the preparation's evidence
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
#define SND_ROOM_EVIDENCE 1
// R-R3-87: one resolved zone of the last preparation, as it was read and made
struct reverbRoomRecord_t
{
	int					zone, numCandidates, result;
	unsigned char		isP, isOwn, snap, hasHeldIn;
	float				collected, range, heldDirIn[3];
	int					lastValidIn;		// AXR3a3S-4: the range's and the coefficient's inputs before the resolution
	float				lastLengthIn, coefIn;
	sndRouteOut_t		route;
	idSoundSmooth		smooth[2][5];		// before and after: point x y z, alpha, levelDb
	sndRoomTrack_t		before, after;
	sndRoomTrackIn_t	in;
	sndRoomTrackOut_t	out;
};
// the preparation's own inputs, its wants and the slot its update's publication sent to
struct reverbRoomCapture_t
{
	unsigned int		mapSerial, serial, count, prepUs, maxUs, generation;
	int					P, own, candidate, lastLiveP, usableSlots, decode, numLive, liveZones[SND_MIX_MAX_ROOMS];
	int					listed, records, numWants, sendSlot, lastLivePAfter;
	unsigned char		suit, snapAll, pFailed, sent, pValid[2], pad[2];
	float				values[7];			// prepared, aperture, dtMs, glideMs, muffle, minCutoff, suitCoef
	float				parms[12];			// gain, pan, width: tauMs, maxStep, arrive, alpha
	float				targetDb[2], recordDb[2];
	sndRoomWant_t		wants[SND_ROOM_MAX_WANTS];
	//puncho - CR45 (R14): the switches this preparation latched; exitsOn: one was on, so it made exits and prints them
	float				exitParms[3];		// law, scale, fall
	unsigned char		exitsOn, exitPad[3];
};
#endif

// R-R3-78: a zone's range other than P's: its channels' collected range, else 1.1 times its last route's length; at
// least 512 units (a range not finite counts 512). A snap keeps no route from before it (AXR3a3S-1)
//puncho - R3b2 round 2 (AXR3b2S-1, DR-566): snd_occlusion.h's SndRoomTrack_LiveRange, build 105's rule on the dry
// emitters' range; R3b1's eligible rule on the wet reach (R-R3-32) waits for R3b3, so discovery changes nothing audible
//puncho - DL5a (R-DL-9): under the law (energy) a listed zone resolves out to its sources' wet reach too, so that a short
// dry sibling cannot hide a long wet source: R3a cannot recover a label the flood pruned
//puncho - PB2b (AXPB2AC-1): the dry range is a group's (RaiseZoneRange by area), read through the room's group: a room
// past the groups read 0 before; a group's main room reads its own, as before
static float Reverb_RoomRange( const idSoundOcclusion& occ, const int zone, const sndRouteOut_t& last, const bool snap, const bool eligible,
							   const bool energy )
{
	const float live = SndRoomTrack_LiveRange( occ.ZoneRange( occ.RoomGroup( zone ) ), occ.ZoneWetRange( zone ), eligible, last.valid != 0, last.length,
					   snap, SND_ROOM_MIN_RANGE );
	const float wet = occ.ZoneWetRange( zone );
	return ( energy && SndRoomSend_Finite( wet ) && wet > live ) ? wet : live;
}

//puncho - R3b3 (DR-570 ruling 2; R-R3-78, R-R3-32): a zone only the FED test lists resolves at its sources' wet reach,
// with no 512 floor, as the shadow pass would have; a reach not positive takes the rule above
static float Reverb_FedRange( const idSoundOcclusion& occ, const int zone, const sndRouteOut_t& last, const bool snap, const bool energy )
{
	const float reach = occ.ZoneWetRange( zone );
	return ( SndRoomSend_Finite( reach ) && reach > 0.0f ) ? reach : Reverb_RoomRange( occ, zone, last, snap, true, energy );
}

// a zone into the preparation's list once: listed is resolved in this serial (the decision was taken in Update)
static void Reverb_ListRoom( reverbRoomTrack_t* tracks, int* list, int& count, const int numZones, const int z, const unsigned int serial )
{
	if( z >= 0 && z < numZones && tracks[z].lastResolvedSerial != serial )
	{
		tracks[z].lastResolvedSerial = serial;
		list[count++] = z;
	}
}

//puncho - R3b3 round 2 (AXR3b3S-4): a FED-only zone into the list once, after the listed ones, without the R-R3-78
// list's history: its own serial, and its snap from its last resolution of either kind (it glides as a track)
static void Reverb_ListFedRoom( reverbRoomTrack_t* tracks, int* list, int& count, const int numZones, const int z, const unsigned int serial,
								const bool snapAll )
{
	if( z >= 0 && z < numZones && tracks[z].lastResolvedSerial != serial && tracks[z].fedSerial != serial )
	{
		reverbRoomTrack_t& r = tracks[z];
		const unsigned int last = Max( r.lastResolvedSerial, r.fedSerial );
		r.fedSerial = serial;
		r.snap = ( snapAll || last + 1 != serial ) ? 1 : 0;
		list[count++] = z;
	}
}

/*
========================
idSoundReverb::AllocRoomTables

C-R3-8, from the begin hook: the tracks, the output table, the list, B2's level validity, the wants' cache and (not in
retail) the evidence in one block, zeroed. Every track starts never resolved; B2's stored levels are read here once
========================
*/
void idSoundReverb::AllocRoomTables( const idSoundAcoustics& bake )
{
	const int zones = bake.NumZones();	//puncho - PB2a: the rooms: a track, list slot, level cache and candidate a room
	if( zones <= 0 )
	{
		return;
	}
	const size_t trackBytes = ( ( size_t )zones * sizeof( reverbRoomTrack_t ) + 15 ) & ~( size_t )15;
	const size_t outBytes = ( ( size_t )zones * sizeof( sndRoomTrackOut_t* ) + 15 ) & ~( size_t )15;
	const size_t listBytes = ( ( size_t )zones * sizeof( int ) + 15 ) & ~( size_t )15;
	const size_t validBytes = ( ( size_t )zones + 15 ) & ~( size_t )15;
	const size_t wantBytes = ( SND_ROOM_MAX_WANTS * sizeof( sndRoomWant_t ) + 15 ) & ~( size_t )15;
	const size_t levelBytes = ( ( size_t )zones * sizeof( sndRoomLevelCache_t ) + 15 ) & ~( size_t )15;	//puncho - R3b1 (C-R3-15)
	const size_t candBytes = ( ( size_t )zones * sizeof( reverbRoomCandidate_t ) + 15 ) & ~( size_t )15;
	//puncho - TE7a2b (D8): the rooms' M_k, only where the echoes can be cut by bin (a stored response and echo probes)
	//puncho - TE7e (DR-736): echo probes are a version 2 bake's (version 1 loads as none), so TE7b r1's version test is gone
	const bool echoBins = bake.GetIRBakeKind() == SND_IR_BAKE_B2 && bake.NumEchoProbes() > 0;
	//puncho - TE7a3 (D9): bins 0..15, the late span's too (SND_MIX_EARLY_BINS a room; past a short response's end, 0)
	const size_t binBytes = echoBins ? ( ( size_t )zones * SND_MIX_EARLY_BINS * sizeof( double ) + 15 ) & ~( size_t )15 : 0;
	//puncho - CR45 (R3, R8, R13): each room's exit (36 B), A, 1 / T and smallest exit (12 B): 48 B a room, 12 KB at the 256 cap.
	//puncho - CR45 r1 (F3): the exit 40 B, so 52 B a room, 13 KB at the cap
	// The block's size is printed nowhere, so both switches off keep every line (R14)
	const size_t exitBytes = ( ( size_t )zones * sizeof( reverbRoomExit_t ) + 15 ) & ~( size_t )15;
	const size_t roomFloatBytes = ( ( size_t )zones * 3 * sizeof( float ) + 15 ) & ~( size_t )15;
	size_t evidenceBytes = 0;
#if defined( SND_ROOM_EVIDENCE )
	const size_t recordBytes = ( SND_ROOM_MAX_RECORDS * sizeof( reverbRoomRecord_t ) + 15 ) & ~( size_t )15;
	evidenceBytes = recordBytes + sizeof( reverbRoomCapture_t );
#endif
	const size_t total = trackBytes + outBytes + listBytes + validBytes + wantBytes + levelBytes + candBytes + binBytes + exitBytes + roomFloatBytes +
						 evidenceBytes;
	roomTables = ( byte* )Mem_Alloc16( total, TAG_AUDIO );
	if( roomTables == NULL )
	{
		common->Warning( "acoustics: %s no memory for the room tracks (%d bytes); no room is wanted", bake.GetMapName(), ( int )total );
		return;
	}
	memset( roomTables, 0, total );
	byte* at = roomTables;
	roomTracks = ( reverbRoomTrack_t* )at;
	at += trackBytes;
	roomOuts = ( const sndRoomTrackOut_t** )at;
	at += outBytes;
	roomList = ( int* )at;
	at += listBytes;
	roomStoredValid = ( unsigned char* )at;
	at += validBytes;
	roomWants = ( sndRoomWant_t* )at;
	at += wantBytes;
	roomLevels = ( sndRoomLevelCache_t* )at;	//puncho - R3b1 (R-R3-31, R-R3-40)
	at += levelBytes;
	roomCands = ( reverbRoomCandidate_t* )at;
	at += candBytes;
	roomEarlyBins = echoBins ? ( double* )at : NULL;	//puncho - TE7a2b (D8)
	at += binBytes;
	roomExits = ( reverbRoomExit_t* )at;		//puncho - CR45
	at += exitBytes;
	roomAbsorb = ( float* )at;
	roomInvT = roomAbsorb + zones;
	roomExitMinM2 = roomInvT + zones;
	at += roomFloatBytes;
#if defined( SND_ROOM_EVIDENCE )
	roomRecords = ( reverbRoomRecord_t* )at;
	at += recordBytes;
	roomCapture = ( reverbRoomCapture_t* )at;
#endif
	numRoomZones = zones;
	numRoomWants = 0;
	physicalZone = -1;
	roomPrepP = -1;		//puncho - R3b3 round 3 (U1)
	roomSerial = 1;
	roomPrepSerial = 0;
	roomPrepCount = 0;
	roomSnapAll = false;
	roomExitsFrom = 0;		//puncho - CR45: the block is zeroed, every exit serial 0 (never made)
	//puncho start - CR45 (R9, R13): each room's guarded A and 1 / T once a load, from its record (BAK_ZONES, one a room)
	const sndReverb_t* records = bake.GetZones();
	for( int z = 0; z < zones; z++ )
	{
		const float T = records[z].decayTime[1];
		roomAbsorb[z] = SndRoomCouple_Absorb( records[z].roomSize, T );
		roomInvT[z] = ( SndRoomSend_Finite( T ) && T > 0.0f && SndRoomSend_Finite( 1.0f / T ) ) ? 1.0f / T : 0.0f;
	}
	//puncho - CR45 (R8): each room's smallest exit, the fallback's: its own openings, and the portal edges of its own areas (an
	// area's own probes' rooms, else its group's main room, as InitRoomFlood lists them) whose other area lies in another group
	// (the route core's exit test); a group's inner portals left out, so no main room takes a split room's doorways
	const sndBakeArea_t* bakeAreas = bake.GetAreas();
	const sndBakeProbe_t* bakeProbes = bake.GetProbes();
	const int32* probeRooms = ( bake.NumProbeRooms() == bake.NumProbes() ) ? bake.GetProbeRooms() : NULL;
	const sndPortalEdge_t* edges = bake.GetEdges();
	const sndPortalArea_t* areaEdges = bake.GetAreaEdges();
	const int numAreas = bake.NumAreas();
	for( int a = 0; a < numAreas && edges != NULL && areaEdges != NULL; a++ )
	{
		bool own = false;
		for( int p = bakeAreas[a].firstProbe, end = p + bakeAreas[a].probeCount; p <= end; p++ )
		{
			// the area's probes' rooms, each probe's room taking the area's exits (a room seen twice takes the same minimum),
			// then, past the last probe, the main room for an area with none of its own
			const int r = ( p < end ) ? ( ( bakeProbes[p].area == a ) ? ( ( probeRooms != NULL ) ? probeRooms[p] : bakeAreas[a].zone ) : -1 ) :
						  ( own ? -1 : bakeAreas[a].zone );
			if( r < 0 || r >= zones )
			{
				continue;
			}
			own = own || p < end;
			for( int e = areaEdges[a].firstEdge, last = e + areaEdges[a].numEdges; e < last; e++ )
			{
				const int other = edges[e].otherArea;
				if( other < 0 || other >= numAreas || bakeAreas[other].zone == bakeAreas[a].zone || edges[e].w == NULL )
				{
					continue;
				}
				const float S = edges[e].w->GetArea() * SND_ROOM_UNITS_TO_M * SND_ROOM_UNITS_TO_M;
				if( SndRoomSend_Finite( S ) && S > 0.0f && ( roomExitMinM2[r] == 0.0f || S < roomExitMinM2[r] ) )
				{
					roomExitMinM2[r] = S;
				}
			}
		}
	}
	for( int i = 0; i < bake.NumOpenings() && bake.GetOpenings() != NULL; i++ )
	{
		const sndBakeOpening_t& o = bake.GetOpenings()[i];
		const int ends[2] = { o.roomA, o.roomB };
		for( int k = 0; k < 2; k++ )
		{
			if( ends[k] >= 0 && ends[k] < zones && SndRoomSend_Finite( o.areaM2 ) && o.areaM2 > 0.0f &&
					( roomExitMinM2[ends[k]] == 0.0f || o.areaM2 < roomExitMinM2[ends[k]] ) )
			{
				roomExitMinM2[ends[k]] = o.areaM2;
			}
		}
	}
	//puncho end
	// R-R3-80: B2's validity is the stored levels' (a failed lookup invalid, never the record)
	if( bake.GetIRBakeKind() == SND_IR_BAKE_B2 )
	{
		for( int z = 0; z < zones; z++ )
		{
			sndRoomLevelSource_t source;
			memset( &source, 0, sizeof( source ) );
			source.kind = SND_IR_BAKE_B2;
			sndIRStoredView_t view;
			source.lookupOk = bake.GetZoneIR( z, view ) && idSoundIRBuilder::ReadStoredLevels( view, source.early, source.late );
			bool earlyValid, lateValid;
			SndRoomLevels_Select( source, earlyValid, lateValid );
			roomStoredValid[z] = ( unsigned char )( ( earlyValid ? 1 : 0 ) | ( lateValid ? 2 : 0 ) );
		}
	}
	//puncho start - TE7a2b (TE7-DESIGN D8): each room's M_k once, on the load screen: its stored response's partitions 0..7
	// decoded as the pool loads them into its convolver (the builder's stored mode) and counted in roomEarly's unit, both
	// ears over 2 (UpdateListenerEchoes' roomEarly is their sum, as ReadStoredLevels' early energy counts the same taps). A
	// room with fewer partitions, or none, keeps 0 past them: those bins have nothing to cut. 8 x 441 samples a room
	if( roomEarlyBins != NULL )
	{
		idSoundIRBuilder builder;
		float left[SND_IR_PARTITION], right[SND_IR_PARTITION];
		for( int z = 0; z < zones; z++ )
		{
			sndIRStoredView_t view;
			double* const bins = roomEarlyBins + ( size_t )z * SND_MIX_EARLY_BINS;	//puncho - TE7a3
			if( !bake.GetZoneIR( z, view ) || !builder.BeginStored( view ) )
			{
				continue;
			}
			for( int k = 0; k < SND_MIX_EARLY_BINS && builder.NextPartition( left, right ); k++ )	//puncho - TE7a3
			{
				bins[k] = SndMixEarly_BinEnergy( left, right );
			}
		}
	}
	//puncho end
}

/*
========================
idSoundReverb::PrepareRooms

R-R3-76 to R-R3-82, from the hardware's update tick, after BeginFrame and every ResolveEmitter, before TickRooms; once a
serial (a repeat returns the cache). P has no route: its smoothers are left as they are, forgotten at a snap. Another
zone's route moves its smoothers; with none its level glides to -120 dB and its last geometry stays, except at a snap,
which keeps nothing from before it
========================
*/
int idSoundReverb::PrepareRooms( const sndRoomPrepIn_t& in, sndRoomWant_t* wants, const int capacity )
{
	//puncho - R3b1 round 2b (AXR3b1S-11): this serial's candidates frozen on entry, before any guard can return
	roomCandFrozen = roomCandFrozen || ( roomCandSerial != 0 && roomCandSerial == roomSerial );
	//puncho start - R3b3 part 1f (AXR3b3T-9): before this serial's first preparation moves roomPrepP, each candidate of its
	// snapshot is marked when its estimate's held route was the carried unity: its zone this roomPrepP and not P, as
	// ZoneRouteEnergy tests them, the route 1 as used. A record appended after the preparation meets roomPrepP equal to P
	// and keeps 0. Before the guards, so a serial whose preparation returns early still marks what its estimates read
	if( roomPrepSerial != roomSerial && roomCapEnabled && roomCapCands != NULL && roomCapHead != NULL &&
			roomCapHead->u[RSH_U_ROOM_SERIAL] == roomSerial )
	{
		for( int k = 0; k < roomCapCount[0]; k++ )
		{
			sndRoomCapCand_t& c = roomCapCands[k];
			const int z = c.i[RSC_I_SOURCE_ZONE];
			c.i[RSC_I_CARRIED_UNITY] = ( c.i[RSC_I_HAS_LAW] != 0 && z >= 0 && z < numRoomZones && z == roomPrepP && z != physicalZone &&
										 c.f[RSC_F_ROUTE_ENERGY] == 1.0f ) ? 1 : 0;
		}
	}
	//puncho end
	idSoundOcclusion* occ = world->occlusion;
	//puncho - PB2a: the tracks are a room's, as the occlusion's room sets; its routes are by group (ResolveZoneRoute maps)
	if( !armed || numRoomZones == 0 || acoustics == NULL || occ == NULL || occ->NumRouteRooms() != numRoomZones )
	{
		return 0;
	}
	if( roomPrepSerial == roomSerial )
	{
		return CachedRoomWants( wants, capacity );
	}
	const uint64 startUs = Sys_Microseconds();
	roomPrepSerial = roomSerial;
	roomPrepCount++;
	roomCandFrozen = ( roomCandSerial != 0 && roomCandSerial == roomSerial );	//puncho - R3b1 (R-R3-40, R-R3-49)
	const int P = ( physicalZone < numRoomZones ) ? physicalZone : -1;
	//puncho - NPB: (B5) s_acousticPlace's latch, read here
	//puncho - NPB r1: (AXNPB-O-4, -C-5, -N-5) PB5's early switch below is earlyPlaceOn now: no local hides the member
	const bool sitePlace = placeOn;
	//puncho - NPB: (B5) the room that was P at the last preparation: routed in this one if P left it (its level snapped to its route)
	const int leftP = ( sitePlace && roomPrepP >= 0 && roomPrepP < numRoomZones && roomPrepP != P ) ? roomPrepP : -1;
	//puncho - R3b3 round 3 (U1, DR-574): this preparation resolves the room P left as foreign; the carry ends here
	roomPrepP = P;
	const bool energy = ( world->distanceLaw != SND_DISTANCE_MODE_STOCK );	//puncho - DL5a (R-DL-8, R-DL-9): DL4a's latch
	//puncho - CR45 (R3, R14): the exits made only under the law with a switch on (this update's latch); both off, nothing new
	const bool exitsOn = energy && ( roomCoupleLaw != 0 || roomFallScale > 0.0f );
	//puncho - PB5r1 (AXPB5C-2): the switch changed since the last preparation: R3's early slot snaps to its new target
	// below (0 when on, P's correction when off), as PB5's listener half snaps in and out, so P's early part is never
	// corrected twice nor left uncorrected for R3's glide (up to 24 updates)
	const bool earlyPlaceOn = EarlyPlaceOn();
	const bool earlyPlaceFlip = ( earlyPlaceOn != placeWasOn );
	placeWasOn = earlyPlaceOn;
	const int own = ( zone >= 0 && zone < numRoomZones ) ? zone : -1;
	const int cand = ( candidate >= 0 && candidate < numRoomZones ) ? candidate : -1;
	//puncho - PB3 (D8): the room flood from P before anything is listed or ranged: a room of P's group other than P is
	// routed through the doorways (RoomFloodRoutes), so it neither extends nor copies the area flood. Nothing without openings
	const float roomListener[3] = { world->listener.pos.x, world->listener.pos.y, world->listener.pos.z };
	double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	occ->PrepareRoomFlood( P, area, roomListener );
	SndCost_Add( SND_COST_FLOOD, costStart );

	// R-R3-78: P, OWN, every live zone, the candidate and every zone with a channel, each once; one flood preparation
	int listed = 0;
	Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, P, roomSerial );
	Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, own, roomSerial );
	Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, leftP, roomSerial );	//puncho - NPB: (B5) -1 lists nothing
	// F3-05: keep active Stage E spillRoom listed every serial so trackFresh never oscillates between directE and trackE
	if( spillOn && spillRoom >= 0 )
	{
		Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, spillRoom, roomSerial );
	}
	for( int i = 0; i < in.numLiveZones; i++ )
	{
		Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, in.liveZones[i], roomSerial );
	}
	Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, cand, roomSerial );
	for( int z = 0; z < numRoomZones; z++ )
	{
		//puncho - PB2b (AXPB2AC-1): a channel's range is its group's; a group's main room is listed by it as before, a room
		// past the groups only when one of this update's sources registered that room (so a room with sources is listed)
		const int group = occ->RoomGroup( z );
		if( occ->ZoneRange( group ) > 0.0f && ( z == group || occ->ZoneRegistered( z ) ) )
		{
			Reverb_ListRoom( roomTracks, roomList, listed, numRoomZones, z, roomSerial );
		}
	}
	//puncho start - R3b3 (DR-570 ruling 2): and every zone the merge may want FED (an eligible source, positive frozen
	// power: its own test) that the rule above did not list, after its zones. Those keep build 109's list, ranges, flood
	// and resolution; these resolve after them, the flood extended to their reach, so that a FED want has its track
	int tracked = listed;
	float fedRange = 0.0f;
	for( int z = 0; z < numRoomZones; z++ )
	{
		double sumW2 = 0.0;
		int count = 0;
		bool hasSource = false;
		if( RoomCandidate( roomSerial, z, sumW2, count, hasSource ) && SndRoomWants_Fed( hasSource, sumW2 ) )
		{
			Reverb_ListFedRoom( roomTracks, roomList, tracked, numRoomZones, z, roomSerial, roomSnapAll );
		}
	}
	for( int i = listed; i < tracked; i++ )
	{
		if( occ->RoomFloodRoutes( roomList[i] ) )
		{
			continue;		//puncho - PB3 + PB2br1 (AXPB2BP-4): routed through the doorways, not the area flood
		}
		const reverbRoomTrack_t& r = roomTracks[roomList[i]];
		fedRange = Max( fedRange, Reverb_FedRange( *occ, roomList[i], r.lastRoute, r.snap != 0, energy ) );
	}
	//puncho end
	float prepared = 0.0f;
	for( int i = 0; i < listed; i++ )
	{
		if( roomList[i] != P && !occ->RoomFloodRoutes( roomList[i] ) )	//puncho - PB3 + PB2br1 (AXPB2BP-4): the doorways' rooms need no area flood
		{
			const reverbRoomTrack_t& r = roomTracks[roomList[i]];
			prepared = Max( prepared, Reverb_RoomRange( *occ, roomList[i], r.lastRoute, r.snap != 0, RoomEligible( roomList[i] ), energy ) );
		}
	}
	if( prepared > 0.0f )
	{
		occ->PrepareRoutes( prepared );
	}
	//puncho - R3b3 (DR-571 ruling 2): B1's refresh reaches the FED-only zones after the listed ones, as theirs (a stale
	// level would misprice the zone's key); the listed zones' steps come first and are build 109's
	RoomPrepareSends( in, tracked );		//puncho - R3b1 (R-R3-31, R-R3-37)

	// this serial's shared values: the world's parameter sets, the width's own, every alpha from this update's dtMs
	const float listener[3] = { world->listener.pos.x, world->listener.pos.y, world->listener.pos.z };
	const float aperture = s_acousticRoomAperture.GetFloat();
	const float glideMs = s_acousticRoomGlideMs.GetFloat();
	const float muffle = occ->GetMuffle();
	const float minCutoff = occ->GetMinCutoff();
	const float ones[3] = { 1.0f, 1.0f, 1.0f };
	const float suitCoef = SndRoute_Coefficient( ones, muffle, minCutoff, in.suit );
	const soundSmoothParms_t& panParms = world->panParms;
	// AXR3a3S-3: the level keeps the gain set's rate bound over this update's dtMs; the world's post-cut ramp lifts its
	// own cap (R-E6-38), not this one
	soundSmoothParms_t gainParms = world->gainParms;
	gainParms.maxStep = Min( s_smoothGainRateDBs.GetFloat() * dtMs * 0.001f, s_smoothGainMaxStepDB.GetFloat() );
	soundSmoothParms_t widthParms;
	widthParms.tauMs = SND_ROOM_WIDTH_TAU_MS;
	widthParms.maxStep = SMOOTH_NO_CAP;
	widthParms.arrive = SND_ROOM_WIDTH_ARRIVE;
	const float panAlpha = idSoundSmooth::Alpha( dtMs, panParms.tauMs );
	const float gainAlpha = idSoundSmooth::Alpha( dtMs, gainParms.tauMs );
	const float widthAlpha = idSoundSmooth::Alpha( dtMs, widthParms.tauMs );

	// R-R3-80: P's correction targets against its record, and where its levels may be trusted
	float targetDb[2] = { 0.0f, 0.0f }, recordDb[2] = { 0.0f, 0.0f };
	bool pValid[2] = { false, false };
	if( P >= 0 )
	{
		const sndReverb_t& record = acoustics->GetZones()[P];
		recordDb[0] = record.earlyDb;
		recordDb[1] = record.lateDb;
		targetDb[0] = target[3] - record.earlyDb;
		targetDb[1] = target[4] - record.lateDb;
		if( acoustics->GetIRBakeKind() == SND_IR_BAKE_B2 )
		{
			pValid[0] = ( roomStoredValid[P] & 1 ) != 0;
			pValid[1] = ( roomStoredValid[P] & 2 ) != 0;
		}
		else
		{
			sndRoomLevelSource_t source;
			memset( &source, 0, sizeof( source ) );
			source.kind = acoustics->GetIRBakeKind();
			source.recordEarlyDb = record.earlyDb;
			source.recordLateDb = record.lateDb;
			source.built = in.pool != NULL && in.pool->GetBuiltLevels( in.mapSerial, P, source.early, source.late, &source.incarnation );
			SndRoomLevels_Select( source, pValid[0], pValid[1] );
		}
	}

	for( int z = 0; z < numRoomZones; z++ )
	{
		roomOuts[z] = NULL;
	}
	costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3) the rooms' loop
	for( int i = 0; i < tracked; i++ )
	{
		//puncho - PB3: not when every FED-only zone is routed through the doorways (fedRange 0): no snapshot copy for them.
		// Elsewhere a FED-only zone's range is 512 or its reach, above 0, so the call is made as before
		if( i == listed && fedRange > 0.0f )
		{
			occ->PrepareShadowRoutes( fedRange );	//puncho - R3b3: grows the flood after every listed zone resolved
		}
		const int z = roomList[i];
		reverbRoomTrack_t& r = roomTracks[z];
		const bool isP = ( z == P );
		const bool snap = ( r.snap != 0 );
		const bool hasHeld = r.track.hasHeld != 0 && !snap;	// a snap resolves with no direction from before it
		sndRouteTrace_t* tracePtr = NULL;
#if defined( SND_ROOM_EVIDENCE )
		sndRouteTrace_t trace;
		memset( &trace, 0, sizeof( trace ) );
		reverbRoomRecord_t* record = ( i < SND_ROOM_MAX_RECORDS ) ? &roomRecords[i] : NULL;
		if( record != NULL )
		{
			memset( record, 0, sizeof( *record ) );
			tracePtr = &trace;
			record->before = r.track;
			for( int k = 0; k < 3; k++ )
			{
				record->smooth[0][k] = r.point[k];
				record->heldDirIn[k] = r.track.heldDir[k];
			}
			record->smooth[0][3] = r.alpha;
			record->smooth[0][4] = r.levelDb;
			record->lastValidIn = r.lastRoute.valid;
			record->lastLengthIn = r.lastRoute.length;
			record->coefIn = r.coef;
		}
#endif
		sndRouteOut_t route;
		memset( &route, 0, sizeof( route ) );
		float range = 0.0f;
		bool valid = false;
		if( !isP )
		{
			range = ( i < listed ) ? Reverb_RoomRange( *occ, z, r.lastRoute, snap, RoomEligible( z ), energy ) :
					Reverb_FedRange( *occ, z, r.lastRoute, snap, energy );
			valid = occ->ResolveZoneRoute( z, range, listener, aperture, r.track.heldDir, hasHeld, route, tracePtr );
			if( valid && exitsOn )
			{
				NoteRoomExit( z, route, P );	//puncho - CR45 (R3): while its flood's labels are the ones it read
			}
		}
		if( valid )
		{
			r.lastRoute = route;
			r.coef = SndRoute_Coefficient( route.energy, muffle, minCutoff, in.suit );
			for( int k = 0; k < 3; k++ )
			{
				r.point[k].Step( route.target[k], panAlpha, panParms, snap );
			}
			r.alpha.Step( route.alpha, widthAlpha, widthParms, snap );
			//puncho - NPB: (B5) the room P just left takes its route's level at once: its level was frozen while it was P
			r.levelDb.Step( Max( SND_ROOM_SILENT_DB, 10.0f * log10f( route.energy[0] ) ), gainAlpha, gainParms, snap || z == leftP );
		}
		else
		{
			if( snap )
			{
				for( int k = 0; k < 3; k++ )
				{
					r.point[k].Invalidate();
				}
				r.alpha.Invalidate();
				memset( &r.lastRoute, 0, sizeof( r.lastRoute ) );
			}
			if( !isP )
			{
				r.levelDb.Step( SND_ROOM_SILENT_DB, gainAlpha, gainParms, snap );
			}
			else if( snap )
			{
				r.levelDb.Invalidate();
			}
		}
		r.routeEnergy = r.levelDb.valid ? ( float )pow( 10.0, r.levelDb.value / 10.0 ) : 0.0f;

		sndRoomTrackIn_t step;
		memset( &step, 0, sizeof( step ) );
		step.serial = roomSerial;
		step.isP = isP;
		step.isOwn = ( z == own );
		step.snap = snap;
		step.routeValid = valid;
		step.earlyValid = isP && pValid[0];
		step.lateValid = isP && pValid[1];
		step.dtMs = dtMs;
		step.glideMs = glideMs;
		for( int k = 0; k < 3; k++ )
		{
			step.point[k] = r.point[k].value;
			step.listener[k] = listener[k];
			for( int j = 0; j < 3; j++ )
			{
				step.axis[k][j] = world->listener.axis[k][j];
			}
		}
		step.alpha = r.alpha.value;
		step.levelDb = r.levelDb.valid ? r.levelDb.value : SND_ROOM_SILENT_DB;
		step.coef = r.lastRoute.valid ? r.coef : 1.0f;	// AXR3a3S-2: the last valid route's; 1 with none or after a snap
		step.suitCoef = suitCoef;
		//puncho - DL5a (R-DL-8): under the law P's two position corrections glide to unity (0 dB, 0.5 dB a step), so the
		// room's level is the same across it; its IR's own power and decay stay
		//puncho - PB5: with s_acousticEarlyPlace the listener's early correction is PB5's, through the room's early input
		// (UpdateListenerPlace), so R3's output-side slot glides to 0 dB under either law; its late slot is R3's as before
		step.corrEarlyTargetDb = ( isP && !energy && !earlyPlaceOn ) ? targetDb[0] : 0.0f;
		step.corrLateTargetDb = ( isP && !energy ) ? targetDb[1] : 0.0f;
		step.decode = in.decode;
		//puncho - NPB: (B5) the place switch's blend, by the zone's weight this update (memset: 0 off): the level lerp( route, 1, e )
		// glided in dB (its span is the route's few dB, so the glide keeps up with e), the filter and the role by e itself. Off, the
		// level's glide is forgotten, so the update the switch turns on (and a snap) starts it on its target
		step.placeOn = sitePlace ? 1 : 0;
		step.placeWeight = sitePlace ? RoomPlaceWeight( z ) : 0.0f;
		if( sitePlace )
		{
			const float route = ( step.levelDb > SND_ROOM_SILENT_DB ) ? powf( 10.0f, 0.05f * step.levelDb ) : 0.0f;
			const float blended = route + ( 1.0f - route ) * step.placeWeight;
			const float blendedDb = ( blended > 1e-6f ) ? 20.0f * log10f( blended ) : SND_ROOM_SILENT_DB;
			soundSmoothParms_t placeParms = gainParms;
			placeParms.maxStep = Min( gainParms.maxStep, 0.5f );
			//puncho - NPB r1: (AXNPB-C-4, -N-3, -O-5) a rise starts no lower than REVERB_PLACE_RISE_DB under its target: an unrouted room's
			// level had sunk to -120 dB and took 2.7 to 4 s at 0.5 dB a step to be heard; from 40 dB under (silent at the gate's 0.03 for
			// any feed to +10 dB) and at the gain set's own step on a rise (0.75 dB an update) a unity feed is heard in about 0.2 s and at
			// its level in 53 steps. A fall keeps the place blends' 0.5
			if( r.placeLevelDb.valid && !snap && blendedDb > SND_ROOM_SILENT_DB && r.placeLevelDb.value < blendedDb - REVERB_PLACE_RISE_DB )
			{
				r.placeLevelDb.value = blendedDb - REVERB_PLACE_RISE_DB;
			}
			if( r.placeLevelDb.valid && r.placeLevelDb.value < blendedDb )
			{
				placeParms.maxStep = gainParms.maxStep;
			}
			r.placeLevelDb.Step( blendedDb, gainAlpha, placeParms, snap );
			step.placeLevel = ( r.placeLevelDb.value > SND_ROOM_SILENT_DB ) ? powf( 10.0f, 0.05f * r.placeLevelDb.value ) : 0.0f;
		}
		else
		{
			r.placeLevelDb.Invalidate();
		}
		//puncho - PB5r1 (AXPB5C-2): the snap at the switch's change, R3's hold of a target (+-12 dB; 0 not valid or not finite);
		// a repeat of the serial keeps its cache
		if( earlyPlaceFlip && !( r.track.resolved && r.track.serial == roomSerial ) )
		{
			r.track.corrEarlyDb = ( step.earlyValid && SndRoomSend_Finite( step.corrEarlyTargetDb ) ) ?
								  idMath::ClampFloat( -SND_ROOMPLACE_MAX_DB, SND_ROOMPLACE_MAX_DB, step.corrEarlyTargetDb ) : 0.0f;
		}
		sndRoomTrackOut_t out;
		SndRoomTrack_Step( step, r.track, out );
		roomOuts[z] = &r.track.last;
#if defined( SND_ROOM_EVIDENCE )
		if( record != NULL )
		{
			record->zone = z;
			record->numCandidates = trace.in.numCandidates;
			record->result = trace.result;
			record->isP = isP ? 1 : 0;
			record->isOwn = step.isOwn ? 1 : 0;
			record->snap = snap ? 1 : 0;
			record->hasHeldIn = hasHeld ? 1 : 0;
			record->collected = occ->ZoneRange( occ->RoomGroup( z ) );	//puncho - PB2b (AXPB2AC-1): its group's
			record->range = range;
			record->route = route;
			for( int k = 0; k < 3; k++ )
			{
				record->smooth[1][k] = r.point[k];
			}
			record->smooth[1][3] = r.alpha;
			record->smooth[1][4] = r.levelDb;
			record->in = step;
			record->after = r.track;
			record->out = out;
		}
#endif
	}
	SndCost_Add( SND_COST_ROOMS, costStart );		//puncho - NPB: (DR-808 3)
	sndPlaceCost.counts[SND_COUNT_ROOMS] += ( unsigned int )tracked;

	// R-R3-82: one want a zone
	sndRoomWantsIn_t wantsIn;
	wantsIn.P = P;
	wantsIn.lastLiveP = in.lastLiveP;
	wantsIn.own = own;
	wantsIn.candidate = cand;
	wantsIn.usableSlots = in.usableSlots;
	wantsIn.liveZones = in.liveZones;
	wantsIn.numLiveZones = in.numLiveZones;
	wantsIn.zoneFailed = in.zoneFailed;
	wantsIn.outs = roomOuts;
	wantsIn.numZones = numRoomZones;
	numRoomWants = SndRoomWants_Build( wantsIn, roomWants, SND_ROOM_MAX_WANTS );

	//puncho - R3b2 round 3 (AXR3b2S2-1, DR-567): the shadow discovery, after every live track and want, so that none
	// reads it: the zones only the sources' wet reach registered, resolved at that reach on the shared flood, their
	// energy kept in the occlusion for the next update's estimate. Inside prepUs; the scratch is the list's unused tail
	//puncho - R3b3 round 2 (AXR3b3S-4): a FED-only track of this serial is live here too, as before the split
	const auto shadowLive = [this]( const int z ) { return roomTracks[z].lastResolvedSerial == roomSerial || roomTracks[z].fedSerial == roomSerial; };
	//puncho - PB3r1 (AXPB3P-3): the area flood extended for the rooms it routes only. A room the room flood routes (P's group,
	// through the doorways) resolves without it, and under the energy law its reach (the map's) extended the whole area flood
	// and copied its snapshot for nothing: the pass's range less those rooms, none left no extension. Without openings no
	// room is such, and the pass's range is taken as it was
	const float* const shadowWet = occ->RoomWetRanges();
	const auto shadowPrepare = [this, occ, P, shadowWet, &shadowLive]( const float range )
	{
		if( occ->NumRoomOpenings() == 0 )
		{
			occ->PrepareShadowRoutes( range );
			return;
		}
		float areaRange = 0.0f;
		for( int z = 0; z < numRoomZones; z++ )
		{
			if( z != P && shadowWet[z] > 0.0f && !shadowLive( z ) && !occ->RoomFloodRoutes( z ) )
			{
				areaRange = ( shadowWet[z] > areaRange ) ? shadowWet[z] : areaRange;
			}
		}
		if( areaRange > 0.0f )
		{
			occ->PrepareShadowRoutes( areaRange );
		}
	};
	//puncho - CR45 (R3): and each shadow room's exit, while its flood's labels are the ones it read
	const auto shadowResolve = [this, occ, &listener, aperture, exitsOn, P]( const int z, const float range, float& energy )
	{
		sndRouteOut_t route;
		const bool valid = occ->ResolveZoneRoute( z, range, listener, aperture, NULL, false, route, NULL );
		energy = route.energy[0];
		if( valid && exitsOn )
		{
			NoteRoomExit( z, route, P );
		}
		return valid;
	};
	SndRoomShadow_Pass( occ->RoomShadow(), roomSerial, occ->RoomWetRanges(), P, shadowLive, shadowPrepare, shadowResolve,
						roomList + tracked );

#if defined( SND_ROOM_EVIDENCE )
	reverbRoomCapture_t& c = *roomCapture;
	const unsigned int maxUs = c.maxUs;
	memset( &c, 0, sizeof( c ) );
	c.mapSerial = in.mapSerial;
	c.serial = roomSerial;
	c.count = roomPrepCount;
	c.generation = occ->RouteGeneration();	// DR-555: the snapshot's flood stamp, 0 none
	c.P = P;
	c.own = own;
	c.candidate = cand;
	c.lastLiveP = in.lastLiveP;
	c.usableSlots = in.usableSlots;
	c.decode = in.decode;
	c.numLive = Min( in.numLiveZones, ( int )SND_MIX_MAX_ROOMS );
	for( int i = 0; i < c.numLive; i++ )
	{
		c.liveZones[i] = in.liveZones[i];
	}
	c.listed = tracked;		//puncho - R3b3: the FED-only zones' records after the listed ones
	c.records = Min( tracked, SND_ROOM_MAX_RECORDS );
	c.numWants = numRoomWants;
	c.sendSlot = -1;
	c.lastLivePAfter = -1;
	c.suit = in.suit ? 1 : 0;
	c.snapAll = roomSnapAll ? 1 : 0;
	c.pFailed = ( P >= 0 && in.zoneFailed != NULL && ( ( in.zoneFailed[P >> 3] >> ( P & 7 ) ) & 1 ) != 0 ) ? 1 : 0;
	c.pValid[0] = pValid[0] ? 1 : 0;
	c.pValid[1] = pValid[1] ? 1 : 0;
	const float values[7] = { prepared, aperture, dtMs, glideMs, muffle, minCutoff, suitCoef };
	memcpy( c.values, values, sizeof( values ) );
	const float parms[12] = { gainParms.tauMs, gainParms.maxStep, gainParms.arrive, gainAlpha, panParms.tauMs, panParms.maxStep,
							  panParms.arrive, panAlpha, widthParms.tauMs, widthParms.maxStep, widthParms.arrive, widthAlpha };
	memcpy( c.parms, parms, sizeof( parms ) );
	c.targetDb[0] = targetDb[0];
	c.targetDb[1] = targetDb[1];
	c.recordDb[0] = recordDb[0];
	c.recordDb[1] = recordDb[1];
	c.exitsOn = exitsOn ? 1 : 0;		//puncho - CR45 (R14)
	c.exitParms[0] = ( float )roomCoupleLaw;
	c.exitParms[1] = roomCoupleScale;
	c.exitParms[2] = roomFallScale;
	memcpy( c.wants, roomWants, ( size_t )numRoomWants * sizeof( sndRoomWant_t ) );
	c.prepUs = ( unsigned int )( Sys_Microseconds() - startUs );
	c.maxUs = Max( maxUs, c.prepUs );
#else
	( void )startUs;
#endif
	return CachedRoomWants( wants, capacity );
}

int idSoundReverb::CachedRoomWants( sndRoomWant_t* wants, const int capacity ) const
{
	const int count = Min( numRoomWants, capacity );
	for( int i = 0; i < count; i++ )
	{
		wants[i] = roomWants[i];
	}
	return count;
}

//puncho - R3b3 (DR-570 ruling 2): the zone's track output of this serial's preparation, as SndRoomWants_Build's want
// takes it: early, late, filter and encode into w. False, w untouched (the caller's none), for no output this serial or
// one not finite
bool idSoundReverb::RoomTrackWant( const int zoneIndex, sndRoomWant_t& w ) const
{
	if( roomOuts == NULL || roomPrepSerial == 0 || roomPrepSerial != roomSerial || zoneIndex < 0 || zoneIndex >= numRoomZones ||
			roomOuts[zoneIndex] == NULL )
	{
		return false;
	}
	const sndRoomTrackOut_t& o = *roomOuts[zoneIndex];
	bool finite = SndRoomSend_Finite( o.early ) && SndRoomSend_Finite( o.late ) && SndRoomSend_Finite( o.filterCoef );
	for( int k = 0; k < 8 && finite; k++ )
	{
		finite = SndRoomSend_Finite( o.encode[k >> 2][k & 3] );
	}
	if( !finite )
	{
		return false;
	}
	w.earlyGain = o.early;
	w.lateGain = o.late;
	w.filterCoef = o.filterCoef;
	memcpy( w.encode, o.encode, sizeof( w.encode ) );
	// Exact scale factor embedded in normalized W row (encode[0][0] == encode[1][0] == scale).
	const float encScale = 0.5f * ( o.encode[0][0] + o.encode[1][0] );
	w.foaWeight = ( ( float )o.rhoQ * ( 1.0f / 255.0f ) ) * encScale;
	return true;
}

bool idSoundReverb::SnappedThisUpdate( const int zoneIndex ) const
{
	return zoneIndex >= 0 && zoneIndex < numRoomZones && roomTracks[zoneIndex].snap != 0;
}

//puncho start - PB5: the early reflections by place
bool idSoundReverb::EarlyPlaceOn()
{
	return s_acousticEarlyPlace.GetBool();
}

/*
========================
idSoundReverb::SourcePlaceDb

The source half's target: probe (the emitter's, SndProbeOfPoint's rule at its origin) counts only when it is one of
room's, the room the sound plays in (a source folded into P from another room of P's group has none); then its early
dB less the room's record, SndRoomPlace_DeltaDb's. 0 otherwise, with the switch off or no room sections
========================
*/
float idSoundReverb::SourcePlaceDb( const int room, const int probe ) const
{
	if( !EarlyPlaceOn() || acoustics == NULL || room < 0 || room >= numRoomZones || probe < 0 || probe >= acoustics->NumProbes() ||
			acoustics->NumProbeRooms() != acoustics->NumProbes() || acoustics->GetProbeRooms()[probe] != room )
	{
		return 0.0f;
	}
	return SndRoomPlace_DeltaDb( acoustics->GetProbes()[probe].reverb.earlyDb, acoustics->GetZones()[room].earlyDb, true );
}

// the listener half's extra on room: P's, as UpdateListenerPlace left it; 0 for any other room and with the switch off
float idSoundReverb::ListenerPlaceExtra( const int room ) const
{
	//puncho - PB5r1 (AXPB5M-1): and only while the switch is on (an update held in no area does not reach the place)
	return SndRoomPlace_ListenerExtra( placeListener, EarlyPlaceOn(), room );
}

/*
========================
idSoundReverb::UpdateListenerPlace

The listener half, at the end of Update with P final. The target is the early dB of the first of P's 4 nearest probes
the listener sees (Reverb_FirstClearProbe: the take's segment rule, with its own memo, so a still listener traces
nothing) less P's record; none seen gives 0. It snaps at a cut, the arm, a new P and the switch's first update, else
glides 0.5 dB an update (R3's correction's step). Switch off: 0 at once and forgotten. s_acousticRoomDebug 1 prints the
target each time it is 1 dB or more from the one last printed
========================
*/
void idSoundReverb::UpdateListenerPlace( const idVec3& L, const bool cut )
{
	const int P = ( physicalZone >= 0 && physicalZone < numRoomZones ) ? physicalZone : -1;
	if( !EarlyPlaceOn() || P < 0 )
	{
		SndRoomPlace_ListenerStep( placeListener, false, -1, -1, 0.0f, cut );	//puncho - PB5r1: forgotten
		return;
	}
	// as the take's segment (AXPB2BM-1): no world model or a listener not finite traces nothing and sees no probe
	int probe = -1;
	if( collisionModelManager != NULL && collisionModelManager->GetNumModels() > 0 && SndFloatsFinite( L.ToFloatPtr(), ( int )sizeof( L ) ) )
	{
		if( placeSegmentRoom == P && memcmp( placeSegmentL, L.ToFloatPtr(), sizeof( placeSegmentL ) ) == 0 )
		{
			probe = placeSegmentProbe;
		}
		else
		{
			probe = Reverb_FirstClearProbe( acoustics, P, L );
			placeSegmentRoom = P;
			memcpy( placeSegmentL, L.ToFloatPtr(), sizeof( placeSegmentL ) );
			placeSegmentProbe = probe;
		}
	}
	const float recordDb = acoustics->GetZones()[P].earlyDb;
	const float probeDb = ( probe >= 0 ) ? acoustics->GetProbes()[probe].reverb.earlyDb : recordDb;
	const float target = ( probe >= 0 ) ? SndRoomPlace_DeltaDb( probeDb, recordDb, true ) : 0.0f;
	SndRoomPlace_ListenerStep( placeListener, true, P, probe, target, cut );	//puncho - PB5r1 (AXPB5M-1): the plain rule
	if( s_acousticRoomDebug.GetInteger() != 0 && fabsf( target - placeListenerPrintDb ) >= 1.0f )
	{
		placeListenerPrintDb = target;
		common->Printf( "early place: P %d, listener probe %d: dL %+.1f dB (probe %.1f, room %.1f dB), now %+.1f dB, early x %.3f, at %.0f %.0f %.0f\n",
						P, probe, target, probeDb, recordDb, placeListener.db, 1.0f + SndRoomPlace_Extra( placeListener.db ), L.x, L.y, L.z );
	}
}
//puncho end

//puncho start - NPB: (NP-DESIGN r2 B1, B2, B4, B5)
// the glides' floor: 0.01 linear (-40 dB), under it silent; a target of 0 is a little under it, so a glide ends silent. A feed of up
// to 3 times unity (+9.5 dB) leaving silence through it starts under section 9's 0.03
static const float	REVERB_PLACE_FLOOR_DB = -40.0f;
static const float	REVERB_PLACE_SILENT_DB = -40.5f;
static_assert( REVERB_PLACE_ROOMS == SND_ROOMS_MAX_MAP, "NPB: a glide for every room a bake may hold" );

static float Reverb_PlaceDb( const float x )
{
	return ( x >= 1.0f ) ? 0.0f : ( ( x > 0.00999f ) ? 20.0f * log10f( x ) : REVERB_PLACE_SILENT_DB );
}

// the raw target of a room's 1 - e (or 1 - e*(1 - g) under Stage E spill), dB (0: no room near), for a glide of the caller's own
float idSoundReverb::RoomPlaceOffDb( const int room ) const
{
	if( !placeOn || room < 0 )
	{
		return 0.0f;
	}
	const float e = RoomPlaceWeight( room );
	const float g = !spillOn ? 0.0f : ( ( room < REVERB_PLACE_ROOMS ) ? spillG[room] :
					( ( room == physicalZone || ( spillNearRoom >= 0 && room == spillNearRoom ) ) ? 1.0f : 0.0f ) );
	return Reverb_PlaceDb( 1.0f - e * ( 1.0f - g ) );
}

static float Reverb_PlaceGain( const float db )
{
	return ( db > REVERB_PLACE_FLOOR_DB ) ? ( ( db >= 0.0f ) ? 1.0f : powf( 10.0f, 0.05f * db ) ) : 0.0f;
}

float idSoundReverb::PlaceGainOfDb( const float db )
{
	return Reverb_PlaceGain( db );		//puncho - NPB r1
}

// e_E x the fade of the last 0.5 s once he left E (B5): the echo glide's target
static float Reverb_EchoLevel( const float weight, const bool left, const float leftMs )
{
	const float fade = left ? idMath::ClampFloat( 0.0f, 1.0f, ( REVERB_ECHO_LEFT_MS - leftMs ) / REVERB_ECHO_FADE_MS ) : 1.0f;
	return weight * fade;
}

/*
========================
idSoundReverb::PlaceListener

B1 and B2 for the listener: his label (PlaceLabel, up to 4 traces) kept while he moves under 8 units in one stamp; corrected on
the planes of its openings within 320 units (no trace) and, where one names the other room, that correction kept only with
one clear trace to the opening (PlaceEdgeClear), made once for that opening in the label's window; then 8 units of
hysteresis on the plane between P and the new room. -1 with no probe near (the caller takes the rule before)
//puncho - NPB r1: the label tries every kept probe (16) and sees no room through a shut door; with none seen P stands; the
correction takes the next opening when the nearest is blocked and names its far room; the hysteresis reads the opening nearest
him alone
========================
*/
int idSoundReverb::PlaceListener( const idVec3& L, const bool cut )
{
	idSoundOcclusion* occ = world->occlusion;
	if( occ == NULL || !SndFloatsFinite( L.ToFloatPtr(), ( int )sizeof( L ) ) )
	{
		return -1;
	}
	const bool canTrace = collisionModelManager != NULL && collisionModelManager->GetNumModels() > 0;
	const idVec3 moved( L.x - placeLPos[0], L.y - placeLPos[1], L.z - placeLPos[2] );
	if( placeLStamp != placeStamp || placeLRoom < 0 || !( moved.LengthSqr() < REVERB_PLACE_LISTENER_MOVE * REVERB_PLACE_LISTENER_MOVE ) )
	{
		//puncho - NPB r1: (AXNPB-O-3, -C-2, -N-2) every kept probe of his 27 cells tried before giving up (he relabels once in 8
		// units), and a shut door across a trace blocks it as a wall does
		int traces = 0;
		bool reached = true;
		placeLRoom = acoustics->PlaceLabel( L, canTrace ? SND_PLACE_KEPT : 0, placeLProbe, traces, reached, idSoundOcclusion::ShutDoorBlocked, occ );
		placeLReached = reached;
		placeListenerTraces += traces;
		placeLStamp = placeStamp;
		memcpy( placeLPos, L.ToFloatPtr(), sizeof( placeLPos ) );
		numPlaceLEdges = 0;		// the openings' answers go with the label
	}
	placeLTook = -1;
	if( placeLRoom < 0 )
	{
		return -1;
	}
	placeLPlaneDist = 0.0f;
	//puncho - NPB r1: (AXNPB-O-3, -C-2) no probe of his cells seen (a wall or a shut door between him and every one): his P stands,
	// unless he jumped (a cut) or has none, when the nearest's room is the best known
	if( !placeLReached && !cut && physicalZone >= 0 && physicalZone < numRoomZones )
	{
		return physicalZone;
	}
	//puncho start - NPB r1: (AXNPB-N-5) the correction tries the openings he lies beyond nearest first, a blocked one giving way to the
	// next; each answer kept for the label's window, an opening no longer tried dropped (its answer was another place's). The first
	// clear names the room across. (Item 13) chained: from that room again, at most 3 steps, never back to a room already named, so
	// where the bake kept one of two openings at one doorway (to the small room the doorway is cut into, or to the large one past it)
	// the plane of the opening between the two names the same room either way
	int keptEdges[8];
	bool keptClears[8];
	int numKept = 0;
	int room = placeLRoom;
	int named[4] = { placeLRoom, -1, -1, -1 };
	placeLChain = 0;
	placeLChainEdge = -1;
	for( int step = 0; step < 3; step++ )
	{
		int edges[4];
		const int numEdges = occ->PlaceCorrect( room, L.ToFloatPtr(), true, edges, 4 );
		int next = -1;
		for( int k = 0; k < numEdges && next < 0; k++ )
		{
			int slot = 0;
			while( slot < numPlaceLEdges && placeLEdges[slot] != edges[k] )
			{
				slot++;
			}
			bool clear;
			if( slot < numPlaceLEdges )
			{
				clear = placeLEdgeClears[slot];
			}
			else
			{
				clear = canTrace && occ->PlaceEdgeClear( edges[k], L );
				placeListenerTraces += canTrace ? 1 : 0;
			}
			if( numKept < 8 )
			{
				keptEdges[numKept] = edges[k];
				keptClears[numKept++] = clear;
			}
			const int across = occ->EdgeFarRoom( edges[k] );
			bool seen = ( across < 0 );
			for( int n = 0; n <= step && !seen; n++ )
			{
				seen = ( named[n] == across );
			}
			if( clear && !seen )
			{
				next = across;
				placeLChainEdge = ( step == 0 ) ? edges[k] : placeLChainEdge;
				placeLTook = ( step == 0 ) ? k : placeLTook;
			}
		}
		if( next < 0 )
		{
			break;
		}
		room = next;
		named[step + 1] = room;
		placeLChain = step + 1;
	}
	memcpy( placeLEdges, keptEdges, ( size_t )numKept * sizeof( int ) );
	memcpy( placeLEdgeClears, keptClears, ( size_t )numKept * sizeof( bool ) );
	numPlaceLEdges = numKept;
	//puncho end
	//puncho - NPB r1: (AXNPB-O-1) the hysteresis on the one opening between P and that room nearest him, the one he crossed (and the
	// opening a chain crossed P into, item 13); its plane distance is the print's (no 65 calls of the old hold to find it: AXNPB-N-4)
	if( !cut && physicalZone >= 0 && room >= 0 && room != physicalZone )
	{
		int holdEdge = -1;
		const float past = occ->PlaceHoldPast( physicalZone, room, L.ToFloatPtr(), holdEdge, placeLChainEdge, placeCrossEdge );
		if( holdEdge >= 0 && past < REVERB_PLACE_HOLD )
		{
			room = physicalZone;
		}
		else
		{
			placeLPlaneDist = past;
		}
	}
	return room;
}

/*
========================
idSoundReverb::UpdatePlaceEcho

B4: each room across one of P's openings weighs 1 - dist / W (s_acousticPlaceWidth), P 1. B5's echo room E: the room he left
while its weight is above 0, at most 1.5 s (the last 0.5 s gliding to 0); it becomes P when its weight is 0, at that time, at a
cut, or when the publication finds no live slot for it, and then rises from 0 in 200 ms; a flip sets it to P with no rise
========================
*/
void idSoundReverb::UpdatePlaceEcho( const idVec3& L, const bool cut, const bool placeFlip, const bool spillFlip )
{
	numPlaceWeights = 0;
	spillSnapPending = false;
	const int P = ( physicalZone >= 0 && physicalZone < numRoomZones ) ? physicalZone : -1;
	if( !placeOn || P < 0 || world->occlusion == NULL )
	{
		echoE = -1;
		echoELeftMs = 0.0f;
		echoRise = 1.0f;
		ClearSpillTarget();
		return;
	}
	const float widthM = s_acousticPlaceWidth.GetFloat();
	const float width = ( SndRoomSend_Finite( widthM ) && widthM > 0.0f ) ? widthM / SND_ROOM_UNITS_TO_M : 1.5f / SND_ROOM_UNITS_TO_M;
	numPlaceWeights = world->occlusion->RoomPlaceWeights( P, L.ToFloatPtr(), width, REVERB_PLACE_HOLD, placeWeightRooms, placeWeights,
					  ( int )( sizeof( placeWeightRooms ) / sizeof( placeWeightRooms[0] ) ), placeCrossEdge );	//puncho - NPB r1: (item 13) the crossing's room too
	//puncho - NPE: choose P's spill target S & opening before gliding spillG[z] and placeGlideOff[z]
	UpdatePlaceSpill( L, width, REVERB_PLACE_HOLD );
	// the glides' step: the gain set's rate (as R3's levels: 30 dB a second), at most 0.5 dB an update (2 frames' worth at 60 Hz), so
	// a ring whose own glide moves with one of these stays under section 9's 1 dB an update; a cut, the arm and a flip snap
	const bool snap = cut || placeFlip || echoE < 0 || echoE >= numRoomZones;
	const bool snapSpill = snap || spillFlip;
	const float maxStep = Min( s_smoothGainRateDBs.GetFloat() * Max( dtMs, 0.0f ) * 0.001f, Min( s_smoothGainMaxStepDB.GetFloat(), 0.5f ) );
	const float gStep = ( dtMs > 0.0f ) ? dtMs / 200.0f : 0.0f;
	const int glided = Min( numRoomZones, REVERB_PLACE_ROOMS );
	//puncho - NPB: (DR-808 3) each room's e as RoomPlaceWeight gives it (P 1, the first of the list's entries, else 0) in one pass of
	// the list, and the two targets of a room at e 0 (all but at most 16) made once: the same values, no logarithm for each room
	float weightOf[REVERB_PLACE_ROOMS];
	unsigned char weighted[REVERB_PLACE_ROOMS];
	memset( weighted, 0, sizeof( weighted ) );
	for( int i = 0; i < numPlaceWeights; i++ )
	{
		const int room = placeWeightRooms[i];
		if( room >= 0 && room < glided && room != P && weighted[room] == 0 )
		{
			weighted[room] = 1;
			weightOf[room] = placeWeights[i];
		}
	}
	const float noneE = Reverb_PlaceDb( 0.0f ), noneOff = Reverb_PlaceDb( 1.0f - 0.0f );
	for( int z = 0; z < glided; z++ )
	{
		//puncho - NPE: g_z glides in 200 ms toward 1 for P and the room across the near opening, 0 otherwise,
		// ensuring 0.00 dB continuity across the doorway plane while keeping (1 - e_z) on any second nearby doorway.
		// Snap g_z to 1 when the room's played off-factor is at unity or had e==0 last update so a stepped e_z never dips.
		const float gTarget = ( spillOn && ( z == P || ( spillNearRoom >= 0 && z == spillNearRoom ) ) ) ? 1.0f : 0.0f;
		const bool wasWeighted = ( placePrevWeighted[z >> 5] & ( 1u << ( z & 31 ) ) ) != 0u;
		const bool gSnap = snapSpill || ( gTarget == 1.0f && ( placeGlideOff[z] >= 0.0f || !wasWeighted ) );
		spillG[z] = gSnap ? gTarget : SndRoomLaw_Toward( spillG[z], gTarget, gStep );
		const float e = ( z == P ) ? 1.0f : ( weighted[z] != 0 ) ? weightOf[z] : 0.0f;
		const bool none = ( z != P && weighted[z] == 0 );
		if( !none )
		{
			placePrevWeighted[z >> 5] |= ( 1u << ( z & 31 ) );
		}
		else
		{
			placePrevWeighted[z >> 5] &= ~( 1u << ( z & 31 ) );
		}
		const float targetE = none ? noneE : Reverb_PlaceDb( e );
		const float offLin = spillOn ? ( 1.0f - e * ( 1.0f - spillG[z] ) ) : ( 1.0f - e );
		const float targetOff = ( !spillOn && z == P ) ? REVERB_PLACE_SILENT_DB :
								( !spillOn && none ) ? noneOff : Reverb_PlaceDb( offLin );
		//puncho - NPB r1: (AXNPB-C-4) a rise starts no lower than REVERB_PLACE_RISE_DB under its target
		const float fromE = ( placeGlideE[z] < targetE ) ? Max( placeGlideE[z], targetE - REVERB_PLACE_RISE_DB ) : placeGlideE[z];
		const float fromOff = ( placeGlideOff[z] < targetOff ) ? Max( placeGlideOff[z], targetOff - REVERB_PLACE_RISE_DB ) : placeGlideOff[z];
		placeGlideE[z] = snap ? targetE : SndRoomLaw_Toward( fromE, targetE, maxStep );
		placeGlideOff[z] = snapSpill ? targetOff : SndRoomLaw_Toward( fromOff, targetOff, maxStep );
	}
	if( snap )
	{
		echoE = P;
		echoELeftMs = 0.0f;
		echoGlideDb = 0.0f;
	}
	else if( echoE != P )
	{
		// Hand early reflections over to the entered room P promptly once past the doorway midpoint
		// (instead of starving P of TE7/TE8 echoes for 1.5 s+ while waiting for e_E -> 0 and -40 dB).
		echoELeftMs += Max( dtMs, 0.0f );
		const float wOld = RoomPlaceWeight( echoE );
		const float level = Reverb_EchoLevel( wOld, true, echoELeftMs );
		const float targetEchoDb = Reverb_PlaceDb( level );
		const float riseStep = Min( s_smoothGainRateDBs.GetFloat() * Max( dtMs, 0.0f ) * 0.001f, Min( s_smoothGainMaxStepDB.GetFloat(), REVERB_ECHO_RISE_STEP_DB ) );
		echoGlideDb = SndRoomLaw_Toward( echoGlideDb, targetEchoDb, ( targetEchoDb > echoGlideDb ) ? riseStep : maxStep );
		if( wOld < 0.75f || echoELeftMs >= 250.0f || ( !( level > 0.0f ) && !( echoGlideDb > REVERB_PLACE_FLOOR_DB ) ) || !echoELive )
		{
			echoE = P;
			echoELeftMs = 0.0f;
			// Keep echoGlideDb continuous (clamped above -12 dB); the mixer tap-line 50 ms crossfade smooths the room switch.
			echoGlideDb = Max( echoGlideDb, -12.0f );
		}
	}
	else
	{
		echoELeftMs = 0.0f;
		//puncho - NPB r1: the rise at the gain set's step (0.75 dB an update), a fall at the place glides' 0.5
		const float riseStep = Min( s_smoothGainRateDBs.GetFloat() * Max( dtMs, 0.0f ) * 0.001f, Min( s_smoothGainMaxStepDB.GetFloat(), REVERB_ECHO_RISE_STEP_DB ) );
		echoGlideDb = SndRoomLaw_Toward( echoGlideDb, 0.0f, ( echoGlideDb < 0.0f ) ? riseStep : maxStep );
	}
	if( s_acousticRoomDebug.GetInteger() != 0 && echoE != echoPrintE )
	{
		echoPrintE = echoE;
		common->Printf( "echo room: E %d, P %d at %.1f %.1f %.1f\n", echoE, P, L.x, L.y, L.z );
	}
}

float idSoundReverb::RoomPlaceWeight( const int room ) const
{
	if( room < 0 )
	{
		return 0.0f;
	}
	if( room == physicalZone )
	{
		return 1.0f;
	}
	for( int i = 0; i < numPlaceWeights; i++ )
	{
		if( placeWeightRooms[i] == room )
		{
			return placeWeights[i];
		}
	}
	return 0.0f;
}

void idSoundReverb::ResetPlaceGlides()
{
	for( int z = 0; z < REVERB_PLACE_ROOMS; z++ )
	{
		placeGlideE[z] = REVERB_PLACE_SILENT_DB;
		placeGlideOff[z] = 0.0f;
		spillG[z] = 0.0f;
	}
	memset( placePrevWeighted, 0, sizeof( placePrevWeighted ) );
	echoGlideDb = 0.0f;
}

void idSoundReverb::ClearSpillTarget()
{
	spillRoom = spillEdge = spillNearRoom = spillHoldRoom = -1;
	spillHoldBand = false;
	spillPoint[0] = spillPoint[1] = spillPoint[2] = 0.0f;
	spillAreaM2 = spillRadius = spillListenerM = spillDoorLossDb = spillDoorOcclusion = spillShareOwn = spillRouteEnergy = 0.0f;
}

void idSoundReverb::ClearSpillState()
{
	spillOn = false;
	spillLatched = false;
	spillFlipThisUpdate = false;
	spillSnapPending = false;
	ClearSpillTarget();
	memset( spillG, 0, sizeof( spillG ) );
}

void idSoundReverb::NoteLiveRooms( const int* zones, const int count )
{
	numLiveRooms = 0;
	if( zones == NULL || count <= 0 )
	{
		return;
	}
	const int take = Min( count, SND_MIX_MAX_ROOMS );
	for( int i = 0; i < take; i++ )
	{
		liveRooms[numLiveRooms++] = zones[i];
	}
}

void idSoundReverb::UpdatePlaceSpill( const idVec3& L, const float width, const float hold )
{
	spillRoom = spillEdge = spillNearRoom = -1;
	spillPoint[0] = spillPoint[1] = spillPoint[2] = 0.0f;
	spillAreaM2 = spillRadius = spillListenerM = spillDoorLossDb = spillDoorOcclusion = spillShareOwn = spillRouteEnergy = 0.0f;
	const int P = ( physicalZone >= 0 && physicalZone < numRoomZones ) ? physicalZone : -1;
	if( !spillOn || P < 0 || world == NULL || world->occlusion == NULL )
	{
		spillHoldRoom = -1;
		spillHoldBand = false;
		return;
	}
	idSoundOcclusion* const occ = world->occlusion;
	int nearOpenRoom = -1, nearOpenEdge = -1, nearShutRoom = -1, nearShutEdge = -1;
	occ->RoomSpillOpening( P, L.ToFloatPtr(), width, hold, placeCrossEdge, spillHoldRoom, spillHoldBand,
						   nearOpenRoom, nearOpenEdge, nearShutRoom, nearShutEdge );
	int chosenRoom = -1;
	int chosenEdge = -1;
	bool chosenNearOpen = false;
	if( nearOpenRoom >= 0 && nearOpenEdge >= 0 )
	{
		chosenNearOpen = true;
		chosenRoom = nearOpenRoom;
		chosenEdge = nearOpenEdge;
		spillHoldRoom = nearOpenRoom;
		spillHoldBand = true;
	}
	else
	{
		int bestRoom = -1, bestEdge = -1;
		float bestDb = -999.0f;
		int holdEdge = -1;
		float holdDb = -999.0f;
		for( int i = 0; i < numLiveRooms; i++ )
		{
			const int r = liveRooms[i];
			if( r < 0 || r >= numRoomZones || r == P || roomTracks == NULL || !roomTracks[r].levelDb.valid ||
					roomTracks[r].levelDb.value <= SND_ROOM_SILENT_DB )
			{
				continue;
			}
			float early = 0.0f, late = 0.0f;
			if( !RoomLevels( r, early, late ) || !( early + late > 1.0e-12f ) )
			{
				continue;
			}
			float tmpArea = 0.0f, tmpPt[3] = {}, tmpRad = 0.0f, tmpDist = 0.0f, tmpDoor[3] = {};
			const int e = occ->RoomDirectEdge( P, r, L.ToFloatPtr(), placeCrossEdge, -1, tmpArea, tmpPt, tmpRad, tmpDist, tmpDoor );
			if( e < 0 )
			{
				continue;
			}
			const float shareDb = ( roomCoupleLaw != 0 && roomAbsorb != NULL && P < numRoomZones )
								  ? 20.0f * log10f( Max( SndRoomCouple_Own( tmpArea, roomAbsorb[P] ), SND_ROOMCOUPLE_FLOOR ) )
								  : 0.0f;
			const float heardDb = roomTracks[r].levelDb.value + 10.0f * log10f( early + late ) + shareDb - tmpDoor[0];
			if( r == spillHoldRoom )
			{
				holdDb = heardDb;
				holdEdge = e;
			}
			if( bestRoom < 0 || heardDb > bestDb || ( heardDb == bestDb && r < bestRoom ) )
			{
				bestDb = heardDb;
				bestRoom = r;
				bestEdge = e;
			}
		}
		if( holdEdge >= 0 && ( bestRoom < 0 || bestRoom == spillHoldRoom || bestDb <= holdDb + 3.0f ) )
		{
			chosenRoom = spillHoldRoom;
			chosenEdge = holdEdge;
			spillHoldBand = false;
		}
		else if( bestRoom >= 0 )
		{
			chosenRoom = bestRoom;
			chosenEdge = bestEdge;
			spillHoldRoom = bestRoom;
			spillHoldBand = false;
		}
		else if( nearShutRoom >= 0 && nearShutEdge >= 0 )
		{
			chosenRoom = nearShutRoom;
			chosenEdge = nearShutEdge;
			spillHoldRoom = nearShutRoom;
			spillHoldBand = true;
		}
		else
		{
			spillHoldRoom = -1;
			spillHoldBand = false;
		}
	}
	if( chosenRoom < 0 )
	{
		return;
	}
	float doorLoss3[3] = {};
	const int edge = occ->RoomDirectEdge( P, chosenRoom, L.ToFloatPtr(), placeCrossEdge, chosenEdge,
										  spillAreaM2, spillPoint, spillRadius, spillListenerM, doorLoss3 );
	if( edge < 0 )
	{
		return;
	}
	if( chosenNearOpen )
	{
		spillNearRoom = chosenRoom;
	}
	spillRoom = chosenRoom;
	spillEdge = edge;
	spillDoorLossDb = doorLoss3[0];
	float dummyLevel = 0.0f;
	float doorOcc = 0.0f;
	if( doorLoss3[1] > doorLoss3[0] )
	{
		// Read live cvars (BeginFrame hasn't run on arm Frame 1 yet, where occ->GetMinCutoff() would be 0).
		extern idCVar s_occlusionMuffle;
		extern idCVar s_occlusionMinCutoff;
		const float mRead = s_occlusionMuffle.GetFloat();
		const float cRead = s_occlusionMinCutoff.GetFloat();
		const float muffle = ( SndWall_Finite( mRead ) && mRead >= 0.0f ) ? idMath::ClampFloat( 0.0f, 2.0f, mRead ) : 2.0f;
		const float minCut = ( SndWall_Finite( cRead ) && cRead >= 20.0f ) ? idMath::ClampFloat( 20.0f, 6124.0f, cRead ) : 250.0f;
		SndWall_Fit( doorLoss3, muffle, minCut, dummyLevel, doorOcc );
	}
	spillDoorOcclusion = doorOcc;
	spillShareOwn = ( roomAbsorb != NULL && P < numRoomZones ) ? SndRoomCouple_Own( spillAreaM2, roomAbsorb[P] ) : 0.0f;
	// Only trust roomTracks[spillRoom] when resolved/fed on the immediately preceding serial so a stale open-door level
	// cannot override directE by +25 dB after a door shuts and defeats the audibility floor.
	const bool trackFresh = ( roomTracks != NULL && spillRoom < numRoomZones && !roomSnapAll &&
							  ( roomTracks[spillRoom].lastResolvedSerial + 1u == roomSerial ||
								roomTracks[spillRoom].fedSerial + 1u == roomSerial ) );
	const float trackE = trackFresh ? ZoneRouteEnergy( spillRoom ) : 0.0f;
	const float shadowE = occ->ZoneShadowEnergy( spillRoom, P, trackE );
	const float apRead = s_acousticRoomAperture.GetFloat();
	const float ap = ( SndRoomSend_Finite( apRead ) && apRead >= 0.0f ) ? apRead : 1.0f;
	const float directDenom = spillAreaM2 + 6.2831853f * spillListenerM * spillListenerM;
	const float directE = ap * ( ( spillAreaM2 >= 0.01f && directDenom > 0.0f ) ? ( spillAreaM2 / directDenom ) : 0.0f ) *
						  ( spillDoorLossDb > 0.0f ? powf( 10.0f, -0.1f * spillDoorLossDb ) : 1.0f );
	const float baseE = ( shadowE > 0.0f ) ? shadowE : directE;
	const float eS = RoomPlaceWeight( spillRoom );
	const float ampS = sqrtf( idMath::ClampFloat( 0.0f, 1.0f, baseE ) );
	const float blendedS = ampS + ( 1.0f - ampS ) * eS;
	spillRouteEnergy = blendedS * blendedS;
}

float idSoundReverb::RoomPlaceGlided( const int room ) const
{
	if( room < 0 || room >= numRoomZones )
	{
		return 0.0f;
	}
	// before the first step since a flip or a load (echoE -1), and past the glides' rooms: unglided
	return ( echoE >= 0 && room < REVERB_PLACE_ROOMS ) ? Reverb_PlaceGain( placeGlideE[room] ) : RoomPlaceWeight( room );
}

float idSoundReverb::RoomPlaceGlidedOff( const int room ) const
{
	if( room < 0 || room >= numRoomZones )
	{
		return 1.0f;
	}
	if( echoE >= 0 && room < REVERB_PLACE_ROOMS )
	{
		return Reverb_PlaceGain( placeGlideOff[room] );
	}
	const float e = RoomPlaceWeight( room );
	const float g = ( spillOn && ( room == physicalZone || ( spillNearRoom >= 0 && room == spillNearRoom ) ) ) ? 1.0f : 0.0f;
	return 1.0f - e * ( 1.0f - g );
}

int idSoundReverb::EchoRoom() const
{
	return ( placeOn && echoE >= 0 ) ? echoE : physicalZone;
}

float idSoundReverb::EchoFactor() const
{
	return ( placeOn && echoE >= 0 ) ? Reverb_PlaceGain( echoGlideDb ) : 1.0f;
}

int idSoundReverb::PlaceHoldRoom() const
{
	//puncho - NPB r1: (AXNPB-C-4) B6's own words: E while e_E is above 0. Its fade after that (up to 1.5 s) pinned a slot past them
	return ( placeOn && echoE >= 0 && echoE != physicalZone && RoomPlaceWeight( echoE ) > 0.0f ) ? echoE : -1;
}
//puncho end

//puncho start - TE3 (TE-DESIGN D5, D6): the listener's room's traced echoes. snd_mixer.h's rules read the bake's units
//puncho - TE7a3 (D7): a set's taps are a version 2 run's (window A's then B's), the line's reach version 2's
static_assert( SND_MIX_EARLY_TAPS == SND_ECHO_V2_MAX_TAPS && SND_MIX_EARLY_MAX_DELAY == ( float )SND_ECHO_MAX_DELAY &&
			   SND_MIX_LINE_MAX_DELAY == ( float )SND_ECHO_V2_MAX_DELAY && SND_MIX_EARLY_BINS == SND_ECHO_V2_BINS &&
			   SND_MIX_EARLY_SPEED == ( double )SND_ECHO_SPEED && ( float )SND_MIX_EARLY_METRES == SND_ECHO_METRES &&
			   SND_MIX_EARLY_RATE == ( double )SND_ECHO_RATE && SND_ECHO_KINDS == 5, "TE3: the mixer's echo units are the bake's" );

bool idSoundReverb::EarlyEchoesOn()
{
	return s_acousticEarlyEchoes.GetBool();
}

bool idSoundReverb::ListenerEchoes( const int room, sndMixEarly_t& out ) const
{
	if( !EarlyEchoesOn() || room < 0 || room != echoRoom || echoSet.numTaps == 0 )
	{
		return false;
	}
	out = echoSet;
	return true;
}

//puncho start - TE4 (TE-DESIGN D7)
float idSoundReverb::ListenerEchoWeight( const int room, const float distanceM ) const
{
	if( !EarlyEchoesOn() || room < 0 || room != echoRoom || echoSet.numTaps == 0 || !( echoPathM > 0.0f ) )
	{
		return 0.0f;
	}
	if( !( distanceM >= 0.0f ) )
	{
		return 0.0f;	// not a number: no echo
	}
	const float w = echoPathM / idMath::Sqrt( distanceM * distanceM + echoPathM * echoPathM );
	const float held = ( w > 0.0f && w <= 1.0f ) ? w : ( w > 1.0f ? 1.0f : 0.0f );
	return placeOn ? held * EchoFactor() : held;	//puncho - NPB: (B5) w x e_E x rise
}

//puncho - TE3r1: AXTE3M-2, AXTE3P-1: no set: the mixer's line crosses out and every weight is 0 (the serial runs on)
void idSoundReverb::ForgetEchoes()
{
	echoSet.numTaps = 0;
	echoRoom = -1;
	echoProbe = -1;
	echoPathM = 0.0f;
	//puncho - TE5: the next set's taps all take new keys, and its order-1 taps are traced afresh
	//puncho - TE5r2: AXTE5P-2: the verdicts are the memo's: count 0 forgets them with the keys
	echoKeys.count = 0;
	echoSeenPending = false;
	echoSeenNext = 0;	//puncho - TE5r1: AXTE5M-1: the turns start afresh
	echoLegCount = echoLegNext = echoLegPlayNext = 0;	//puncho - TE7d r2: AXTE7D-M-2: the leg tracer and play's turn too
	echoBorrowed = -1;		//puncho - TE7f: nothing borrowed
}
//puncho end

// the line's bands as it plays them (SndMixEarly_Bands on SndIR_Butterworth4's sections, as the mixer's Init makes them),
// made once, on the main thread, at the first set
//puncho - TE3r1: AXTE3C-3, AXTE3P-3: made at the first load of a map with echo probes (OnMapAcousticsLoaded); the call in
// UpdateListenerEchoes stays as a fallback that never runs (a set needs echo probes, whose load made the table)
static sndMixEarlyBands_t	reverbEchoBands;
static bool					reverbEchoBandsMade = false;
static void Reverb_MakeEchoBands()
{
	if( reverbEchoBandsMade )
	{
		return;
	}
	float b[SND_MIX_EARLY_SECTIONS][3], a[SND_MIX_EARLY_SECTIONS][2];
	SndIR_Butterworth4( false, 800.0, b, a );
	SndIR_Butterworth4( true, 800.0, b + 2, a + 2 );
	SndIR_Butterworth4( false, 8000.0, b + 4, a + 4 );
	SndIR_Butterworth4( true, 8000.0, b + 6, a + 6 );
	SndMixEarly_Bands( b, a, reverbEchoBands );
	reverbEchoBandsMade = true;
}

//puncho - TE3r1: AXTE3C-2, AXTE3P-1: L farther than this from the point the set in play was made at (a teleport or camera cut
// under s_smoothCutDistance, a hitch while running) is a new set, crossed over, not a glide of every delay in one block:
// a path change past about 160 samples. A walk moves well under it an update (10 units at 30 fps and 320 units a second)
#define REVERB_ECHO_JUMP		24.0f
//puncho - TE5 (trap 4): the order-1 taps traced in one update at most (one set's: a box has 6, a few us each); the rest wait
// for the next update, a still listener's too (echoSeenPending)
//puncho - TE5r1: AXTE5C-1: now rays, the same budget: one tap's ring (SND_MIX_EARLY_SEEN_RING, 9) an update
#define REVERB_ECHO_SEEN_TRACES	12

/*
========================
idSoundReverb::UpdateListenerEchoes

At the end of Update with P final. With the switch on, P's probe is the first of P's 4 nearest the listener sees
(Reverb_FirstClearProbe, PB5's rule, with a segment memo as PB5's; PB5's own answer when it traced this point); none
seen, or a bake without echoes: no set. The set is SndMixEarly_Fill's: each of the probe's taps mirrored at L through its
plane chain, re-timed, panned in his frame (world->listener.axis), scaled to P's stored early energy, and the cut g. The
same room, probe, point and facing (bit for bit) make nothing. A new room or probe raises echoSerial, so the mixer
crosses the old set over to the new. s_acousticRoomDebug 1 prints a line when the room or the probe changes, or the
nearest delay moves 1 ms or g 0.01 from the line last printed
TE3r1: AXTE3P-1, AXTE3C-2: a cut (the update's: a teleport, a respawn, the load) or L more than REVERB_ECHO_JUMP units
from the last set's point raises echoSerial too; the director's: the share is held to s_acousticEarlyEchoesShare, whose
change remakes the set. TE4 (D7): D, the set's mean tap path, kept with it for the emitters' weights (ListenerEchoWeight)
TE5 (trap 3): a new probe no longer raises echoSerial: each tap takes its key from the last set by its plane chain
(SndMixEarly_Keys), so the mixer keeps the line tap of every chain both probes have and crosses over only the others; a
new room, a cut or a jump still crosses the whole set (every key new). TE3's C-2: the record carries the updates' smoothed
interval (dtMs, echoGlideMs), over which the mixer glides each tap. Trap 4: each order-1 tap's reflection point at L (the
foot of L on its plane) is traced from L (one Translation, as Reverb_FirstClearProbe's) when L has moved since its verdict
or the tap is new, at most REVERB_ECHO_SEEN_TRACES an update; one he cannot see there, or off its wall, is silent under
s_acousticEarlyEchoesSeen 1 (its energy to the noise through the fill's share), kept under 0. With s_acousticRoomDebug 1
the line also counts them, and prints again when the count changes. TE4r1 (AXTE4P-2): the share's hold read through a
finite check (the cvar's bounds pass a NaN, which remade the set every update and held the share to 0.2): NaN is 0.5
TE5r1 (AXTE5C-1): a tap is proved as the bake proved it at its probe: the 9 points of its ring around the foot, each a ray
from L reaching 24 units past the plane, a first hit on a surface parallel to it (24 behind to 32 in front) clear; fewer
than 5 clear is unseen (SndMixEarly_SeenRay, _SeenPoint, _SeenAdd, _SeenDecide), all 9 cast (the offset is their
median). One tap an update (its 9 rays, within REVERB_ECHO_SEEN_TRACES): taps never
proved first, then by turns; a set's order 1 is proved over as many updates as it has such taps (6 at most on te_box and
tester2: 100 ms at 60 updates a second), each tap keeping its last verdict and offset meanwhile, a new one playing off its
own plane. Under s_acousticEarlyEchoesSeen 1 a seen tap whose clear points meet a recessed or covering surface plays off
it: its plane moved by their median offset (SndMixEarly_SeenShift), its path longer by twice a recess. The line counts
those too ("moved")
TE5r2 (AXTE5P-2): the keys and the verdicts are kept by chain in one memo of SND_MIX_EARLY_KEYS entries (the line's
size), so a bounce between two probes keeps both probes' keys and verdicts (SndMixEarly_Keys). AXTE5P-1: a standing
wakeup (only the seen test had work) fills the set again only where the proved tap's unseen flag or offset as played
changed (SndMixEarly_SeenPlayed); otherwise the set in play stands. DR-712: a parallel surface is within 0.95
TE7a2b (TE7-DESIGN D8, trap 4): the fill holds and cuts each 10 ms bin 0..7 against P's M_k (roomEarlyBins, decoded at the
load), so the set carries h_k and the refill; with none of P's nearest probes seen, the nearest that carries echoes plays
TE7b (TE7-DESIGN D9): under s_acousticEarlyEchoesRest 1 (a change remakes the set) each bin's target is the probe's traced
curve (version 2's T), scaled to the room's span; the h hold's bites are counted and printed
========================
*/
//puncho start - TE7a3 r1: AXTE7A3-O-1 (a): the legs of one tap's path at his point. The image of L through the chain (its
// bounces in order, as SndMixEarly_Image takes them); from L toward the last image the path meets the last bounce's plane, from
// there toward the image before it the bounce before, and so on: its points P_n .. P_1. The legs L-P_n, P_n-P_n-1, .. P_1-L, each
// pulled in 1 unit at both ends, traced as the seen test traces (one Translation each); blocked: any leg hit, or a point not
// between its ends (no such path at his point). Returns the legs it took (0: none to trace)
#define REVERB_ECHO_LEG_TRACES	32
//puncho - TE7d (DR-728): the geometry is SndMixEarly_Legs' (snd_mixer.h), shared with play's leg test and echo_bins' proof
//puncho - TE7f: the legs and the on-wall rays by SndStatics_Translation (the statics with model 0)
static int Reverb_EchoLegs( const sndMixEchoIn_t& tap, const float Lf[3], bool* blocked, const idSoundAcoustics* acoustics )
{
	const double L[3] = { Lf[0], Lf[1], Lf[2] };
	double legs[SND_MIX_EARLY_MAX_LEGS][2][3];
	sndMixEarlyFoot_t feet[SND_MIX_EARLY_MAX_LEGS];
	int numFeet = 0;
	const int count = SndMixEarly_Legs( tap.plane, tap.chain[3] & 255, tap.order, tap.series, L, legs, feet, &numFeet );
	*blocked = count < 0;		//puncho - TE7d r2: AXTE7D-M-1: -1 no path; 0 nothing to trace
	int traces = 0;
	for( int i = 0; i < count && !*blocked; i++ )
	{
		trace_t trace;
		SndStatics_Translation( trace, idVec3( ( float )legs[i][0][0], ( float )legs[i][0][1], ( float )legs[i][0][2] ),
								idVec3( ( float )legs[i][1][0], ( float )legs[i][1][1], ( float )legs[i][1][2] ), acoustics );
		*blocked = trace.fraction < 1.0f;
		traces++;
	}
	//puncho start - TE7a4/TE7d r1: AXTE7D-O-1 (DR-730): each foot's on-wall ray, once the legs are clear: from 2 units out of the
	// bounce point to 2 behind it, a hit on a surface parallel to the bounce's plane (or either plane of an edge) within the ray;
	// none is a bounce past its wall's end (a doorway, a low wall's top, a pillar's side): the tap is dropped as a blocked one
	for( int f = 0; f < numFeet && !*blocked; f++ )
	{
		idVec3 from, to;
		for( int k = 0; k < 3; k++ )
		{
			from[k] = ( float )( feet[f].point[k] + 2.0 * feet[f].out[k] );
			to[k] = ( float )( feet[f].point[k] - 2.0 * feet[f].out[k] );
		}
		trace_t trace;
		SndStatics_Translation( trace, from, to, acoustics );
		traces++;
		double along = 0.0;
		for( int w = 0; w < 2 && trace.fraction < 1.0f; w++ )
		{
			const double d = fabs( trace.c.normal[0] * feet[f].normal[w][0] + trace.c.normal[1] * feet[f].normal[w][1] + trace.c.normal[2] * feet[f].normal[w][2] );
			along = d > along ? d : along;
		}
		*blocked = !( along > 0.95 );
	}
	//puncho end
	return traces;	//puncho - TE7a4/TE7d r1: the traces taken (legs and on-wall rays), the slice's count; TE7d r2: 0 possible
}

void idSoundReverb::UpdateEchoLegs()
{
	int legs = 0;
	while( echoLegNext < echoLegCount && legs < REVERB_ECHO_LEG_TRACES )
	{
		const sndMixEchoIn_t& tap = echoLegIn[echoLegNext];
		const int kind = tap.chain[3] & 255;
		const int window = echoLegNext < echoLegWindowA ? 0 : 1;
		echoLegNext++;
		if( kind == SND_ECHO_MIRROR || tap.unseen )
		{
			continue;		// order 1 has the seen test; a dropped tap plays nothing
		}
		bool blocked = false;
		const int took = Reverb_EchoLegs( tap, echoLegL, &blocked, acoustics );
		legs += took > 0 ? took : 1;
		const int slot = kind == SND_ECHO_EDGE ? 0 : kind == SND_ECHO_CORNER ? 1 : kind == SND_ECHO_PAIR ? 2 : 3;
		echoLegTraced[window][slot]++;		//puncho - TE7d r2: AXTE7D-M-1: every tap proved counts, traced or not
		echoLegBlocked[window][slot] += blocked ? 1 : 0;
	}
	if( echoLegNext >= echoLegCount )
	{
		//puncho - TE7f: the ring gate's count is out of the line (TE7F-DESIGN 4)
		common->Printf( "early echoes: P %d, legs traced at ( %.0f %.0f %.0f ), blocked of traced: window A edge %d/%d corner %d/%d pair %d/%d "
						"series %d/%d, window B edge %d/%d corner %d/%d series %d/%d; dropped by their legs A %d B %d\n", echoLegRoom,
						echoLegL[0], echoLegL[1], echoLegL[2], echoLegBlocked[0][0], echoLegTraced[0][0], echoLegBlocked[0][1], echoLegTraced[0][1],
						echoLegBlocked[0][2], echoLegTraced[0][2], echoLegBlocked[0][3], echoLegTraced[0][3], echoLegBlocked[1][0], echoLegTraced[1][0],
						echoLegBlocked[1][1], echoLegTraced[1][1], echoLegBlocked[1][3], echoLegTraced[1][3],
						echoLegPrintDropped[0], echoLegPrintDropped[1] );	//puncho - TE7f r0: the copy's set's, not a later set's
		echoLegCount = 0;
		echoLegNext = 0;
	}
}
//puncho end

//puncho start - TE7f: one tap of the section as the rule reads it (its chain's planes looked up; the load proved every id in
// range), for the probe's own run and a borrowed floor tap alike (the loop UpdateListenerEchoes had, unchanged)
static void Reverb_EchoIn( const sndBakeEchoTap_t& tap, const sndBakeEchoPlane_t* planes, sndMixEchoIn_t& to )
{
	memset( &to, 0, sizeof( to ) );
	for( int k = 0; k < SndEchoKindPlanes( tap.kind ); k++ )
	{
		const sndBakeEchoPlane_t& plane = planes[tap.planes[k]];
		to.plane[k][0] = plane.normal[0];
		to.plane[k][1] = plane.normal[1];
		to.plane[k][2] = plane.normal[2];
		to.plane[k][3] = plane.dist;
	}
	to.length = tap.length;
	to.energy[0] = tap.energy[0];
	to.energy[1] = tap.energy[1];
	to.energy[2] = tap.energy[2];
	to.order = tap.order;
	to.series = ( tap.kind == SND_ECHO_SERIES ) ? 1 : 0;
	//puncho - TE5 (trap 3): the chain's identity, map-wide (the section's plane ids)
	to.chain[0] = tap.planes[0];
	to.chain[1] = tap.planes[1];
	to.chain[2] = tap.planes[2];
	to.chain[3] = ( int )tap.kind | ( ( int )tap.order << 8 );
}

//puncho - TE7f (TE7F-DESIGN 2 and 3, rule 2): the borrowed floor. Where every order-1 tap of the set has been proved (its chain's
// memo entry holds a verdict, at whatever point) and none of its floor taps (SndMixEarly_SeenFloor at his point) is seen, the
// first of P's SND_ROOM_TAKE_PROBES nearest probes (the pick's list, no map scan), other than his own, that carries a floor
// mirror at his point on a plane none of the set's order-1 taps stands on lends its first such tap (window A, the nearest at
// that probe): the section's tap index, its probe in *from; -1 none (he has a floor, or one is not yet proved, or none of the
// four has one). The tap joins the set at the end of window A, keyed by its own chain, and is proved by the floor ring at his
// point as any other (until then, and where it is not seen, silent)
//puncho - TE7f r2 (AXTE7F-P-4): P's nearest probes come from the reverb's memo (echoBorrow*: room, point, list), filled here
// when the room or the point (bit for bit) is not the one it holds, so a moving update with no seen floor scans the map's
// probes once a point, not once a call (the check after the proofs asks again at the same point)
compile_time_assert( SND_ROOM_TAKE_PROBES == 4 );	// idSoundReverb::echoBorrowNearest
static int Reverb_BorrowFloor( const idSoundAcoustics* acoustics, const sndMixEarlyKeys_t& memo, const sndMixEchoIn_t* in, const int count,
							   const int room, const int probe, const idVec3& L, int* from, float memoL[3], int& memoRoom, int& memoFound,
							   int memoNearest[SND_ROOM_TAKE_PROBES] )
{
	*from = -1;
	const double at[3] = { L.x, L.y, L.z };
	for( int t = 0; t < count; t++ )
	{
		if( ( in[t].chain[3] & 255 ) != SND_ECHO_MIRROR )
		{
			continue;
		}
		int e = -1;
		for( int u = 0; u < memo.count && u < SND_MIX_EARLY_KEYS && e < 0; u++ )
		{
			e = ( memo.chain[u][0] == in[t].chain[0] && memo.chain[u][1] == in[t].chain[1] && memo.chain[u][2] == in[t].chain[2] &&
				  memo.chain[u][3] == in[t].chain[3] ) ? u : -1;
		}
		if( e < 0 || memo.seenVerdict[e] == 0 )
		{
			return -1;		// not yet proved: his own set first
		}
		if( memo.seenVerdict[e] == SND_MIX_EARLY_SEEN && SndMixEarly_SeenFloor( in[t].plane[0], at ) )
		{
			return -1;		// he has a floor
		}
	}
	if( memoRoom != room || memcmp( memoL, L.ToFloatPtr(), sizeof( float ) * 3 ) != 0 )	//puncho - TE7f r2 (AXTE7F-P-4)
	{
		memoFound = acoustics->RoomNearestProbes( room, L, memoNearest );
		memoRoom = room;
		memcpy( memoL, L.ToFloatPtr(), sizeof( float ) * 3 );
	}
	const int* nearest = memoNearest;
	const int found = memoFound;
	const sndBakeEchoTap_t* taps = acoustics->GetEchoTaps();
	const sndBakeEchoPlane_t* planes = acoustics->GetEchoPlanes();
	for( int i = 0; i < found; i++ )
	{
		sndEchoProbeView_t other;
		if( nearest[i] == probe || !acoustics->GetEchoProbe( nearest[i], other ) )
		{
			continue;
		}
		for( int k = 0; k < other.numTaps; k++ )
		{
			const sndBakeEchoTap_t& tap = taps[other.firstTap + k];
			if( tap.kind != SND_ECHO_MIRROR )
			{
				continue;
			}
			const sndBakeEchoPlane_t& plane = planes[tap.planes[0]];
			const double floorPlane[4] = { plane.normal[0], plane.normal[1], plane.normal[2], plane.dist };
			bool own = !SndMixEarly_SeenFloor( floorPlane, at );
			for( int t = 0; t < count && !own; t++ )
			{
				own = ( in[t].chain[3] & 255 ) == SND_ECHO_MIRROR && in[t].chain[0] == tap.planes[0];
			}
			if( !own )
			{
				*from = nearest[i];
				return other.firstTap + k;
			}
		}
	}
	return -1;
}
//puncho end

void idSoundReverb::UpdateListenerEchoes( const idVec3& L, const bool cut )
{
	//puncho - NPB: (B5) the set is the echo room E's under s_acousticPlace (the room he left, for a while), P's otherwise
	const int setRoom = EchoRoom();
	const int P = ( setRoom >= 0 && setRoom < numRoomZones ) ? setRoom : -1;
	if( !EarlyEchoesOn() || P < 0 || acoustics == NULL || acoustics->NumEchoProbes() <= 0 || acoustics->NumEchoProbes() != acoustics->NumProbes() )
	{
		ForgetEchoes();
		return;
	}
	//puncho - TE5 (TE3's C-2): the updates' interval (R-SB4-7's dtMs), smoothed
	if( dtMs > 0.0f )
	{
		echoGlideMs = ( echoGlideMs > 0.0f ) ? echoGlideMs + 0.125f * ( dtMs - echoGlideMs ) : dtMs;
	}
	const bool canTrace = collisionModelManager != NULL && collisionModelManager->GetNumModels() > 0 && SndFloatsFinite( L.ToFloatPtr(), ( int )sizeof( L ) );
	int probe = -1;
	if( canTrace )
	{
		if( placeSegmentRoom == P && memcmp( placeSegmentL, L.ToFloatPtr(), sizeof( placeSegmentL ) ) == 0 )
		{
			probe = placeSegmentProbe;
		}
		else if( echoSegmentRoom == P && memcmp( echoSegmentL, L.ToFloatPtr(), sizeof( echoSegmentL ) ) == 0 )
		{
			probe = echoSegmentProbe;
		}
		else
		{
			probe = Reverb_FirstClearProbe( acoustics, P, L );
			echoSegmentRoom = P;
			memcpy( echoSegmentL, L.ToFloatPtr(), sizeof( echoSegmentL ) );
			echoSegmentProbe = probe;
		}
	}
	//puncho start - TE7a2b (TE7-DESIGN trap 4, TE6b finding 1): none of P's nearest probes seen: P's nearest probe that carries
	// echoes plays instead. echo_bins measured the set going to none for one update and back inside one room, against it staying:
	// a click's bin 0 1.7 dB down at 60 updates a second, 2.4 dB at 30 (the cut back on its voices at once, the taps crossing back
	// in over 5 blocks), over the ruling's 1 dB; across a room change 0.000 dB (the line crosses out of the old slot first)
	//puncho - TE7b r1: AXTE7A2B-O-3: not one update. TE6b's "one update" was the echo line printing only when the set changed:
	// at the five testar2 places (four doorways, rooms 0 -> 3, 4 -> 5 twice, 4 -> 6, and the window slot's wall top) he has no
	// clear probe for 24 to 60 units of walking, 9 to 22 updates, and for all that time (0.3 to 0.6 s) this plays P's nearest
	// probe with echoes, one he cannot see: its order-1 taps still take the seen test at L, its higher orders none (trap 6). The
	// choice is deterministic (straight distance, ties to the lower index, P's SND_ROOM_TAKE_PROBES nearest). The director A/Bs
	// those places against build 162 (no echoes there) on TE7a3's rig and rules: keep it, cap it, or keep P's last seen probe
	bool nearestOnly = false;
	if( canTrace && probe < 0 )
	{
		//puncho - TE7b r1: AXTE7A2B-P-3: the same room from the same point (bit for bit) has the same answer, so standing or
		// turning in a pocket no probe sees no longer scans the map's probes for P's nearest each update (1.9 us on te_big)
		if( echoFallbackRoom == P && memcmp( echoFallbackL, L.ToFloatPtr(), sizeof( echoFallbackL ) ) == 0 )
		{
			probe = echoFallbackProbe;
		}
		else
		{
			int nearest[SND_ROOM_TAKE_PROBES];
			const int found = acoustics->RoomNearestProbes( P, L, nearest );
			for( int i = 0; i < found && probe < 0; i++ )
			{
				sndEchoProbeView_t carried;
				acoustics->GetEchoProbe( nearest[i], carried );
				probe = ( carried.numTaps > 0 ) ? nearest[i] : -1;
			}
			echoFallbackRoom = P;
			memcpy( echoFallbackL, L.ToFloatPtr(), sizeof( echoFallbackL ) );
			echoFallbackProbe = probe;
		}
		nearestOnly = probe >= 0;
	}
	//puncho end
	const idMat3& axis = world->listener.axis;
	//puncho - TE3r1 (the director's); TE4r1: AXTE4P-2: through a finite check
	const float raw = s_acousticEarlyEchoesShare.GetFloat();
	const float hold = SndFloatsFinite( &raw, ( int )sizeof( raw ) ) ? raw : 0.5f;
	const bool seenMode = s_acousticEarlyEchoesSeen.GetBool();	//puncho - TE5 (trap 4)
	const bool restMode = s_acousticEarlyEchoesRest.GetBool();	//puncho - TE7b (D9)
	const bool smoothMode = s_acousticEarlyEchoesSmooth.GetBool();	//puncho - TE7b r1: AXTE7A2B-O-1
	const bool floorMode = s_acousticEarlyEchoesFloor.GetBool();	//puncho - TE7f (TE7F-DESIGN 2 and 3)
	//puncho - TE5r2: AXTE5P-1: standing: the set in play was made for this room, probe, point, facing, hold and seen mode,
	// so only the seen test can have work left (echoSeenPending); with none there is nothing to do
	const bool standing = !cut && P == echoRoom && probe == echoProbe && memcmp( echoL, L.ToFloatPtr(), sizeof( echoL ) ) == 0 &&
						  memcmp( echoAxis, axis.ToFloatPtr(), sizeof( echoAxis ) ) == 0 && hold == echoHold && seenMode == echoSeenMode &&
						  restMode == echoRest && smoothMode == echoSmooth && floorMode == echoFloor;	//puncho - TE7b: a change of the switch remakes the set (r1: either; TE7f: the floor's too)
	//puncho - TE7a3 r1: AXTE7A3-O-1 (a): the leg tracer's slice (debug only), standing too
	//puncho - TE7d r2: AXTE7D-M-2: with the debug off no copy is kept (none is traced later from an old set)
	if( s_acousticRoomDebug.GetInteger() == 0 )
	{
		echoLegCount = echoLegNext = 0;
	}
	//puncho - TE7d r3: AXTE7D-M-R1-2 (Neon): not on an update that cuts, jumps, changes room or finds no probe (its slice would
	// trace the last set's taps at a point they no longer belong to)
	//puncho - TE7e: AXTE7D-R3-1 (Opus): on an update that finds a probe. The slice traces the copy at the copy's own point
	// (echoLegL) and prints that point and room, so a cut, a jump or a new room misplaces nothing; the rig walks by setviewpos,
	// a teleport (a cut) every step, so that gate left the copy one slice a step and the lines printed only where he stood
	if( canTrace && s_acousticRoomDebug.GetInteger() != 0 && echoLegNext < echoLegCount && probe >= 0 )
	{
		UpdateEchoLegs();
	}
	if( standing && !echoSeenPending )
	{
		return;
	}
	//puncho - TE3r1: AXTE3P-1, AXTE3C-2: a cut or a jump is a new set too
	//puncho - TE5 (trap 3): a new probe is not: its taps are matched by key; a new serial gives every tap a new key
	const idVec3 moved( L.x - echoL[0], L.y - echoL[1], L.z - echoL[2] );
	const bool jumped = !( moved.LengthSqr() <= REVERB_ECHO_JUMP * REVERB_ECHO_JUMP );
	//puncho - TE7f: and a change of the floor switch: every verdict was proved by the other ring
	if( cut || jumped || P != echoRoom || floorMode != echoFloor )
	{
		echoSerial = ( echoSerial + 1u == 0u ) ? 1u : echoSerial + 1u;
		echoKeys.count = 0;
		//puncho - TE7f r0 (TE7e r1, AXTE7E-M-1): play's turn only. The debug slice keeps its copy and its own point (echoLegL)
		// across the cut and finishes it (TE7e's fix let it start on a teleport walk, but this zeroed it every step)
		echoLegPlayNext = 0;	//puncho - TE7d r2: AXTE7D-M-2: a cut, a jump, a new room
	}
	echoRoom = P;
	echoProbe = probe;
	echoHold = hold;
	echoSeenMode = seenMode;
	echoRest = restMode;	//puncho - TE7b
	echoSmooth = smoothMode;	//puncho - TE7b r1
	echoFloor = floorMode;	//puncho - TE7f
	memcpy( echoL, L.ToFloatPtr(), sizeof( echoL ) );
	memcpy( echoAxis, axis.ToFloatPtr(), sizeof( echoAxis ) );
	//puncho - TE5r2: AXTE5P-1: echoSet, echoPathM and echoInfo are remade only where the set is filled (below)
	sndMixEarlyInfo_t info;
	memset( &info, 0, sizeof( info ) );
	int count = 0, mirrors = 0, hidden = 0, off = 0, shifted = 0;
	int floorTaps = 0, floorSeen = 0, merged = 0;	//puncho - TE7f: floor taps at his point, those that play, those one slap left out
	int borrowed = -1, borrowedFrom = -1, borrowedAt = -1;	//puncho - TE7f: the borrowed floor tap (section index), its probe, its place in the set
	int windowA = 0, lateUnseen = 0;		//puncho - TE7a3 (trap 6): window A's taps, and window B's unseen
	if( probe >= 0 && probe < acoustics->NumEchoProbes() )
	{
		// the room's early level: its stored response's taps 0..3527, both ears (BAK_ZONE_IR's directory), an ear
		sndIRStoredView_t view;
		sndIRLevel_t early, late;
		const bool stored = acoustics->GetZoneIR( P, view ) && idSoundIRBuilder::ReadStoredLevels( view, early, late ) && !early.silent;
		const double roomEarly = stored ? 0.5 * early.energy : 0.0;
		Reverb_MakeEchoBands();		//puncho - TE3r1: AXTE3P-3: made at the load; here only as a fallback
		// the probe's taps as the rule reads them: each chain's planes looked up (the load proved every id in range)
		//puncho - TE7a1 (TE7-DESIGN D3, D4): either version's record (SndBakeEchoProbeRead). A version 2 set plays window A
		// only, its first numTaps (window B, after them, is held in the bake's block and not played), and the early sums
		// come from T's bins 0..7 (SndBakeEchoEarlySum), which its writer rounds to version 1's floats: so a version 2 bake
		// plays bit-equal to a version 1 bake of the same map, and a version 1 file as build 160
		//puncho - TE7e (DR-736): a version 2 record alone (a version 1 file has no echo probes now)
		sndEchoProbeView_t record;
		acoustics->GetEchoProbe( probe, record );
		const sndBakeEchoTap_t* taps = acoustics->GetEchoTaps() + record.firstTap;
		const sndBakeEchoPlane_t* planes = acoustics->GetEchoPlanes();
		//puncho - TE7a3 (D7): window A's taps, then window B's (version 2's numLate), re-timed alike
		count = Min( record.numTaps + Max( record.numLate, 0 ), SND_MIX_EARLY_TAPS );
		windowA = Min( record.numTaps, count );
		sndMixEchoIn_t in[SND_MIX_EARLY_TAPS];
		for( int t = 0; t < count; t++ )
		{
			Reverb_EchoIn( taps[t], planes, in[t] );	//puncho - TE7f: the loop's body made a function, for the borrowed tap too
		}
		const double at[3] = { L.x, L.y, L.z };
		//puncho - TE7f (TE7F-DESIGN 2 and 3, rule 2): the borrowed floor tap at the end of window A, under the floor switch and the
		// seen test (both its proof's), while the line has room; its verdict is its chain's, as any tap's (none yet: silent)
		if( floorMode && seenMode && canTrace && count < SND_MIX_EARLY_TAPS )
		{
			borrowed = Reverb_BorrowFloor( acoustics, echoKeys, in, count, P, probe, L, &borrowedFrom, echoBorrowL, echoBorrowRoom,
				   echoBorrowFound, echoBorrowNearest );	//puncho - TE7f r2
			if( borrowed >= 0 )
			{
				for( int t = count; t > windowA; t-- )
				{
					in[t] = in[t - 1];
				}
				Reverb_EchoIn( acoustics->GetEchoTaps()[borrowed], planes, in[windowA] );
				borrowedAt = windowA;
				count++;
				windowA++;
			}
		}
		unsigned int keys[SND_MIX_EARLY_TAPS];
		int entries[SND_MIX_EARLY_TAPS];		//puncho - TE5r2: AXTE5P-2: each tap's memo entry (its key and verdict)
		SndMixEarly_Keys( echoKeys, in, count, keys, entries );
		//puncho start - TE5 (trap 4): the order-1 taps' verdicts at L, carried by key, traced where L moved since or the tap is
		// new; the trace from L past the foot of L on the tap's plane (TE5's one ray: the ring below in TE5r1)
		//puncho - TE5r1: AXTE5C-1: the ring's rays in place of the one; each verdict carried by key with its offset and the
		// point it was proved at, so a tap is stale only where he has moved since its own proof; one tap's ring an update
		//puncho - TE5r2: AXTE5P-2: read from the tap's memo entry, which outlives a set of another probe's (the oldest chain
		// is forgotten only when a new one finds the memo full); 0 there is never proved, so stale
		unsigned char verdict[SND_MIX_EARLY_TAPS];
		float offset[SND_MIX_EARLY_TAPS];
		bool stale[SND_MIX_EARLY_TAPS];
		bool floorTap[SND_MIX_EARLY_TAPS];		//puncho - TE7f: proved by the floor ring (snd_mixer.h SndMixEarly_SeenFloor)
		for( int t = 0; t < count; t++ )
		{
			verdict[t] = 0;
			offset[t] = 0.0f;
			stale[t] = false;
			floorTap[t] = false;
			if( ( in[t].chain[3] & 255 ) != SND_ECHO_MIRROR )	//puncho - TE7f: the set's own kind (a borrowed tap is not the probe's)
			{
				continue;
			}
			floorTap[t] = floorMode && SndMixEarly_SeenFloor( in[t].plane[0], at );
			mirrors++;
			const int e = entries[t];
			verdict[t] = echoKeys.seenVerdict[e];
			offset[t] = echoKeys.seenOffset[e];
			stale[t] = verdict[t] == 0 || memcmp( echoKeys.seenAt[e], L.ToFloatPtr(), sizeof( echoKeys.seenAt[e] ) ) != 0;
		}
		bool pending = false;
		bool changed = !standing || borrowed != echoBorrowed;	//puncho - TE5r2: AXTE5P-1: the set is filled again only where what it plays changed (TE7f: or what it borrows)
		const bool borrowedUnproved = borrowedAt >= 0 && verdict[borrowedAt] == 0;	//puncho - TE7f: silent until proved (below)
		if( ( seenMode || s_acousticRoomDebug.GetInteger() != 0 ) && canTrace && mirrors > 0 )
		{
			//puncho - TE5r1: AXTE5M-1: the taps never proved, then the other stale ones by turns (SndMixEarly_SeenNext), a ring each
			for( int traced = 0; traced + SND_MIX_EARLY_SEEN_RING <= REVERB_ECHO_SEEN_TRACES; traced += SND_MIX_EARLY_SEEN_RING )
			{
				const int t = SndMixEarly_SeenNext( stale, verdict, count, echoSeenNext );
				if( t < 0 )
				{
					break;
				}
				sndMixEarlySeen_t tally;
				memset( &tally, 0, sizeof( tally ) );
				for( int r = 0; r < SND_MIX_EARLY_SEEN_RING; r++ )
				{
					double end[3];
					if( !SndMixEarly_SeenRay( in[t].plane[0], at, r, end, floorTap[t] ) )	//puncho - TE7f: a floor tap's reach
					{
						break;
					}
					trace_t trace;
					SndStatics_Translation( trace, L, idVec3( ( float )end[0], ( float )end[1], ( float )end[2] ), acoustics );	//puncho - TE7f
					const bool hit = trace.fraction < 1.0f;
					double point[3] = { 0.0, 0.0, 0.0 }, normal[3] = { 0.0, 0.0, 0.0 };
					if( hit )
					{
						for( int k = 0; k < 3; k++ )
						{
							point[k] = trace.c.point[k];
							normal[k] = trace.c.normal[k];
						}
					}
					double away = 0.0;
					const int verdictPoint = SndMixEarly_SeenPoint( in[t].plane[0], at, hit, point, normal, &away, floorTap[t] );	// before away is read
					SndMixEarly_SeenAdd( tally, verdictPoint, away );
				}
				//puncho - TE5r2: AXTE5P-1: what the tap played before its proof against what it plays now (AXTE5P-2: the
				// verdict, its offset and its point kept in place in its memo entry)
				float shiftWas, shiftNow;
				const int unseenWas = SndMixEarly_SeenPlayed( seenMode, verdict[t], offset[t], &shiftWas );
				const int decided = SndMixEarly_SeenDecide( tally );
				verdict[t] = ( unsigned char )decided;
				offset[t] = ( decided == SND_MIX_EARLY_SEEN ) ? ( float )SndMixEarly_SeenOffset( tally ) : 0.0f;
				const int unseenNow = SndMixEarly_SeenPlayed( seenMode, verdict[t], offset[t], &shiftNow );
				changed = changed || unseenNow != unseenWas || shiftNow != shiftWas;
				const int e = entries[t];
				echoKeys.seenVerdict[e] = verdict[t];
				echoKeys.seenOffset[e] = offset[t];
				memcpy( echoKeys.seenAt[e], L.ToFloatPtr(), sizeof( echoKeys.seenAt[e] ) );
				stale[t] = false;
				echoSeenNext = ( t + 1 ) % count;
			}
			for( int t = 0; t < count; t++ )
			{
				pending = pending || stale[t];
			}
		}
		//puncho start - TE7d (DR-728): the leg test at play. A version 2 set's non-mirror taps (series, pairs, edges, corners, both
		// windows) are proved as the ring proves the mirrors: each tap's legs at his point (SndMixEarly_Legs), traced from L's own
		// point as the ring's rays are, the verdict (SND_MIX_EARLY_SEEN clear, _HIDDEN a leg blocked) and the point kept by key
		// in its memo entry. Taps never proved first, then the stale ones by turns, whole taps, at most REVERB_ECHO_LEG_TRACES legs
		// an update; a still listener with every verdict at his point traces nothing. Under s_acousticEarlyEchoesSeen 1 a blocked
		// tap is dropped (its energy the noise's, as an unseen mirror's); under 0 it plays and is only counted
		bool legStale[SND_MIX_EARLY_TAPS];
		unsigned char legVerdict[SND_MIX_EARLY_TAPS];
		bool legs = false;
		for( int t = 0; t < count; t++ )
		{
			const bool test = roomEarlyBins != NULL && ( in[t].chain[3] & 255 ) != SND_ECHO_MIRROR;	//puncho - TE7f: the set's own kind
			const int e = entries[t];
			legVerdict[t] = test ? echoKeys.seenVerdict[e] : 0;
			legStale[t] = test && ( legVerdict[t] == 0 || memcmp( echoKeys.seenAt[e], L.ToFloatPtr(), sizeof( echoKeys.seenAt[e] ) ) != 0 );
			legs = legs || test;
		}
		if( ( seenMode || s_acousticRoomDebug.GetInteger() != 0 ) && canTrace && legs )
		{
			int traced = 0;
			while( traced < REVERB_ECHO_LEG_TRACES )
			{
				const int t = SndMixEarly_SeenNext( legStale, legVerdict, count, echoLegPlayNext );
				if( t < 0 )
				{
					break;
				}
				bool blocked = false;
				traced += Reverb_EchoLegs( in[t], L.ToFloatPtr(), &blocked, acoustics );
				const unsigned char decided = ( unsigned char )( blocked ? SND_MIX_EARLY_HIDDEN : SND_MIX_EARLY_SEEN );
				changed = changed || ( seenMode && ( decided == SND_MIX_EARLY_HIDDEN ) != ( legVerdict[t] == SND_MIX_EARLY_HIDDEN ) );
				legVerdict[t] = decided;
				const int e = entries[t];
				echoKeys.seenVerdict[e] = decided;
				echoKeys.seenOffset[e] = 0.0f;
				memcpy( echoKeys.seenAt[e], L.ToFloatPtr(), sizeof( echoKeys.seenAt[e] ) );
				legStale[t] = false;
				echoLegPlayNext = ( t + 1 ) % count;
			}
			for( int t = 0; t < count; t++ )
			{
				pending = pending || legStale[t];
			}
		}
		echoLegPlayDropped[0] = echoLegPlayDropped[1] = 0;
		for( int t = 0; t < count; t++ )
		{
			if( legVerdict[t] == SND_MIX_EARLY_HIDDEN && seenMode )
			{
				in[t].unseen = 1;
				echoLegPlayDropped[t < windowA ? 0 : 1]++;
			}
		}
		//puncho end
		//puncho start - TE7f (rule 2): a borrowed tap plays only once proved at his point (a tap never proved plays as baked, and
		// this one was baked at another probe); and where this update proved the set's last tap or its floor away, so that a
		// tap is now to be borrowed, the next update must come even for a still listener
		if( borrowedAt >= 0 && verdict[borrowedAt] == 0 )
		{
			in[borrowedAt].unseen = 1;
		}
		changed = changed || ( borrowedUnproved && verdict[borrowedAt] != 0 );	// silent before its proof, which SeenPlayed does not know
		if( floorMode && seenMode && canTrace && borrowed < 0 && count < SND_MIX_EARLY_TAPS )
		{
			int lender = -1;
			pending = pending || Reverb_BorrowFloor( acoustics, echoKeys, in, count, P, probe, L, &lender, echoBorrowL, echoBorrowRoom,
					   echoBorrowFound, echoBorrowNearest ) >= 0;	//puncho - TE7f r2
		}
		//puncho - TE7f r1 (AXTE7F-M-1): and where a tap is borrowed but one of his own floor taps is seen now (this update's proof
		// can turn it), the next update must come too, still or not: its borrow test finds his floor and the set drops the lent tap
		else if( floorMode && seenMode && canTrace && borrowedAt >= 0 )
		{
			for( int t = 0; t < count && !pending; t++ )
			{
				pending = t != borrowedAt && floorTap[t] && verdict[t] == SND_MIX_EARLY_SEEN;
			}
		}
		//puncho end
		echoSeenPending = pending;
		for( int t = 0; t < count; t++ )
		{
			hidden += ( verdict[t] == SND_MIX_EARLY_HIDDEN ) ? 1 : 0;
			off += ( verdict[t] == SND_MIX_EARLY_OFF ) ? 1 : 0;
			lateUnseen += ( t >= windowA && ( verdict[t] == SND_MIX_EARLY_HIDDEN || verdict[t] == SND_MIX_EARLY_OFF ) ) ? 1 : 0;	//puncho - TE7a3
			//puncho - TE5r1: AXTE5C-1: a seen tap whose ring meets a recessed or covering surface plays off it
			//puncho - TE5r2: AXTE5P-1: through SndMixEarly_SeenPlayed, the rule a proof's comparison above reads too
			float shift;
			in[t].unseen = SndMixEarly_SeenPlayed( seenMode, verdict[t], offset[t], &shift ) || in[t].unseen;	//puncho - TE7d: or its legs
			shifted += ( verdict[t] == SND_MIX_EARLY_SEEN && offset[t] != 0.0f ) ? 1 : 0;
			if( shift != 0.0f )
			{
				SndMixEarly_SeenShift( in[t].plane[0], at, shift );
			}
		}
		//puncho start - TE7f (TE7F-DESIGN 2 and 3): one slap a surface. Under the floor ring two floor taps of a set can land on one
		// tread (probe 12 holds z 48 and z 0): of the floor taps that play, those whose moved planes lie within 1 unit of each
		// other at his point, the strongest plays (bands summed; a tie to the first) and the others are unseen, their energy the
		// fill's. Judged on what played before this pass, so the order of the taps does not matter
		//puncho - TE7f r1b (DR-742): within SND_MIX_EARLY_FLOOR_SLAP (2 units) now, not 1
		bool playing[SND_MIX_EARLY_TAPS];
		for( int t = 0; t < count; t++ )
		{
			playing[t] = floorTap[t] && !in[t].unseen;
			floorTaps += floorTap[t] ? 1 : 0;
		}
		for( int t = 0; t < count; t++ )
		{
			if( !playing[t] )
			{
				continue;
			}
			//puncho - TE7f r1 (AXTE7F-O-1): where each moved plane crosses the vertical through his ear (its distance over |nz|, a floor
			// tap's |nz| at least SND_MIX_EARLY_FLOOR_Z): a sloped plane and a flat one under the same spot met it 1.6 units apart
			// along their own normals, the same point straight down, and both played (tester2's hall terrain)
			const double height = fabs( in[t].plane[0][0] * at[0] + in[t].plane[0][1] * at[1] + in[t].plane[0][2] * at[2] - in[t].plane[0][3] ) /
								 fabs( in[t].plane[0][2] );
			const double strength = in[t].energy[0] + in[t].energy[1] + in[t].energy[2];
			bool weaker = false;
			for( int u = 0; u < count && !weaker; u++ )
			{
				if( u == t || !playing[u] )
				{
					continue;
				}
				const double other = fabs( in[u].plane[0][0] * at[0] + in[u].plane[0][1] * at[1] + in[u].plane[0][2] * at[2] - in[u].plane[0][3] ) /
									 fabs( in[u].plane[0][2] );
				const double otherStrength = in[u].energy[0] + in[u].energy[1] + in[u].energy[2];
				weaker = fabs( other - height ) <= SND_MIX_EARLY_FLOOR_SLAP && ( otherStrength > strength || ( otherStrength == strength && u < t ) );	//puncho - TE7f r1b
			}
			if( weaker )
			{
				in[t].unseen = 1;
				merged++;
			}
			else
			{
				floorSeen++;
			}
		}
		//puncho end
		//puncho - TE7f (TE7F-DESIGN 4): the ring gate for series (TE7a3 r1, AXTE7A3-O-1 (b)) is out: all but 29 of its 7,086 drops
		// on the walks were the series' own leg and on-wall tests', and those 29 were real paths failing the order-1 ring's size rule
		//puncho end
		//puncho start - TE5r2: AXTE5P-1 (Carbon): a standing wakeup (the set in play made for this room, probe, point,
		// facing, hold and seen mode) only proved a tap. Where its proof left what it plays as it was (its unseen flag and its
		// offset under the seen mode), the set in play is the one this fill would make: it stays, unfilled (TE5r1 filled it on
		// every such wakeup: 6 to 54 us each, as many wakeups as order-1 taps once he stops). A still listener proves his set's
		// taps a ring an update and fills only where a verdict he hears changed; then nothing (the return above)
		if( changed )
		{
			memset( &echoSet, 0, sizeof( echoSet ) );
			echoSet.cut = 1.0f;
			float facing[3][3];
			for( int k = 0; k < 3; k++ )
			{
				for( int j = 0; j < 3; j++ )
				{
					facing[k][j] = axis[k][j];
				}
			}
			const float minDistance = acoustics->GetSettings().irradianceMinDistance;	// the bake's dMin, metres
			const double dMin = ( minDistance > 0.0f && minDistance <= 1000.0f ) ? minDistance : 0.0;
			//puncho - TE7a1: the early sums; TE7a2b (D8): and P's M_k, so the hold and the cut are a bin's each
			const double* const bins = ( roomEarlyBins != NULL ) ? roomEarlyBins + ( size_t )P * SND_MIX_EARLY_BINS : NULL;	//puncho - TE7a3
			//puncho - TE7b (D9): and by place the probe's traced curve T (version 2's; a version 1 record has none)
			const float* const curve = restMode ? record.traced : NULL;
			SndMixEarly_Fill( in, count, record.early, roomEarly, dMin, hold, reverbEchoBands, at, facing, echoSet, info, bins, curve,
							  record.numBins, smoothMode, windowA );	//puncho - TE7b r1: AXTE7A2B-O-1; TE7a3: window A's count (D's taps)
			echoRestSets += info.rest;		//puncho - TE7b: how often the h hold takes a bin
			//puncho - TE7a3 r1: AXTE7A3-O-1 (a): the set's chains to the leg tracer (debug only)
			//puncho - TE7f r0 (AXTE7E-M-1): only once the slice in hand has printed, with the play drops of this set beside it
			if( s_acousticRoomDebug.GetInteger() != 0 && echoLegNext >= echoLegCount )
			{
				echoLegPrintDropped[0] = echoLegPlayDropped[0];
				echoLegPrintDropped[1] = echoLegPlayDropped[1];
				memcpy( echoLegIn, in, sizeof( in[0] ) * count );
				memcpy( echoLegL, L.ToFloatPtr(), sizeof( echoLegL ) );
				echoLegCount = count;
				echoLegWindowA = windowA;
				echoLegNext = 0;
				echoLegRoom = P;
				memset( echoLegTraced, 0, sizeof( echoLegTraced ) );
				memset( echoLegBlocked, 0, sizeof( echoLegBlocked ) );
			}
			echoRestBitten += info.bitten > 0 ? 1 : 0;
			for( int t = 0; t < echoSet.numTaps; t++ )
			{
				echoSet.taps[t].key = keys[t];	//puncho - TE5 (trap 3)
			}
			echoPathM = ( echoSet.numTaps > 0 ) ? ( float )( info.path * SND_MIX_EARLY_METRES ) : 0.0f;	//puncho - TE4: D, metres
			echoInfo = info;
			echoBorrowed = borrowed;	//puncho - TE7f: the set in play's borrowed tap
		}
		else
		{
			info = echoInfo;	// the set in play's, for the debug line
		}
		//puncho end
	}
	else
	{
		//puncho - TE5r2: AXTE5P-1: no set (made here, no longer at the top)
		memset( &echoSet, 0, sizeof( echoSet ) );
		echoSet.cut = 1.0f;
		for( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			echoSet.h[k] = 1.0f;	//puncho - TE7a2b: none cuts no bin (the debug line's)
		}
		echoPathM = 0.0f;
		echoKeys.count = 0;		//puncho - TE5: no set: the next one's taps take new keys and are traced afresh
		echoLegCount = echoLegNext = echoLegPlayNext = 0;	//puncho - TE7d r2: AXTE7D-M-2
		echoSeenPending = false;
		echoBorrowed = -1;		//puncho - TE7f
	}
	//puncho - TE5 (TE3's C-2): the expected interval to the next set, samples (60 a second before the first measure)
	const float glide = ( echoGlideMs > 0.0f ? echoGlideMs : 1000.0f / 60.0f ) * ( float )SND_MIX_RATE * 0.001f;
	echoSet.glide = ( unsigned short )( glide < 1.0f ? 1.0f : glide > 65535.0f ? 65535.0f : glide + 0.5f );
	echoSet.serial = echoSerial;
	if( s_acousticRoomDebug.GetInteger() != 0 )
	{
		const float nearestMs = ( info.kept > 0 ) ? ( float )info.nearest[0] : -1.0f;
		const int unseen = hidden + off;
		//puncho - TE7f: the floor's counts change the line too
		//puncho - TE7f r1 (AXTE7F-M-4): the three counts (each at most SND_MIX_EARLY_TAPS) packed unsigned, the lender kept apart (a probe
		// index past 255 wrapped, and past 127 shifted into the sign bit)
		const uint32 floorPrint = ( ( uint32 )floorTaps << 16 ) | ( ( uint32 )floorSeen << 8 ) | ( uint32 )merged;
		if( P != echoPrintRoom || probe != echoPrintProbe || fabsf( nearestMs - echoPrintMs ) >= 1.0f || fabsf( echoSet.cut - echoPrintCut ) >= 0.01f ||
				unseen != echoPrintUnseen || shifted != echoPrintMoved || info.bitten != echoPrintBitten || floorPrint != echoPrintFloor ||
				borrowedFrom != echoPrintBorrowed )
		{
			echoPrintRoom = P;
			echoPrintProbe = probe;
			echoPrintMs = nearestMs;
			echoPrintCut = echoSet.cut;
			echoPrintUnseen = unseen;
			echoPrintMoved = shifted;		//puncho - TE5r1
			echoPrintBitten = info.bitten;	//puncho - TE7b
			echoPrintFloor = floorPrint;	//puncho - TE7f
			echoPrintBorrowed = borrowedFrom;	//puncho - TE7f r1
			//puncho - TE4: and D, the weights' scale
			//puncho - TE5 (trap 4): and the order-1 taps he cannot see at his point or off their wall, dropped or kept
			//puncho - TE5r1: AXTE5C-1: and those that play off a recessed or covering surface (moved)
			//puncho - TE7a2b (D8): and the cut of each 10 ms bin 0..7 (h_k, 1.00 where no tap plays) beside g, their whole
			//puncho - TE7a2b (trap 4): and whether no probe was seen, so the nearest with echoes plays
			common->Printf( "early echoes: P %d, listener probe %d%s: %d taps, %d playing here, share %.2f (held %.2f), g %.3f, "
							"h %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f, "
							"D %.1f m, nearest %.1f %.1f %.1f ms, at %.0f %.0f %.0f; order 1: %d, unseen %d (hidden %d, off the wall %d), "
							"moved %d, %s; floor %d of %d seen, %d one slap, borrowed from probe %d\n", P, probe, nearestOnly ? " (none seen: the nearest with echoes)" : "",
							count, info.kept, info.share, info.held, echoSet.cut, echoSet.h[0], echoSet.h[1], echoSet.h[2],
							echoSet.h[3], echoSet.h[4], echoSet.h[5], echoSet.h[6], echoSet.h[7], echoPathM, info.nearest[0],
							info.nearest[1], info.nearest[2], L.x, L.y, L.z, mirrors, unseen, hidden, off, shifted, seenMode ? "dropped" : "kept",
							floorSeen, floorTaps, merged, borrowedFrom );	//puncho - TE7f: the floor taps at his point, those that play, those one slap left out; the lender (-1 none)
			//puncho - TE7a3 (traps 6, D9): window B's taps, their unseen (window A's the rest), the late bins' cuts 8..15 and target
			if( echoSet.numTaps > 0 && count > windowA )
			{
				common->Printf( "early echoes: P %d, late taps %d (window A %d), unseen by window A %d B %d; late h %.2f %.2f %.2f %.2f %.2f %.2f %.2f "
								"%.2f, target %s (lambda %.3f)\n", P, count - windowA, windowA, unseen - lateUnseen, lateUnseen, echoSet.h[8], echoSet.h[9],
								echoSet.h[10], echoSet.h[11], echoSet.h[12], echoSet.h[13], echoSet.h[14], echoSet.h[15], info.restLate != 0 ?
								"by place" : "the room's mean", info.lambdaLate );
			}
			//puncho - TE7b (D9): the target of the bins, and how often the h hold has taken one on this map
			if( echoSet.numTaps > 0 && info.rest != 0 )
			{
				common->Printf( "early echoes: P %d, target by place (lambda %.3f): h held in %d of 16 bins; %d of %d sets by place held a bin\n", P,
								info.lambda, info.bitten, echoRestBitten, echoRestSets );
			}
			else if( echoSet.numTaps > 0 )
			{
				common->Printf( "early echoes: P %d, target the room's mean (%s)\n", P, !restMode ? "s_acousticEarlyEchoesRest 0" : "no traced curve" );
			}
		}
	}
}
//puncho end

//puncho start - TE8 (TE8-DESIGN 1 to 5, TE8-DESIGN-R1 1 to 4; DR-760, DR-762, DR-763): source-side echoes, the main thread's half.
// The lines' states, the proofs' budget (48 traces an update over every line, 3 a tap; a new holder's taps first, 36 at most, so
// one new shot is proved in the update that starts it), a holder's hold (silent 1 s, or a challenger at twice its score), and
// DR-763's share played s = q / ( u^2 h ): up over the taps' five-block crossover, down over half a second, so his slaps never
// flicker back as a tap's verdict flips or a holder gives way
#define REVERB_SOURCE_FREE			0
#define REVERB_SOURCE_HELD			1
#define REVERB_SOURCE_RELEASED		2
#define REVERB_SOURCE_TRACES		48
#define REVERB_SOURCE_FRESH_TRACES	36
#define REVERB_SOURCE_SILENT_MS		1000.0f
#define REVERB_SOURCE_CHALLENGE		2.0f
#define REVERB_SOURCE_RISE_MS		( 1000.0f * SND_MIX_EARLY_FADE_BLOCKS * SND_MIX_BLOCK / SND_MIX_RATE )
#define REVERB_SOURCE_FALL_MS		500.0f
#define REVERB_SOURCE_CANDIDATES	( 2 * SND_ROOM_TAKE_PROBES * SND_ECHO_V2_MAX_TAPS )
// a tap's verdict: 0 never proved
#define REVERB_SOURCE_CLEAR			1
#define REVERB_SOURCE_LEG			2		// a leg blocked
#define REVERB_SOURCE_OFF_WALL		3		// no surface within SND_MIX_SOURCE_PARALLEL of its plane at its point: the wall has ended

bool idSoundReverb::SourceEchoesOn()
{
	return s_acousticSourceEchoes.GetBool() && EarlyEchoesOn();
}

bool idSoundReverb::NoteSourceEchoWanted( const int sourceZone ) const
{
	return SourceEchoesOn() && acoustics != NULL && roomEarlyBins != NULL && sourceZone >= 0 && sourceZone == echoRoom && echoSet.numTaps > 0;
}

void idSoundReverb::NoteSourceEcho( const reverbSourceNote_t& note )
{
	if( numSourceNotes < REVERB_SOURCE_NOTES )
	{
		sourceNotes[numSourceNotes++] = note;
	}
}

void idSoundReverb::FreeSourceEchoes()
{
	memset( sourceLines, 0, sizeof( sourceLines ) );
	numSourceNotes = 0;
	sourceTraces = 0;
	sourceTraceSum = 0;			//puncho - TE8 r1 (AXTE8-P-4)
	sourceTraceUpdates = 0;
	sourceRoom = -1;			//puncho - CR3 r5 (AXG-C-2): the lines belong to no room
}

// u from a wall loss: the share of the dry's energy the wall took, sqrt( 1 - 10^( -loss / 10 ) )
static float Reverb_SourceU( const float lossDb )
{
	const double t = lossDb > 0.0f ? pow( 10.0, -0.1 * lossDb ) : 1.0;
	return ( float )sqrt( t < 1.0 ? 1.0 - t : 0.0 );
}

// One tap's three traces (TE8-DESIGN 3, TE8-DESIGN-R1 4): its legs and its on-wall ray by SndStatics_Translation; the traces it
// took are added to *traces
static unsigned char Reverb_SourceProof( const double plane[4], const double S[3], const double L[3], const idSoundAcoustics* acoustics,
		int* traces )
{
	double image[3], X[3], d = 0.0, side = 0.0;
	if( !SndMixSource_Foot( plane, S, L, image, X, &d, &side ) )
	{
		return REVERB_SOURCE_LEG;
	}
	double legs[2][2][3], wall[2][3];
	const int count = SndMixSource_Legs( plane, S, L, X, side, legs, wall );
	for( int i = 0; i < count; i++ )
	{
		trace_t trace;
		SndStatics_Translation( trace, idVec3( ( float )legs[i][0][0], ( float )legs[i][0][1], ( float )legs[i][0][2] ),
								idVec3( ( float )legs[i][1][0], ( float )legs[i][1][1], ( float )legs[i][1][2] ), acoustics );
		( *traces )++;
		if( trace.fraction < 1.0f )
		{
			return REVERB_SOURCE_LEG;
		}
	}
	trace_t trace;
	SndStatics_Translation( trace, idVec3( ( float )wall[0][0], ( float )wall[0][1], ( float )wall[0][2] ),
							idVec3( ( float )wall[1][0], ( float )wall[1][1], ( float )wall[1][2] ), acoustics );
	( *traces )++;
	const double along = trace.fraction < 1.0f ? fabs( trace.c.normal[0] * plane[0] + trace.c.normal[1] * plane[1] + trace.c.normal[2] * plane[2] ) : 0.0;
	return along > SND_MIX_SOURCE_PARALLEL ? REVERB_SOURCE_CLEAR : REVERB_SOURCE_OFF_WALL;
}

// A tap's energy at S and L as the fill moves it, its bands summed (the candidates' ranking)
static double Reverb_SourceMoved( const sndBakeEchoTap_t& tap, const double d, const double dMin )
{
	const double his = d * SND_MIX_EARLY_METRES > dMin ? d * SND_MIX_EARLY_METRES : dMin;
	const double at = tap.length * SND_MIX_EARLY_METRES > dMin ? tap.length * SND_MIX_EARLY_METRES : dMin;
	double e = 0.0;
	for( int b = 0; b < 3; b++ )
	{
		const double moved = at * at / ( his * his ) * exp( -sndMixEarlyAir[b] * ( d - tap.length ) * SND_MIX_EARLY_METRES );
		const double ratio = moved < SND_MIX_EARLY_MAX_RETIME ? moved : SND_MIX_EARLY_MAX_RETIME;
		e += tap.energy[b] > 0.0f && tap.energy[b] <= FLT_MAX && ratio > 0.0 ? tap.energy[b] * ratio : 0.0;
	}
	return e;
}

/*
========================
idSoundReverb::UpdateSourceEchoes

TE8 (TE8-DESIGN 1 to 5, TE8-DESIGN-R1 1 to 4; DR-762, DR-763). After the emitter pass, with his set made this update (P its
room). Off (the switch, his set, the map): every line free at once, the notes dropped, nothing traced. Else:
- A held line whose holder was noted takes its note; unheard, its silence counts and at REVERB_SOURCE_SILENT_MS it is released.
- Each noted sound holding no line, its wall loss over SND_MIX_SOURCE_MIN_LOSS, in falling score (send x u): a free line takes
  it (a new serial, fresh); else the weakest held line whose score it reaches REVERB_SOURCE_CHALLENGE times over is released
  for it (it takes that line once its share has fallen to 0, if it is still a challenger then).
- Each heard line's candidates: the mirror taps of P's SND_ROOM_TAKE_PROBES probes nearest S, then of those nearest L, both
  windows; a plane with S and L not on one side is none (SndMixSource_Foot); one tap a plane, the strongest at S and L; the
  first SND_MIX_SOURCE_PROVED by that energy (a stable sort: ties keep their order). A plane's verdict carries over from the
  line's last set.
- The proofs, REVERB_SOURCE_TRACES an update over every line: a fresh line's never-proved taps first (at most
  REVERB_SOURCE_FRESH_TRACES), then every held line's never-proved taps, then the stale ones (proved at another S or L) by
  turns. Only a tap that can play is proved (its delay past the 2 ms floor and inside 80 ms); a stale one keeps its verdict.
- The fill (SndMixSource_Fill) at S and L: each tap re-timed every update, its gain the dry the sound plays at the tap's path
  (the energy law with its taper at d, the ear's share toward the image) over its own send, held to his set's hold.
- The share s: toward sigma held / h where the line holds a sound whose taps play, else 0; up over REVERB_SOURCE_RISE_MS, down
  over REVERB_SOURCE_FALL_MS; a released line at 0 goes free.
s_acousticRoomDebug 1 prints a line a holder when its serial or its playing taps change
TE8 r1 (DR-765): a holder is its emitter, channel and the emitter's creation (O-5); each note's score made once (P-5); a challenger
releases at most one line, and none while a line released for a challenger still falls (O-2); the candidates memoised by P, S and
L, L's nearest probes made once an update (P-3); SND_MIX_SOURCE_PROVED (12) kept and proved, the strongest SND_MIX_SOURCE_TAPS (8)
playing ones carried (P-1, (a')); the stale taps' turn read once (O-4); the dry made for clear taps alone (P-3)
========================
*/
void idSoundReverb::UpdateSourceEchoes( const idVec3& L )
{
	const bool on = SourceEchoesOn() && acoustics != NULL && roomEarlyBins != NULL && echoRoom >= 0 && echoSet.numTaps > 0 &&
					collisionModelManager != NULL && collisionModelManager->GetNumModels() > 0 && SndFloatsFinite( L.ToFloatPtr(), ( int )sizeof( L ) );
	if( !on )
	{
		bool any = false;
		for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
		{
			any = any || sourceLines[i].state != REVERB_SOURCE_FREE;
		}
		if( any )
		{
			FreeSourceEchoes();
		}
		numSourceNotes = 0;
		return;
	}
	const int P = echoRoom;
	//puncho start - CR3 r5 (AXG-C-2, DR-786): the lines are the room's they were taken in. Once P changes no sound of that room is
	// noted again (NoteSourceEchoWanted), so its holders would sit unheard for a second and keep this room's blocked sounds off every
	// line: they are cleared here, before the notes are matched (sourceLines alone: the walk's trace record runs on). The mixer's
	// lines then cross out on the old room's slot, and this room's sounds take free lines in this update
	if( P != sourceRoom )
	{
		memset( sourceLines, 0, sizeof( sourceLines ) );
		sourceRoom = P;
	}
	//puncho end
	const float dt = dtMs > 0.0f ? dtMs : 1000.0f / 60.0f;
	sourceTraces = 0;
	memcpy( sourceL, L.ToFloatPtr(), sizeof( sourceL ) );
	// his set's hold (s_acousticEarlyEchoesShare, finite-checked at the set) and P's sum M_k over bins 0..7
	const double hold = echoHold < SND_MIX_EARLY_MIN_SHARE ? SND_MIX_EARLY_MIN_SHARE : echoHold > SND_MIX_SOURCE_MAX_HOLD ? SND_MIX_SOURCE_MAX_HOLD : echoHold;
	const double* const bins = roomEarlyBins + ( size_t )P * SND_MIX_EARLY_BINS;
	double roomSum = 0.0;
	for( int k = 0; k < SND_MIX_EARLY_NEAR_BINS; k++ )
	{
		roomSum += bins[k] > 0.0 && bins[k] <= DBL_MAX ? bins[k] : 0.0;
	}
	// the holders heard this update
	bool noteHeld[REVERB_SOURCE_NOTES];
	memset( noteHeld, 0, sizeof( noteHeld ) );
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		reverbSourceLine_t& line = sourceLines[i];
		line.heard = false;
		line.fresh = false;
		line.traced = 0;
		if( line.state == REVERB_SOURCE_FREE )
		{
			continue;
		}
		for( int n = 0; n < numSourceNotes && !line.heard; n++ )
		{
			//puncho - TE8 r1 (AXTE8-O-5): and the emitter's creation
			if( sourceNotes[n].emitter == line.note.emitter && sourceNotes[n].channel == line.note.channel && sourceNotes[n].born == line.note.born )
			{
				line.note = sourceNotes[n];
				line.heard = true;
				noteHeld[n] = true;
			}
		}
		line.silentMs = line.heard ? 0.0f : line.silentMs + dt;
		if( line.heard )
		{
			line.u = Reverb_SourceU( line.note.lossDb );
			line.score = line.note.scoreSend * line.u;		//puncho - CR45 (R10): the send before the fall, so F moves no choice
		}
		if( line.state == REVERB_SOURCE_HELD && line.silentMs >= REVERB_SOURCE_SILENT_MS )
		{
			line.state = REVERB_SOURCE_RELEASED;
		}
	}
	// the challengers, by falling score (a note's order breaks a tie)
	//puncho - TE8 r1 (AXTE8-P-5): each note's score once, before the sort
	int order[REVERB_SOURCE_NOTES];
	float noteScore[REVERB_SOURCE_NOTES];
	int challengers = 0;
	for( int n = 0; n < numSourceNotes; n++ )
	{
		if( noteHeld[n] || !( sourceNotes[n].lossDb > SND_MIX_SOURCE_MIN_LOSS ) )
		{
			continue;
		}
		const float score = sourceNotes[n].scoreSend * Reverb_SourceU( sourceNotes[n].lossDb );	//puncho - CR45 (R10)
		noteScore[n] = score;
		int at = challengers++;
		while( at > 0 && noteScore[order[at - 1]] < score )
		{
			order[at] = order[at - 1];
			at--;
		}
		order[at] = n;
	}
	//puncho - TE8 r1 (AXTE8-O-2): a challenger releases at most one line, and none is released while a line released for a challenger
	// still falls: one loud blocked sound never strips every holder
	bool challengeFalling = false;
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		challengeFalling = challengeFalling || ( sourceLines[i].state == REVERB_SOURCE_RELEASED && sourceLines[i].challenged );
	}
	for( int c = 0; c < challengers; c++ )
	{
		const reverbSourceNote_t& note = sourceNotes[order[c]];
		const float score = noteScore[order[c]];
		int take = -1;
		for( int i = 0; i < SND_MIX_SOURCE_LINES && take < 0; i++ )
		{
			take = sourceLines[i].state == REVERB_SOURCE_FREE ? i : -1;
		}
		if( take >= 0 )
		{
			reverbSourceLine_t& line = sourceLines[take];
			memset( &line, 0, sizeof( line ) );
			line.state = REVERB_SOURCE_HELD;
			line.note = note;
			line.heard = true;
			line.fresh = true;
			line.u = Reverb_SourceU( note.lossDb );
			line.score = score;
			sourceSerial = ( sourceSerial + 1u == 0u ) ? 1u : sourceSerial + 1u;
			line.serial = sourceSerial;
			continue;
		}
		int weakest = -1;
		for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
		{
			const reverbSourceLine_t& line = sourceLines[i];
			if( line.state == REVERB_SOURCE_HELD && ( weakest < 0 || line.score < sourceLines[weakest].score ) )
			{
				weakest = i;
			}
		}
		if( !challengeFalling && weakest >= 0 && score >= REVERB_SOURCE_CHALLENGE * sourceLines[weakest].score )
		{
			sourceLines[weakest].state = REVERB_SOURCE_RELEASED;
			sourceLines[weakest].challenged = true;
			challengeFalling = true;
		}
	}
	// each heard line's candidates, their verdicts carried by plane
	const float minDistance = acoustics->GetSettings().irradianceMinDistance;
	const double dMin = ( minDistance > 0.0f && minDistance <= 1000.0f ) ? minDistance : 0.0;
	const sndBakeEchoTap_t* const allTaps = acoustics->GetEchoTaps();
	const sndBakeEchoPlane_t* const planes = acoustics->GetEchoPlanes();
	const double at[3] = { L.x, L.y, L.z };
	//puncho - TE8 r1 (AXTE8-P-3): L's nearest probes once an update (made at the first line that needs them)
	int nearL[SND_ROOM_TAKE_PROBES];
	int foundL = -1;
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		reverbSourceLine_t& line = sourceLines[i];
		if( line.state == REVERB_SOURCE_FREE || !line.heard )
		{
			continue;
		}
		//puncho - TE8 r1 (AXTE8-P-3): the memo. The candidates are a function of P, S, L and the bake alone (dMin is the map's), so a line
		// whose P, S and L are those it made them at keeps its kept list (its verdicts carried as they stand): bit for bit the list a
		// remaking gives. Any change of the three makes them again
		if( line.memoValid && line.memoP == P && memcmp( line.memoS, line.note.origin, sizeof( line.memoS ) ) == 0 &&
				memcmp( line.memoL, sourceL, sizeof( line.memoL ) ) == 0 )
		{
			continue;
		}
		line.memoValid = true;
		line.memoP = P;
		memcpy( line.memoS, line.note.origin, sizeof( line.memoS ) );
		memcpy( line.memoL, sourceL, sizeof( line.memoL ) );
		const double S[3] = { line.note.origin[0], line.note.origin[1], line.note.origin[2] };
		const idVec3 Sv( line.note.origin[0], line.note.origin[1], line.note.origin[2] );
		int probes[2 * SND_ROOM_TAKE_PROBES];
		int numProbes = 0;
		if( foundL < 0 )
		{
			foundL = acoustics->RoomNearestProbes( P, L, nearL );
		}
		for( int side = 0; side < 2; side++ )
		{
			int nearS[SND_ROOM_TAKE_PROBES];
			const int found = side == 0 ? acoustics->RoomNearestProbes( P, Sv, nearS ) : foundL;
			const int* const nearest = side == 0 ? nearS : nearL;
			for( int k = 0; k < found; k++ )
			{
				bool have = false;
				for( int j = 0; j < numProbes && !have; j++ )
				{
					have = probes[j] == nearest[k];
				}
				if( !have )
				{
					probes[numProbes++] = nearest[k];
				}
			}
		}
		int candPlane[REVERB_SOURCE_CANDIDATES], candTap[REVERB_SOURCE_CANDIDATES];
		double candEnergy[REVERB_SOURCE_CANDIDATES];
		int numCands = 0;
		for( int j = 0; j < numProbes; j++ )
		{
			sndEchoProbeView_t view;
			if( !acoustics->GetEchoProbe( probes[j], view ) )
			{
				continue;
			}
			const int count = view.numTaps + ( view.numLate > 0 ? view.numLate : 0 );
			for( int k = 0; k < count; k++ )
			{
				const sndBakeEchoTap_t& tap = allTaps[view.firstTap + k];
				if( tap.kind != SND_ECHO_MIRROR )
				{
					continue;
				}
				const sndBakeEchoPlane_t& plane = planes[tap.planes[0]];
				const double p[4] = { plane.normal[0], plane.normal[1], plane.normal[2], plane.dist };
				double image[3], X[3], d = 0.0, side = 0.0;
				if( !SndMixSource_Foot( p, S, at, image, X, &d, &side ) )
				{
					continue;		// TE8-DESIGN-R1 4: the side test before the ranking
				}
				const double e = Reverb_SourceMoved( tap, d, dMin );
				int c = 0;
				while( c < numCands && candPlane[c] != ( int )tap.planes[0] )
				{
					c++;
				}
				if( c < numCands )
				{
					if( e > candEnergy[c] )
					{
						candTap[c] = view.firstTap + k;
						candEnergy[c] = e;
					}
					continue;
				}
				if( numCands < REVERB_SOURCE_CANDIDATES )
				{
					candPlane[numCands] = tap.planes[0];
					candTap[numCands] = view.firstTap + k;
					candEnergy[numCands] = e;
					numCands++;
				}
			}
		}
		// the strongest SND_MIX_SOURCE_PROVED, a stable insertion of each into the kept list (TE8 r1: 12 proved, 8 carried)
		int kept[SND_MIX_SOURCE_PROVED];
		int numKept = 0;
		for( int c = 0; c < numCands; c++ )
		{
			int pos = numKept;
			while( pos > 0 && candEnergy[kept[pos - 1]] < candEnergy[c] )
			{
				pos--;
			}
			if( pos >= SND_MIX_SOURCE_PROVED )
			{
				continue;
			}
			const int last = numKept < SND_MIX_SOURCE_PROVED ? numKept : SND_MIX_SOURCE_PROVED - 1;
			for( int m = last; m > pos; m-- )
			{
				kept[m] = kept[m - 1];
			}
			kept[pos] = c;
			numKept = numKept < SND_MIX_SOURCE_PROVED ? numKept + 1 : numKept;
		}
		reverbSourceTap_t next[SND_MIX_SOURCE_PROVED];
		memset( next, 0, sizeof( next ) );
		for( int t = 0; t < numKept; t++ )
		{
			next[t].plane = candPlane[kept[t]];
			next[t].tap = candTap[kept[t]];
			for( int o = 0; o < line.numTaps; o++ )
			{
				if( line.taps[o].plane == next[t].plane )
				{
					next[t].verdict = line.taps[o].verdict;
					memcpy( next[t].provedS, line.taps[o].provedS, sizeof( next[t].provedS ) );
					memcpy( next[t].provedL, line.taps[o].provedL, sizeof( next[t].provedL ) );
				}
			}
		}
		memcpy( line.taps, next, sizeof( line.taps ) );
		line.numTaps = numKept;
	}
	// the proofs: a fresh line's never-proved taps, every held line's never-proved taps, the stale ones by turns
	int freshLine = -1;
	for( int i = 0; i < SND_MIX_SOURCE_LINES && freshLine < 0; i++ )
	{
		freshLine = sourceLines[i].fresh ? i : -1;
	}
	//puncho - TE8 r1 (AXTE8-O-4): each line's turn read once, at pass 2's start, so its stale taps are proved from it in turn
	int turnAt[SND_MIX_SOURCE_LINES];
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		turnAt[i] = sourceLines[i].turn;
	}
	for( int pass = 0; pass < 3; pass++ )
	{
		const int budget = pass == 0 ? REVERB_SOURCE_FRESH_TRACES : REVERB_SOURCE_TRACES;
		for( int k = 0; k < SND_MIX_SOURCE_PROVED * SND_MIX_SOURCE_LINES; k++ )
		{
			// pass 0: the fresh line alone, in tap order; pass 1: each line in turn, in tap order; pass 2: line by line, each from its turn
			const int i = pass == 0 ? freshLine : k % SND_MIX_SOURCE_LINES;
			if( i < 0 || ( pass == 0 && k >= SND_MIX_SOURCE_PROVED ) )
			{
				break;
			}
			reverbSourceLine_t& line = sourceLines[i];
			const int slot = pass == 0 ? k : k / SND_MIX_SOURCE_LINES;
			if( line.state != REVERB_SOURCE_HELD || !line.heard || slot >= line.numTaps )
			{
				continue;
			}
			const int t = pass == 2 ? ( turnAt[i] + slot ) % line.numTaps : slot;
			reverbSourceTap_t& tap = line.taps[t];
			const bool stale = tap.verdict == 0 || memcmp( tap.provedS, line.note.origin, sizeof( tap.provedS ) ) != 0 ||
							   memcmp( tap.provedL, sourceL, sizeof( tap.provedL ) ) != 0;
			if( !stale || ( pass < 2 && tap.verdict != 0 ) || ( pass == 2 && tap.verdict == 0 ) )
			{
				continue;
			}
			const sndBakeEchoPlane_t& plane = planes[tap.plane];
			const double p[4] = { plane.normal[0], plane.normal[1], plane.normal[2], plane.dist };
			const double S[3] = { line.note.origin[0], line.note.origin[1], line.note.origin[2] };
			double image[3], X[3], d = 0.0, side = 0.0;
			if( !SndMixSource_Foot( p, S, at, image, X, &d, &side ) )
			{
				continue;
			}
			const double r = sqrt( ( S[0] - at[0] ) * ( S[0] - at[0] ) + ( S[1] - at[1] ) * ( S[1] - at[1] ) + ( S[2] - at[2] ) * ( S[2] - at[2] ) );
			const double delay = ( d - r ) * SND_MIX_EARLY_METRES / SND_MIX_EARLY_SPEED * SND_MIX_EARLY_RATE;
			if( !( delay > SND_MIX_EARLY_FLOOR ) || delay > SND_MIX_EARLY_MAX_DELAY )
			{
				continue;		// it cannot play here: not traced
			}
			if( sourceTraces + 3 > REVERB_SOURCE_TRACES || ( pass == 0 && line.traced + 3 > budget ) )
			{
				break;
			}
			const int before = sourceTraces;
			tap.verdict = Reverb_SourceProof( p, S, at, acoustics, &sourceTraces );
			line.traced += sourceTraces - before;
			memcpy( tap.provedS, line.note.origin, sizeof( tap.provedS ) );
			memcpy( tap.provedL, sourceL, sizeof( tap.provedL ) );
			if( pass == 2 )
			{
				line.turn = ( t + 1 ) % line.numTaps;
			}
		}
	}
	sourceTraceSum += sourceTraces;		//puncho - TE8 r1 (AXTE8-P-4)
	sourceTraceUpdates++;
	// the fill, the share and the print
	float facing[3][3];
	for( int k = 0; k < 3; k++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			facing[k][j] = world->listener.axis[k][j];
		}
	}
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		reverbSourceLine_t& line = sourceLines[i];
		if( line.state == REVERB_SOURCE_FREE )
		{
			continue;
		}
		if( line.heard )
		{
			const double S[3] = { line.note.origin[0], line.note.origin[1], line.note.origin[2] };
			sndMixSourceIn_t in[SND_MIX_SOURCE_PROVED];
			memset( in, 0, sizeof( in ) );
			for( int t = 0; t < line.numTaps; t++ )
			{
				const sndBakeEchoPlane_t& plane = planes[line.taps[t].plane];
				const sndBakeEchoTap_t& tap = allTaps[line.taps[t].tap];
				in[t].plane[0] = plane.normal[0];
				in[t].plane[1] = plane.normal[1];
				in[t].plane[2] = plane.normal[2];
				in[t].plane[3] = plane.dist;
				for( int b = 0; b < 3; b++ )
				{
					in[t].energy[b] = tap.energy[b];
				}
				in[t].length = tap.length;
				in[t].key = ( unsigned int )line.taps[t].plane + 1u;
				in[t].valid = line.taps[t].verdict == REVERB_SOURCE_CLEAR ? 1 : 0;
				// the dry this sound plays at the tap's path (the energy law's I T at d with no wall loss, held as DryTarget holds the
				// dry), the ear's share toward its image, over its own send as published
				//puncho - TE8 r1 (AXTE8-P-3): for a clear tap only (the fill reads no other tap's dryOverSend)
				double image[3], X[3], d = 0.0, side = 0.0;
				if( !in[t].valid || !SndMixSource_Foot( in[t].plane, S, at, image, X, &d, &side ) || !( line.note.send > 0.0f ) )
				{
					continue;
				}
				sndDistanceEval_t law;
				if( !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, line.note.law, d * SND_MIX_EARLY_METRES, false, law, false ) || law.exactZero )
				{
					continue;
				}
				double dry = pow( 2.0, ( line.note.shaderDb + 6.0 * log2( law.amplitude ) ) / 6.0 );
				dry = !line.note.unclamped && dry > 1.0 ? 1.0 : dry;
				const double toward[3] = { image[0] - at[0], image[1] - at[1], image[2] - at[2] };
				const double rel[2] = { facing[0][0] * toward[0] + facing[0][1] * toward[1] + facing[0][2] * toward[2],
										facing[1][0] * toward[0] + facing[1][1] * toward[1] + facing[1][2] * toward[2]
									  };
				const double ratio = dry * sqrt( SndMixSource_EarPan( rel, line.note.innerUnits ) ) / line.note.send;
				in[t].dryOverSend = ratio <= DBL_MAX ? ratio : 0.0;
			}
			Reverb_MakeEchoBands();		// made at the load; a fallback that never runs
			//puncho - CR45 (R10): sigma and the hold on one footing, the send before the source tap's fall: the taps' gains are over
			// the published send (F cancels in their level, 3500's divide), so P's sum is taken at it too, ( scoreSend / send )^2
			// up. A held line's level and the kappa cut then stay where they were without the fall; no fall: roomSum itself
			const double lineSum = ( line.note.scoreSend > line.note.send && line.note.send > 0.0f ) ?
								   roomSum * ( ( double )line.note.scoreSend / line.note.send ) * ( ( double )line.note.scoreSend / line.note.send ) : roomSum;
			SndMixSource_Fill( in, line.numTaps, S, at, facing, dMin, hold, lineSum, reverbEchoBands, line.out, line.info );
			//puncho - TE8 r1 (AXTE8-P-1, DR-765: (a')): the strongest SND_MIX_SOURCE_TAPS playing taps carried; past them a tap is
			// filled again as not valid, so sigma and the hold count what the line plays (none dropped: the fill stands as made)
			if( SndMixSource_Carry( in, line.numTaps, line.info, line.carried ) < line.info.playing )
			{
				for( int t = 0; t < line.numTaps; t++ )
				{
					in[t].valid = in[t].valid && line.carried[t] ? 1 : 0;
				}
				SndMixSource_Fill( in, line.numTaps, S, at, facing, dMin, hold, lineSum, reverbEchoBands, line.out, line.info );
			}
			line.hold = ( float )hold;
		}
		// DR-763's share: toward sigma held / h where a held sound's taps play, else 0
		const float target = line.state == REVERB_SOURCE_HELD && line.heard && line.info.playing > 0 && line.hold > 0.0f ?
							 ( float )( line.info.held / line.hold ) : 0.0f;
		const float up = dt / REVERB_SOURCE_RISE_MS, down = dt / REVERB_SOURCE_FALL_MS;
		line.s = target > line.s ? ( line.s + up < target ? line.s + up : target ) : ( line.s - down > target ? line.s - down : target );
		line.s = line.s > 1.0f ? 1.0f : line.s < 0.0f ? 0.0f : line.s;
		if( s_acousticRoomDebug.GetInteger() != 0 && ( line.serial != line.printSerial || line.info.playing != line.printPlaying ) )
		{
			line.printSerial = line.serial;
			line.printPlaying = line.info.playing;
			common->Printf( "source echoes: line %d serial %u %s, emitter %d channel %d (%s) at %.0f %.0f %.0f: loss %.2f dB, u %.3f, %d taps, %d play "
							"(nearest %.1f ms), sigma %.3f held %.3f, s %.3f, traces %d\n", i, line.serial, line.state == REVERB_SOURCE_HELD ? "held" :
							"released", line.note.emitterIndex, line.note.channel, line.note.shader != NULL ? line.note.shader : "", line.note.origin[0],
							line.note.origin[1], line.note.origin[2], line.note.lossDb, line.u, line.numTaps, line.info.playing, line.info.nearest >= 0.0 ?
							line.info.nearest * 1000.0 / SND_MIX_EARLY_RATE : -1.0, line.info.sigma, line.info.held, line.s, line.traced );
		}
		if( line.state == REVERB_SOURCE_RELEASED && line.s <= 0.0f )
		{
			const unsigned int serial = line.serial;
			memset( &line, 0, sizeof( line ) );
			line.printSerial = serial;		// so the next holder of this line prints
		}
	}
	numSourceNotes = 0;
}

// TE8 (step 3): line i's record. q = s u^2 h (DR-763: ( u fade )^2 sigma held, s being fade^2 sigma held / h, slewed); an unheard
// holder's line keeps its taps and falling share but no voice (none feeds it: its voice may be another sound's by now)
bool idSoundReverb::SourceEcho( const int i, sndMixSource_t& out, const void** voice ) const
{
	memset( &out, 0, sizeof( out ) );
	*voice = NULL;
	if( i < 0 || i >= SND_MIX_SOURCE_LINES || sourceLines[i].state == REVERB_SOURCE_FREE || sourceLines[i].serial == 0 )
	{
		return false;
	}
	const reverbSourceLine_t& line = sourceLines[i];
	out.serial = line.serial;
	out.u = line.u;
	out.hold = line.hold;
	out.sigma = ( float )line.info.held;
	out.q = SndMixSource_Q( line.s * line.u * line.u * line.hold, line.u, line.hold );
	//puncho - NPB: (B5) the lines' level times E's glided weight (e_E, the last 0.5 s's fade, the rise): q is energy, so its square
	if( placeOn && echoE >= 0 )
	{
		const float level = EchoFactor();
		out.q *= level * level;
	}
	//puncho - TE8 r1 (AXTE8-P-1): SND_MIX_SOURCE_TAPS of the line's taps, the playing ones first (the carried: SndMixSource_Carry), then
	// silent ones in kept order while room remains (a tap gone silent keeps its key and glides to 0, as before)
	int numOut = 0;
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int t = 0; t < line.numTaps && numOut < SND_MIX_SOURCE_TAPS; t++ )
		{
			const sndMixEarlyTap_t& tap = line.out[t];
			const bool plays = tap.gain[0][0] != 0.0f || tap.gain[0][1] != 0.0f || tap.gain[0][2] != 0.0f || tap.gain[1][0] != 0.0f ||
							   tap.gain[1][1] != 0.0f || tap.gain[1][2] != 0.0f;
			if( plays == ( pass == 0 ) )
			{
				out.taps[numOut++] = tap;
			}
		}
	}
	out.numTaps = ( unsigned char )numOut;
	out.glide = echoSet.glide;
	*voice = line.heard ? line.note.voice : NULL;
	return true;
}

// listSourceEchoes: each line as the last update left it, field by field (the rig's comparison with te8/oracle/source.py)
void idSoundReverb::ListSourceEchoes() const
{
	//puncho - TE8 r1 (AXTE8-P-4): and the traces and updates since the lines were last freed (a walk's record)
	//puncho - CR3 r5 (AXG-C-5): the record's counts 64-bit
	common->Printf( "listSourceEchoes: s_acousticSourceEchoes %d, P %d, L %.3f %.3f %.3f, traces %d, refill %.4f; %lld traces over %lld updates\n",
					s_acousticSourceEchoes.GetInteger(), echoRoom, sourceL[0], sourceL[1], sourceL[2], sourceTraces, echoSet.refill, sourceTraceSum,
					sourceTraceUpdates );
	for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		const reverbSourceLine_t& line = sourceLines[i];
		if( line.state == REVERB_SOURCE_FREE )
		{
			continue;
		}
		const float w = SndVoice_EchoWeight( SndVoice_EchoQ( line.note.echoWeight ) );
		const float q = SndMixSource_Q( line.s * line.u * line.u * line.hold, line.u, line.hold );
		const float wEff = SndMixSource_Weight( w, line.u, q, line.hold );
		const float a = echoSet.refill;
		const float qRoot = line.info.held > 0.0 ? q : 0.0f;	//puncho - TE8 r1 (DR-765's split): the root takes q only while a tap plays
		common->Printf( "source line %d serial %u %s%s: emitter %d channel %d (%s) S %.3f %.3f %.3f loss %.3f u %.5f send %.6f shader %.3f dB "
						"unclamped %d inner %.2f w %.5f w_eff %.5f q %.9g s %.5f h %.3f radicand %.4f; %d taps, %d play, sigma %.9g held %.9g, traced %d\n", i,
						line.serial, line.state == REVERB_SOURCE_HELD ? "held" : "released", line.heard ? "" : " (unheard)", line.note.emitterIndex,
						line.note.channel, line.note.shader != NULL ? line.note.shader : "", line.note.origin[0], line.note.origin[1], line.note.origin[2],
						line.note.lossDb, line.u, line.note.send, line.note.shaderDb, line.note.unclamped, line.note.innerUnits, w, wEff, q, line.s, line.hold,
						1.0f + 2.0f * wEff * wEff * a + wEff * wEff * a * a - qRoot, line.numTaps, line.info.playing, line.info.sigma, line.info.held, line.traced );
		for( int t = 0; t < line.numTaps; t++ )
		{
			const sndMixEarlyTap_t& out = line.out[t];
			const bool here = memcmp( line.taps[t].provedS, line.note.origin, sizeof( line.taps[t].provedS ) ) == 0 &&
							  memcmp( line.taps[t].provedL, sourceL, sizeof( line.taps[t].provedL ) ) == 0;
			common->Printf( "source tap %d %d: plane %d tap %d key %u verdict %d%s delay %.4f gains %.7g %.7g %.7g %.7g %.7g %.7g\n", i, t, line.taps[t].plane,
							line.taps[t].tap, out.key, line.taps[t].verdict, line.taps[t].verdict != 0 && !here ? " (stale)" : "", out.delay, out.gain[0][0],
							out.gain[0][1], out.gain[0][2], out.gain[1][0], out.gain[1][1], out.gain[1][2] );
		}
	}
}

CONSOLE_COMMAND( listSourceEchoes, "the source echoes' lines (s_acousticSourceEchoes): holders, taps, verdicts, gains", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		common->Printf( "listSourceEchoes: no playing sound world\n" );
		return;
	}
	w->reverb.ListSourceEchoes();
}
//puncho end

float idSoundReverb::ZoneRouteEnergy( const int zoneIndex ) const
{
	if( zoneIndex < 0 || zoneIndex >= numRoomZones )
	{
		return 0.0f;
	}
	if( zoneIndex == physicalZone )
	{
		return 1.0f;
	}
	//puncho - R3b3 round 3 (U1, DR-574): on an ordinary crossing the room P left takes the last preparation's unity
	// until a preparation resolves its foreign route, so its sources keep their power and admission through the update
	// before it; Update's cut or arm clears roomPrepP (a teleport keeps the rule below)
	if( zoneIndex == roomPrepP )
	{
		return 1.0f;
	}
	const reverbRoomTrack_t& r = roomTracks[zoneIndex];
	//puncho - R3b3 round 2 (AXR3b3S-4): a track resolved by either kind
	if( ( r.lastResolvedSerial == 0 && r.fedSerial == 0 ) || !r.levelDb.valid )
	{
		return 0.0f;
	}
	return r.routeEnergy;
}

//puncho start - CR45 (CR4, CR5; R3 to R9, R13; DR-793, DR-794)
/*
========================
idSoundReverb::NoteRoomExit

R3: from the preparation, a switch on, right after zone's route resolved (a listed room's or the shadow pass's): its exit
as RouteExit reads it, its held share, stamped with this serial (never 0) and P. A route with no exit leaves the last one
========================
*/
void idSoundReverb::NoteRoomExit( const int zone, const sndRouteOut_t& route, const int P )
{
	sndRouteExit_t exit;
	if( roomExits == NULL || world->occlusion == NULL || zone < 0 || zone >= numRoomZones || P < 0 || P >= numRoomZones || roomSerial == 0 ||
			!world->occlusion->RouteExit( zone, route, P, exit ) )
	{
		return;
	}
	reverbRoomExit_t& e = roomExits[zone];
	e.exit = exit;
	e.share = SndRoomCouple_Own( exit.areaM2, roomAbsorb[zone] );
	e.P = P;
	e.serial = roomSerial;
}

/*
========================
idSoundReverb::RoomCouple

One channel's targets in the emitter pass, from the exits the last preparation made (the order ZoneRouteEnergy has).
zone the sound's room, own zone == P, origin units, directM metres. The source tap's fall (CR5): in its own room at d, in
another at the metres to that room's exit point (straight to him with no exit read). R3: an exit is this P's when made
by the last preparation, for this P, since roomExitsFrom; else R4's fallback, the room's last exit, its smallest exit, or
the fixed share. share: the coupled tap's (law 1: c = min( 1, m sqrt( s^2 F_Z^2 + n ) ), n only from an exit made for
this P, R7: the sound's metres to its winding; law 0: the fixed share stays and the coupled fall takes F_Z). The coupled
fall: P's from its entry (an exit made for this P alone; 1 in a fallback). R13: the exit read once, r^2 once, a root only
where a fall takes r
========================
*/
void idSoundReverb::RoomCouple( const int zone, const bool own, const idVec3& origin, const float directM, const bool share,
								sndRoomGainMemo_t& zoneMemo, sndRoomCouple_t& out ) const
{
	out.fallDb = 0.0f;
	out.share = -1.0f;
	out.coupledFallDb = 0.0f;
	out.rM = directM;
	out.kind = SND_ROOMEXIT_FIXED;
	const float f = roomFallScale;
	//puncho - CR45 r1 (F4, AXCR45B-N-6): the fixed share as read, held to [ 0, 1 ], 0 when not finite
	const float fixedRead = s_acousticRoomCoupled.GetFloat();
	const float fixed = ( SndRoomSend_Finite( fixedRead ) && fixedRead > 0.0f ) ? Min( fixedRead, 1.0f ) : 0.0f;
	if( roomExits == NULL || zone < 0 || zone >= numRoomZones )
	{
		out.share = ( roomCoupleLaw != 0 && share ) ? fixed : -1.0f;
		return;
	}
	if( own )
	{
		out.kind = SND_ROOMEXIT_FRESH;		//puncho - CR45 r1 (F1): the sound's own room reads no exit: its value is current
		out.fallDb = SndRoomFall_Db( directM, roomInvT[zone], f );
		return;
	}
	//puncho - CR45 r1 (F1, AXCR45B-O-3, -C-1, -N-4): the exit by SndRoomExit_Kind (never one from before roomExitsFrom), its point
	// giving r only when made for this P; F3 (AXCR45B-O-2): r^2 once, its root where the fall or n's bound takes it
	const int P = physicalZone;
	const reverbRoomExit_t& e = roomExits[zone];
	const int exitKind = SndRoomExit_Kind( e.serial, roomPrepSerial, roomExitsFrom, e.P, P, roomExitMinM2[zone] > 0.0f );
	const bool fresh = ( exitKind == SND_ROOMEXIT_FRESH );
	const float s = ( exitKind == SND_ROOMEXIT_FRESH || exitKind == SND_ROOMEXIT_LAST ) ? e.share :
					( ( exitKind == SND_ROOMEXIT_SMALLEST ) ? SndRoomCouple_Own( roomExitMinM2[zone], roomAbsorb[zone] ) : 0.0f );
	out.kind = ( s > 0.0f ) ? exitKind : SND_ROOMEXIT_FIXED;		// R9: a guard's room takes the fixed share
	const bool law1 = share && roomCoupleLaw != 0 && out.kind != SND_ROOMEXIT_FIXED;
	float rUnits = -1.0f;
	if( SndRoomExit_PointGivesR( exitKind, e.P, P ) && ( f > 0.0f || ( law1 && fresh ) ) )
	{
		const float d[3] = { origin.x - e.exit.point[0], origin.y - e.exit.point[1], origin.z - e.exit.point[2] };
		rUnits = sqrtf( d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
		out.rM = ( f > 0.0f ) ? rUnits * SND_ROOM_UNITS_TO_M : directM;
	}
	const float zoneFallDb = SndRoomFall_Db( out.rM, roomInvT[zone], f );
	out.fallDb = zoneFallDb;
	if( !share )
	{
		return;
	}
	const float entryFallDb = fresh ? SndRoomFall_Db( e.exit.entryM, roomInvT[P], f ) : 0.0f;
	if( roomCoupleLaw == 0 )
	{
		out.coupledFallDb = zoneFallDb + entryFallDb;		// the fixed share at the sound room's exit, then P's from its entry
		return;
	}
	out.coupledFallDb = entryFallDb;
	const float zoneFall = 1.0f - SndRoomGain_Cut( zoneMemo, zoneFallDb );		//puncho - CR45 r1 (F3): F_Z's one exp, when it moves
	if( out.kind == SND_ROOMEXIT_FIXED )
	{
		out.share = Min( 1.0f, fixed * zoneFall );
		return;
	}
	float n = 0.0f;
	//puncho - CR45 r1 (F3, AXCR45B-O-2): the winding searched only where n's bound can move c by 0.05 dB
	if( fresh && world->occlusion != NULL && rUnits >= 0.0f &&
			SndRoomCouple_NearCounts( e.exit.areaM2, rUnits, e.exit.radius, SND_ROOM_UNITS_TO_M, s, zoneFall ) )
	{
		const float r2 = world->occlusion->ExitDistanceSq( e.exit.edge, origin.ToFloatPtr() );
		n = ( r2 >= 0.0f ) ? SndRoomCouple_Near( e.exit.areaM2, r2 * ( SND_ROOM_UNITS_TO_M * SND_ROOM_UNITS_TO_M ) ) : 0.0f;
	}
	out.share = SndRoomCouple_Share( s, zoneFall, n, roomCoupleScale );
}

/*
========================
idSoundReverb::RoomSpillCouple

//puncho - NPE: (NP-DESIGN r2 section 7) CR4/CR5 coupled expression for an own-room (P) sound spilling
out through spillEdge into spillRoom. Kept separate from the own tap's Barron fall so own and spill
each reflect their true distances (r_direct vs r_to_opening).
========================
*/
void idSoundReverb::RoomSpillCouple( const idVec3& origin, sndRoomGainMemo_t& zoneMemo, sndRoomCouple_t& out, float& pathM ) const
{
	out.fallDb = 0.0f;
	out.share = -1.0f;
	out.coupledFallDb = 0.0f;
	out.rM = 0.0f;
	out.kind = SND_ROOMEXIT_FRESH;
	pathM = 0.0f;
	const int P = physicalZone;
	if( !spillOn || spillRoom < 0 || spillEdge < 0 || P < 0 || P >= numRoomZones || roomInvT == NULL )
	{
		return;
	}
	const float d[3] = { origin.x - spillPoint[0], origin.y - spillPoint[1], origin.z - spillPoint[2] };
	const float rUnits = sqrtf( d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
	const float rM = rUnits * SND_ROOM_UNITS_TO_M;
	out.rM = rM;
	pathM = rM + spillListenerM;
	const float f = roomFallScale;
	const float zoneFallDb = SndRoomFall_Db( rM, roomInvT[P], f );
	const float fixedRead = s_acousticRoomCoupled.GetFloat();
	const float fixed = ( SndRoomSend_Finite( fixedRead ) && fixedRead > 0.0f ) ? Min( fixedRead, 1.0f ) : 0.0f;
	if( roomCoupleLaw == 0 )
	{
		out.coupledFallDb = zoneFallDb;
		return;
	}
	const float zoneFall = 1.0f - SndRoomGain_Cut( zoneMemo, zoneFallDb );
	if( !( spillShareOwn > 0.0f ) )
	{
		out.share = Min( 1.0f, fixed * zoneFall );
		return;
	}
	float n = 0.0f;
	if( world != NULL && world->occlusion != NULL &&
			SndRoomCouple_NearCounts( spillAreaM2, rUnits, spillRadius, SND_ROOM_UNITS_TO_M, spillShareOwn, zoneFall ) )
	{
		const float r2 = world->occlusion->ExitDistanceSq( -2 - spillEdge, origin.ToFloatPtr() );
		n = ( r2 >= 0.0f ) ? SndRoomCouple_Near( spillAreaM2, r2 * ( SND_ROOM_UNITS_TO_M * SND_ROOM_UNITS_TO_M ) ) : 0.0f;
	}
	out.share = SndRoomCouple_Share( spillShareOwn, zoneFall, n, roomCoupleScale );
}
//puncho end

int idSoundReverb::PhysicalZone() const
{
	return physicalZone;
}

//puncho - TE2 (the TE2 row): UpdateListenerPlace's probe rule (its guards, Reverb_FirstClearProbe) without its memo or its
// switch, for s_acousticsShow 64 only: up to SND_ROOM_TAKE_PROBES traces a call
int idSoundReverb::ListenerProbe( const idVec3& L )
{
	const int P = ( physicalZone >= 0 && physicalZone < numRoomZones ) ? physicalZone : -1;
	if( P < 0 || acoustics == NULL || collisionModelManager == NULL || collisionModelManager->GetNumModels() <= 0
			|| !SndFloatsFinite( L.ToFloatPtr(), ( int )sizeof( L ) ) )
	{
		return -1;
	}
	//puncho - TE2r1: AXTE2P-3: the same room from the same point (bit for bit) has the same answer: PB5's memo, else the
	// echoes' (UpdateListenerEchoes'), which a trace here fills
	if( placeSegmentRoom == P && memcmp( placeSegmentL, L.ToFloatPtr(), sizeof( placeSegmentL ) ) == 0 )
	{
		return placeSegmentProbe;
	}
	if( echoSegmentRoom != P || memcmp( echoSegmentL, L.ToFloatPtr(), sizeof( echoSegmentL ) ) != 0 )
	{
		echoSegmentProbe = Reverb_FirstClearProbe( acoustics, P, L );
		echoSegmentRoom = P;
		memcpy( echoSegmentL, L.ToFloatPtr(), sizeof( echoSegmentL ) );
	}
	return echoSegmentProbe;
}

/*
========================
idSoundReverb::ResetRooms

R-R3-77, from the hardware's Init (s_restart, a lost device): P -1, every track, output, cached want and decision
cleared; B2's stored validity is the map's and stays. No preparation until the next update gives a serial
========================
*/
void idSoundReverb::ResetRooms()
{
	physicalZone = -1;
	SndRoomPlace_ListenerForget( placeListener );	//puncho - PB5: the next listener place snaps (its segment answer kept: the map's)
	//puncho - TE3: the next update makes a new set (its segment answer kept)
	//puncho - TE3r1: AXTE3P-1: the set dropped whole and the print reset, so s_acousticRoomDebug prints after s_restart
	ForgetEchoes();
	FreeSourceEchoes();		//puncho - TE8: and the source lines
	echoPrintRoom = -1;
	echoPrintProbe = -1;
	roomPrepP = -1;		//puncho - R3b3 round 3 (U1)
	//puncho - NPB: no echo room (its glides snap at the next update), every place made again, the listener's label too
	echoE = -1;
	placeStamp = ( placeStamp + 1u != 0u ) ? placeStamp + 1u : 1u;
	placeLRoom = -1;
	numPlaceLEdges = 0;		//puncho - NPB r1
	placeCrossEdge = -1;
	ClearSpillTarget();
	numLiveRooms = 0;
	memset( spillG, 0, sizeof( spillG ) );
	numRoomWants = 0;
	roomSnapAll = false;
	roomPrepSerial = roomSerial;
	memset( roomPubIdentity, 0, sizeof( roomPubIdentity ) );	//puncho - R3b1 (R-R3-41)
	if( world != NULL && world->occlusion != NULL )
	{
		SndRoomShadow_Clear( world->occlusion->RoomShadow() );	//puncho - R3b2 round 3 (AXR3b2S2-1): no shadow energy
		world->occlusion->ForgetRoomRoutes();	//puncho - PB3r1 (AXPB3M-1): no room flood or route memo of before the reset
	}
	roomCandSerial = 0;
	roomCandFrozen = false;
	//puncho - R3b1 round 3 (AXR3b1S2-2): no old head or level step printable after a reset, a failed reopen too
	SndRoomCap_Invalidate( roomCapCount, roomCapTruncated, roomCapStepsPending,
						   ( roomCapHead != NULL ) ? &roomCapHead->u[RSH_U_ROOM_SERIAL] : NULL );
	if( roomTables == NULL )
	{
		return;
	}
	memset( roomTracks, 0, ( size_t )numRoomZones * sizeof( reverbRoomTrack_t ) );
	memset( roomExits, 0, ( size_t )numRoomZones * sizeof( reverbRoomExit_t ) );	//puncho - CR45 (R3): none made; A, 1 / T, the smallest stay
	for( int z = 0; z < numRoomZones; z++ )
	{
		roomOuts[z] = NULL;
	}
	//puncho - R3b1 round 2b (AXR3b1S-7): no level readable from here; OnCarrierReacquired's epoch event and level pass,
	// which the hardware's Init reaches only after the device and the mixer open, refill them
	SndRoomLevels_Invalidate( roomLevels, numRoomZones );
#if defined( SND_ROOM_EVIDENCE )
	memset( roomCapture, 0, sizeof( *roomCapture ) );
#endif
}

void idSoundReverb::NoteRoomSend( const int slot, const int lastLiveP )
{
#if defined( SND_ROOM_EVIDENCE )
	// the first publication after a preparation is its update's own
	if( roomCapture != NULL && roomCapture->serial != 0 && roomCapture->serial == roomPrepSerial && !roomCapture->sent )
	{
		roomCapture->sent = 1;
		roomCapture->sendSlot = slot;
		roomCapture->lastLivePAfter = lastLiveP;
	}
#else
	( void )slot;
	( void )lastLiveP;
#endif
}

bool idSoundReverb::GetRoomTrackView( const int zoneIndex, float& levelDb, float& alphaDeg, float& rho ) const
{
	//puncho - R3b3 round 2 (AXR3b3S-4): a track resolved by either kind
	if( zoneIndex < 0 || zoneIndex >= numRoomZones || ( roomTracks[zoneIndex].lastResolvedSerial == 0 && roomTracks[zoneIndex].fedSerial == 0 ) )
	{
		return false;
	}
	const reverbRoomTrack_t& r = roomTracks[zoneIndex];
	levelDb = ( zoneIndex == physicalZone ) ? 0.0f : ( r.levelDb.valid ? r.levelDb.value : SND_ROOM_SILENT_DB );
	alphaDeg = r.track.hasHeld ? RAD2DEG( r.track.heldAlpha ) : 0.0f;	// AXR3a3S-7: the width encoded; 0 own only
	rho = r.track.rho;
	return true;
}

#if defined( SND_ROOM_EVIDENCE )
static void Reverb_Add( char* line, const int size, int& used, const char* fmt, ... )
{
	va_list argptr;
	va_start( argptr, fmt );
	const int wrote = idStr::vsnPrintf( line + used, size - used, fmt, argptr );
	va_end( argptr );
	used = ( wrote < 0 || used + wrote >= size ) ? size - 1 : used + wrote;
}

// floats as %.9g with their bits, as the route dump prints them
static void Reverb_AddFloats( char* line, const int size, int& used, const float* v, const int count )
{
	for( int i = 0; i < count; i++ )
	{
		unsigned int bits;
		memcpy( &bits, &v[i], sizeof( bits ) );
		Reverb_Add( line, size, used, " %.9g %08x", v[i], bits );
	}
}

static void Reverb_AddTrack( char* line, const int size, int& used, const sndRoomTrack_t& t )
{
	Reverb_Add( line, size, used, " serial %u hasHeld %d resolved %d snapped %d pad %d", t.serial, t.hasHeld, t.resolved, t.snapped, t.pad );
	Reverb_AddFloats( line, size, used, t.heldDir, 3 );
	const float values[4] = { t.heldAlpha, t.rho, t.corrEarlyDb, t.corrLateDb };
	Reverb_AddFloats( line, size, used, values, 4 );
	Reverb_Add( line, size, used, " last %d", t.last.snapped );
	Reverb_AddFloats( line, size, used, &t.last.early, 3 );
	Reverb_AddFloats( line, size, used, &t.last.encode[0][0], 8 );
}
#endif

/*
========================
idSoundReverb::ListRoomTracks

R-R3-87 (not retail), s_listRoomTracks: the last preparation, its header first ("prep 1 serial <n>"), every float
%.9g with its bits; TOOLS/conv/roomroute --tracks reads it. format 2 (round 2): the snapshot's flood generation, and
the zone line's last route and coefficient before the resolution (round 1's captures print generation -1, no format)
========================
*/
void idSoundReverb::ListRoomTracks() const
{
#if defined( SND_ROOM_EVIDENCE )
	if( roomCapture == NULL || roomCapture->serial == 0 )
	{
		common->Printf( "s_listRoomTracks: no preparation on this map\n" );
		return;
	}
	const reverbRoomCapture_t& c = *roomCapture;
	char line[2048];
	int used = 0;
	Reverb_Add( line, sizeof( line ), used, "prep 1 serial %u map %u generation %u count %u us %u maxUs %u listed %d records %d truncated %d "
				"format 2", c.serial, c.mapSerial, c.generation, c.count, c.prepUs, c.maxUs, c.listed, c.records, c.listed > c.records ? 1 : 0 );
	common->Printf( "%s\n", line );
	used = 0;
	Reverb_Add( line, sizeof( line ), used, "prep head serial %u P %d own %d candidate %d lastLiveP %d usable %d decode %d suit %d snapAll %d "
				"pFailed %d valid %d %d live %d", c.serial, c.P, c.own, c.candidate, c.lastLiveP, c.usableSlots, c.decode, c.suit,
				c.snapAll, c.pFailed, c.pValid[0], c.pValid[1], c.numLive );
	for( int i = 0; i < c.numLive; i++ )
	{
		Reverb_Add( line, sizeof( line ), used, " %d", c.liveZones[i] );
	}
	common->Printf( "%s\n", line );
	used = 0;
	Reverb_Add( line, sizeof( line ), used, "prep parms serial %u", c.serial );
	Reverb_AddFloats( line, sizeof( line ), used, c.values, 7 );
	Reverb_AddFloats( line, sizeof( line ), used, c.parms, 12 );
	Reverb_AddFloats( line, sizeof( line ), used, c.targetDb, 2 );
	Reverb_AddFloats( line, sizeof( line ), used, c.recordDb, 2 );
	common->Printf( "%s\n", line );
	if( c.exitsOn != 0 )
	{
		//puncho - CR45 (R14): the switches the preparation latched, only while one was on
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep exit serial %u parms law scale fall", c.serial );
		Reverb_AddFloats( line, sizeof( line ), used, c.exitParms, 3 );
		common->Printf( "%s\n", line );
	}
	for( int i = 0; i < c.records; i++ )
	{
		const reverbRoomRecord_t& r = roomRecords[i];
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep zone serial %u index %d zone %d isP %d isOwn %d snap %d hasHeld %d candidates %d result %d",
					c.serial, i, r.zone, r.isP, r.isOwn, r.snap, r.hasHeldIn, r.numCandidates, r.result );
		Reverb_AddFloats( line, sizeof( line ), used, &r.collected, 1 );
		Reverb_AddFloats( line, sizeof( line ), used, &r.range, 1 );
		Reverb_AddFloats( line, sizeof( line ), used, r.heldDirIn, 3 );
		Reverb_Add( line, sizeof( line ), used, " last %d", r.lastValidIn );
		Reverb_AddFloats( line, sizeof( line ), used, &r.lastLengthIn, 1 );
		Reverb_Add( line, sizeof( line ), used, " coef" );
		Reverb_AddFloats( line, sizeof( line ), used, &r.coefIn, 1 );
		common->Printf( "%s\n", line );
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep route serial %u index %d valid %d groups %d label %d rootEdge %d", c.serial, i,
					r.route.valid, r.route.numGroups, r.route.label, r.route.rootEdge );
		Reverb_AddFloats( line, sizeof( line ), used, &r.route.length, 1 );
		Reverb_AddFloats( line, sizeof( line ), used, r.route.energy, 3 );
		Reverb_AddFloats( line, sizeof( line ), used, r.route.target, 3 );
		Reverb_AddFloats( line, sizeof( line ), used, &r.route.alpha, 1 );
		common->Printf( "%s\n", line );
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep smooth serial %u index %d", c.serial, i );
		for( int b = 0; b < 2; b++ )
		{
			for( int k = 0; k < 5; k++ )
			{
				Reverb_Add( line, sizeof( line ), used, " %d", r.smooth[b][k].valid ? 1 : 0 );
				Reverb_AddFloats( line, sizeof( line ), used, &r.smooth[b][k].value, 1 );
			}
		}
		common->Printf( "%s\n", line );
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep track0 serial %u index %d", c.serial, i );
		Reverb_AddTrack( line, sizeof( line ), used, r.before );
		common->Printf( "%s\n", line );
		used = 0;
		const sndRoomTrackIn_t& s = r.in;
		Reverb_Add( line, sizeof( line ), used, "prep stepin serial %u index %d serial %u flags %d %d %d %d %d %d decode %d", c.serial, i,
					s.serial, s.isP, s.isOwn, s.snap, s.routeValid, s.earlyValid, s.lateValid, s.decode );
		const float values[11] = { s.dtMs, s.glideMs, s.point[0], s.point[1], s.point[2], s.alpha, s.levelDb, s.coef, s.suitCoef,
								   s.corrEarlyTargetDb, s.corrLateTargetDb };
		Reverb_AddFloats( line, sizeof( line ), used, values, 11 );
		Reverb_AddFloats( line, sizeof( line ), used, s.listener, 3 );
		Reverb_AddFloats( line, sizeof( line ), used, &s.axis[0][0], 9 );
		common->Printf( "%s\n", line );
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep track1 serial %u index %d", c.serial, i );
		Reverb_AddTrack( line, sizeof( line ), used, r.after );
		common->Printf( "%s\n", line );
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep out serial %u index %d snapped %d", c.serial, i, r.out.snapped );
		Reverb_AddFloats( line, sizeof( line ), used, &r.out.early, 3 );
		Reverb_AddFloats( line, sizeof( line ), used, &r.out.encode[0][0], 8 );
		common->Printf( "%s\n", line );
		//puncho start - CR45 (R14): only for a preparation that latched a switch on: the room's exit as it stands (made by this
		// preparation when made is 1), then sqrt( k ) raw, the held share, S, A, 1 / T, the entry's metres, the smallest exit,
		// the exit point and the smallest exit's held share
		if( c.exitsOn != 0 && r.zone >= 0 && r.zone < numRoomZones )
		{
			const reverbRoomExit_t& e = roomExits[r.zone];
			const float A = roomAbsorb[r.zone];
			const float raw = ( e.exit.areaM2 > 0.0f && A > 0.0f ) ? sqrtf( e.exit.areaM2 / ( e.exit.areaM2 + A ) ) : 0.0f;
			const float values[11] = { raw, e.share, e.exit.areaM2, A, roomInvT[r.zone], e.exit.entryM, roomExitMinM2[r.zone], e.exit.point[0],
									   e.exit.point[1], e.exit.point[2], SndRoomCouple_Own( roomExitMinM2[r.zone], A )
									 };
			used = 0;
			Reverb_Add( line, sizeof( line ), used, "prep exit serial %u index %d zone %d made %d at %u P %d edge %d", c.serial, i, r.zone,
						( e.serial == c.serial ) ? 1 : 0, e.serial, e.P, e.exit.edge );
			Reverb_AddFloats( line, sizeof( line ), used, values, 11 );
			common->Printf( "%s\n", line );
		}
		//puncho end
	}
	for( int i = 0; i < c.numWants; i++ )
	{
		const sndRoomWant_t& w = c.wants[i];
		used = 0;
		Reverb_Add( line, sizeof( line ), used, "prep want serial %u index %d zone %d kind %d", c.serial, i, w.zone, w.kind );
		Reverb_AddFloats( line, sizeof( line ), used, &w.score, 4 );
		Reverb_AddFloats( line, sizeof( line ), used, &w.encode[0][0], 8 );
		common->Printf( "%s\n", line );
	}
	common->Printf( "prep send serial %u sent %d slot %d lastLiveP %d\n", c.serial, c.sent, c.sendSlot, c.lastLivePAfter );
	common->Printf( "prep end serial %u records %d wants %d\n", c.serial, c.records, c.numWants );
#endif
}

//puncho start - R3b1 (R-R3-31, R-R3-33, R-R3-37, R-R3-40, R-R3-41): the room sends' adapters, main thread only
/*
========================
idSoundReverb::RoomEpochEvent

R-R3-41, at the begin hook, the end hook, the detach and OnCarrierReacquired: the epoch only grows and is never 0;
every cache made under the old one compares unequal. The publication identities and this serial's sums go with it
========================
*/
void idSoundReverb::RoomEpochEvent()
{
	roomEpoch = SndRoomEpoch_Next( roomEpoch );	// AXR3b1S-9: 0 for good at exhaustion, never a reused epoch
	memset( roomPubIdentity, 0, sizeof( roomPubIdentity ) );
	roomCandSerial = 0;
	roomCandFrozen = false;
	//puncho - R3b1 round 2b (AXR3b1S-6): the old snapshot invalid, the level steps that follow kept for the next head
	SndRoomCap_EpochEvent( roomCapCount, roomCapTruncated, roomCapStepsPending,
						   ( roomCapHead != NULL ) ? &roomCapHead->u[RSH_U_ROOM_SERIAL] : NULL );
}

/*
========================
idSoundReverb::RoomLevelPass

R-R3-31, C-R3-15: one SndRoomLevels_Step a zone under the current epoch. B2: GetZoneIR, then ReadStoredLevels, both
checked, the values passed only on success (no sample scan); B1: the record's estimate until a preparation finds the
pool's completed levels. The pool's map serial is not known here: 0, which B1's first preparation replaces
========================
*/
void idSoundReverb::RoomLevelPass()
{
	if( roomLevels == NULL || acoustics == NULL )
	{
		return;
	}
	const int kind = acoustics->GetIRBakeKind();
	const sndReverb_t* records = acoustics->GetZones();
	for( int z = 0; z < numRoomZones; z++ )
	{
		sndRoomLevelIn_t in;
		memset( &in, 0, sizeof( in ) );
		in.sourceEpoch = roomEpoch;
		in.zone = z;
		in.bakeKind = kind;
		in.recordEarlyDb = records[z].earlyDb;
		in.recordLateDb = records[z].lateDb;
		if( kind == SND_IR_BAKE_B2 )
		{
			sndIRStoredView_t view;
			sndIRLevel_t early, late;
			in.getterSuccess = acoustics->GetZoneIR( z, view ) && idSoundIRBuilder::ReadStoredLevels( view, early, late );
			if( in.getterSuccess )
			{
				in.early.db = early.db;
				in.early.silent = early.silent;
				in.early.offsetValid = early.offsetValid;
				in.late.db = late.db;
				in.late.silent = late.silent;
				in.late.offsetValid = late.offsetValid;
			}
		}
		RoomLevelStep( in, roomLevels[z] );
	}
}

// the shared step, with its before, input and after kept for the capture (R-R3-31's adapter evidence)
void idSoundReverb::RoomLevelStep( const sndRoomLevelIn_t& in, sndRoomLevelCache_t& cache )
{
	const sndRoomLevelCache_t before = cache;
	SndRoomLevels_Step( in, cache );
	if( roomCapEnabled && roomCapSteps != NULL )
	{
		if( roomCapCount[3] < SND_ROOMCAP_MAX_LEVEL_STEPS )
		{
			SndRoomCap_LevelStepPack( in, before, cache, roomCapSteps[roomCapCount[3]++] );
		}
		else
		{
			roomCapTruncated = true;
		}
	}
}

bool idSoundReverb::RoomEligible( const int zoneIndex ) const
{
	return roomCands != NULL && roomCandFrozen && zoneIndex >= 0 && zoneIndex < numRoomZones && roomCands[zoneIndex].serial == roomSerial &&
		   roomCands[zoneIndex].hasEligibleSource != 0;
}

/*
========================
idSoundReverb::RoomPrepareSends

From PrepareRooms, once a serial, after the zones are listed: B1's refresh through the pool's GetBuiltLevels for each
listed zone (at most one slot probe each; a completion this tick is seen by a later preparation), then the capture's
head fields known only here and one zone record for each zone with candidates
========================
*/
void idSoundReverb::RoomPrepareSends( const sndRoomPrepIn_t& in, const int listed )
{
	if( roomLevels != NULL && acoustics->GetIRBakeKind() == SND_IR_BAKE_B1 )
	{
		const sndReverb_t* records = acoustics->GetZones();
		for( int i = 0; i < listed; i++ )
		{
			const int z = roomList[i];
			sndRoomLevelIn_t step;
			memset( &step, 0, sizeof( step ) );
			step.mapSerial = in.mapSerial;
			step.sourceEpoch = roomEpoch;
			step.zone = z;
			step.bakeKind = SND_IR_BAKE_B1;
			step.recordEarlyDb = records[z].earlyDb;
			step.recordLateDb = records[z].lateDb;
			sndIRLevel_t early, late;
			unsigned int incarnation = 0;
			step.getterSuccess = in.pool != NULL && in.pool->GetBuiltLevels( in.mapSerial, z, early, late, &incarnation );
			if( step.getterSuccess )
			{
				step.incarnation = incarnation;
				step.early.db = early.db;
				step.early.silent = early.silent;
				step.early.offsetValid = early.offsetValid;
				step.late.db = late.db;
				step.late.silent = late.silent;
				step.late.offsetValid = late.offsetValid;
			}
			RoomLevelStep( step, roomLevels[z] );
		}
	}
	if( !roomCapEnabled || roomCapHead == NULL || roomCapHead->u[RSH_U_ROOM_SERIAL] != roomSerial )
	{
		return;
	}
	sndRoomCapHead_t& h = *roomCapHead;
	h.u[RSH_U_MAP_SERIAL] = in.mapSerial;
	for( int k = 0; k < roomCapCount[0]; k++ ) { roomCapCands[k].u[RSC_U_MAP_SERIAL] = in.mapSerial; } //puncho - R3b2: Req 1
	h.u[RSH_U_GENERATION] = world->occlusion->RouteGeneration();
	h.i[RSH_I_USABLE_SLOTS] = in.usableSlots;
	//puncho - R3b3 round 4 (AXR3b3S3-1): RSH_I_ROOM_PREPARED and RSH_I_BOOTSTRAP are the hardware tick's, written before
	// its zone guard and this function's guards (TickReverb), so a capture with no room tracks or no arm keeps them too
	h.i[RSH_I_P] = physicalZone;		// this preparation's P, OWN and candidate (Update wrote the lookup's before)
	h.i[RSH_I_OWN] = zone;
	h.i[RSH_I_CANDIDATE] = candidate;
	h.i[RSH_I_PREPARED] = 1;
	h.i[RSH_I_FROZEN] = roomCandFrozen ? 1 : 0;
	for( int z = 0; z < numRoomZones && roomCands != NULL; z++ )
	{
		const reverbRoomCandidate_t& c = roomCands[z];
		if( c.serial != roomSerial || c.count == 0 )
		{
			continue;
		}
		sndRoomCapZone_t* r = AppendRoomCaptureZone();
		if( r == NULL )
		{
			break;
		}
		r->d[RSZ_D_SUM_W2] = c.sumW2;
		r->u[RSZ_U_ROOM_SERIAL] = roomSerial;
		r->i[RSZ_I_ZONE] = z;
		r->i[RSZ_I_COUNT_CANDIDATES] = c.count;
		r->i[RSZ_I_HAS_SOURCE] = c.hasEligibleSource;
		r->f[RSZ_F_REACH] = world->occlusion->ZoneWetRange( z );    //puncho - R3b2: DR-565, the sources' reach (round 2)
		r->i[RSZ_I_RESERVED] = world->occlusion->ZoneRegistered( z ) ? 1 : 0;    //puncho - R3b2: DR-565, registered
	}
}

bool idSoundReverb::RoomLevels( const int zoneIndex, float& early, float& late ) const
{
	early = late = 0.0f;
	if( roomLevels == NULL || zoneIndex < 0 || zoneIndex >= numRoomZones )
	{
		return false;
	}
	const sndRoomLevelCache_t& c = roomLevels[zoneIndex];
	if( !c.valid || roomEpoch == 0 || c.sourceEpoch != roomEpoch || c.zone != zoneIndex )
	{
		return false;
	}
	early = c.early;
	late = c.late;
	return true;
}

bool idSoundReverb::RoomLevelFlags( const int zoneIndex, bool& earlyOffset, bool& lateOffset, bool& actual ) const
{
	earlyOffset = lateOffset = actual = false;
	float early, late;
	if( !RoomLevels( zoneIndex, early, late ) )
	{
		return false;
	}
	const sndRoomLevelCache_t& c = roomLevels[zoneIndex];
	earlyOffset = c.earlyOffsetValid;
	lateOffset = c.lateOffsetValid;
	actual = c.actual;
	return true;
}

//puncho - R3b2 round 3 (AXR3b2S-5, DR-567): RoomLevels' terms with the cache's provenance, under its rule (a false
// return: zeros, kind -1, incarnation 0), read by the estimate before the preparation's B1 refresh steps the cache
bool idSoundReverb::RoomLevelSource( const int zoneIndex, float& early, float& late, int& kind, unsigned int& incarnation ) const
{
	kind = -1;
	incarnation = 0;
	if( !RoomLevels( zoneIndex, early, late ) )
	{
		return false;
	}
	kind = roomLevels[zoneIndex].bakeKind;
	incarnation = roomLevels[zoneIndex].incarnation;
	return true;
}

unsigned int idSoundReverb::RoomSourceEpoch() const
{
	return roomEpoch;
}

//puncho - R3b2 round 2 (AXR3b2S-2): this update's serial only while its candidate table is open (or frozen by its
// preparation), else 0: a failed room-table allocation, epoch 0, an update that returned before its serial and an epoch
// event give 0, so the emitters' arm stays false. Every caller is snd_emitter.cpp's
unsigned int idSoundReverb::RoomSerial() const
{
	return ( roomCands != NULL && roomCandSerial != 0 && roomCandSerial == roomSerial ) ? roomSerial : 0;
}

uint64 idSoundReverb::NextRoomEmitterId()
{
	return SndRoomId_Next( roomEmitterIds );	// AXR3b1S-9: 0 at exhaustion, never a reused id
}

// R-R3-40: once a channel, before world selection, in traversal order; a valid power, the open serial, not frozen
bool idSoundReverb::AddRoomCandidate( const unsigned int serial, const int zoneIndex, const float sourceWetPower )
{
	if( roomCands == NULL || serial == 0 || serial != roomCandSerial || roomCandFrozen || zoneIndex < 0 || zoneIndex >= numRoomZones ||
			!SndRoomSend_Finite( sourceWetPower ) || sourceWetPower < 0.0f )
	{
		return false;
	}
	reverbRoomCandidate_t& c = roomCands[zoneIndex];
	double sum = c.sumW2;
	int count = c.count;
	if( !SndRoomCand_Add( c.serial == serial, sum, count, sourceWetPower ) )	// AXR3b1S-11: the count's overflow refused
	{
		return false;
	}
	c.count = count;
	c.serial = serial;
	c.sumW2 = sum;
	c.hasEligibleSource = 1;	// at zero power too; zero total has no score
	return true;
}

bool idSoundReverb::RoomCandidate( const unsigned int serial, const int zoneIndex, double& sumW2, int& count, bool& hasEligibleSource ) const
{
	sumW2 = 0.0;
	count = 0;
	hasEligibleSource = false;
	if( roomCands == NULL || !roomCandFrozen || serial == 0 || serial != roomCandSerial || zoneIndex < 0 || zoneIndex >= numRoomZones ||
			roomCands[zoneIndex].serial != serial )
	{
		return false;
	}
	sumW2 = roomCands[zoneIndex].sumW2;
	count = roomCands[zoneIndex].count;
	hasEligibleSource = roomCands[zoneIndex].hasEligibleSource != 0;
	return true;
}

float idSoundReverb::RoomMaxPortalM2() const
{
	return SndRoomWet_MaxPortalM2( roomPortal );
}

// R-R3-40: M (snd_roomsend.h); FLT_MAX without portal bounds or with unknown portal geometry (AXR3b1S-8)
float idSoundReverb::RoomMapReach( const float listener[3] ) const
{
	return SndRoomWet_MapReach( roomPortal, listener );
}

sndRoomPubIdentity_t* idSoundReverb::RoomPubIdentity( const int slot )
{
	return ( slot >= 0 && slot < SND_ROOM_PUB_IDENTITIES ) ? &roomPubIdentity[slot] : NULL;
}

bool idSoundReverb::RoomCaptureEnabled() const
{
	return roomCapEnabled;
}

sndRoomCapHead_t* idSoundReverb::RoomCaptureHead()
{
	return roomCapEnabled ? roomCapHead : NULL;
}

// R-R3-37: a cleared record, or NULL when the capture is off or full; a full array marks the snapshot truncated
sndRoomCapCand_t* idSoundReverb::AppendRoomCaptureCandidate()
{
	if( !roomCapEnabled || roomCapCands == NULL )
	{
		return NULL;
	}
	if( roomCapCount[0] >= SND_ROOMCAP_MAX_CANDIDATES )
	{
		roomCapTruncated = true;
		return NULL;
	}
	sndRoomCapCand_t* r = &roomCapCands[roomCapCount[0]++];
	memset( r, 0, sizeof( *r ) );
	return r;
}

//puncho - R3b3 round 2 (AXR3b3S-7)
const sndRoomCapCand_t* idSoundReverb::RoomCaptureCandidates( int& count ) const
{
	count = ( roomCapEnabled && roomCapCands != NULL ) ? roomCapCount[0] : 0;
	return ( count > 0 ) ? roomCapCands : NULL;
}

sndRoomCapZone_t* idSoundReverb::RoomCaptureZones( int& count )
{
	count = ( roomCapEnabled && roomCapZones != NULL ) ? roomCapCount[1] : 0;
	return ( count > 0 ) ? roomCapZones : NULL;
}

sndRoomCapZone_t* idSoundReverb::AppendRoomCaptureZone()
{
	if( !roomCapEnabled || roomCapZones == NULL )
	{
		return NULL;
	}
	if( roomCapCount[1] >= SND_ROOMCAP_MAX_ZONES )
	{
		roomCapTruncated = true;
		return NULL;
	}
	sndRoomCapZone_t* r = &roomCapZones[roomCapCount[1]++];
	memset( r, 0, sizeof( *r ) );
	return r;
}

sndRoomCapPub_t* idSoundReverb::AppendRoomCapturePublication()
{
	if( !roomCapEnabled || roomCapPubs == NULL )
	{
		return NULL;
	}
	if( roomCapCount[2] >= SND_ROOMCAP_MAX_PUBLICATIONS )
	{
		roomCapTruncated = true;
		return NULL;
	}
	sndRoomCapPub_t* r = &roomCapPubs[roomCapCount[2]++];
	memset( r, 0, sizeof( *r ) );
	return r;
}

#if defined( SND_ROOM_EVIDENCE )
// the emitter's print: a line built in ctx, printed at its "\n" (main thread, on request only)
struct reverbCapLine_t
{
	char	text[8192];
	int		used;
};

static void Reverb_CapPrint( void* ctx, const char* fmt, ... )
{
	reverbCapLine_t& line = *( reverbCapLine_t* )ctx;
	if( fmt[0] == '\n' )
	{
		common->Printf( "%s\n", line.text );
		line.used = 0;
		line.text[0] = 0;
		return;
	}
	va_list argptr;
	va_start( argptr, fmt );
	const int wrote = idStr::vsnPrintf( line.text + line.used, ( int )sizeof( line.text ) - line.used, fmt, argptr );
	va_end( argptr );
	line.used = ( wrote < 0 || line.used + wrote >= ( int )sizeof( line.text ) ) ? ( int )sizeof( line.text ) - 1 : line.used + wrote;
}
#endif

/*
========================
idSoundReverb::ListRoomSends

R-R3-37 (not retail): s_listRoomSends prints the last update's snapshot (roomsends 2) and the level cache;
"capture 1" makes the opt-in block (2,449,152 B with the level steps) on the main thread, "capture 0" frees it
========================
*/
void idSoundReverb::ListRoomSends( const int capture )
{
#if defined( SND_ROOM_EVIDENCE )
	if( capture == 0 )
	{
		Mem_Free16( roomCapBlock );
		roomCapBlock = NULL;
		roomCapHead = NULL;
		roomCapCands = NULL;
		roomCapZones = NULL;
		roomCapPubs = NULL;
		roomCapSteps = NULL;
		roomCapEnabled = false;
		roomCapTruncated = false;
		roomCapStepsPending = false;
		roomCapCount[0] = roomCapCount[1] = roomCapCount[2] = roomCapCount[3] = 0;
		return;
	}
	if( capture == 1 )
	{
		if( roomCapBlock != NULL )
		{
			return;
		}
		const size_t headBytes = 256;
		const size_t candBytes = SND_ROOMCAP_MAX_CANDIDATES * sizeof( sndRoomCapCand_t );
		const size_t zoneBytes = SND_ROOMCAP_MAX_ZONES * sizeof( sndRoomCapZone_t );
		const size_t pubBytes = SND_ROOMCAP_MAX_PUBLICATIONS * sizeof( sndRoomCapPub_t );
		const size_t stepBytes = SND_ROOMCAP_MAX_LEVEL_STEPS * sizeof( sndRoomCapLevelStep_t );
		const size_t total = headBytes + candBytes + zoneBytes + pubBytes + stepBytes;
		roomCapBlock = ( byte* )Mem_Alloc16( total, TAG_AUDIO );
		if( roomCapBlock == NULL )
		{
			common->Warning( "s_listRoomSends: no memory for the capture (%d bytes); capture stays off", ( int )total );
			return;
		}
		memset( roomCapBlock, 0, total );		// every page touched now, not during an update
		roomCapHead = ( sndRoomCapHead_t* )roomCapBlock;
		roomCapCands = ( sndRoomCapCand_t* )( roomCapBlock + headBytes );
		roomCapZones = ( sndRoomCapZone_t* )( roomCapBlock + headBytes + candBytes );
		roomCapPubs = ( sndRoomCapPub_t* )( roomCapBlock + headBytes + candBytes + zoneBytes );
		roomCapSteps = ( sndRoomCapLevelStep_t* )( roomCapBlock + headBytes + candBytes + zoneBytes + pubBytes );
		roomCapEnabled = true;
		common->Printf( "s_listRoomSends: capture on, %d bytes\n", ( int )total );
		return;
	}
	if( capture == 2 )
	{
		//puncho - DL5a r2 (AXDL5A-6): s_roomLaw's rows of this snapshot, each candidate with its published command
		Reverb_LawPrintSnapshot( roomCapEnabled ? roomCapHead : NULL, roomCapCands, roomCapCount[0], roomCapPubs, roomCapCount[2],
								 roomCapZones, roomCapCount[1], roomCapTruncated );	//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7)
		return;
	}
	if( !roomCapEnabled || roomCapHead == NULL || roomCapHead->u[RSH_U_ROOM_SERIAL] == 0 )
	{
		common->Printf( "s_listRoomSends: no snapshot (capture %d); levels of %d zones follow\n", roomCapEnabled ? 1 : 0, numRoomZones );
		reverbCapLine_t line;
		line.used = 0;
		line.text[0] = 0;
		for( int z = 0; z < numRoomZones && roomLevels != NULL; z++ )
		{
			const sndRoomLevelCache_t& l = roomLevels[z];
			Reverb_CapPrint( &line, "rs level %d epoch %u kind %d valid %d actual %d offsets %d %d incarnation %u early %.9g %08x late %.9g %08x",
							 z, l.sourceEpoch, l.bakeKind, l.valid, l.actual, l.earlyOffsetValid, l.lateOffsetValid, l.incarnation,
							 l.early, SndRoomCap_Bits( l.early ), l.late, SndRoomCap_Bits( l.late ) );
			Reverb_CapPrint( &line, "\n" );
		}
		return;
	}
	sndRoomCapHead_t& h = *roomCapHead;
	h.i[RSH_I_TRUNCATED] = roomCapTruncated ? 1 : 0;
	h.i[RSH_I_NUM_CANDIDATES] = roomCapCount[0];
	h.i[RSH_I_NUM_ZONE_RECORDS] = roomCapCount[1];
	h.i[RSH_I_NUM_PUBLICATIONS] = roomCapCount[2];
	sndRoomCapView_t view;
	view.head = roomCapHead;
	view.candidates = roomCapCands;
	view.numCandidates = roomCapCount[0];
	view.zones = roomCapZones;
	view.numZones = roomCapCount[1];
	view.publications = roomCapPubs;
	view.numPublications = roomCapCount[2];
	view.levelSteps = roomCapSteps;
	view.numLevelSteps = roomCapCount[3];
	reverbCapLine_t* line = ( reverbCapLine_t* )Mem_Alloc( sizeof( reverbCapLine_t ), TAG_AUDIO );	// on request, not per update
	if( line == NULL )
	{
		return;
	}
	line->used = 0;
	line->text[0] = 0;
	SndRoomCap_Emit( view, roomLevels, ( roomLevels != NULL ) ? numRoomZones : 0, Reverb_CapPrint, line );
	Mem_Free( line );
#else
	( void )capture;
#endif
}

#if defined( SND_ROOM_EVIDENCE )
CONSOLE_COMMAND( s_listRoomSends, "prints the last update's room sends (roomsends 2) for TOOLS/conv/roomroute --replay-sends; capture 0|1 sets the capture", NULL )
{
	if( soundSystemLocal.currentSoundWorld == NULL )
	{
		common->Printf( "s_listRoomSends: no sound world\n" );
		return;
	}
	int capture = -1;
	if( args.Argc() == 3 && idStr::Icmp( args.Argv( 1 ), "capture" ) == 0 )
	{
		capture = ( atoi( args.Argv( 2 ) ) != 0 ) ? 1 : 0;
	}
	soundSystemLocal.currentSoundWorld->reverb.ListRoomSends( capture );
}
#endif
//puncho end
//puncho start - DL5a (R-DL-8, R-DL-9, R-DL-13): s_roomLaw, the room sends on request (not retail, no file I/O)
//puncho - DL5a r2 (AXDL5A-5, AXDL5A-6): read from the bounded room capture alone (s_listRoomSends capture 1), so each row
// is one law-tagged publication: the snapshot's head (serial, epoch, latched law, P), then each candidate row of it, the
// gated, refused and unadmitted ones too: zone and role, gate and reject reasons, d, the window's target, value and flags
// (1 carrying, 2 seeded, 8 its publication record matched), the own tap, the coupled send with T( p ) and xC, W^2, the
// key and the dry, then its command in the serial's last publication (voice slot and generation, state, stamp, routed
// slots and gains). "s_roomLaw <shader>" prints that shader's rows only. "trace <shader> [serials]" takes the rows of up
// to four channels playing the shader at every serial (each snapshot whole, its fence publications too, at the next
// update's start), a row a serial even where a channel has none; "trace" prints them. "check" runs the fixtures
//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): each row also gives the retained publication's sequence (pub) and its zone's
// summed W^2 with the zone's candidate count (zone W2; W2 is the row's own part), and says INCOMPLETE when the capture's
// bounds truncated its snapshot
#if defined( SND_ROOM_EVIDENCE )
struct reverbLawRow_t
{
	unsigned long long	channelId;
	unsigned int		serial, epoch;
	int					law, P, pubs, fence, found;
	int					zone, own, gate, reject, admitted, flags, slot, generation, state, stamp, slots;
	float				d, target, window, tap, coupled, taperP, xC, power, key, dry, routedOwn, routedCoupled;
	//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): the row's zone's summed W^2 and candidate count (-1 no zone record), the
	// retained publication's sequence (0 none), the snapshot's truncation, and whether the row may lack what it cut (a
	// truncated snapshot, or a command list that overflowed without the row's command)
	double				zoneW2;		//puncho - DL8b1 (AXDL5AR2-4): the capture's double, kept through the print
	int					zoneCount, truncated, incomplete;
	unsigned long long	pubSeq;
	//puncho - CR45 (R14): cr45 1 only when the snapshot's head says a switch was on; then the row's share, falls, r and exit kind
	int					cr45, cr45Kind;
	float				cr45Share, cr45Fall, cr45CoupledFall, cr45R;
};
static const int		REVERB_LAW_TRACE_ROWS = 1024;
static const int		REVERB_LAW_TRACE_IDS = 4;
static reverbLawRow_t	reverbLawTrace[REVERB_LAW_TRACE_ROWS];
static int				reverbLawTraceUsed;
static int				reverbLawTraceSerials;		// serials still to take
static unsigned int		reverbLawTraceLast;			// the serial last taken
static unsigned long long	reverbLawTraceIds[REVERB_LAW_TRACE_IDS];
static int				reverbLawTraceNumIds;
static char				reverbLawFilter[128];		// s_roomLaw's shader, empty for every row

// a candidate row (NULL: the channel has none in this snapshot) with its command in the serial's last publication
//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): with the snapshot's zone records and its truncation
static void Reverb_LawRow( const sndRoomCapHead_t& h, const sndRoomCapCand_t* c, const unsigned long long channelId,
						   const sndRoomCapPub_t* pubs, const int numPubs, const sndRoomCapZone_t* zones, const int numZones,
						   const bool truncated, reverbLawRow_t& row )
{
	memset( &row, 0, sizeof( row ) );
	row.channelId = channelId;
	row.serial = ( unsigned int )h.u[RSH_U_ROOM_SERIAL];
	row.epoch = ( unsigned int )h.u[RSH_U_SOURCE_EPOCH];
	row.law = ( ( h.i[SND_ROOMCAP_I_CAPS] & SND_ROOMCAP_CAPS_DISTANCE_LAW ) != 0 ) ? h.i[SND_ROOMCAP_I_DISTANCE_LAW] : -1;
	row.P = h.i[RSH_I_P];
	row.pubs = numPubs;
	row.fence = ( numPubs > 0 && pubs != NULL ) ? pubs[numPubs - 1].i[RSP_I_FENCE] : -1;
	row.state = row.stamp = row.slots = -1;
	//puncho - DL5a r3 (AXDL5AR-7): the publication shown is the last the capture kept; a truncated snapshot may have lost
	// later ones (a fence's too), candidate rows and zone records, so every row of it is marked incomplete
	row.pubSeq = ( numPubs > 0 && pubs != NULL ) ? pubs[numPubs - 1].u[RSP_U_PUB_SEQUENCE] : 0;
	row.truncated = truncated ? 1 : 0;
	row.incomplete = row.truncated;
	row.zoneW2 = -1.0;
	row.zoneCount = -1;
	if( c == NULL )
	{
		return;
	}
	row.found = 1;
	row.zone = c->i[RSC_I_SOURCE_ZONE];
	//puncho - DL5a r3 (AXDL5AR-6): the zone's sum of W^2 over its candidates (the row's W2 is its own contribution)
	for( int z = 0; z < numZones && zones != NULL && row.zone >= 0; z++ )
	{
		if( zones[z].i[RSZ_I_ZONE] == row.zone )
		{
			row.zoneW2 = zones[z].d[RSZ_D_SUM_W2];	//puncho - DL8b1 (AXDL5AR2-4): never narrowed (16,777,217 stays)
			row.zoneCount = zones[z].i[RSZ_I_COUNT_CANDIDATES];
		}
	}
	row.own = c->i[RSC_I_SAME_ROOM];
	row.gate = c->i[RSC_I_GATE_REASON];
	row.reject = c->i[RSC_I_REJECT_REASON];
	row.admitted = c->i[RSC_I_ADMITTED];
	row.flags = c->i[RSC_I_LAW_FLAGS];
	row.slot = c->i[RSC_I_VOICE_SLOT];
	row.generation = c->i[RSC_I_VOICE_GENERATION];
	row.d = c->f[RSC_F_DISTANCE];
	row.target = c->f[RSC_F_LAW_TARGET];
	row.window = c->f[RSC_F_LAW_WINDOW];
	row.tap = c->f[RSC_F_OUT_SOURCE];
	row.coupled = c->f[RSC_F_OUT_COUPLED];
	row.taperP = c->f[RSC_F_LAW_TAPER_P];
	row.xC = c->f[RSC_F_LAW_XC];
	row.power = c->f[RSC_F_EST_POWER];
	row.key = c->f[RSC_F_EST_KEY];
	row.dry = c->f[RSC_F_OUT_DRY];
	row.cr45 = ( h.f[RSH_F_CR45_ON] != 0.0f ) ? 1 : 0;		//puncho - CR45 (R14)
	row.cr45Kind = ( int )c->f[RSC_F_CR45_KIND];
	row.cr45Share = c->f[RSC_F_CR45_SHARE];
	row.cr45Fall = c->f[RSC_F_CR45_FALL];
	row.cr45CoupledFall = c->f[RSC_F_CR45_COUPLED_FALL];
	row.cr45R = c->f[RSC_F_CR45_R];
	if( numPubs <= 0 || pubs == NULL || row.admitted != 1 )
	{
		return;
	}
	const sndRoomCapPub_t& p = pubs[numPubs - 1];
	const int n = ( p.i[RSP_I_NUM_COMMANDS] < 0 || p.i[RSP_I_NUM_COMMANDS] > SND_ROOMCAP_PUB_COMMANDS ) ? SND_ROOMCAP_PUB_COMMANDS :
				  p.i[RSP_I_NUM_COMMANDS];
	for( int k = 0; k < n; k++ )
	{
		const sndRoomCapCommand_t& m = p.commands[k];
		if( m.i[RSM_I_VOICE_SLOT] == row.slot && m.i[RSM_I_GENERATION] == row.generation )
		{
			row.state = m.i[RSM_I_STATE];
			row.stamp = m.i[RSM_I_ROOM_SERIAL];
			row.slots = m.i[RSM_I_SEND_SLOTS];
			row.routedOwn = m.f[RSM_F_OWN_GAIN];
			row.routedCoupled = m.f[RSM_F_COUPLED_GAIN];
			break;
		}
	}
	//puncho - DL5a r3 (AXDL5AR-7): a command list that overflowed (-1) may have dropped the row's command
	row.incomplete = ( row.incomplete != 0 || ( row.state == -1 && p.i[RSP_I_NUM_COMMANDS] < 0 ) ) ? 1 : 0;
}

// the live channel of a row's id, for its shader's name; NULL when gone
static const idSoundChannel* Reverb_LawChannel( const unsigned long long channelId )
{
	const idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
	for( int i = 0; world != NULL && i < world->emitters.Num(); i++ )
	{
		for( int j = 0; j < world->emitters[i]->channels.Num(); j++ )
		{
			if( world->emitters[i]->channels[j]->roomState.channelId == channelId )
			{
				return world->emitters[i]->channels[j];
			}
		}
	}
	return NULL;
}

static void Reverb_LawPrintRow( const char* tag, const reverbLawRow_t& r )
{
	const idSoundChannel* chan = Reverb_LawChannel( r.channelId );
	const char* name = ( chan != NULL && chan->soundShader != NULL ) ? chan->soundShader->GetName() : "(gone)";
	//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): the retained publication's sequence, the zone's sum of W^2 and its count
	// beside the row's own W2, and INCOMPLETE where the capture's bounds cut the snapshot (or its command list overflowed)
	const char* incomplete = ( r.incomplete == 0 ) ? "" : ( ( r.truncated != 0 ) ? " INCOMPLETE (the snapshot was truncated)" :
							 " INCOMPLETE (its publication's commands overflowed)" );
	if( r.found == 0 )
	{
		common->Printf( "%s serial %u epoch %u law %d P %d pubs %d fence %d pub %llu: channel %llu %s: %s\n", tag, r.serial, r.epoch,
						r.law, r.P, r.pubs, r.fence, r.pubSeq, r.channelId, name, ( r.truncated != 0 ) ?
						"no row, INCOMPLETE (the snapshot was truncated)" : "no row in this serial" );
		return;
	}
	const char* role = ( r.zone < 0 ) ? "none" : ( ( r.own != 0 ) ? "own" : "foreign" );
	//puncho - CR45 (R14): the row's share and falls after its command, only under a snapshot taken with a switch on
	char cr45[128];
	cr45[0] = '\0';
	if( r.cr45 != 0 )
	{
		idStr::snPrintf( cr45, sizeof( cr45 ), " | cr45 kind %d share %.4f fall %.3f cfall %.3f r %.2f", r.cr45Kind, r.cr45Share, r.cr45Fall,
						 r.cr45CoupledFall, r.cr45R );
	}
	common->Printf( "%s serial %u epoch %u law %d P %d pubs %d fence %d pub %llu: channel %llu %s zone %d %s gate %d reject %d "
					"admitted %d d %.2f target %.4f window %.4f flags %d tap %.4f coupled %.4f T(p) %.3f xC %.2f W2 %.6f zone W2 %.6f (%d) "
					"key %.2f dry %.4f | slot %d gen %d state %d stamp %d slots %02x own %.4f coupled %.4f%s%s\n", tag, r.serial, r.epoch,
					r.law, r.P, r.pubs, r.fence, r.pubSeq, r.channelId, name, r.zone, role, r.gate, r.reject, r.admitted, r.d, r.target,
					r.window, r.flags, r.tap, r.coupled, r.taperP, r.xC, r.power, r.zoneW2, r.zoneCount, r.key, r.dry, r.slot,
					r.generation, r.state, r.stamp, r.slots & 0xff, r.routedOwn, r.routedCoupled, cr45, incomplete );
}

static void Reverb_LawPrintSnapshot( const sndRoomCapHead_t* h, const sndRoomCapCand_t* cands, const int numCands,
									 const sndRoomCapPub_t* pubs, const int numPubs, const sndRoomCapZone_t* zones, const int numZones,
									 const bool truncated )
{
	if( h == NULL || h->u[RSH_U_ROOM_SERIAL] == 0 )
	{
		common->Printf( "s_roomLaw: no snapshot (run s_listRoomSends capture 1 first)\n" );
		return;
	}
	reverbLawRow_t row;
	Reverb_LawRow( *h, NULL, 0, pubs, numPubs, zones, numZones, truncated, row );
	//puncho - DL5a r3 (AXDL5AR-7): the last retained publication's sequence, and the truncation said once for the snapshot
	common->Printf( "s_roomLaw: snapshot serial %u epoch %u law %d (%s), P %d, %d candidates, %d publications (the last fence %d, "
					"pub %llu)%s\n", row.serial, row.epoch, row.law, ( row.law == SND_DISTANCE_MODE_ENERGY ) ? "energy" : ( ( row.law < 0 ) ?
					"unmarked" : "stock" ), row.P, numCands, numPubs, row.fence, row.pubSeq, truncated ? ", INCOMPLETE: the snapshot was "
					"truncated (rows, zones or publications past the capture's bounds are missing, the last shown may not be the serial's)" : "" );
	for( int k = 0; k < numCands; k++ )
	{
		const unsigned long long id = cands[k].u[RSC_U_CHANNEL_ID];
		const idSoundChannel* chan = Reverb_LawChannel( id );
		if( reverbLawFilter[0] != '\0' && ( chan == NULL || chan->soundShader == NULL ||
											  idStr::Icmp( chan->soundShader->GetName(), reverbLawFilter ) != 0 ) )
		{
			continue;
		}
		Reverb_LawRow( *h, &cands[k], id, pubs, numPubs, zones, numZones, truncated, row );
		Reverb_LawPrintRow( " ", row );
	}
}

// at the next update's start: this snapshot's rows of the traced channels, once a serial
static void Reverb_LawTraceTake( const sndRoomCapHead_t& h, const sndRoomCapCand_t* cands, const int numCands,
								 const sndRoomCapPub_t* pubs, const int numPubs, const sndRoomCapZone_t* zones, const int numZones,
								 const bool truncated )
{
	const unsigned int serial = ( unsigned int )h.u[RSH_U_ROOM_SERIAL];
	if( reverbLawTraceSerials <= 0 || serial == 0 || serial == reverbLawTraceLast )
	{
		return;
	}
	reverbLawTraceLast = serial;
	reverbLawTraceSerials--;
	for( int t = 0; t < reverbLawTraceNumIds && reverbLawTraceUsed < REVERB_LAW_TRACE_ROWS; t++ )
	{
		const sndRoomCapCand_t* found = NULL;
		for( int k = 0; k < numCands && found == NULL && cands != NULL; k++ )
		{
			found = ( cands[k].u[RSC_U_CHANNEL_ID] == reverbLawTraceIds[t] ) ? &cands[k] : NULL;
		}
		Reverb_LawRow( h, found, reverbLawTraceIds[t], pubs, numPubs, zones, numZones, truncated,
						   reverbLawTrace[reverbLawTraceUsed++] );
	}
}

static void Reverb_LawCheck( int* counts, const char* name, const bool pass, const float actual, const float expected )
{
	common->Printf( "DL5a check %s: %s: %.6f, want %.6f\n", pass ? "PASS" : "FAIL", name, actual, expected );
	counts[0] += pass ? 1 : 0;
	counts[1]++;
}

// a unit room (s, Iz, Rzp and Ip 1, fade and add 0, c 0.5) under the law: the estimate and the post-cushion evaluation
static void Reverb_LawUnit( const bool own, const bool beyond, const float window, const float taperP, const float preDb,
							const float postDb, sndRoomSendEstimate_t& est, sndRoomSendOut_t& out )
{
	sndRoomSendIn_t in;
	memset( &in, 0, sizeof( in ) );
	in.preCushionDb = preDb;
	in.straightDb = preDb;
	in.coupled = 0.5f;
	in.send = in.irSource = in.irListener = in.routeEnergy = 1.0f;
	in.sameRoom = own;
	in.beyondReach = beyond;
	sndRoomLawIn_t law;
	memset( &law, 0, sizeof( law ) );
	law.window = window;
	law.taperP = taperP;
	law.energy = true;
	SndRoomLaw_Estimate( in, law, est );
	SndRoomLaw_Evaluate( in, law, est, postDb, 0.0f, out );
}

//puncho - DL5a r2 (AXDL5A-1, AXDL5A-4): a unit source across a doorway at zone 3, epoch 7, 16 ms updates over the 300 ms
// glide: serials 1 and 2 before the crossing, then the last place contested against a .75 key (the key is the window
// here). Only a winner keeps its voice: H1 notes its window and the publication routes it (routed false: skipped)
static int Reverb_LawDoorway( const bool leaving, const float T, const bool routed, const unsigned int cutAt, float& held,
							  const int zone )
{
	const float before = leaving ? 1.0f : T;
	const float after = leaving ? T : 1.0f;
	sndRoomWindow_t w;
	SndRoomWindow_Clear( w );
	sndRoomOwnPub_t pub;
	SndRoomOwnPub_Write( pub, false, false, -1, 0, 0, 0, 0 );
	bool voice = true;
	for( unsigned int s = 1; s < 40; s++ )
	{
		const bool ownNow = ( s < 3 ) ? leaving : !leaving;
		const bool published = voice && SndRoomOwnPub_Matches( pub, zone, 7, s - 1 );
		const float window = SndRoomLaw_Window( w, ownNow, ( s < 3 ) ? before : after, zone, 7, s, s != cutAt, published,
												16.0f / 300.0f );
		held = ( s == 3 ) ? window : held;
		voice = ( s < 3 ) || window > 0.75f;
		if( voice )
		{
			SndRoomLaw_Note( w, zone, 7, s );
		}
		SndRoomOwnPub_Write( pub, voice && routed, voice, zone, ( unsigned char )( ( SND_ROOMPUB_SLOT_NONE << 4 ) | 2 ), 7, s, 11 );
		if( s > 3 && voice != leaving )
		{
			return ( int )s;
		}
	}
	return 0;
}

static void Reverb_LawFixtures()
{
	int counts[2] = { 0, 0 };	// passed, run
	sndRoomSendEstimate_t est;
	sndRoomSendOut_t out;
	float worst = 0.0f;
	for( int i = 0; i < 6; i++ )	// 2, 5, 10, 20, 36.6 and 70 m (past E = 60): one tap, window 1 in P
	{
		const float dryDb = ( i == 5 ) ? DB_SILENCE : -6.0f * ( float )i;
		Reverb_LawUnit( true, i == 5, 1.0f, 0.0f, dryDb, dryDb, est, out );
		worst = Max( worst, idMath::Fabs( SndRoomSend_B( out.sourceSend ) ) );
	}
	Reverb_LawCheck( counts, "own tap flat 2 to 70 m (dB)", worst <= 0.01f, worst, 0.0f );
	sndDistanceResolved_t c;
	const float raw[SND_DISTANCE_RAW_LAYERS] = { 0.0f, 0.0f, 0.0f, 0.0f };
	SndDistance_Resolve( 5.0f, 30.0f, raw, c );		// r 5, E 60 inferred, K 45
	sndDistanceEval_t e;
	SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, 52.5, false, e );
	const float T = ( float )( e.amplitude / ( 5.0 / 52.5 ) );
	Reverb_LawUnit( false, false, T, 0.0f, DB_SILENCE, DB_SILENCE, est, out );
	Reverb_LawCheck( counts, "foreign at 52.5 m: tap", idMath::Fabs( out.sourceSend - 0.5f ) < 1e-5f, out.sourceSend, 0.5f );
	Reverb_LawCheck( counts, "foreign at 52.5 m: W^2", idMath::Fabs( est.sourceWetPower - 0.25f ) < 1e-5f, est.sourceWetPower, 0.25f );
	Reverb_LawUnit( false, false, 1.0f, 1.0f, DB_SILENCE, DB_SILENCE, est, out );
	Reverb_LawCheck( counts, "coupled at D = 0", out.coupledSend == 0.5f && out.dryGain == 0.0f, out.coupledSend, 0.5f );
	//puncho - DL5a r2 (AXDL5A-1, AXDL5A-4, AXDL5A-9): both ways, the loser gliding on without its voice
	for( int way = 0; way < 2; way++ )
	{
		const bool leaving = ( way == 0 );
		float held = 0.0f;
		const int flip = Reverb_LawDoorway( leaving, T, true, 0, held, 3 );
		Reverb_LawCheck( counts, leaving ? "leaving holds 1" : "returning holds .5", held == ( leaving ? 1.0f : T ), held,
						 leaving ? 1.0f : T );
		Reverb_LawCheck( counts, leaving ? "leaving loses on the glide's 5th update (serial 8)" :
						 "returning, voiceless, wins on the glide's 5th update (serial 8)", flip == 8, ( float )flip, 8.0f );
	}
	float held = 0.0f;
	Reverb_LawDoorway( true, T, false, 0, held, 3 );
	Reverb_LawCheck( counts, "a skipped publication seeds nothing: leaving takes .5", held == T, held, T );
	Reverb_LawDoorway( true, T, true, 3, held, 3 );
	Reverb_LawCheck( counts, "a cut at the crossing takes the target", held == T, held, T );
	Reverb_LawDoorway( true, T, true, 0, held, 32768 );
	Reverb_LawCheck( counts, "zone 32768 holds 1 as zone 3 does", held == 1.0f, held, 1.0f );
	//puncho - DL5a r2 (AXDL4R-4, AXDL5A-3): a cut path is not observed; a dry route from another area couples nothing
	Reverb_LawCheck( counts, "a cut path excess is unobserved", !SndRoomLaw_PathObserved( true, true ) &&
					 SndRoomLaw_PathObserved( true, false ) && !SndRoomLaw_PathObserved( false, false ), 0.0f, 0.0f );
	Reverb_LawCheck( counts, "a dry route from another area is not the coupled path", !SndRoomLaw_PathFrom( true, 0, 1 ) &&
					 SndRoomLaw_PathFrom( true, 1, 1 ) && SndRoomLaw_PathFrom( false, 0, 1 ), 0.0f, 0.0f );
	//puncho - DL5a r3 (AXDL5AR-1, AXDL5AR-2): a dry fallback beside a foreign room resolves the coupled path from the
	// verified area (an own room does not); the path excess glides only on consecutive observations from one endpoint
	Reverb_LawCheck( counts, "a dry fallback beside a foreign room takes its path from the verified area",
					 SndRoomLaw_PathSource( true, 0, 1, true ) == SND_ROOMLAW_PATH_RESOLVE &&
					 SndRoomLaw_PathSource( true, 0, 1, false ) == SND_ROOMLAW_PATH_NONE &&
					 SndRoomLaw_PathSource( true, 1, 1, true ) == SND_ROOMLAW_PATH_DRY, 0.0f, 0.0f );
	sndRoomPathSeen_t seen = {};
	const bool seeded = !SndRoomLaw_PathNext( seen, true, 5, 7, 1 );
	const bool glides = SndRoomLaw_PathNext( seen, true, 6, 7, 1 );
	const bool moved = !SndRoomLaw_PathNext( seen, true, 7, 7, 2 );
	const bool gap = !SndRoomLaw_PathNext( seen, true, 9, 7, 2 );
	Reverb_LawCheck( counts, "the path excess glides only on consecutive observations from one area", seeded && glides &&
					 moved && gap, 0.0f, 0.0f );
	common->Printf( "DL5a check: %d of %d passed\n", counts[0], counts[1] );
}

CONSOLE_COMMAND( s_roomLaw, "prints the room sends of the last capture snapshot under s_distanceLaw (DL5a); [shader], trace, check", NULL )
{
	idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
	if( args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "check" ) == 0 )
	{
		Reverb_LawFixtures();
		return;
	}
	if( world == NULL )
	{
		common->Printf( "s_roomLaw: no sound world\n" );
		return;
	}
	if( args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "trace" ) == 0 )
	{
		common->Printf( "s_roomLaw trace: %d rows, %d serials still to take\n", reverbLawTraceUsed, reverbLawTraceSerials );
		for( int k = 0; k < reverbLawTraceUsed; k++ )
		{
			Reverb_LawPrintRow( "DL5a trace", reverbLawTrace[k] );
		}
		return;
	}
	if( args.Argc() >= 3 && idStr::Icmp( args.Argv( 1 ), "trace" ) == 0 )
	{
		reverbLawTraceUsed = 0;
		reverbLawTraceNumIds = 0;
		reverbLawTraceLast = 0;
		for( int i = 0; i < world->emitters.Num() && reverbLawTraceNumIds < REVERB_LAW_TRACE_IDS; i++ )
		{
			for( int j = 0; j < world->emitters[i]->channels.Num() && reverbLawTraceNumIds < REVERB_LAW_TRACE_IDS; j++ )
			{
				const idSoundChannel* chan = world->emitters[i]->channels[j];
				if( chan->soundShader != NULL && idStr::Icmp( chan->soundShader->GetName(), args.Argv( 2 ) ) == 0 )
				{
					reverbLawTraceIds[reverbLawTraceNumIds++] = chan->roomState.channelId;
				}
			}
		}
		const int asked = ( args.Argc() >= 4 ) ? atoi( args.Argv( 3 ) ) : 240;
		const int most = ( reverbLawTraceNumIds > 0 ) ? REVERB_LAW_TRACE_ROWS / reverbLawTraceNumIds : 0;
		reverbLawTraceSerials = ( asked < 1 ) ? 1 : ( ( asked > most ) ? most : asked );
		world->reverb.ListRoomSends( 1 );	// the capture on (nothing when it is)
		common->Printf( "s_roomLaw trace: %d channels of %s for %d serials\n", reverbLawTraceNumIds, args.Argv( 2 ), reverbLawTraceSerials );
		return;
	}
	const idSoundReverb& reverb = world->reverb;
	const int P = reverb.PhysicalZone();
	sndRoomWant_t pw;
	memset( &pw, 0, sizeof( pw ) );
	const bool pOut = reverb.RoomTrackWant( P, pw );
	common->Printf( "s_roomLaw: law %d (%s) now, serial %u, epoch %u, P %d: corrections early %.4f late %.4f%s\n", world->distanceLaw,
					( world->distanceLaw != SND_DISTANCE_MODE_STOCK ) ? "energy" : "stock", reverb.RoomSerial(), reverb.RoomSourceEpoch(), P,
					pOut ? pw.earlyGain : 0.0f, pOut ? pw.lateGain : 0.0f, pOut ? "" : " (no preparation this serial)" );
	idStr::Copynz( reverbLawFilter, ( args.Argc() == 2 ) ? args.Argv( 1 ) : "", sizeof( reverbLawFilter ) );
	world->reverb.ListRoomSends( 2 );	// the snapshot (Reverb_LawPrintSnapshot)
	reverbLawFilter[0] = '\0';
}
#endif
//puncho end
#if defined( SND_ROOM_EVIDENCE )
CONSOLE_COMMAND( s_listRoomTracks, "prints the last room preparation for TOOLS/conv/roomroute --tracks", NULL )
{
	if( soundSystemLocal.currentSoundWorld == NULL )
	{
		common->Printf( "s_listRoomTracks: no sound world\n" );
		return;
	}
	soundSystemLocal.currentSoundWorld->reverb.ListRoomTracks();
}
#endif
//puncho end
#endif
