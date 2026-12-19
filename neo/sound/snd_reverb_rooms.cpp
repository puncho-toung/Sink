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
#include "snd_reverb_local.h"

static const int	SND_ROOM_MAX_RECORDS = 72;		// R-R3-87: the evidence's zones a preparation
static const float	SND_ROOM_MIN_RANGE = 512.0f;	// R-R3-78: units, the range of a zone with no channel and no route
static const float	SND_ROOM_WIDTH_TAU_MS = 40.0f;	// R-R3-79: the width's smoother
static const float	SND_ROOM_WIDTH_ARRIVE = 0.01f;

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

//puncho start - R3a3 (R-R3-76 to R-R3-88): the room tracks, their wants and the preparation's evidence
#if defined( SND_ROOM_EVIDENCE )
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

//puncho - DL5a r2 (AXDL5A-5, AXDL5A-6): s_roomLaw's snapshot print and its trace's take (below, with the command)
//puncho - DL5a r3 (AXDL5AR-6, AXDL5AR-7): with the snapshot's zone records and its truncation
static void Reverb_LawPrintSnapshot( const sndRoomCapHead_t* h, const sndRoomCapCand_t* cands, int numCands, const sndRoomCapPub_t* pubs,
									 int numPubs, const sndRoomCapZone_t* zones, int numZones, bool truncated );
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
void Reverb_LawTraceTake( const sndRoomCapHead_t& h, const sndRoomCapCand_t* cands, const int numCands,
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

#endif // USE_SOUND_MIXER
