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
#include "snd_reverb.h"
#include "snd_occlusion.h"
#include "snd_roomroute.h"
#include "snd_wallmath.h"
#include "snd_reverb_local.h"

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
static const float	REVERB_PLACE_HOLD = 8.0f;			// B2: units past an opening's plane before P changes
static const float	REVERB_PLACE_LISTENER_MOVE = 8.0f;	// B1: the listener's label kept while he moves under this
static const float	REVERB_ECHO_LEFT_MS = 1500.0f;		// B5: E at most this long after he left it, its last 500 ms gliding to 0
static const float	REVERB_ECHO_FADE_MS = 500.0f;
static const float	REVERB_ECHO_RISE_MS = 200.0f;		// B5: the new E's rise
//puncho - NPB r1: (AXNPB-C-4, -N-3, -O-5) a place glide's rise starts no further than this under its target, never from -120 dB; the
// new echo room's at the gain set's own step (0.75 dB an update), not the place blends' 0.5
static const float	REVERB_ECHO_RISE_STEP_DB = 0.75f;
//puncho end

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
void Reverb_MakeEchoBands()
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

#endif // USE_SOUND_MIXER
