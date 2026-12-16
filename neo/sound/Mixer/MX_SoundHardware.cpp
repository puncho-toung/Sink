/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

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
//puncho - C3e-C: the engine's mixer lifetime, publication and sample fence.
#pragma hdrstop
#include "precompiled.h"
#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"
#include "../snd_acousticfile.h"
#include "../snd_acoustics.h"
#include "../snd_roomroute.h"	//puncho - R3a3 (R-R3-83): SndRoomSend_After
#include "../snd_occlusion.h"	//puncho - R3b3 (R-R3-50): RoomPrepareNeighbours
#include "../../imgui/BFGimgui.h"
#include "../../imgui/ImGui_Hooks.h"
#include "../../libs/pffft/pffft.h"
#include <xmmintrin.h>
//puncho - R2c r4 (DR-526): a thread clock for the take on Windows on x86 (QueryThreadCycleTime counts the thread's
// cycles of the time-stamp counter); elsewhere none, and the room line prints no thread time
#if defined( _WIN32 ) && defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) )
	#define MIXER_THREAD_CLOCK
#endif

idCVar s_showLevelMeter( "s_showLevelMeter", "0", CVAR_BOOL | CVAR_ARCHIVE, "Show VU meter" );
idCVar s_meterTopTime( "s_meterTopTime", "1000", CVAR_INTEGER | CVAR_ARCHIVE, "Peak hold in milliseconds" );
idCVar s_meterPosition( "s_meterPosition", "100 100 20 200", CVAR_ARCHIVE, "VU meter location (x y w h)" );
idCVar s_showPerfData( "s_showPerfData", "0", CVAR_BOOL, "Print mixer performance once a second" );
idCVar s_showMixer( "s_showMixer", "0", CVAR_INTEGER, "Compact mixer + level meter HUD (1 = standard, 2 = adds sync/glitch counters); prints telemetry to console once a second", 0, 2 );
extern idCVar s_volume_dB;
extern idCVar s_debugHardware;
extern idCVar s_smoothMaxDtMs;
extern idCVar s_occlusionEdge;
static idOverlayHandle mixerOverlay;
//puncho - DL4 r2 (AXDL4-6): the first publication made with the recording open (the stock law's: the energy law closes
// or refuses it first), 0 while none is open. The recording's L rows take a status the mixer made from it on, never one
// held from before the recording (a level meter left on keeps its own gate, firstMeterSequence)
static unsigned long long mixRecordMeterSequence = 0;
//puncho - DL4 r3 (AXDL4R-8): forgotten at the link's initialization (an s_restart keeps the recording open while the
// sequences start again from 0) and at each open and close of a recording (a new name in one update), so the next
// publication with a recording open takes it again
void Mixer_ResetRecordMeter()
{
	mixRecordMeterSequence = 0;
}
//puncho - DL8b2 (carried row 35, the restart timing): whether a closing request has anything to fade. The last published
// frame carried a command with the energy pair (main thread, PublishFrame), or the last block's output carries the energy
// law (the callback, idSoundMixer::OutputEnergy after each Block). Neither: a stock stream, closed at once as build 129
// closed it, with no request and no wait
static bool						mixerPublishedEnergy;
static std::atomic< unsigned int >	mixerOutputEnergy;
#ifndef ID_RETAIL
//puncho start - DL8b2 (AXDL5AR-4, carried row 15): s_mixTestSpare [ms], the spare's own test voice, not retail. Armed by
// the command; the first hardware Update after it with exactly one slot free and the other 127 slots playing takes that
// slot and starts a silent loop on it (mixerTestSparePcm: static, the program's own, so no fence or free can reach its
// sample) under the playing world's latch, for ms (500 by default), then stops and frees it; a later winner meets no free
// slot meanwhile. Update prints its start, the first consumed status with its generation playing beside 127 others (128
// mixed: "witnessed") and its end; an arm with no such update in 10 s lapses, said so. Init forgets a voice in play
static short				mixerTestSparePcm[SND_MIX_BLOCK * 10];
struct mixerTestSpare_t
{
	int				askedMs;	// armed with this length; 0 none
	int				armedMs;	// Sys_Milliseconds at the arm
	int				slot;		// the voice's slot; -1 none
	int				startMs;
	bool			witnessed;
};
static mixerTestSpare_t		mixerTestSpare = { 0, 0, -1, 0, false };
//puncho end
#endif
//puncho - R2c (R-R2-31, DR-375): the rooms a map may hold at once, read at each begin hook; not archived
idCVar s_acousticRooms( "s_acousticRooms", "4", CVAR_SOUND | CVAR_INTEGER, "Room slots of a baked map, read at map load", 1, SND_MIX_MAX_ROOMS );
idCVar s_roomHeadphones( "s_roomHeadphones", "1", CVAR_SOUND | CVAR_ARCHIVE | CVAR_BOOL, "CIPIC-124 binaural HRTF decode of 4-channel FOA room bus (1 = headphones, 0 = stereo matrix)" );
static const int ROOM_LIVE_BUDGET = 800;	//puncho - R2c (R-R2-34, DR-501): CostUnits, the pool's liveBudget
//puncho - TE7a2b (DR-718): six long rooms at s_acousticRooms 6 still fit beside the near input's one reservation
static_assert( SND_MIX_MAX_ROOMS * SND_CONV_SHORT_PARTITIONS + SND_CONV_NEAR_UNITS <= ROOM_LIVE_BUDGET,
			   "TE7a2b: 6 x 128 + 32 = 800: six long rooms and P's near input in the pool's budget" );

//puncho start - R3b3 (R-R3-49, R-R3-50, R-R3-52): the merge's record is the hardware's member roomMerge (DR-570 ruling 4,
// mixerRoomMerge_t in MX_SoundHardware.h)
unsigned int SndOcc_FloodInspections();		// snd_occlusion.cpp: the current flood's edge inspections (AXR3b2T2-2)

// a zone's terminal failure, read only with the map's bits, a zone inside their extent and the map prepared
static bool Mixer_ZoneFailed( const int zone, const int numZones, const unsigned char* bits )
{
	return bits != NULL && zone >= 0 && zone < numZones && ( ( bits[zone >> 3] >> ( zone & 7 ) ) & 1 ) != 0;
}

//puncho - R3b3 round 2 (AXR3b3S-1): a zone's build completed with both levels silent (a zero-partition IR) is its
// outcome, not a pending one: READY until its admission makes it LIVE, nothing waits for it meanwhile
static bool Mixer_ZoneSilentDone( const idSoundReverbMix& pool, const unsigned int mapSerial, const int zone, const int numZones )
{
	sndIRLevel_t early, late;
	return zone >= 0 && zone < numZones && pool.GetBuiltLevels( mapSerial, zone, early, late, NULL ) && early.silent && late.silent;
}

// R-R3-49: a slot's status level is its room's residual only under its publication identity: LIVE and not closing on
// this map, the identity's epoch, zone and incarnation the slot's and the status's, and the status's sequence inside
// the identity's published range and acknowledged; any other is 0, never a guess from a reused slot
static double Mixer_RoomResidual( const sndRoomPubIdentity_t* id, const sndMixRoom_t& entry, const int state, const int zone,
								  const sndMixRoomStatus_t& status, const unsigned long long statusSequence, const unsigned long long acknowledged,
								  const unsigned long long published, const unsigned int mapSerial, const unsigned int epoch )
{
	if( id == NULL || id->used == 0 || state != SND_ROOM_LIVE || entry.fadeOut != 0 || epoch == 0 || id->epoch != epoch ||
			id->mapSerial != mapSerial || id->zone != zone || id->incarnation != entry.incarnation || status.incarnation != entry.incarnation ||
			statusSequence < id->firstSequence || statusSequence > id->lastSequence || statusSequence > acknowledged ||
			acknowledged > published || status.tail < 0 || !SndRoomSend_Finite( status.level ) || status.level < 0.0f )
	{
		return 0.0;
	}
	return ( double )status.level;
}

/*
========================
Mixer_MergeRoomWants

R-R3-49, R-R3-50: at a serial's first ordinary tick, its frozen source sums (every eligible candidate, before voice
selection) and one status snapshot's matched residuals give each source-fed zone its acoustic score; R3b1's merge
then orders HOLD P, the previous HOLD, FED by score, the other live rooms RING, the candidate and the two-portal
neighbours. Each kept want takes its zone's track values from R3a3's wants; a FED zone R3a3 did not want takes its own
track's (RoomTrackWant: the preparation tracks every FED zone, DR-570); any other zone R3a3 did not want has none (0).
Any other tick passes that merge again: no candidate pass, accumulation, status read or preparation
========================
*/
static int Mixer_MergeRoomWants( idSoundReverb& reverb, const idSoundReverbMix& pool, const sndMixRoom_t* rooms, const sndMixStatus_t& status,
								 const unsigned long long acknowledged, const unsigned long long published, const unsigned int mapSerial, const int lastLiveP,
								 const int usableSlots, const bool pFailed, const bool ordinary, const int* liveZones, const int numLive, const int numZones,
								 idSoundOcclusion* occ, const int listenerArea, const idVec3& listenerPos, sndRoomWant_t* wants, const int numBase,
								 mixerRoomMerge_t& m )	//puncho - PB2b: listenerPos, for the neighbours by place
{
	const unsigned int serial = reverb.RoomSerial();
	if( serial == 0 )
	{
		m.serial = 0;
		m.numWants = m.numFed = 0;
		return numBase;		// the rooms unarmed: R3a3's wants as its builder made them
	}
	if( ordinary && m.serial != serial )
	{
		m.serial = serial;
		const int P = ( reverb.PhysicalZone() >= 0 && reverb.PhysicalZone() < numZones ) ? reverb.PhysicalZone() : -1;
		const bool pLive = P >= 0 && pool.SlotOfZone( P ) >= 0;
		//puncho - R3b3 round 2 (AXR3b3S-1): P completed silent holds no previous room for a fallback
		m.pSilent = Mixer_ZoneSilentDone( pool, mapSerial, P, numZones );
		const bool pPending = SndRoomWants_Pending( P >= 0, pLive || m.pSilent, pFailed );
		const bool prevLive = lastLiveP >= 0 && pool.SlotOfZone( lastLiveP ) >= 0;
		double slotResidual[SND_MIX_MAX_ROOMS];
		for( int s = 0; s < SND_MIX_MAX_ROOMS; s++ )
		{
			slotResidual[s] = Mixer_RoomResidual( reverb.RoomPubIdentity( s ), rooms[s], pool.State( s ), pool.Zone( s ), status.rooms[s],
												  status.sequence, acknowledged, published, mapSerial, reverb.RoomSourceEpoch() );
			//puncho - R3b3 round 2 (AXR3b3S-7): its inputs and identity as the residual read them, for the capture
			mixerRoomMerge_t::slot_t& e = m.slots[s];
			const sndRoomPubIdentity_t* id = reverb.RoomPubIdentity( s );
			memset( &e.id, 0, sizeof( e.id ) );
			if( id != NULL )
			{
				e.id = *id;
			}
			e.incarnation = rooms[s].incarnation;
			e.statusIncarnation = status.rooms[s].incarnation;
			e.state = pool.State( s );
			e.zone = pool.Zone( s );
			e.fadeOut = rooms[s].fadeOut;
			e.tail = status.rooms[s].tail;
			e.level = status.rooms[s].level;
			e.residual = ( float )slotResidual[s];		// exact: a status level or 0
		}
		m.statusSequence = status.sequence;
		m.acknowledged = acknowledged;
		m.published = published;
		m.mapSerial = mapSerial;
		m.epoch = reverb.RoomSourceEpoch();
		// the source-fed zones' best 16 by score, ties the lower zone: no FED want past them can be kept
		int fedZones[SND_ROOMMERGE_MAX_WANTS];
		float fedScores[SND_ROOMMERGE_MAX_WANTS];
		int numFed = 0;
		for( int z = 0; z < numZones; z++ )
		{
			double sumW2 = 0.0;
			int count = 0;
			bool hasSource = false;
			if( !reverb.RoomCandidate( serial, z, sumW2, count, hasSource ) || !SndRoomWants_Fed( hasSource, sumW2 ) )
			{
				continue;
			}
			double residual = 0.0;
			for( int s = 0; s < SND_MIX_MAX_ROOMS; s++ )
			{
				residual += ( pool.Zone( s ) == z ) ? slotResidual[s] : 0.0;
			}
			float score;
			if( !SndRoomScore_Acoustic( sumW2, residual, score ) )
			{
				continue;		// no score for zero power, never log( 0 )
			}
			if( numFed == SND_ROOMMERGE_MAX_WANTS && !( score > fedScores[numFed - 1] ) )
			{
				continue;
			}
			int at = ( numFed < SND_ROOMMERGE_MAX_WANTS ) ? numFed++ : numFed - 1;
			while( at > 0 && fedScores[at - 1] < score )
			{
				fedZones[at] = fedZones[at - 1];
				fedScores[at] = fedScores[at - 1];
				at--;
			}
			fedZones[at] = z;
			fedScores[at] = score;
		}
		int candidate = -1;
		for( int j = 0; j < numBase && candidate < 0; j++ )
		{
			candidate = ( wants[j].kind == SND_ROOM_WANT_PREPARE ) ? wants[j].zone : -1;
		}
		int neighbours[SND_ROOMNBR_MAX_ZONES];
		//puncho - PB2b (trap 3): and the rooms by the listener's 27 cells, P left out
		const int numNeighbours = ( occ != NULL && listenerArea >= 0 ) ? occ->RoomPrepareNeighbours( listenerArea, listenerPos, P, neighbours ) : 0;
		sndRoomMergeIn_t mi;
		mi.P = P;
		mi.prevHold = SndRoomWants_PrevHold( lastLiveP, P, prevLive, usableSlots, pPending, true ) ? lastLiveP : -1;
		//puncho - NPB: (B6) the second hold is the echo room E while its weight is above 0 (s_acousticPlace), else today's: never a third
		const int placeHold = reverb.PlaceHoldRoom();
		if( placeHold >= 0 && placeHold < numZones && placeHold != P )
		{
			mi.prevHold = placeHold;
		}
		mi.fedZones = fedZones;
		mi.fedScores = fedScores;
		mi.numFed = numFed;
		mi.liveZones = liveZones;
		mi.numLive = numLive;
		mi.candidate = candidate;
		mi.neighbours = neighbours;
		mi.numNeighbours = numNeighbours;
		mi.numZones = numZones;
		sndRoomMergeWant_t merged[SND_ROOMMERGE_MAX_WANTS];
		m.numWants = SndRoomWants_Merge( mi, merged, SND_ROOMMERGE_MAX_WANTS );
		m.numFed = 0;
		for( int k = 0; k < m.numWants; k++ )
		{
			sndRoomWant_t& w = m.wants[k];
			memset( &w, 0, sizeof( w ) );
			w.filterCoef = 1.0f;
			bool based = false;
			for( int j = 0; j < numBase; j++ )
			{
				if( wants[j].zone == merged[k].zone )
				{
					w = wants[j];		// R3a3's track values, the first (the higher kind) of the zone
					based = true;
					break;
				}
			}
			if( !based && merged[k].kind == SND_ROOM_WANT_FED )
			{
				//puncho - R3b3 (DR-570 ruling 2): a FED zone R3a3 did not want: its own track of this serial's preparation
				reverb.RoomTrackWant( merged[k].zone, w );
			}
			w.zone = merged[k].zone;
			w.kind = merged[k].kind;
			bool hasSource = false;
			m.count[k] = 0;
			m.sumW2[k] = m.residual[k] = 0.0;
			reverb.RoomCandidate( serial, w.zone, m.sumW2[k], m.count[k], hasSource );
			for( int s = 0; s < SND_MIX_MAX_ROOMS; s++ )
			{
				m.residual[k] += ( pool.Zone( s ) == w.zone ) ? slotResidual[s] : 0.0;
			}
			//puncho - R3b3 round 2 (AXR3b3S-6): every kept want's score from its frozen sum and matched residual, HOLD and
			// RING too (a FED one's is its rank's, the same expression); no power: -200, never log( 0 )
			SndRoomScore_Acoustic( m.sumW2[k], m.residual[k], w.score );
			m.numFed += ( w.kind == SND_ROOM_WANT_FED ) ? 1 : 0;
		}
		//puncho start - R3b3 round 2 (AXR3b3S-7, AXR3b3S-8): every zone with candidates: its matched residual, score and
		// want kind (-1 none) in this serial's capture row, and the overlay's zones the wants left out
		int numRows = 0;
		sndRoomCapZone_t* rows = reverb.RoomCaptureZones( numRows );
		//puncho - R3b3 round 3 (AXR3b3S2-5): the overlay pages them, 8 a page and the next page every 64 serials
		//puncho - R3b3 round 4 (AXR3b3S3-3): over this merge's count, counted first by the pass's own test (round 3 took
		// the last merge's, so a count that shrank showed a page past it, and none of its zones, for one merge)
		int numBeyond = 0;
		for( int z = 0; z < numZones; z++ )
		{
			double sumW2 = 0.0;
			int count = 0;
			bool hasSource = false;
			reverb.RoomCandidate( serial, z, sumW2, count, hasSource );
			int kind = -1;
			for( int k = 0; k < m.numWants && kind < 0; k++ )
			{
				kind = ( m.wants[k].zone == z ) ? m.wants[k].kind : -1;
			}
			numBeyond += ( kind < 0 && count > 0 ) ? 1 : 0;
		}
		const int pages = ( numBeyond + 7 ) / 8;
		m.beyondPage = ( pages > 1 ) ? ( int )( ( serial >> 6 ) % ( unsigned int )pages ) : 0;
		m.numBeyondShown = 0;
		m.numBeyond = 0;
		for( int z = 0; z < numZones; z++ )
		{
			double sumW2 = 0.0;
			int count = 0;
			bool hasSource = false;
			reverb.RoomCandidate( serial, z, sumW2, count, hasSource );
			if( count <= 0 )
			{
				continue;
			}
			double residual = 0.0;
			for( int s = 0; s < SND_MIX_MAX_ROOMS; s++ )
			{
				residual += ( pool.Zone( s ) == z ) ? slotResidual[s] : 0.0;
			}
			float score;
			const bool scored = SndRoomScore_Acoustic( sumW2, residual, score );
			int kind = -1;
			for( int k = 0; k < m.numWants && kind < 0; k++ )
			{
				kind = ( m.wants[k].zone == z ) ? m.wants[k].kind : -1;
			}
			for( int r = 0; r < numRows; r++ )
			{
				if( rows[r].u[RSZ_U_ROOM_SERIAL] == serial && rows[r].i[RSZ_I_ZONE] == z )
				{
					rows[r].d[RSZ_D_RESIDUAL] = residual;
					rows[r].i[RSZ_I_HAS_SCORE] = scored ? 1 : 0;
					rows[r].f[RSZ_F_SCORE] = score;
					rows[r].i[RSZ_I_WANT_KIND] = kind;
				}
			}
			if( kind < 0 && count > 0 )
			{
				if( m.numBeyond / 8 == m.beyondPage )
				{
					const int b = m.numBeyond & 7;
					m.beyondZone[b] = z;
					m.beyondCount[b] = count;
					m.beyondScore[b] = score;
					m.beyondPower[b] = sumW2;
					m.beyondResidual[b] = residual;
					m.numBeyondShown = b + 1;
				}
				m.numBeyond++;
			}
		}
		assert( m.numBeyond == numBeyond );	//puncho - R3b3 round 4 (AXR3b3S3-3): the two passes count alike
		//puncho end
	}
	if( m.serial == 0 )
	{
		return numBase;		// a fence tick before this map's first merge
	}
	for( int k = 0; k < m.numWants; k++ )
	{
		wants[k] = m.wants[k];
	}
	return m.numWants;
}

// R-R3-54: one publication's post-tick rooms with their input status, its first 8 failure bytes, the commands of every
// voice not OFF as the frame carries them (after the slot patch), and the wants of its tick
static void Mixer_CapturePublication( sndRoomCapPub_t& pub, const sndMixFrame_t& frame, const idSoundReverbMix& pool, const sndMixRoom_t* rooms,
									  const sndMixStatus_t& status, const mixerRoomMerge_t& m, const unsigned char* bits, const int numZones )
{
	pub.u[RSP_U_STATUS_SEQUENCE] = status.sequence;
	for( int b = 0; b < 8; b++ )
	{
		pub.i[RSP_I_FAILED_BITS_0 + b] = ( bits != NULL && b < ( numZones + 7 ) / 8 ) ? bits[b] : -1;
	}
	for( int s = 0; s < SND_ROOMCAP_PUB_ROOMS && s < SND_MIX_MAX_ROOMS; s++ )
	{
		sndRoomCapRoom_t& r = pub.rooms[s];
		r.i[RSR_I_ZONE] = pool.Zone( s );
		r.i[RSR_I_STATE] = pool.State( s );
		r.i[RSR_I_PUB_INCARNATION] = ( int )rooms[s].incarnation;
		r.i[RSR_I_LIVE] = rooms[s].live;
		r.i[RSR_I_FADE_OUT] = rooms[s].fadeOut;
		r.i[RSR_I_TAIL] = status.rooms[s].tail;
		r.i[RSR_I_DRAINED] = status.rooms[s].drained;
		r.i[RSR_I_FADED] = status.rooms[s].faded;
		r.i[RSR_I_STATUS_INCARNATION] = ( int )status.rooms[s].incarnation;
		r.f[RSR_F_IN_GAIN] = rooms[s].inGain;
		r.f[RSR_F_EARLY] = rooms[s].earlyGain;
		r.f[RSR_F_LATE] = rooms[s].lateGain;
		r.f[RSR_F_FILTER] = rooms[s].filterCoef;
		r.f[RSR_F_LEVEL] = status.rooms[s].level;
		//puncho - R3b3 part 1f (AXR3b3T-4): the post-tick map's own answer for the row's zone, the one PublishFrame's
		// routing read (its fed bit, not the input gain a send of 0 or past 4 zeroes)
		r.f[RSR_F_SLOT_FED] = ( pool.SlotOfZone( pool.Zone( s ) ) == s ) ? 1.0f : 0.0f;
	}
	int n = 0;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		const sndVoiceCmd_t& v = frame.voices[i];
		if( v.state == SND_VOICE_OFF )
		{
			continue;
		}
		if( n == SND_ROOMCAP_PUB_COMMANDS )
		{
			pub.i[RSP_I_NUM_COMMANDS] = -1;		// overflow: the reader refuses the capture
			break;
		}
		sndRoomCapCommand_t& c = pub.commands[n++];
		c.i[RSM_I_VOICE_SLOT] = i;
		c.i[RSM_I_GENERATION] = ( int )v.generation;
		c.i[RSM_I_STATE] = v.state;
		c.i[RSM_I_START] = v.startFrame;
		c.i[RSM_I_SAMPLE_FRAMES] = v.leadin.numFrames;	// R3b3 round 2 (AXR3b3S-7): the id is CaptureRoomEvidence's
		c.i[RSM_I_SEND_SLOTS] = v.sendSlots;
		c.i[RSM_I_TAP] = v.tap;
		c.i[RSM_I_CANDIDATE] = -1;
		c.f[RSM_F_DRY_GAIN] = v.dryGain;
		c.f[RSM_F_OWN_GAIN] = v.sendGain;
		c.f[RSM_F_COUPLED_GAIN] = v.coupledGain;
		c.f[RSM_F_PITCH] = v.pitch;
		c.f[RSM_F_FILTER] = v.filterCoef;
		for( int k = 0; k < 2 * SND_VOICE_MAX_OUT; k++ )
		{
			c.f[RSM_F_MATRIX_0 + k] = v.matrix[k / SND_VOICE_MAX_OUT][k % SND_VOICE_MAX_OUT];
		}
	}
	if( pub.i[RSP_I_NUM_COMMANDS] != -1 )
	{
		pub.i[RSP_I_NUM_COMMANDS] = n;
	}
	pub.i[RSP_I_NUM_WANTS] = Min( m.numTickWants, ( int )SND_ROOMCAP_PUB_WANTS );
	for( int k = 0; k < pub.i[RSP_I_NUM_WANTS]; k++ )
	{
		const sndRoomWant_t& w = m.tickWants[k];
		sndRoomCapWant_t& c = pub.wants[k];
		c.i[RSW_I_ZONE] = w.zone;
		c.i[RSW_I_KIND] = w.kind;
		c.f[RSW_F_SCORE] = w.score;
		c.f[RSW_F_EARLY] = w.earlyGain;
		c.f[RSW_F_LATE] = w.lateGain;
		c.f[RSW_F_FILTER] = w.filterCoef;
		for( int e = 0; e < 8; e++ )
		{
			c.f[RSW_F_ENCODE_0 + e] = w.encode[e / 4][e % 4];
		}
	}
}
//puncho end
//puncho - R2c r6 (DR-529): a pool arena owns its pages. A Windows lock is per page and not counted, so an arena that
// shared a page with another block lost that page's lock at the other's unlock, and the load's trim paged it out.
// Each block is over-allocated with Mem_Alloc16 by a page, its arena aligned to a page inside it, and only the arena's
// range rounded up to whole pages is locked and unlocked: no other allocation holds a byte on those pages. The engine
// gives no page size (no call in sys_public.h or idLib), so 4,096: the page of Windows on x86, x64 and ARM64, the one
// system where the lock acts (posix's Sys_LockMemory is a stub).
static const size_t ROOM_PAGE_BYTES = 4096;
static size_t Mixer_RoomPages( size_t bytes )	// an arena's locked range: its bytes rounded up to whole pages
{
	return ( bytes + ROOM_PAGE_BYTES - 1 ) & ~( ROOM_PAGE_BYTES - 1 );
}
static size_t Mixer_RoomBacking( size_t bytes )	// the block Mem_Alloc16 makes for an arena: its pages and one more
{
	return Mixer_RoomPages( bytes ) + ROOM_PAGE_BYTES;
}
static void* Mixer_RoomArena( void* block )	// the block's first page boundary, under a page into it; NULL: NULL
{
	return ( void* )( ( ( uintptr_t )block + ROOM_PAGE_BYTES - 1 ) & ~( uintptr_t )( ROOM_PAGE_BYTES - 1 ) );
}
#ifndef ID_RETAIL
idCVar s_mixTestNoRoomMemory( "s_mixTestNoRoomMemory", "0", CVAR_SOUND | CVAR_BOOL, "Test a baked map with room allocation refused" );
idCVar s_mixTestDump( "s_mixTestDump", "0", CVAR_BOOL, "Dump mixer commands beside s_mixRecord's CSV" );

void idSoundHardware_Mixer::TestStall_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 || args.Argc() > 3 || ( args.Argc() == 3 && idStr::Icmp( args.Argv( 2 ), "hold" ) != 0 ) )
	{
		idLib::Printf( "usage: s_mixTestStall <ms> [hold] (applied by the next Update)\n" );
		return;
	}
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	hw.testStallMS = idMath::ClampInt( 0, 60000, atoi( args.Argv( 1 ) ) );
	hw.testHold = args.Argc() == 3;
	idLib::Printf( "mixer test: queued %d ms %s\n", hw.testStallMS, hw.testHold ? "hold" : "zeros" );
}

void idSoundHardware_Mixer::TestPurge_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		idLib::Printf( "usage: s_mixTestPurge <sample name from listSamples>\n" );
		return;
	}
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idSoundSample* sample = soundSystemLocal.samples[i];
		if( idStr::Icmp( sample->GetName(), args.Argv( 1 ) ) == 0 )
		{
			if( sample == soundSystemLocal.defaultSample )
			{
				idLib::Printf( "mixer test: refusing the missing-sound sample '%s'\n", sample->GetName() );
				return;
			}
			const uint64 begin = Sys_Microseconds();
			sample->FreeData();
			sample->LoadResource();
			idLib::Printf( "mixer purge: %s elapsedUs=%llu loaded=%d\n", sample->GetName(),
				( unsigned long long )( Sys_Microseconds() - begin ), sample->IsLoaded() ? 1 : 0 );
			return;
		}
	}
	idLib::Printf( "mixer test: sample '%s' not found\n", args.Argv( 1 ) );
}

// A pacifier can make the loop keep a candidate. Observe it before another pass can free it.
void idSoundHardware_Mixer::ReportKeptCandidates()
{
	if( !testLoadActive || !s_debugHardware.GetBool() )
	{
		return;
	}
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idSoundSample* sample = soundSystemLocal.samples[i];
		if( sample->WasMixerPurgeCandidate() )
		{
			idLib::Printf( "mixer purge kept: %s\n", sample->GetName() );
			sample->SetMixerPurgeCandidate( false );
			testLoadKept++;
		}
	}
}

void idSoundHardware_Mixer::TestViews_f( const idCmdArgs& args )
{
	const bool beginLoad = args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "beginLoad" ) == 0;
	const bool endLoad = args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "endLoad" ) == 0;
	if( args.Argc() != 1 && !beginLoad && !endLoad )
	{
		idLib::Printf( "usage: s_mixTestViews [beginLoad|endLoad]\n" );
		return;
	}
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( beginLoad )
	{
		hw.testLoadKept = 0;
		hw.testLoadWaits = hw.fenceWaits;
		hw.testLoadWaitUs = hw.fenceWaitUs;
		hw.testLoadActive = true;
		for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
		{
			soundSystemLocal.samples[i]->SetMixerPurgeCandidate( false );
		}
		idLib::Printf( "mixer load: begin waits=%u sumWaitUs=%llu\n", hw.testLoadWaits, ( unsigned long long )hw.testLoadWaitUs );
		return;
	}
	if( endLoad )
	{
		if( !hw.testLoadActive )
		{
			idLib::Printf( "mixer load: no beginLoad mark\n" );
			return;
		}
		hw.ReportKeptCandidates();
		idLib::Printf( "mixer load: waits=%u sumWaitUs=%llu kept=%u\n", hw.fenceWaits - hw.testLoadWaits,
			( unsigned long long )( hw.fenceWaitUs - hw.testLoadWaitUs ), hw.testLoadKept );
		hw.testLoadActive = false;
	}
	int loaded = 0, valid = 0;
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		const idSoundSample* sample = soundSystemLocal.samples[i];
		sndSampleView_t view;
		const char* reason = NULL;
		const bool hasView = sample->GetView( view, &reason );
		loaded += sample->IsLoaded() ? 1 : 0;
		valid += hasView ? 1 : 0;
		if( sample->IsLoaded() && !hasView )
		{
			idLib::Printf( "mixer view: %s: %s\n", sample->GetName(), reason );
		}
	}
	idLib::Printf( "mixer views: total=%d loaded=%d valid=%d loadedWithoutView=%d\n",
		soundSystemLocal.samples.Num(), loaded, valid, loaded - valid );
}
#endif

void idSoundHardware_Mixer::PrepareSettings( const float* values )
{
	// Copy masterdemo::CleanSettings' parameter mapping, including both HDR clean passes.
	float v[NUM_SETTINGS];
	memcpy( v, values, sizeof( v ) );
	const float oldHeadroom = hdrParms.headroomDb;
	SndHdr_DefaultParms( hdrParms );
	hdrParms.minTopDb = hdrParms.referenceDb + v[HDR_CEILING];
	hdrParms.headroomDb = -v[HDR_CEILING];
	hdrParms.releaseTime = v[HDR_RELEASE] * 0.001f;
	SndHdr_CleanParms( hdrParms );
	v[HDR_CEILING] = -hdrParms.headroomDb;
	hdrParms.minTopDb = hdrParms.referenceDb + v[HDR_CEILING];
	SndHdr_CleanParms( hdrParms );
	hdrOn = v[HDR_ON] != 0.0f;
	sndMasterParms_t p;
	SndMaster_DefaultParms( p );
	p.eqOn = v[EQ_ON] != 0.0f;
	p.compOn = v[COMP_ON] != 0.0f;
	p.lowHz = v[LOW_HZ];
	p.lowDb = v[LOW_DB];
	p.highHz = v[HIGH_HZ];
	p.highDb = v[HIGH_DB];
	p.compThresholdDb = v[HDR_CEILING] - v[COMP_UNDER];
	p.compRatio = v[COMP_RATIO];
	p.compAttackMs = v[COMP_ATTACK];
	p.compReleaseMs = v[COMP_RELEASE];
	p.makeupDb = v[MAKEUP];
	p.limitCeilingDb = v[LIMIT_CEILING];
	p.limitHoldMs = v[LIMIT_HOLD];
	p.limitReleaseMs = v[LIMIT_RELEASE];
	p.linkPower = 1;
	SndMaster_CleanParms( p );
	SndMaster_Prepare( masterCoefs, p );
	if( hdrParms.headroomDb != oldHeadroom )
	{
		hdrSerial++;
	}
}

idSoundHardware_Mixer::idSoundHardware_Mixer() : gate( 1 ), inBlock( 0 ), pulls( 0 ), maxPublishWaitUs( 0 )
{
	mixerMemory = NULL;
	freeHead = freeCount = 0;
	memset( freeSlots, 0, sizeof( freeSlots ) );
	generation = resetSerial = hdrSerial = 0;
	stopSequence = 0;
	memset( &hdrParms, 0, sizeof( hdrParms ) );
	memset( &masterCoefs, 0, sizeof( masterCoefs ) );
	memset( &lastStatus, 0, sizeof( lastStatus ) );
	reverbOwner = NULL;
	memset( roomMemory, 0, sizeof( roomMemory ) );
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	memset( &roomMerge, 0, sizeof( roomMerge ) );	//puncho - R3b3: zero as the file-scope record it replaces started
	roomCapacity = roomCount = usableSlots = 0;
	prevOwnZone = -1;
	roomZoneFailed = NULL;
	roomWarned = roomBootstrap = false;
	roomPrepared = true;
	memset( roomWorkUs, 0, sizeof( roomWorkUs ) );
	memset( roomLoadUs, 0, sizeof( roomLoadUs ) );
	roomWorkCount = roomLoadCount = 0;
	for( int i = 0; i < 64; i++ )
	{
		roomBlockUs[i].store( 0, std::memory_order_relaxed );
	}
	roomBlockCount.store( 0, std::memory_order_relaxed );
	roomTakeUs = 0;
	memset( roomReserve, 0, sizeof( roomReserve ) );
	roomAllocUs = roomAttachUs = roomTakeThreadUs = roomReserveUs = roomUnreservedTakes = 0;
	roomPeakBytes = 0;
	roomReservedCount = 0;
	roomTakeThreadValid = false;
	roomLockFailures = 0;
	roomReserveBlockBytes = 0;
	clockBaseUs = clockBaseTicks = 0;
	reverbMapSerial = 0;
	reverbTickUs = 0;
	reverbMaxTickUs = 0;
	reverbRefusedSeen = 0;
	reverbRefusedSerial = ~0u;
	vuMeterRMS = vuMeterPeak = NULL;
	lastResetTime = streamChannels = 0;
	memset( blockTimes, 0, sizeof( blockTimes ) );
	blockTimeIndex = lateBlocks = 0;
	lastSequence = 0;
	fences = fenceWaits = stalls = 0;
	maxFenceWaitUs = fenceWaitUs = 0;
	memset( settingValues, 0, sizeof( settingValues ) );
	hdrOn = meters = false;
	firstMeterSequence = 0;
	memset( meterPeakTimes, 0, sizeof( meterPeakTimes ) );
	memset( hudRms, 0, sizeof( hudRms ) );
	memset( hudPeak, 0, sizeof( hudPeak ) );
	memset( hudPeakHold, 0, sizeof( hudPeakHold ) );
	memset( hudPeakHoldTimes, 0, sizeof( hudPeakHoldTimes ) );
	memset( hudChannelNames, 0, sizeof( hudChannelNames ) );
	hudLastMeterMs = 0;
	hudMetersValid = false;
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;
	specSetup = NULL;
	specArena = NULL;
	memset( specHann, 0, sizeof( specHann ) );
	memset( specBandEdges, 0, sizeof( specBandEdges ) );
	for( int i = 0; i < SPEC_RING_SIZE; i++ )
	{
		specRingL[i].store( 0.0f, std::memory_order_relaxed );
		specRingR[i].store( 0.0f, std::memory_order_relaxed );
	}
	specTapEnabled.store( 0, std::memory_order_relaxed );
	specWritePos.store( 0, std::memory_order_relaxed );
	specEnablePos = 0;
	specLastReadPos = 0;
	for( int i = 0; i < SPEC_NUM_BANDS; i++ )
	{
		specBandDb[i] = -99.0f;
		specBandPeakDb[i] = -99.0f;
		specBandPeakTimes[i] = 0;
	}
	specValid = false;
	recordRing = NULL;
	recordFile = NULL;
	recordActive.store( 0, std::memory_order_relaxed );
	recordWritePos.store( 0, std::memory_order_relaxed );
	recordReadPos.store( 0, std::memory_order_relaxed );
	recordDroppedBlocks.store( 0, std::memory_order_relaxed );
	recordFramesWritten = 0;
	memset( recordLeftWeights, 0, sizeof( recordLeftWeights ) );
	memset( recordRightWeights, 0, sizeof( recordRightWeights ) );
	recordRecentPeak = 0.0f;
	recordApplyMasterGain = true;
	recordWriteFailed = false;
	recordRelPath[0] = '\0';
	recordLastSavedPath[0] = '\0';
	lastPerfPrintTime = showMixer = 0;
	publishUs = 0;
	reportedMaxPublishWaitUs = 0;
#ifndef ID_RETAIL
	testLoadKept = testLoadWaits = 0;
	testLoadWaitUs = 0;
	testLoadActive = false;
	testStallMS = 0;
	testHold = false;
	testZeroUntilUs.store( 0 );
	testHoldMS.store( 0 );
	testHoldStartUs.store( 0 );
	testHoldEndUs.store( 0 );
#endif
#if defined( _DEBUG )
	insideSampleFree = false;
#endif
}

idSoundHardware_Mixer::~idSoundHardware_Mixer()
{
	StopAudioRecord();
	FreeSpectrum();
	if( roomZoneFailed != NULL )
	{
		Mem_Free( roomZoneFailed );
		roomZoneFailed = NULL;
	}
}

void idSoundHardware_Mixer::Init()
{
	assert( idLib::IsMainThread() );
	assert( gate.load( std::memory_order_seq_cst ) != 0 );
	maxPublishWaitUs.store( 0, std::memory_order_relaxed ); //puncho - DR-318: a new reporting interval.
	reportedMaxPublishWaitUs = 0;
	cmdSystem->AddCommand( "listDevices", idSoundSink_XAudio2::ListDevices, 0, "Lists the connected sound devices", NULL );
	cmdSystem->AddCommand( "s_recordAudio", RecordAudio_f, CMD_FL_SOUND, "Record mixed stereo WAV to debug/audio/: [start [tag] [raw] | stop | status] (raw: without the volume of s_volume_dB; no args toggles)" );
#ifndef ID_RETAIL
	cmdSystem->AddCommand( "s_mixTestStall", TestStall_f, CMD_FL_SOUND, "Temporarily zero or hold the mixer pull" );
	cmdSystem->AddCommand( "s_mixTestPurge", TestPurge_f, CMD_FL_SOUND, "Free and reload a named sound sample" );
	cmdSystem->AddCommand( "s_mixTestViews", TestViews_f, CMD_FL_SOUND, "Report views, or mark/report a load with beginLoad/endLoad" );
	testStallMS = 0;
	testHold = false;
	testZeroUntilUs.store( 0 );
	testHoldMS.store( 0 );
#endif
	Sys_Microseconds();	// initialise the clock divisor before XAudio2 can pull
	//puncho - R3a3 (R-R3-77, AXR3a3S-5): P -1, no track, no cache and no lastLiveP after a restart, failed ones too
	prevOwnZone = -1;
	//puncho - R3b3 round 3 (AXR3b3S2-4): and no merge, so the new epoch's first fence passes no old want
	memset( &roomMerge, 0, sizeof( roomMerge ) );
	if( reverbOwner != NULL )
	{
		reverbOwner->ResetRooms();
	}
	if( !sink.Open( this ) )
	{
		Shutdown();
		return;
	}
	idSoundVoice::InitSurround( sink.OutputChannels(), sink.ChannelMask() );
	const size_t mixerBytes = idSoundMixer::MemoryBytes();
	mixerMemory = Mem_Alloc16( Mixer_RoomBacking( mixerBytes ), TAG_AUDIO );
	if( mixerMemory == NULL || !mixer.Init( Mixer_RoomArena( mixerMemory ) ) )
	{
		idLib::Warning( "sound mixer: could not allocate or initialise the mixer" );
		Shutdown();
		return;
	}
	LockRoomBlock( mixerMemory, mixerBytes );
	//puncho - C4-R: Init runs behind the shut/wait gate, before a new sequence domain.
	//puncho - R2c (R-R2-36): the pool's Init once, detached; a restart keeps the map's targets and failure bits, and
	// later updates attach the slots again, the own room first when a bake is current
	reverbMix.Init();
	reverbMix.ReclaimAll();
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	roomBootstrap =roomPrepared && roomCapacity > 0 && reverbOwner != NULL && reverbOwner->acoustics != NULL;
	//puncho - R2c r4 (DR-526): the memory a restart takes again is the reserve, made here; the takes allocate nothing
	ReserveRooms();
#if defined( MIXER_THREAD_CLOCK )
	clockBaseUs = Sys_Microseconds();
	clockBaseTicks = __rdtsc();
#endif
	link.Init();
	mixRecordMeterSequence = 0;	//puncho - DL4 r3 (AXDL4R-8): the new link's sequences start again
	freeHead = 0;
	freeCount = SND_MIX_MAX_VOICES;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		freeSlots[i] = i;
		voices[i].slot = i;
		memset( &voices[i].command, 0, sizeof( voices[i].command ) );
		memset( &voices[i].leadinView, 0, sizeof( voices[i].leadinView ) );
		memset( &voices[i].loopView, 0, sizeof( voices[i].loopView ) );
		voices[i].started = voices[i].noMeter = false;
		voices[i].ClearRoom();	//puncho - R3b3 round 2 (AXR3b3S-3): a device reset keeps no room command
		//puncho - DL8b1 (AXDL7R-4): a new link's sequences start again, so no kept life, reclaimed generation, life's first
		// publication or reservation survives it (an acknowledged old stop at sequence 4 reopened at the new 3)
		memset( voices[i].kept, 0, sizeof( voices[i].kept ) );
		voices[i].reclaimed = 0;
		voices[i].startSequence = 0;
		voices[i].reserved = 0;
	}
	stopSequence = 0;
	vuMeterRMS = console->CreateGraph( sink.OutputChannels() );
	vuMeterPeak = console->CreateGraph( sink.OutputChannels() );
	vuMeterRMS->Enable( false );
	vuMeterPeak->Enable( false );
	vuMeterPeak->SetFillMode( idDebugGraph::GRAPH_LINE );
	vuMeterPeak->SetBackgroundColor( idVec4( 0.0f, 0.0f, 0.0f, 0.0f ) );
	vuMeterRMS->AddGridLine( 0.500f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	vuMeterRMS->AddGridLine( 0.250f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	vuMeterRMS->AddGridLine( 0.125f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	const char* channelNames[] = { "L", "R", "C", "S", "Lb", "Rb", "Lf", "Rf", "Cb", "Ls", "Rs" };
	memset( hudChannelNames, 0, sizeof( hudChannelNames ) );
	int named = 0;
	for( int ci = 0; ci < ( int )( sizeof( channelNames ) / sizeof( channelNames[0] ) ) && named < sink.OutputChannels(); ci++ )
	{
		if( ( sink.ChannelMask() & BIT( ci ) ) != 0 )
		{
			vuMeterRMS->SetLabel( named, channelNames[ci] );
			idStr::Copynz( hudChannelNames[named], channelNames[ci], sizeof( hudChannelNames[named] ) );
			named++;
		}
	}
	for( ; named < sink.OutputChannels() && named < SND_MIX_MAX_OUT; named++ )
	{
		idStr::snPrintf( hudChannelNames[named], sizeof( hudChannelNames[named] ), "C%d", named );
	}
	// Precompute ITU-R BS.775 stereo folddown weights for WAV capture
	memset( recordLeftWeights, 0, sizeof( recordLeftWeights ) );
	memset( recordRightWeights, 0, sizeof( recordRightWeights ) );
	const int outCh = Min( sink.OutputChannels(), SND_MIX_MAX_OUT );
	if( outCh == 1 )
	{
		recordLeftWeights[0] = 1.0f;
		recordRightWeights[0] = 1.0f;
	}
	else if( outCh == 2 )
	{
		recordLeftWeights[0] = 1.0f;
		recordRightWeights[1] = 1.0f;
	}
	else
	{
		// Bit indices match WAVEFORMATEXTENSIBLE speaker positions (FL, FR, FC, LFE, BL, BR, FLC, FRC, BC, SL, SR)
		static const float kL[11] = { 1.0f, 0.0f, 0.70710678f, 0.5f, 0.70710678f, 0.0f, 0.85f, 0.25f, 0.5f, 0.70710678f, 0.0f };
		static const float kR[11] = { 0.0f, 1.0f, 0.70710678f, 0.5f, 0.0f, 0.70710678f, 0.25f, 0.85f, 0.5f, 0.0f, 0.70710678f };
		int chIdx = 0;
		for( int bit = 0; bit < 11 && chIdx < outCh; bit++ )
		{
			if( ( sink.ChannelMask() & BIT( bit ) ) != 0 )
			{
				recordLeftWeights[chIdx] = kL[bit];
				recordRightWeights[chIdx] = kR[bit];
				chIdx++;
			}
		}
		if( chIdx == 0 && outCh >= 2 )
		{
			recordLeftWeights[0] = 1.0f;
			recordRightWeights[1] = 1.0f;
		}
		else
		{
			// Normalize multi-channel fold-down weights so full-scale surround mixes cannot clip stereo output
			float sumL = 0.0f, sumR = 0.0f;
			for( int c = 0; c < outCh; c++ )
			{
				sumL += recordLeftWeights[c];
				sumR += recordRightWeights[c];
			}
			const float maxSum = Max( sumL, sumR );
			if( maxSum > 1.0f )
			{
				const float inv = 1.0f / maxSum;
				for( int c = 0; c < outCh; c++ )
				{
					recordLeftWeights[c] *= inv;
					recordRightWeights[c] *= inv;
				}
			}
		}
	}
	specTapEnabled.store( 0, std::memory_order_relaxed );
	specWritePos.store( 0, std::memory_order_relaxed );
	specEnablePos = 0;
	specLastReadPos = 0;
	specValid = false;
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;

	for( int i = 0; i < NUM_SETTINGS; i++ )
	{
		settingValues[i] = mixerSettings[i].GetFloat();
	}
	PrepareSettings( settingValues );
	meters = false;
	firstMeterSequence = 0;
	memset( meterPeakTimes, 0, sizeof( meterPeakTimes ) );
	memset( hudRms, 0, sizeof( hudRms ) );
	memset( hudPeak, 0, sizeof( hudPeak ) );
	memset( hudPeakHold, 0, sizeof( hudPeakHold ) );
	memset( hudPeakHoldTimes, 0, sizeof( hudPeakHoldTimes ) );
	hudLastMeterMs = 0;
	hudMetersValid = false;
	resetSerial++;
	streamChannels = sink.OutputChannels();
	mixerOutputEnergy.store( 0u, std::memory_order_release );	//puncho - DL8b2 (carried row 35): the new stream's, none yet
#ifndef ID_RETAIL
	mixerTestSpare.slot = -1;	//puncho - DL8b2 (AXDL5AR-4): the voices above start again; a test voice in play is gone
	mixerTestSpare.askedMs = 0;
#endif
	memset( &lastStatus, 0, sizeof( lastStatus ) );
	memset( blockTimes, 0, sizeof( blockTimes ) );
	blockTimeIndex = lateBlocks = 0;
	lastSequence = 0;
	// The first frame of this link is empty even when an owner survived Shutdown.
	if( reverbOwner != NULL )
	{
		AcquireReverbCarrier();
		reverbOwner->OnCarrierReacquired();
	}
	PublishFrame( false ); // ReclaimAll permits this one empty restart frame.
	gate.store( 0, std::memory_order_seq_cst );	// last: every object a pull may read is ready
}

void idSoundHardware_Mixer::ShutAndWait()
{
	gate.store( 1, std::memory_order_seq_cst );
	while( inBlock.load( std::memory_order_seq_cst ) != 0 )
	{
		Sys_Sleep( 1 );
	}
}

void idSoundHardware_Mixer::Shutdown()
{
	//puncho - DL6 r2 (AXDL6-4, R-DL-11): a restart's or a shutdown's declick on the still-open sink, before the gate
	// closes it. Gate 2 asks the next pull to play the mixer's declick of its last block's output (its dry and wet
	// returns; zeros unless the energy law played into it) in place of a Block, once (the pull moves the gate to 3), and
	// every later pull zeros; the gate closes once two more pulls have followed that one, or after 100 ms where the
	// sink stopped pulling. Restart's Mute publishes nothing, so the last block is the old stream's as it played
	//puncho - DL6 r3 (AXDL6R-4): the wait counts from the request's own claim, not from pulls read before the request
	// (three healthy pulls there closed the sink with no declick): the claiming pull, then the two that acknowledge its
	// buffer's submission and drain (snd_mixer.h's SND_MIX_GATE_*); the limit runs from the request, for a lost sink
	//puncho - DL8b2 (carried row 35): against build 129 (before DL6), every restart and quit on an open sink waited for
	// this request, about three pulls (30 ms) or 100 ms, under either law: a stock stream played zeros meanwhile, its
	// already-queued audio played on and the restart came later. Now only a stream the energy law may still play into
	// asks (mixerPublishedEnergy, mixerOutputEnergy): a stock one goes straight to ShutAndWait, as build 129 did.
	// AXDL6R2-1: the request's submission and drain are the sink's witness of its own claimed buffer (ResetClosing before
	// the request, idSoundMixer::GateSink), never later pulls; a refused submission ends the wait (no fade reached the
	// device) and says so; the 100 ms limit stays for a sink that stopped pulling
	const bool energyMayPlay = mixerPublishedEnergy || mixerOutputEnergy.load( std::memory_order_acquire ) != 0;
	const bool openStream = sink.IsOpen() && gate.load( std::memory_order_seq_cst ) == 0;
	if( openStream && energyMayPlay )
	{
		sink.ResetClosing();
		gate.store( SND_MIX_GATE_ASKED, std::memory_order_seq_cst );
		const uint64 askedUs = Sys_Microseconds();	// after the request, so a preemption before it shortens nothing
		unsigned int closing = SND_MIX_GATE_ASKED;
		for( ;; )
		{
			closing = idSoundMixer::GateSink( gate.load( std::memory_order_seq_cst ), sink.Closing() );
			if( idSoundMixer::GateWaitDone( closing, Sys_Microseconds() - askedUs ) )
			{
				break;
			}
			Sys_Sleep( 1 );
		}
		if( closing == SND_MIX_GATE_REFUSED )
		{
			idLib::Warning( "sound mixer: the device refused the closing fade's buffer; the stream closed without its declick" );
		}
		if( s_debugHardware.GetBool() )
		{
			idLib::Printf( "mixer close: the energy law may play into the stream: its declick %s, %llu us after the request\n",
						   closing == SND_MIX_GATE_DRAINED ? "played out (OnBufferEnd) or nothing to fade" : closing == SND_MIX_GATE_REFUSED ?
						   "refused" : "not witnessed (the 100 ms limit)", ( unsigned long long )( Sys_Microseconds() - askedUs ) );
		}
	}
	else if( openStream && s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer close: a stock stream: closed at once, no request (as build 129)\n" );
	}
	ShutAndWait();
	//puncho - C4-R: no callback can retain either instance beyond this point.
	//puncho - R2c (R-R2-36): every slot FREE, then each attached block detached and freed before the class goes
	reverbMix.ReclaimAll();
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if( roomMemory[i] != NULL )
		{
			//puncho - R2c r5 (DR-528): its size taken before Detach clears the capacity; unlocked, then freed
			const size_t blockBytes = idSoundReverbMix::ArenaBytes( reverbMix.Capacity( i ) );
			//puncho - R2c r6 (DR-529): the slot holds the block's arena
			verify( reverbMix.Detach( i ) == Mixer_RoomArena( roomMemory[i] ) );
			FreeRoomBlock( roomMemory[i], blockBytes );
			roomMemory[i] = NULL;
		}
	}
	FreeRoomReserve();	//puncho - R2c r4 (DR-526): the blocks no take attached
	reverbMix.Shutdown();
	usableSlots = 0;
	reverbTickUs = 0;
#ifndef ID_RETAIL
	if( testHoldStartUs.load() != 0 )
	{
		idLib::Printf( "mixer hold: pullStartUs=%llu pullEndUs=%llu shutdownJoinedUs=%llu\n",
			testHoldStartUs.load(), testHoldEndUs.load(), ( unsigned long long )Sys_Microseconds() );
		testHoldStartUs.store( 0 );
	}
#endif
	// Destroy any cinematic source voices created on the shared IXAudio2 before sink.Close() releases it
	extern void CinematicAudio_XAudio2_ShutdownAll();
	CinematicAudio_XAudio2_ShutdownAll();
	sink.Close();
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;
	StopAudioRecord();
	FreeSpectrum();
	// roomZoneFailed is the map's, not the device's: a restart in the map goes on reading it ( EndReverbMap frees it )
	mixer.Shutdown();
	if( mixerMemory != NULL )
	{
		FreeRoomBlock( mixerMemory, idSoundMixer::MemoryBytes() );
		mixerMemory = NULL;
	}
	if( vuMeterRMS != NULL )
	{
		console->DestroyGraph( vuMeterRMS );
		vuMeterRMS = NULL;
	}
	if( vuMeterPeak != NULL )
	{
		console->DestroyGraph( vuMeterPeak );
		vuMeterPeak = NULL;
	}
	// CO-12: slots and their free list survive the samples freed after this call.
}

//puncho - R2c (DR-501): the middle and the largest of a ring's filled entries; main thread, at a print only
static unsigned int Mixer_RingMedian( const unsigned int ring[64], unsigned int count, unsigned int& largest )
{
	unsigned int sorted[64];
	const int n = count < 64 ? ( int )count : 64;
	largest = 0;
	for( int i = 0; i < n; i++ )
	{
		int j = i;
		for( ; j > 0 && sorted[j - 1] > ring[i]; j-- )
		{
			sorted[j] = sorted[j - 1];
		}
		sorted[j] = ring[i];
		largest = Max( largest, ring[i] );
	}
	return n > 0 ? sorted[n / 2] : 0;
}

void idSoundHardware_Mixer::TickReverb( bool allowIRSlice )
{
	//puncho - C4-R: Update and a sample-fence publish use the same snapshot rules.
	//puncho - R2c (R-R2-33): every tick, whatever is attached, after the caller's status read: at most one obsolete slot
	// detached and freed; in an ordinary update at most one take, which loads nothing in its update; a fence tick takes
	// and loads nothing; then exactly one TickRooms.
	const uint64 nowUs = Sys_Microseconds();
	const idSoundAcoustics* bake = reverbOwner != NULL ? reverbOwner->acoustics : NULL;
	const int numZones = bake != NULL && roomPrepared ? bake->NumZones() : 0;	// a map without its bits makes no wants
	//puncho - R3a3 (R-R3-83): the room HELD first is P's, the listener's area's zone, for the latch below
	const int zone = numZones > 0 && reverbOwner->PhysicalZone() >= 0 && reverbOwner->PhysicalZone() < numZones ? reverbOwner->PhysicalZone() : -1;
	usableSlots = 0;
	for( int i = 0; i < roomCount; i++ )
	{
		usableSlots += roomMemory[i] != NULL && reverbMix.Capacity( i ) == roomCapacity;
	}
	bool took = false;
	const int slot = reverbMix.ResizeCandidate( roomCapacity, roomCount );
	//puncho - R2c r5 (DR-527): a slot below the reserved count with no reserve block was refused at the reserve:
	// the map has fewer rooms, and no update takes or allocates for that slot until the next reserve
	const bool refused = slot >= 0 && slot < roomReservedCount && roomReserve[slot] == NULL;
	if( slot >= 0 && roomMemory[slot] != NULL )
	{
		// FREE, attached and obsolete: its block goes back
		//puncho - R2c r5 (DR-528): its size taken before Detach clears the capacity; unlocked, then freed
		const size_t blockBytes = idSoundReverbMix::ArenaBytes( reverbMix.Capacity( slot ) );
		//puncho - R2c r6 (DR-529): the slot holds the block's arena
		verify( reverbMix.Detach( slot ) == Mixer_RoomArena( roomMemory[slot] ) );
		FreeRoomBlock( roomMemory[slot], blockBytes );
		roomMemory[slot] = NULL;
	}
	else if( slot >= 0 && allowIRSlice && roomPrepared && !refused && !( roomBootstrap && usableSlots > 0 ) )
	{
		// the bootstrap latch: the own room first, so no second slot until it is ready
		took = true;
		const uint64 takeUs = Sys_Microseconds();
#if defined( MIXER_THREAD_CLOCK )
		//puncho - R2c r5 (DR-527): each cycle query's result checked; a failed one gives the take no thread time
		ULONG64 takeCycles = 0;
		const bool takeCyclesRead = QueryThreadCycleTime( GetCurrentThread(), &takeCycles ) != 0;
#endif
		//puncho - R2c r4 (DR-526): the slot's reserve block, made and touched at the hook; with none held (a count raised
		// in a map: a slot beyond the reserved count) the take allocates as before, counted apart
		void* memory = roomReserve[slot];
		const bool reserved = memory != NULL;
		//puncho - R2c r5 (DR-527): allocUs and attachUs each bracket their own call alone; 0 where it was not made
		roomAllocUs = roomAttachUs = 0;
		const size_t arenaBytes = idSoundReverbMix::ArenaBytes( roomCapacity );
		if( !reserved )
		{
			roomUnreservedTakes++;
			bool take = true;
#ifndef ID_RETAIL
			take = !s_mixTestNoRoomMemory.GetBool();
#endif
			if( take )
			{
				const uint64 allocUs = Sys_Microseconds();
				//puncho - R2c r6 (DR-529): over-allocated by a page, as a reserve block is
				memory = Mem_Alloc16( Mixer_RoomBacking( arenaBytes ), TAG_AUDIO );
				roomAllocUs = ( unsigned int )( Sys_Microseconds() - allocUs );
			}
			if( memory != NULL )
			{
				//puncho - R2c r5 (DR-527): held from here, so the peak counts it before Attach can fail
				roomPeakBytes = Max( roomPeakBytes, RoomBytes() + arenaBytes );
				//puncho - R2c r5 (DR-528): locked as a reserve block is
				LockRoomBlock( memory, arenaBytes );
			}
		}
		bool attached = false;
		if( memory != NULL )
		{
			const uint64 attachUs = Sys_Microseconds();
			//puncho - R2c r6 (DR-529): the slot gets the block's arena
			attached = reverbMix.Attach( slot, Mixer_RoomArena( memory ), roomCapacity );
			roomAttachUs = ( unsigned int )( Sys_Microseconds() - attachUs );
		}
		if( attached )
		{
			roomMemory[slot] = memory;
			roomReserve[slot] = NULL;
			usableSlots++;
		}
		else
		{
			// a reserve block stays held for the slot's next take
			if( !reserved )
			{
				FreeRoomBlock( memory, arenaBytes );
			}
			if( !roomWarned )
			{
				roomWarned = true;
				idLib::Warning( "sound mixer: no memory for room slot %d (%d partitions): fewer rooms on this map; with none it plays dry",
								slot, roomCapacity );
			}
		}
#if defined( MIXER_THREAD_CLOCK )
		ULONG64 doneCycles = 0;
		const bool doneCyclesRead = QueryThreadCycleTime( GetCurrentThread(), &doneCycles ) != 0;
#endif
		const uint64 doneUs = Sys_Microseconds();
		roomTakeUs = ( unsigned int )( doneUs - takeUs );
#if defined( MIXER_THREAD_CLOCK )
		// the thread's cycles count at the time-stamp counter's rate, that rate taken against the engine's clock since Init
		//puncho - R2c r5 (DR-527): the rate is used only when validated: at least 100 ms since Init's base, and
		// 100 to 10,000 counter cycles a microsecond (0.1 to 10 GHz); else, or with a failed query, no thread time
		const uint64 sinceUs = doneUs - clockBaseUs;
		const double cyclesPerUs = sinceUs > 0 ? ( double )( __rdtsc() - clockBaseTicks ) / ( double )sinceUs : 0.0;
		roomTakeThreadValid = takeCyclesRead && doneCyclesRead && sinceUs >= 100000 && cyclesPerUs >= 100.0 && cyclesPerUs <= 10000.0;
		roomTakeThreadUs = roomTakeThreadValid ? ( unsigned int )( ( double )( doneCycles - takeCycles ) / cyclesPerUs ) : 0;
#endif
	}

	sndReverbMixIn_t in = {};
	in.bakeKind = SND_IR_BAKE_NONE;	//puncho: R1b2 (SR12-1): explicit here; a zero input would be B1
	in.noIRSlice = !allowIRSlice;
	in.noSlice = !allowIRSlice || took;
	in.published = link.Published();
	in.acknowledged = link.Acknowledged();
	in.statusSequence = lastStatus.sequence;
	in.roomStatus = lastStatus.rooms;
	in.mapSerial = reverbMapSerial;
	in.zoneFailedSerial = reverbMapSerial;	//puncho - R2c r2 (AXCS-6): every tick, an empty or unprepared map's too
	in.dtMs = reverbTickUs == 0 ? 0.0f : idMath::ClampFloat( 0.0f, s_smoothMaxDtMs.GetFloat(), ( float )( nowUs - reverbTickUs ) * 0.001f );
	reverbTickUs = nowUs;
	in.send = s_acousticReverbSend.GetFloat();
	in.maxLive = roomCount;
	in.liveBudget = ROOM_LIVE_BUDGET;
	in.targetCapacity = roomCapacity;
	in.targetCount = roomCount;
	sndRoomWant_t wants[SND_ROOM_MAX_WANTS];	//puncho - R3a3 (R-R3-82): one a zone, at most the pool reads
	if( reverbOwner != NULL )
	{
		in.heard = reverbOwner->world == soundSystemLocal.currentSoundWorld;
		in.cut = reverbOwner->mixerCutPending;
		reverbOwner->mixerCutPending = false;
		//puncho - TE7a2b (DR-717, DR-718): the near input's price is the pool's to keep while the echoes can play
		in.echoes = idSoundReverb::EarlyEchoesOn() && reverbOwner->acoustics != NULL && reverbOwner->acoustics->NumEchoProbes() > 0;
	}
	if( in.cut )
	{
		prevOwnZone = -1;	// a cut drops the held room with the rest, as today's call did
		//puncho - R3b3 (R-R3-49): and the publication identities; each slot's next publication starts its own anew
		for( int s = 0; s < SND_MIX_MAX_ROOMS && reverbOwner != NULL; s++ )
		{
			sndRoomPubIdentity_t* id = reverbOwner->RoomPubIdentity( s );
			if( id != NULL )
			{
				memset( id, 0, sizeof( *id ) );
			}
		}
	}
	//puncho start - R3b3 round 4 (AXR3b3S3-1): the capture head's two latches from the first ordinary tick of its open
	// snapshot, before the zone and preparation guards (round 3 wrote them past both, so a snapshot with no room tracks,
	// no zones or no arm showed 0/0) and before this tick's TickRooms can clear the bootstrap. The head's prepared field
	// is 0 only as opened, or as written from a latch 0, which holds the bootstrap 0 to the snapshot's end (every hook
	// or reset that sets a latch closes the snapshot first): a later tick can only write 0/0 over it again
	sndRoomCapHead_t* head = ( allowIRSlice && reverbOwner != NULL ) ? reverbOwner->RoomCaptureHead() : NULL;
	if( head != NULL && head->u[RSH_U_ROOM_SERIAL] != 0 && head->u[RSH_U_ROOM_SERIAL] == reverbOwner->roomSerial &&
			head->i[RSH_I_ROOM_PREPARED] == 0 )
	{
		head->i[RSH_I_ROOM_PREPARED] = roomPrepared ? 1 : 0;
		head->i[RSH_I_BOOTSTRAP] = roomBootstrap ? 1 : 0;
	}
	//puncho end
	if( numZones > 0 )
	{
		// The builder consumes seven floats, not the record's eighth roomSize field.
		static_assert( offsetof( sndReverb_t, decayTime ) == 0 && offsetof( sndReverb_t, earlyDb ) == 12 &&
			offsetof( sndReverb_t, lateDb ) == 16 && offsetof( sndReverb_t, preDelay ) == 20 &&
			offsetof( sndReverb_t, lateDelay ) == 24 && sizeof( sndReverb_t ) == 32, "room record layout" );
		in.zones = ( const float* )bake->GetZones();
		in.numZones = numZones;
		in.zoneStride = sizeof( sndReverb_t );
		in.bakeKind = bake->GetIRBakeKind();	//puncho: R1b2: B1 or B2 for a loaded bake
		in.storedIR = bake->GetStoredIR();		// NULL unless B2
		const int16* foaData = NULL;
		int foaBins = 0;
		roomHasZoneFoa = bake->GetZoneFoa( 0, foaData, foaBins );
		if( roomHasZoneFoa )
		{
			in.zoneFoa = foaData;
			in.zoneFoaBins = foaBins;
		}
		in.zoneFailed = roomZoneFailed;
		in.zoneFailedBytes = ( numZones + 7 ) / 8;
		//puncho - R3a3 (R-R3-76, R-R3-82): one want a zone from the room tracks (HOLD P, HOLD the room P left while P's is
		// not live, RING the other live rooms, PREPARE step 1's candidate), prepared once a serial in an update's tick
		// after the take; a fence tick prepares nothing and passes that serial's wants again. lastLiveP is prevOwnZone
		int liveZones[SND_MIX_MAX_ROOMS];
		int numLive = 0;
		for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
		{
			if( reverbMix.State( i ) == SND_ROOM_LIVE && roomOut[i].fadeOut == 0 )
			{
				liveZones[numLive++] = reverbMix.Zone( i );
			}
		}
		if( allowIRSlice )
		{
			sndRoomPrepIn_t prep;
			prep.mapSerial = reverbMapSerial;
			prep.pool = &reverbMix;
			prep.liveZones = liveZones;
			prep.numLiveZones = numLive;
			prep.lastLiveP = prevOwnZone;
			prep.usableSlots = usableSlots;
			prep.zoneFailed = roomZoneFailed;
			const bool headphones = ( streamChannels == 2 && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() );
			prep.decode = ( streamChannels == 1 ) ? SND_MIX_DECODE_MONO :
				( headphones ? SND_MIX_DECODE_HEADPHONES : SND_MIX_DECODE_STEREO );
			prep.suit = reverbOwner->world->enviroSuitActive;
			//puncho - R3b3 round 4 (AXR3b3S3-1): the head takes the latches above now and nothing reads these two; they
			// stay filled, never indeterminate, until snd_reverb.h drops them
			prep.roomPrepared = roomPrepared;	//puncho - R3b3 round 3 (AXR3b3S2-3): the capture head's, before TickRooms
			prep.bootstrap = roomBootstrap;
			const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
			in.numWants = reverbOwner->PrepareRooms( prep, wants, SND_ROOM_MAX_WANTS );
			SndCost_Add( SND_COST_PREPARE, costStart );
		}
		else
		{
			in.numWants = reverbOwner->CachedRoomWants( wants, SND_ROOM_MAX_WANTS );
		}
		//puncho - R3b3 (R-R3-49, R-R3-50): merged with this serial's frozen candidates at its first ordinary tick
		in.numWants = Mixer_MergeRoomWants( *reverbOwner, reverbMix, roomOut, lastStatus, link.Acknowledged(), link.Published(),
											reverbMapSerial, prevOwnZone, usableSlots, Mixer_ZoneFailed( zone, numZones, roomZoneFailed ), allowIRSlice,
											liveZones, numLive, numZones, reverbOwner->world->occlusion, reverbOwner->world->listener.area,
											reverbOwner->world->listener.pos, wants, in.numWants, roomMerge );	//puncho - PB2b: the listener's position
		in.wants = wants;
	}
	roomMerge.numTickWants = in.numWants;	//puncho - R3b3 (R-R3-54): the wants this tick passed, for the capture
	for( int k = 0; k < in.numWants; k++ )
	{
		roomMerge.tickWants[k] = wants[k];
	}
	int before[SND_MIX_MAX_ROOMS], beforeZone[SND_MIX_MAX_ROOMS];
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		before[i] = reverbMix.State( i );
		beforeZone[i] = reverbMix.Zone( i );
	}
	reverbMix.TickRooms( in, roomOut );
	reverbMix.FillFoa( roomConvolverZX, roomFoaWeight );
	//puncho - NPE: feed current live room slots back to reverb for Stage E spill target selection
	if( reverbOwner != NULL )
	{
		int liveAfter[SND_MIX_MAX_ROOMS];
		int numLiveAfter = 0;
		for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
		{
			if( reverbMix.State( i ) == SND_ROOM_LIVE && roomOut[i].fadeOut == 0 )
			{
				liveAfter[numLiveAfter++] = reverbMix.Zone( i );
			}
		}
		reverbOwner->NoteLiveRooms( liveAfter, numLiveAfter );
	}
	const unsigned int tickUs = ( unsigned int )( Sys_Microseconds() - nowUs );
	if( zone >= 0 )
	{
		// After the tick: P's room live or failed releases the latch, as does P's room loaded and waiting for admission.
		//puncho - R3a3 (R-R3-83): the hold of the room before it ends in the publication (SndRoomSend_After)
		const bool failedNow = roomZoneFailed != NULL && ( ( roomZoneFailed[zone >> 3] >> ( zone & 7 ) ) & 1 ) != 0;
		const bool live = reverbMix.SlotOfZone( zone ) >= 0;
		bool ready = live || failedNow;
		for( int i = 0; i < SND_MIX_MAX_ROOMS && !ready; i++ )
		{
			ready = reverbMix.State( i ) == SND_ROOM_READY && reverbMix.Zone( i ) == zone;
		}
		roomBootstrap = roomBootstrap && !ready;
	}
	// The overlay's medians: an update that took, or loaded (a room LOADING, or one FREE or LOADING before now READY).
	//puncho - R2c r3 (AXCS2-5): or a READY slot now another zone's: a short room replaced it and loaded whole in this tick
	bool loaded = false;
	for( int i = 0; i < SND_MIX_MAX_ROOMS && !in.noSlice; i++ )
	{
		const int state = reverbMix.State( i );
		loaded |= state == SND_ROOM_LOADING ||
				  ( state == SND_ROOM_READY && ( before[i] == SND_ROOM_FREE || before[i] == SND_ROOM_LOADING ||
												 beforeZone[i] != reverbMix.Zone( i ) ) );
	}
	if( took || loaded )
	{
		roomWorkUs[roomWorkCount++ & 63] = tickUs;
	}
	if( loaded )
	{
		roomLoadUs[roomLoadCount++ & 63] = tickUs;	//puncho - R2c r2 (AXCS-5): the loads apart (a take loads nothing)
	}
	//puncho: R1b2 (PX5-1): the room's work, taken before the warning's print
	reverbMaxTickUs = Max( reverbMaxTickUs, tickUs );
	//puncho: R1b2 (DR-458): a stored room longer than the room capacity plays dry; said once per map
	if( reverbMix.RefusedRooms() != reverbRefusedSeen )
	{
		reverbRefusedSeen = reverbMix.RefusedRooms();
		if( reverbRefusedSerial != reverbMapSerial )
		{
			reverbRefusedSerial = reverbMapSerial;
			idLib::Warning( "sound mixer: room %d needs %d partitions, more than the %d the room holds: it plays dry (DR-458)",
							reverbMix.LastRefusedZone(), reverbMix.LastRefusedPartitions(), roomCapacity );
		}
	}
}

//puncho start - R3b3 round 2 (AXR3b3S-7): what an isolated stage-3 capture needs to check its commands and scores:
// the merge's inputs a slot with the identity it matched, its status and counts, P's silent completion, the
// allocation counts before the slot patch, the tick's prepared and bootstrap state, and a command's voice side (its
// sample's name hash, room stamp, sends before the patch, wet-only mark) and candidate (same voice slot and generation)
void idSoundHardware_Mixer::CaptureRoomEvidence( sndRoomCapPub_t& pub, const sndMixFrame_t& frame, const bool pSilent, const int allocated,
		const int awaiting )
{
	const mixerRoomMerge_t& m = roomMerge;
	pub.u[RSP_U_M_SERIAL] = m.serial;
	pub.u[RSP_U_M_STATUS_SEQUENCE] = m.statusSequence;
	pub.u[RSP_U_M_ACKNOWLEDGED] = m.acknowledged;
	pub.u[RSP_U_M_PUBLISHED] = m.published;
	pub.i[RSP_I_M_MAP_SERIAL] = ( int )m.mapSerial;
	pub.i[RSP_I_M_EPOCH] = ( int )m.epoch;
	pub.i[RSP_I_M_NUM_WANTS] = m.numWants;
	pub.i[RSP_I_M_NUM_FED] = m.numFed;
	pub.i[RSP_I_P_SILENT] = pSilent ? 1 : 0;
	pub.i[RSP_I_ALLOCATED] = allocated;
	pub.i[RSP_I_AWAITING] = awaiting;
	pub.i[RSP_I_ROOM_PREPARED] = roomPrepared ? 1 : 0;
	pub.i[RSP_I_BOOTSTRAP] = roomBootstrap ? 1 : 0;
	for( int s = 0; s < SND_ROOMCAP_PUB_ROOMS && s < SND_MIX_MAX_ROOMS && m.serial != 0; s++ )
	{
		const mixerRoomMerge_t::slot_t& e = m.slots[s];
		sndRoomCapRoom_t& r = pub.rooms[s];
		r.i[RSR_I_M_STATE] = e.state;
		r.i[RSR_I_M_ZONE] = e.zone;
		r.i[RSR_I_M_INCARNATION] = ( int )e.incarnation;
		r.i[RSR_I_M_FADE_OUT] = e.fadeOut;
		r.i[RSR_I_M_STATUS_INCARNATION] = ( int )e.statusIncarnation;
		r.i[RSR_I_M_TAIL] = e.tail;
		r.i[RSR_I_ID_USED] = e.id.used;
		r.i[RSR_I_ID_EPOCH] = ( int )e.id.epoch;
		r.i[RSR_I_ID_MAP_SERIAL] = ( int )e.id.mapSerial;
		r.i[RSR_I_ID_ZONE] = e.id.zone;
		r.i[RSR_I_ID_INCARNATION] = ( int )e.id.incarnation;
		r.u[RSR_U_ID_FIRST] = e.id.firstSequence;
		r.u[RSR_U_ID_LAST] = e.id.lastSequence;
		r.f[RSR_F_M_LEVEL] = e.level;
		r.f[RSR_F_M_RESIDUAL] = e.residual;
	}
	int candidateOf[SND_MIX_MAX_VOICES];
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		candidateOf[i] = -1;
	}
	int numCands = 0;
	const sndRoomCapCand_t* cands = reverbOwner->RoomCaptureCandidates( numCands );
	for( int k = 0; k < numCands; k++ )
	{
		const sndRoomCapCand_t& c = cands[k];
		const int slot = c.i[RSC_I_VOICE_SLOT];
		if( c.u[RSC_U_ROOM_SERIAL] == reverbOwner->RoomSerial() && c.i[RSC_I_ADMITTED] == 1 && c.i[RSC_I_VOICE_STATE] != SND_VOICE_OFF &&
				slot >= 0 && slot < SND_MIX_MAX_VOICES && c.i[RSC_I_VOICE_GENERATION] == ( int )frame.voices[slot].generation )
		{
			candidateOf[slot] = k;
		}
	}
	const int numCommands = ( pub.i[RSP_I_NUM_COMMANDS] < 0 ) ? SND_ROOMCAP_PUB_COMMANDS : pub.i[RSP_I_NUM_COMMANDS];
	for( int n = 0; n < numCommands; n++ )
	{
		sndRoomCapCommand_t& c = pub.commands[n];
		const int i = c.i[RSM_I_VOICE_SLOT];
		if( i < 0 || i >= SND_MIX_MAX_VOICES )
		{
			continue;
		}
		const idSoundVoice_Mixer& v = voices[i];
#ifndef ID_RETAIL
		c.i[RSM_I_SAMPLE_ID] = v.sampleIds[frame.voices[i].startInLoop != 0 ? 1 : 0];
#else
		c.i[RSM_I_SAMPLE_ID] = 0;	//puncho - R3b3 round 3 (C-R3-15, DR-573): retail keeps no sample hash a voice
#endif
		c.i[RSM_I_CANDIDATE] = candidateOf[i];
		c.i[RSM_I_ROOM_SOURCE_ZONE] = v.roomMode ? v.roomSourceZone : -1;
		c.i[RSM_I_ROOM_EPOCH] = ( int )v.roomEpoch;
		c.i[RSM_I_ROOM_SERIAL] = ( int )v.roomSerial;
		c.f[RSM_F_CMD_OWN] = v.command.sendGain;
		c.f[RSM_F_CMD_COUPLED] = v.command.coupledGain;
		c.f[RSM_F_WET_ONLY] = v.RoomDrySilent() ? 1.0f : 0.0f;
	}
}
//puncho end

//puncho start - DL5a (R-DL-9, AXDLS4-1; WP-DL section 8): the non-retail PublishFrame observer DL6 and DL7 take. Each
// publication's slot-patched frame is copied while it is owned and stamped with the sequence Publish returned, then
// handed to the observer on the main thread after Publish. One observer at a time; NULL clears it. The copy is this
// static frame: nothing is allocated, and no publication copies anything while none is set
static_assert( SND_ROOMPUB_SLOT_NONE == SND_VOICE_SLOT_NONE, "DL5a: snd_roomsend.h's routing names no slot as the command does" );
#ifndef ID_RETAIL
typedef void ( *sndMixFrameObserver_t )( void* ctx, const sndMixFrame_t& frame );
static sndMixFrameObserver_t	mixerFrameObserver;
static void*					mixerFrameObserverCtx;
static sndMixFrame_t			mixerObservedFrame;

void Mixer_SetFrameObserver( const sndMixFrameObserver_t observer, void* const ctx )
{
	mixerFrameObserver = observer;
	mixerFrameObserverCtx = ctx;
}
#endif
//puncho end

//puncho start - DL5a r2 (AXDL5A-4): each voice slot's own send as the last publication routed it, ordinary and fence
// alike (SndRoomOwnPub_Write, main thread), which a channel's next estimate reads for the voice it holds before it
// seeds a doorway's carry: a skip's stamp 0, a stale stamp, a command not playing (a failed Start) or no own slot after
// the tick route none. Every publication writes all 128 records; nothing is allocated
static sndRoomOwnPub_t		mixerRoomOwnPub[SND_MIX_MAX_VOICES];
static const idSoundVoice*	mixerRoomOwnVoices;

bool Mixer_RoomWindowPublished( const idSoundVoice* voice, const int zone, const unsigned int epoch, const unsigned int serial,
								unsigned int& generation )
{
	generation = 0;
	if( voice == NULL || mixerRoomOwnVoices == NULL )
	{
		return false;
	}
	const uintptr_t at = ( uintptr_t )voice;
	const uintptr_t base = ( uintptr_t )mixerRoomOwnVoices;
	if( at < base || at >= base + sizeof( idSoundVoice ) * SND_MIX_MAX_VOICES || ( at - base ) % sizeof( idSoundVoice ) != 0 )
	{
		return false;
	}
	const sndRoomOwnPub_t& p = mixerRoomOwnPub[( at - base ) / sizeof( idSoundVoice )];
	generation = p.generation;
	return SndRoomOwnPub_Matches( p, zone, epoch, serial );
}
//puncho end

#ifndef ID_RETAIL
//puncho start - DL5a r2 (AXDL5A-7; A-DL-8): the run's callback timing for DL8, not retail. Each publication counts the
// commands it plays: at 127 or more (every slot but the insertion spare) whether a slot is still free, and whether every
// stop published before it was consumed (the spare fenced: a start on it meets no unconsumed stop); nothing is allocated
//puncho - DL5a r3 (AXDL5AR-3): the run is the callback's own (mixerTimingRun, written by PullBlock alone). At each block's
// end PullBlock applies a reset the main thread asked for (mixerTimingAsked, a count), counts the block whole (its 0.5 ms
// bin, the last holding 31.5 ms and over, strictly over 10,000 us, the max, the block), then publishes the run as one
// snapshot under mixerTimingSequence, odd while it writes (relaxed atomics between a release fence and a release store).
// s_mixerTiming takes a snapshot only when the sequence was even and unchanged across its copy, so a print never mixes
// two blocks or a reset; one asked and not yet applied prints as pending. The span timed is BeginBlock to the callback's
// end: the mix, the status, EndBlock (the stock status's blockUs stays BeginBlock and the mix)
static const int MIXER_TIMING_BINS = 64;
static const unsigned int MIXER_TIMING_BIN_US = 500;
static const int MIXER_TIMING_OVER = MIXER_TIMING_BINS;			// the snapshot's words: the bins, then these four
static const int MIXER_TIMING_MAX = MIXER_TIMING_BINS + 1;
static const int MIXER_TIMING_BLOCKS = MIXER_TIMING_BINS + 2;
static const int MIXER_TIMING_RUN = MIXER_TIMING_BINS + 3;		// the reset count the run began at
static const int MIXER_TIMING_WORDS = MIXER_TIMING_BINS + 4;
static unsigned int					mixerTimingRun[MIXER_TIMING_WORDS];			// the callback's
static std::atomic< unsigned int >	mixerTimingAsked;							// resets asked (main thread)
static std::atomic< unsigned int >	mixerTimingSequence;						// odd while the callback writes
static std::atomic< unsigned int >	mixerTimingSnapshot[MIXER_TIMING_WORDS];
static unsigned int		mixerSparePublications, mixerSpareWinners, mixerSpareFree, mixerSpareFenced;	// main thread
//puncho start - DL8b2 (carried row 21, DR-590 (3), DR-591): the sound update's time, main thread, each Render's once: from
// the playing world's update start (its smoothLastUpdateUs, taken as its Update begins) to the end of the hardware's
// PublishFrame, so the world's emitters, admission and channel updates and the hardware's room tick and publication.
// A hardware Update with no world update since the last one (StopAllSounds', no playing world) is not one. 100 us bins,
// the last holding 6.3 ms and over; reset with the block timing (s_mixerTiming reset)
static const int			MIXER_UPDATE_BINS = 64;
static const unsigned int	MIXER_UPDATE_BIN_US = 100;
static unsigned int			mixerUpdateBins[MIXER_UPDATE_BINS];
static unsigned int			mixerUpdateCount, mixerUpdateMaxUs;
static unsigned long long	mixerUpdateSumUs;
static uint64				mixerUpdateEndUs;	// the last hardware Update's measured end, all Updates
//puncho end
//puncho - DL8b2 (AXDL5AR-4, carried row 15): the spare's test voice's command (its state with the file's other statics)
CONSOLE_COMMAND( s_mixTestSpare, "plays a silent test voice in the spare slot beside 127 playing ones; arg: milliseconds (500)", NULL )
{
	const int ms = ( args.Argc() >= 2 ) ? atoi( args.Argv( 1 ) ) : 500;
	mixerTestSpare.askedMs = Max( 1, ms );
	mixerTestSpare.armedMs = Sys_Milliseconds();
	common->Printf( "s_mixTestSpare: armed for %d ms; it starts at the first update with one slot free and 127 playing\n",
					mixerTestSpare.askedMs );
}
//puncho end

// the callback, at its block's end
static void MixerTiming_Block( const unsigned int elapsedUs )
{
	unsigned int* const w = mixerTimingRun;
	const unsigned int asked = mixerTimingAsked.load( std::memory_order_acquire );
	if( w[MIXER_TIMING_RUN] != asked )
	{
		memset( w, 0, sizeof( mixerTimingRun ) );
		w[MIXER_TIMING_RUN] = asked;
	}
	w[Min( elapsedUs / MIXER_TIMING_BIN_US, ( unsigned int )( MIXER_TIMING_BINS - 1 ) )]++;
	w[MIXER_TIMING_OVER] += ( elapsedUs > 10000 ) ? 1u : 0u;
	w[MIXER_TIMING_MAX] = Max( w[MIXER_TIMING_MAX], elapsedUs );
	w[MIXER_TIMING_BLOCKS]++;
	const unsigned int sequence = mixerTimingSequence.load( std::memory_order_relaxed );
	mixerTimingSequence.store( sequence + 1, std::memory_order_relaxed );
	std::atomic_thread_fence( std::memory_order_release );
	for( int k = 0; k < MIXER_TIMING_WORDS; k++ )
	{
		mixerTimingSnapshot[k].store( w[k], std::memory_order_relaxed );
	}
	mixerTimingSequence.store( sequence + 2, std::memory_order_release );
}

// the main thread: one whole snapshot; false when the callback was writing at every try
static bool MixerTiming_Read( unsigned int out[MIXER_TIMING_WORDS] )
{
	for( int tries = 0; tries < 1000; tries++ )
	{
		const unsigned int sequence = mixerTimingSequence.load( std::memory_order_acquire );
		if( ( sequence & 1u ) != 0 )
		{
			continue;
		}
		for( int k = 0; k < MIXER_TIMING_WORDS; k++ )
		{
			out[k] = mixerTimingSnapshot[k].load( std::memory_order_relaxed );
		}
		std::atomic_thread_fence( std::memory_order_acquire );
		if( mixerTimingSequence.load( std::memory_order_relaxed ) == sequence )
		{
			return true;
		}
	}
	return false;
}

CONSOLE_COMMAND( s_mixerTiming, "prints the run's mixer block times (500 us bins, > 10 ms) and the spare at 127 winners; reset starts a run", NULL )
{
	if( args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 )
	{
		mixerTimingAsked.fetch_add( 1, std::memory_order_release );
		mixerSparePublications = mixerSpareWinners = mixerSpareFree = mixerSpareFenced = 0;
		memset( mixerUpdateBins, 0, sizeof( mixerUpdateBins ) );	//puncho - DL8b2 (carried row 21): the update timer too
		mixerUpdateCount = mixerUpdateMaxUs = 0;
		mixerUpdateSumUs = 0;
		memset( &sndPlaceCost, 0, sizeof( sndPlaceCost ) );	//puncho - NPB: (DR-808 3) the update's parts too
		common->Printf( "s_mixerTiming: a new run, from the callback's next block\n" );
		return;
	}
	unsigned int w[MIXER_TIMING_WORDS];
	if( !MixerTiming_Read( w ) )
	{
		common->Printf( "s_mixerTiming: the callback was writing at every try; ask again\n" );
		return;
	}
	const unsigned int asked = mixerTimingAsked.load( std::memory_order_acquire );
	const bool pending = ( w[MIXER_TIMING_RUN] != asked );
	if( pending )
	{
		memset( w, 0, sizeof( w ) );	// the run asked for has no block yet
	}
	unsigned int binned = 0;
	idStr bins;
	for( int b = 0; b < MIXER_TIMING_BINS; b++ )
	{
		binned += w[b];
		if( w[b] != 0 )
		{
			bins += va( " [%u us] %u", ( unsigned int )b * MIXER_TIMING_BIN_US, w[b] );
		}
	}
	common->Printf( "s_mixerTiming: %u blocks (%u binned), max %u us, %u over 10000 us, each BeginBlock to the callback's end; run %u%s; "
					"bins from:%s\n", w[MIXER_TIMING_BLOCKS], binned, w[MIXER_TIMING_MAX], w[MIXER_TIMING_OVER], asked,
					pending ? " (reset pending: no block since)" : "", bins.c_str() );
	common->Printf( "s_mixerTiming: %u publications, %u at 127 winners or more, %u of them with a free slot, %u fenced\n",
					mixerSparePublications, mixerSpareWinners, mixerSpareFree, mixerSpareFenced );
	//puncho - DL8b2 (carried row 21): the sound update's run, the same reset (check_dl.py's "update")
	unsigned int updateBinned = 0;
	idStr updateBins;
	for( int b = 0; b < MIXER_UPDATE_BINS; b++ )
	{
		updateBinned += mixerUpdateBins[b];
		if( mixerUpdateBins[b] != 0 )
		{
			updateBins += va( " [%u us] %u", ( unsigned int )b * MIXER_UPDATE_BIN_US, mixerUpdateBins[b] );
		}
	}
	common->Printf( "s_mixerTiming: sound update: %u updates (%u binned), mean %u us, max %u us, each the world's update start to "
					"the publication; bins from:%s\n", mixerUpdateCount, updateBinned,
					mixerUpdateCount != 0 ? ( unsigned int )( mixerUpdateSumUs / mixerUpdateCount ) : 0u, mixerUpdateMaxUs,
					updateBins.c_str() );
	//puncho start - NPB: (DR-808 3) the sound update's parts, each its sum over the run's updates in us an update (and its calls),
	// then the place work's counts (check: body = reverb + begin + refresh + the emitters; tick holds prepare, prepare flood and rooms)
	const double usPerTick = 1000000.0 / Sys_ClockTicksPerSecond();
	const double perUpdate = ( mixerUpdateCount != 0 ) ? usPerTick / ( double )mixerUpdateCount : 0.0;
	static const char* const costNames[SND_COST_PARTS] = { "body", "reverb", "listener", "weights", "begin", "refresh", "relabel", "tick",
															 "prepare", "flood", "rooms", "publish", "resolve", "walls", "legs", "straight", "pick" };	//puncho - NPC: C's parts
	idStr costs;
	for( int p = 0; p < SND_COST_PARTS; p++ )
	{
		costs += va( " %s %.2f (%u)", costNames[p], sndPlaceCost.ticks[p] * perUpdate, sndPlaceCost.calls[p] );
	}
	common->Printf( "s_mixerTiming: parts, us an update:%s; relabels new %u stamp %u epoch %u moved %u; traced voiced %u silent %u; rooms tracked %u\n",
					costs.c_str(), sndPlaceCost.counts[SND_COUNT_NEW], sndPlaceCost.counts[SND_COUNT_STAMP], sndPlaceCost.counts[SND_COUNT_EPOCH],
					sndPlaceCost.counts[SND_COUNT_MOVED], sndPlaceCost.counts[SND_COUNT_VOICED], sndPlaceCost.counts[SND_COUNT_SILENT],
					sndPlaceCost.counts[SND_COUNT_ROOMS] );
	//puncho end
}
//puncho end
#endif

void idSoundHardware_Mixer::PublishFrame( bool tickRoom )
{
	// FenceSamples can publish without Update. Its frame needs its own room tick too.
	if( tickRoom )	//puncho - R2c (R-R2-33): whatever is attached
	{
		lastStatus = link.ReadStatus();
		TickReverb( false );	//puncho: R1b2: the fence publish loads no partition
	}
	sndMixFrame_t& frame = link.WriteFrame();
	frame.sequence = 0;	// Publish supplies the sequence.
	frame.resetSerial = resetSerial;
	frame.hdrSerial = hdrSerial;
	int mask;
	idSoundVoice::GetSurroundLayout( frame.numOut, mask );
	const int lfe = idSoundVoice::GetSurroundLfe();
	frame.lfeOut = frame.numOut > 1 && lfe >= 0 && lfe < frame.numOut ? lfe : -1;
	frame.wetOut[0] = frame.lfeOut == 0 ? 1 : 0;
	frame.wetOut[1] = frame.wetOut[0];
	for( int i = frame.wetOut[0] + 1; i < frame.numOut; i++ )
	{
		if( i != frame.lfeOut )
		{
			frame.wetOut[1] = i;
			break;
		}
	}
	frame.hdrOn = hdrOn;
	frame.meters = meters;
	frame.reserved[0] = frame.reserved[1] = 0;
	frame.hdr = hdrParms;
	frame.master = masterCoefs;
	//puncho - R2c (R-R2-35): the pool's entries whole, at their indices, live or not; the bus decoded for the stream.
	//puncho - R2d3 (R-R2-40): the frame has no legacy entries left to clear
	memcpy( frame.rooms, roomOut, sizeof( frame.rooms ) );
	frame.roomDecode = streamChannels == 1 ? SND_MIX_DECODE_MONO : SND_MIX_DECODE_STEREO;
	memset( frame.roomReserved, 0, sizeof( frame.roomReserved ) );
	memset( &frame.foa, 0, sizeof( frame.foa ) );
	memcpy( frame.foa.convolverZX, roomConvolverZX, sizeof( frame.foa.convolverZX ) );
	memcpy( frame.foa.foaWeight, roomFoaWeight, sizeof( frame.foa.foaWeight ) );
	{
		const idSoundWorldLocal* foaWorld = ( reverbOwner != NULL && reverbOwner->world != NULL ) ?
			reverbOwner->world : soundSystemLocal.currentSoundWorld;
		if( foaWorld != NULL )
		{
			for( int r = 0; r < 3; r++ )
			{
				for( int c = 0; c < 3; c++ )
				{
					frame.foa.axis[r][c] = foaWorld->listener.axis[r][c];
				}
			}
		}
		else
		{
			frame.foa.axis[0][0] = frame.foa.axis[1][1] = frame.foa.axis[2][2] = 1.0f;
		}
		frame.foa.headphones = ( frame.numOut == 2 && frame.roomDecode == SND_MIX_DECODE_STEREO && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() ) ? 1 : 0;
		// F3-03: in non-headphone matrix decode with no baked BAK_ZONE_FOA, twin Z/X convolvers add no directional info
		// (and can create yaw-dependent comb on stored rooms); skip twin work cleanly.
		if( !frame.foa.headphones && !roomHasZoneFoa )
		{
			memset( frame.foa.foaWeight, 0, sizeof( frame.foa.foaWeight ) );
		}
	}
	// Every voice's own send goes to the listener's room after TickRooms, else to the room held before it; slot + 1 in
	// bits 0 to 3, SND_VOICE_SLOT_NONE with no room (0 would be the unread shared row's work, DR-519); no coupled slot,
	// no tap.
	//puncho - R3a3 (R-R3-83): in every publication, fence ticks too: P's room once it is LIVE and fed, else lastLiveP's
	// (prevOwnZone), else none; lastLiveP becomes P there. A room that goes LIVE in this tick is fed in this publication
	const int zone = reverbOwner != NULL && reverbOwner->acoustics != NULL ? reverbOwner->PhysicalZone() : -1;
	//puncho start - R3b3 (R-R3-50): P's terminal failure (its bits read under their guards) clears lastLiveP before this
	// publication, so no later one feeds the room before P; a completion in this tick feeds P's own slot at once
	const int numZones = ( roomPrepared && zone >= 0 ) ? reverbOwner->acoustics->NumZones() : 0;
	const bool pFailed = Mixer_ZoneFailed( zone, numZones, roomZoneFailed );
	const int pSlot = zone >= 0 ? reverbMix.SlotOfZone( zone ) : -1;
	prevOwnZone = SndRoomSend_NextLastLiveP( prevOwnZone, zone, false, pFailed && pSlot < 0 );
	//puncho end
	//puncho - PB5: the listener's place correction on P's live slot (idSoundReverb::ListenerPlaceExtra: 0 with the switch
	// off), 0 on every other slot; the mixer ramps each slot's across a block from the value it last applied
	for( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
	{
		frame.rooms[r].earlyPlace = 0;
	}
	if( reverbOwner != NULL && pSlot >= 0 && pSlot < SND_MIX_MAX_ROOMS )
	{
		frame.rooms[pSlot].earlyPlace = SndVoice_PlaceQ( reverbOwner->ListenerPlaceExtra( zone ) );
	}
	//puncho - TE3: P's traced echoes on P's live slot only (idSoundReverb::ListenerEchoes: none with the switch off, no probe
	// seen or no tap inside 80 ms at his point); every other publication, fence ticks too, carries none, so the mixer's line
	// crosses out and the slot's cut returns to 1
	memset( &frame.early, 0, sizeof( frame.early ) );
	frame.early.cut = 1.0f;
	//puncho start - NPB: (B5) the echo room E's live slot under s_acousticPlace (P's off: E is P); a missing one makes E give way
	const int echoZone = ( reverbOwner != NULL && reverbOwner->acoustics != NULL ) ? reverbOwner->EchoRoom() : zone;
	const int echoSlot = ( echoZone == zone ) ? pSlot : ( echoZone >= 0 ? reverbMix.SlotOfZone( echoZone ) : -1 );
	const bool echoLive = echoSlot >= 0 && echoSlot < SND_MIX_MAX_ROOMS && frame.rooms[echoSlot].live && frame.rooms[echoSlot].convolver != NULL;
	if( reverbOwner != NULL )
	{
		reverbOwner->NoteEchoSlot( echoLive );
	}
	//puncho end
	if( reverbOwner != NULL && echoLive && reverbOwner->ListenerEchoes( echoZone, frame.early ) )
	{
		frame.early.slot = ( unsigned char )( echoSlot + 1 );
		frame.early.incarnation = frame.rooms[echoSlot].incarnation;
	}
	//puncho start - TE8 (TE8-DESIGN 3, step 3): the source lines' records, on his set's slot only (none without it: the mixer's
	// lines then cross out), each line's voice resolved here: its mixer slot and command generation as this publication carries
	// them (none for a holder not heard this update)
	memset( frame.source, 0, sizeof( frame.source ) );
	for( int i = 0; i < SND_MIX_SOURCE_LINES && frame.early.slot != 0 && reverbOwner != NULL; i++ )
	{
		const void* heard = NULL;
		if( !reverbOwner->SourceEcho( i, frame.source[i], &heard ) )
		{
			continue;
		}
		frame.source[i].slot = frame.early.slot;
		frame.source[i].incarnation = frame.early.incarnation;
		const idSoundVoice_Mixer* const voice = static_cast< const idSoundVoice* >( heard );
		if( voice != NULL && voice->slot >= 0 && voice->slot < SND_MIX_MAX_VOICES )
		{
			frame.source[i].voice = ( unsigned char )voice->slot;
			frame.source[i].generation = voice->command.generation;
		}
	}
	//puncho end
	const int ownSlot = SndRoomSend_After( zone, zone >= 0 ? reverbMix.SlotOfZone( zone ) : -1,
										   prevOwnZone >= 0 ? reverbMix.SlotOfZone( prevOwnZone ) : -1, prevOwnZone );
	if( reverbOwner != NULL )
	{
		reverbOwner->NoteRoomSend( ownSlot, prevOwnZone );
	}
	const int own = ownSlot >= 0 ? ownSlot + 1 : SND_VOICE_SLOT_NONE;
	const unsigned char sendSlots = ( unsigned char )( ( SND_VOICE_SLOT_NONE << 4 ) | own );
	//puncho start - R3b3 (R-R3-48): from the same post-tick map, a room-path voice's own send (pre-filter, tap 1) goes to
	// its source zone's LIVE fed slot, never P's in its place; its coupled send to P's slot, else to the still-pending
	// fallback's unless that is the source's own room, else none. A send with no slot is 0 and names no row
	// (SND_VOICE_SLOT_NONE, DR-519); a global or stale voice has none. A legacy voice keeps the line above
	const bool roomsOn = reverbOwner != NULL && reverbOwner->acoustics != NULL;
	//puncho - R3b3 round 2 (AXR3b3S-1): P completed silent ends the fallback in this publication, before its slot is LIVE
	const bool pSilent = Mixer_ZoneSilentDone( reverbMix, reverbMapSerial, zone, numZones );
	const bool fallbackAllowed = SndRoomWants_Pending( zone >= 0 && zone < numZones, pSlot >= 0 || pSilent, pFailed );
	const int fallbackSlot = ( fallbackAllowed && prevOwnZone >= 0 ) ? reverbMix.SlotOfZone( prevOwnZone ) : -1;
	int reverbOnly = 0, allocated = 0, awaiting = 0;
	mixerRoomOwnVoices = voices;	//puncho - DL5a r2 (AXDL5A-4): the slots the records below are kept for
	bool energyTagged = false;	//puncho - DL8b2 (carried row 35): this frame's commands, for Shutdown's request
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		frame.voices[i] = voices[i].command;
		frame.voices[i].sendSlots = sendSlots;
		frame.voices[i].tap = 0;
		frame.voices[i].coupledGain = 0.0f;
		energyTagged = energyTagged || frame.voices[i].lawEndpoint == SND_VOICE_LAW_ENERGY;
		SndRoomOwnPub_Write( mixerRoomOwnPub[i], false, false, -1, 0, 0, 0, 0 );	//puncho - DL5a r2 (AXDL5A-4): none yet
		if( !voices[i].roomMode )
		{
			frame.voices[i].earlyPlace = 0;	//puncho - PB5: a legacy send to P's slot never carries a place (a fence's copy too)
			frame.voices[i].echoWeight = 0;	//puncho - TE4: nor an echo weight
			continue;
		}
		const sndVoiceCmd_t& c = voices[i].command;
		sndVoiceCmd_t& v = frame.voices[i];
		//puncho - R3b3 round 2 (AXR3b3S-3): only a command stamped with this epoch and serial routes, in fence copies too;
		// a stale one (an epoch event's reused zone numbers, a serial its channel was not updated in) sends nothing
		//puncho - DL5a (R-DL-9): the stamp test and the routing are snd_roomsend.h's, which dltest room runs; a skipped
		// commit's stamp is 0, a source of unknown membership has no zone, and the dry is never touched
		const bool stampCurrent = SndRoomPub_StampCurrent( roomsOn, voices[i].roomEpoch, voices[i].roomSerial,
								  roomsOn ? reverbOwner->RoomSourceEpoch() : 0, roomsOn ? reverbOwner->RoomSerial() : 0 );
		const int sourceZone = stampCurrent ? voices[i].roomSourceZone : -1;
		const int coupledZone = stampCurrent ? voices[i].roomCoupledZone : -1;
		sndRoomPubVoice_t routed;
		SndRoomPub_Voice( stampCurrent, sourceZone, zone, ( sourceZone >= 0 ) ? reverbMix.SlotOfZone( sourceZone ) : -1, pSlot,
						  prevOwnZone, fallbackSlot, fallbackAllowed, c.sendGain, c.coupledGain, routed,
						  coupledZone, ( coupledZone >= 0 ) ? reverbMix.SlotOfZone( coupledZone ) : -1 );
		v.sendSlots = routed.sendSlots;
		v.sendGain = routed.sendGain;
		v.coupledGain = routed.coupledGain;
		v.tap = routed.tap;
		//puncho - PB5r1 (AXPB5M-2): an own send this publication does not route (a stale stamp, no zone, no live slot, no
		// gain) carries no early correction either, so no earlier life's or earlier route's value is ever published
		if( !stampCurrent || ( routed.sendSlots & 15 ) == SND_ROOMPUB_SLOT_NONE || routed.sendGain == 0.0f )
		{
			v.earlyPlace = 0;
		}
		//puncho - TE4 (D7): an echo weight only on an own send this publication routes to the slot its early record names (P's
		// live slot with the set: its source zone is P), so a stale stamp, a send not routed or another room's slot carries none
		if( !stampCurrent || routed.sendGain == 0.0f || frame.early.slot == 0 || ( routed.sendSlots & 15 ) != frame.early.slot )
		{
			v.echoWeight = 0;
		}
		//puncho - DL5a r2 (AXDL5A-4): what this publication routed of the voice's own send, under its stamp and generation
		SndRoomOwnPub_Write( mixerRoomOwnPub[i], stampCurrent, c.state == SND_VOICE_PLAY, sourceZone, routed.sendSlots, voices[i].roomEpoch,
							 voices[i].roomSerial, c.generation );
		reverbOnly += ( c.state == SND_VOICE_PLAY && c.dryGain == 0.0f && ( v.sendGain > 0.0f || v.coupledGain > 0.0f ) ) ? 1 : 0;
		//puncho - R3b3 round 2 (AXR3b3S-8): counted before the slot patch too, so a wet-only voice awaiting its slot counts
		const bool allocatedWet = c.state == SND_VOICE_PLAY && c.dryGain == 0.0f && ( c.sendGain > 0.0f || c.coupledGain > 0.0f );
		allocated += allocatedWet ? 1 : 0;
		awaiting += ( allocatedWet && !( v.sendGain > 0.0f || v.coupledGain > 0.0f ) ) ? 1 : 0;
	}
	mixerPublishedEnergy = energyTagged;	//puncho - DL8b2 (carried row 35): published below, unconditionally
#ifndef ID_RETAIL
	//puncho - DL5a r2 (AXDL5A-7): the spare beside 127 winners, counted on this publication's commands
	int playing = 0;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		playing += ( frame.voices[i].state == SND_VOICE_PLAY ) ? 1 : 0;
	}
	mixerSparePublications++;
	if( playing >= SND_MIX_MAX_VOICES - 1 )
	{
		mixerSpareWinners++;
		mixerSpareFree += ( freeCount > 0 ) ? 1u : 0u;
		mixerSpareFenced += ( freeCount > 0 && link.Acknowledged() >= stopSequence ) ? 1u : 0u;
	}
#endif
	roomMerge.reverbOnly = reverbOnly;
	roomMerge.allocated = allocated;
	roomMerge.awaiting = awaiting;
	roomMerge.pending = fallbackAllowed;
	roomMerge.pFailed = pFailed;
	roomMerge.pSilent = pSilent;	//puncho - R3b3 round 2 (AXR3b3S-8): the overlay's terminal outcome, this publication's
	// R-R3-54: this publication's actual commands, rooms and wants, in the snapshot of the serial it publishes
	sndRoomCapPub_t* pub = NULL;
	if( roomsOn && reverbOwner->RoomCaptureEnabled() && reverbOwner->RoomSerial() != 0 )
	{
		const sndRoomCapHead_t* head = reverbOwner->RoomCaptureHead();
		if( head != NULL && head->u[RSH_U_ROOM_SERIAL] == reverbOwner->RoomSerial() )
		{
			pub = reverbOwner->AppendRoomCapturePublication();
		}
	}
	if( pub != NULL )
	{
		Mixer_CapturePublication( *pub, frame, reverbMix, roomOut, lastStatus, roomMerge, roomZoneFailed, numZones );
		pub->u[RSP_U_ROOM_SERIAL] = reverbOwner->RoomSerial();
		pub->u[RSP_U_MAP_SERIAL] = reverbMapSerial;
		pub->u[RSP_U_LINK_EPOCH] = reverbOwner->RoomSourceEpoch();
		pub->i[RSP_I_FENCE] = tickRoom ? 1 : 0;
		pub->i[RSP_I_DESTINATION] = pSlot;
		pub->i[RSP_I_INPUT_STATUS] = ( lastStatus.sequence <= link.Acknowledged() && link.Acknowledged() <= link.Published() ) ? 1 : 0;
		pub->i[RSP_I_INPUT_STATUS + 1] = fallbackAllowed ? fallbackSlot : -1;		// the coupled fallback's slot, -1 none
		pub->i[RSP_I_INPUT_STATUS + 2] = prevOwnZone;
		pub->i[RSP_I_INPUT_STATUS + 3] = zone;
		pub->i[RSP_I_INPUT_STATUS + 4] = pFailed ? 1 : 0;
		pub->i[RSP_I_INPUT_STATUS + 5] = reverbOnly;
		CaptureRoomEvidence( *pub, frame, pSilent, allocated, awaiting );	//puncho - R3b3 round 2 (AXR3b3S-7)
	}
	//puncho end
	assert( frame.numOut >= 1 && frame.numOut <= SND_MIX_MAX_OUT && frame.numOut == streamChannels );
	assert( frame.lfeOut >= -1 && frame.lfeOut < frame.numOut && ( frame.numOut != 1 || frame.lfeOut == -1 ) );
	assert( frame.wetOut[0] >= 0 && frame.wetOut[0] < frame.numOut && frame.wetOut[0] != frame.lfeOut );
	assert( frame.wetOut[1] >= 0 && frame.wetOut[1] < frame.numOut && frame.wetOut[1] != frame.lfeOut );
	frame.publishUs = ( unsigned int )Sys_Microseconds();
#ifndef ID_RETAIL
	//puncho - DL5a (AXDLS4-1): an observer's copy, taken while the frame is owned and stamped with the sequence below
	sndMixFrame_t* const observed = ( mixerFrameObserver != NULL ) ? &mixerObservedFrame : NULL;
	const unsigned long long sequence = SndRoomObserve_Publish( frame, observed, [this]() { return link.Publish(); } );
	if( observed != NULL )
	{
		mixerFrameObserver( mixerFrameObserverCtx, *observed );
	}
#else
	const unsigned long long sequence = link.Publish();
#endif
	//puncho start - R3b3 (R-R3-49): each LIVE slot's publication identity from the entry actually published and its
	// sequence; a new map, epoch, zone or incarnation starts it anew (its first sequence this one)
	for( int s = 0; s < SND_MIX_MAX_ROOMS && roomsOn; s++ )
	{
		sndRoomPubIdentity_t* id = reverbOwner->RoomPubIdentity( s );
		if( id == NULL || roomOut[s].live == 0 || reverbMix.State( s ) != SND_ROOM_LIVE )
		{
			continue;
		}
		const unsigned int epoch = reverbOwner->RoomSourceEpoch();
		if( id->used == 0 || id->mapSerial != reverbMapSerial || id->epoch != epoch || id->zone != reverbMix.Zone( s ) ||
				id->incarnation != roomOut[s].incarnation )
		{
			memset( id, 0, sizeof( *id ) );
			id->used = 1;
			id->mapSerial = reverbMapSerial;
			id->epoch = epoch;
			id->zone = reverbMix.Zone( s );
			id->incarnation = roomOut[s].incarnation;
			id->firstSequence = sequence;
		}
		id->lastSequence = sequence;
	}
	if( pub != NULL )
	{
		pub->u[RSP_U_PUB_SEQUENCE] = sequence;
	}
	//puncho end
	if( meters && firstMeterSequence == 0 )
	{
		firstMeterSequence = sequence;
	}
	if( soundSystemLocal.mixRecordFile != NULL && mixRecordMeterSequence == 0 )
	{
		mixRecordMeterSequence = sequence;	//puncho - DL4 r2 (AXDL4-6): the recording's first publication
	}
}

void idSoundHardware_Mixer::Update()
{
#if defined( _DEBUG )
	AssertOutsideSampleFree();
#endif
	assert( idLib::IsMainThread() );
	if( sink.Lost() )
	{
		soundSystemLocal.SetNeedsRestart();
	}
	if( !sink.IsOpen() )
	{
		const int now = Sys_Milliseconds();
		if( now - lastResetTime > 1000 )
		{
			lastResetTime = now;
			Init();
		}
		return;
	}
	float values[NUM_SETTINGS];
	for( int i = 0; i < NUM_SETTINGS; i++ )
	{
		values[i] = mixerSettings[i].GetFloat();
	}
	if( memcmp( values, settingValues, sizeof( values ) ) != 0 )
	{
		memcpy( settingValues, values, sizeof( values ) );
		PrepareSettings( values );
	}
#ifndef ID_RETAIL
	if( testStallMS != 0 )
	{
		if( testHold )
		{
			testHoldStartUs.store( 0 );
			testHoldEndUs.store( 0 );
			testHoldMS.store( testStallMS );
		}
		else
		{
			testZeroUntilUs.store( Sys_Microseconds() + ( uint64 )testStallMS * 1000 );
		}
		testStallMS = 0;
	}
#endif
	const float masterGain = soundSystem->IsMuted() ? 0.0f : DBtoLinear( s_volume_dB.GetFloat() );
	if( masterGain != lastMasterGain )
	{
		sink.SetMasterVolume( masterGain );
		lastMasterGain = masterGain;
	}
	lastStatus = link.ReadStatus();
	const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	TickReverb( true );	//puncho - R2c (R-R2-33): whatever is attached
	SndCost_Add( SND_COST_TICK, costStart );
	showMixer = s_showMixer.GetInteger();
	const bool perfEnabled = s_showPerfData.GetBool();
	const bool showLevels = s_showLevelMeter.GetBool();
	const bool wantHudMeters = ( showMixer != 0 );
	const bool nextMeters = showLevels || wantHudMeters || soundSystemLocal.mixRecordFile != NULL;
	if( !meters && nextMeters )
	{
		firstMeterSequence = 0;
	}
	meters = nextMeters;
	if( soundSystemLocal.mixRecordFile == NULL )
	{
		mixRecordMeterSequence = 0;	//puncho - DL4 r2 (AXDL4-6): no recording open, none of its publications
	}
#ifndef ID_RETAIL
	//puncho start - DL8b2 (AXDL5AR-4, carried row 15): the spare's test voice (s_mixTestSpare): its witness in the
	// status just read, its end, or its start on the spare beside 127 playing slots, published below
	if( mixerTestSpare.slot >= 0 )
	{
		idSoundVoice& voice = voices[mixerTestSpare.slot];
		const sndMixVoiceStatus_t& seen = lastStatus.voices[mixerTestSpare.slot];
		if( !mixerTestSpare.witnessed && seen.generation == voice.command.generation && seen.playing != 0 &&
				lastStatus.voicesMixed >= SND_MIX_MAX_VOICES )
		{
			mixerTestSpare.witnessed = true;
			idLib::Printf( "s_mixTestSpare: slot %d generation %u consumed playing in block %u (sequence %llu): %d voices mixed\n",
						   mixerTestSpare.slot, voice.command.generation, lastStatus.blocks, lastStatus.sequence, lastStatus.voicesMixed );
		}
		if( Sys_Milliseconds() - mixerTestSpare.startMs >= mixerTestSpare.askedMs )
		{
			idLib::Printf( "s_mixTestSpare: slot %d generation %u stopped after %d ms; 128 mixed %s\n", mixerTestSpare.slot,
						   voice.command.generation, Sys_Milliseconds() - mixerTestSpare.startMs,
						   mixerTestSpare.witnessed ? "witnessed" : "NOT witnessed" );
			FreeVoice( &voice );
			mixerTestSpare.slot = -1;
			mixerTestSpare.askedMs = 0;
		}
	}
	else if( mixerTestSpare.askedMs > 0 )
	{
		int playing = 0;
		for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
		{
			playing += ( voices[i].started && voices[i].command.state == SND_VOICE_PLAY ) ? 1 : 0;
		}
		if( freeCount == 1 && playing == SND_MIX_MAX_VOICES - 1 && gate.load( std::memory_order_seq_cst ) == 0 )
		{
			idSoundVoice& voice = voices[freeSlots[freeHead]];
			freeHead = ( freeHead + 1 ) % SND_MIX_MAX_VOICES;
			freeCount--;
			voice.Create( NULL, NULL );	// no sample: the views are the static silent loop's
			sndSampleView_t& view = voice.leadinView;
			view.data = ( const unsigned char* )mixerTestSparePcm;
			view.numFrames = SND_MIX_BLOCK * 10;
			view.rate = SND_MIX_SAMPLE_RATE;
			view.channels = 1;
			view.format = SND_SAMPLE_PCM16;
			voice.loopView = view;
			voice.SetPosition( vec3_zero );
			voice.SetCenterChannel( 0.0f );
			voice.SetGain( 1.0f );
			voice.SetPitch( 1.0f );
			voice.SetInnerRadius( 0.0f );
			voice.SetOcclusion( 0.0f );
			voice.SetReverbSend( 0.0f );
			const idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
			const bool energy = world != NULL && world->distanceLaw != SND_DISTANCE_MODE_STOCK;
			voice.SetLaw( energy ? SND_VOICE_LAW_ENERGY : SND_VOICE_LAW_STOCK, world != NULL ? world->distanceLawSerial : 0u );
			voice.SetAir( 0.0f );
			voice.Start( 0, 0 );
			mixerTestSpare.slot = voice.slot;
			mixerTestSpare.startMs = Sys_Milliseconds();
			mixerTestSpare.witnessed = false;
			idLib::Printf( "s_mixTestSpare: started slot %d generation %u beside %d playing, law %d, at publication %llu\n", voice.slot,
						   voice.command.generation, playing, energy ? 1 : 0, link.Published() + 1u );
		}
		else if( Sys_Milliseconds() - mixerTestSpare.armedMs > 10000 )
		{
			idLib::Printf( "s_mixTestSpare: lapsed: no update in 10 s with one slot free and 127 playing (now %d free, %d playing)\n",
						   freeCount, playing );
			mixerTestSpare.askedMs = 0;
		}
	}
	//puncho end
#endif
	const bool measurePublish = showMixer != 0 || perfEnabled;
	const uint64 publishStart = measurePublish ? Sys_Microseconds() : 0;
	const double costPublish = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	PublishFrame( false );
	SndCost_Add( SND_COST_PUBLISH, costPublish );
	publishUs = measurePublish ? ( unsigned int )( Sys_Microseconds() - publishStart ) : 0;
#ifndef ID_RETAIL
	//puncho - DL8b2 (carried row 21): this Render's sound update, the playing world's update start to the publication
	{
		const uint64 endUs = Sys_Microseconds();
		const idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
		if( world != NULL && world->smoothLastUpdateUs != 0 && world->smoothLastUpdateUs > mixerUpdateEndUs &&
				endUs >= world->smoothLastUpdateUs )
		{
			const uint64 spanUs = endUs - world->smoothLastUpdateUs;
			const unsigned int us = ( spanUs > 0xffffffffull ) ? 0xffffffffu : ( unsigned int )spanUs;
			mixerUpdateBins[Min( us / MIXER_UPDATE_BIN_US, ( unsigned int )( MIXER_UPDATE_BINS - 1 ) )]++;
			mixerUpdateCount++;
			mixerUpdateSumUs += us;
			mixerUpdateMaxUs = Max( mixerUpdateMaxUs, us );
		}
		mixerUpdateEndUs = endUs;
	}
#endif

	const int now = ( showMixer || perfEnabled || showLevels ) ? Sys_Milliseconds() : 0;
	const bool printPerf = ( showMixer || perfEnabled ) && now - lastPerfPrintTime >= 1000;
	if( printPerf )
	{
		//puncho - DR-318: console telemetry drains the second's max publish wait once per second.
		reportedMaxPublishWaitUs = maxPublishWaitUs.exchange( 0, std::memory_order_relaxed );
		char scene[32];
		if( lastStatus.sceneDb == SND_HDR_SILENT )
		{
			idStr::snPrintf( scene, sizeof( scene ), "silent" );
		}
		else
		{
			idStr::snPrintf( scene, sizeof( scene ), "%.1f", lastStatus.sceneDb );
		}
		char line[640];	//puncho - DL8b2 (carried row 14): 512 B before the glitch fields
		idStr::snPrintf( line, sizeof( line ),
			"mixer: mixed=%d skipped=%d scene=%s top=%.1f factor=%.5f compDb=%.2f limitDb=%.2f peak=%.5f blockUs=%u maxUs=%u maxPublishWaitUs=%u late=%u waitUs=%u latencyFrames=%d publishUs=%u blocks=%u seq=%llu",
			lastStatus.voicesMixed, lastStatus.voicesSkipped, scene, lastStatus.windowTopDb, lastStatus.windowFactor,
			lastStatus.master.compSumReductionDb / SND_MASTER_PIECE, -LinearToDB( Max( 1e-20f, lastStatus.master.limitMinGain ) ),
			lastStatus.master.outPeak, lastStatus.blockUs, lastStatus.maxBlockUs, reportedMaxPublishWaitUs, lastStatus.lateBlocks, lastStatus.waitUs,
			sink.LatencyFrames(), publishUs, lastStatus.blocks, lastStatus.sequence );
		if( showMixer == 2 )
		{
			//puncho - DL8b2 (carried row 14, AXDL8A-5): the device's glitches since the program began (the sink's events:
			// the engine's dropouts, short passes, refused buffers, voice errors), for check_dl.py's "endpoint device"
			idSoundSink_XAudio2::glitches_t glitches;
			sink.Glitches( glitches );
			const int used = strlen( line );
			idStr::snPrintf( line + used, sizeof( line ) - used, " fences=%u waits=%u sumWaitUs=%llu maxWaitUs=%llu stalls=%u pulls=%u"
				" glitches=%u (device %u short %u refused %u errors %u)", fences, fenceWaits, ( unsigned long long )fenceWaitUs,
				( unsigned long long )maxFenceWaitUs, stalls, pulls.load(), glitches.Total(), glitches.device, glitches.shortPasses,
				glitches.refused, glitches.errors );
		}
		idLib::Printf( "%s\n", line );
		//puncho - R3b3 round 3 (AXR3b3S2-5): 2,048 B, for 16 wants and a beyond page of 8 with a want's fields
		char roomLine[2048];	//puncho - R2c (R-R2-38): the pool's line; R3a3 (R-R3-88) its tracks; R3b3 (R-R3-52) wants
		FormatRoomLine( roomLine, sizeof( roomLine ) );
		idLib::Printf( "%s\n", roomLine );
		lastPerfPrintTime = now;
#ifndef ID_RETAIL
		if( perfEnabled )
		{
			for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
			{
				if( voices[i].started && voices[i].command.state == SND_VOICE_PLAY )
				{
					idLib::Printf( "mixer amplitude: slot=%d generation=%u noMeter=%d amplitude=%.9g\n",
						i, voices[i].command.generation, voices[i].noMeter ? 1 : 0, voices[i].GetAmplitude() );
				}
			}
		}
#endif
	}
	if( showMixer != 0 && !ImGuiHook::IsInitialized() )
	{
		// Minimal 2-line fallback if ImGui is not active; primary HUD draws via DrawHudOverlay()
		const bool baked = ( reverbOwner != NULL && reverbOwner->acoustics != NULL );
		console->PrintOverlay( mixerOverlay, JUSTIFY_LEFT,
			"Audio Mixer: voices %d/%d | block %.2f ms (max %.2f) | late %u\nZone %d/%d | slots %d live | %s",
			lastStatus.voicesMixed, SND_MIX_MAX_VOICES, lastStatus.blockUs * 0.001f, lastStatus.maxBlockUs * 0.001f, lastStatus.lateBlocks,
			baked ? reverbOwner->zone : -1, baked ? reverbOwner->acoustics->NumZones() : 0, ReverbBusVoiceCount(),
			( streamChannels == 2 && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() ) ? "HRTF" : "Stereo" );
	}
	// When s_showMixer > 0, the level meter is incorporated into the Audio Mixer HUD; keep standalone DebugGraph for s_showLevelMeter alone
	const bool showStandaloneGraphs = showLevels && ( showMixer == 0 );
	vuMeterRMS->Enable( showStandaloneGraphs );
	vuMeterPeak->Enable( showStandaloneGraphs );
	const bool wasSpecOn = ( specTapEnabled.load( std::memory_order_relaxed ) != 0 );
	if( wantHudMeters && !wasSpecOn )
	{
		specEnablePos = specWritePos.load( std::memory_order_acquire );
		specLastReadPos = specEnablePos;
		specValid = false;
	}
	specTapEnabled.store( wantHudMeters ? 1u : 0u, std::memory_order_relaxed );
	if( recordFile != NULL )
	{
		DrainAudioRecord( masterGain );
	}
	if( !wantHudMeters )
	{
		hudMetersValid = false;
		specValid = false;
	}
	if( !meters || firstMeterSequence == 0 || lastStatus.sequence < firstMeterSequence )
	{
		return;
	}
	float rms[SND_MIX_MAX_OUT], peak[SND_MIX_MAX_OUT];
	for( int i = 0; i < streamChannels; i++ )
	{
		rms[i] = lastStatus.outRms[i] * masterGain;
		peak[i] = lastStatus.outPeak[i] * masterGain;
	}
	//puncho - DL4 r2 (AXDL4-6): only a status the mixer made from the recording's first publication on
	if( soundSystemLocal.mixRecordFile != NULL && mixRecordMeterSequence != 0 && lastStatus.sequence >= mixRecordMeterSequence )
	{
		MixRecord_Levels( rms, peak, streamChannels );
	}
	if( wantHudMeters )
	{
		const float dtSec = ( hudLastMeterMs > 0 && now > hudLastMeterMs )
			? idMath::ClampFloat( 0.001f, 0.25f, ( now - hudLastMeterMs ) * 0.001f )
			: ( 1.0f / 60.0f );
		hudLastMeterMs = now;
		const float rmsDecay = expf( -dtSec / 0.10f );
		const float peakDecay = expf( -dtSec / 0.06f );
		const float holdFallFactor = powf( 10.0f, -24.0f * dtSec / 20.0f );	// -24 dB/s release after hold
		const int holdMs = Max( 0, s_meterTopTime.GetInteger() );
		for( int i = 0; i < streamChannels && i < SND_MIX_MAX_OUT; i++ )
		{
			hudRms[i] = ( rms[i] >= hudRms[i] ) ? rms[i] : ( rms[i] + ( hudRms[i] - rms[i] ) * rmsDecay );
			hudPeak[i] = ( peak[i] >= hudPeak[i] ) ? peak[i] : ( peak[i] + ( hudPeak[i] - peak[i] ) * peakDecay );
			if( peak[i] >= hudPeakHold[i] )
			{
				hudPeakHold[i] = peak[i];
				hudPeakHoldTimes[i] = now + holdMs;
			}
			else if( now >= hudPeakHoldTimes[i] )
			{
				hudPeakHold[i] = Max( peak[i], hudPeakHold[i] * holdFallFactor );
			}
		}
		hudMetersValid = true;
		UpdateSpectrum( now, dtSec, masterGain );
	}
	if( showStandaloneGraphs )
	{
		float left = 100.0f, top = 100.0f, width = 20.0f, height = 200.0f;
		sscanf( s_meterPosition.GetString(), "%f %f %f %f", &left, &top, &width, &height );
		vuMeterRMS->SetPosition( left, top, width * streamChannels, height );
		vuMeterPeak->SetPosition( left, top, width * streamChannels, height );
		for( int i = 0; i < streamChannels; i++ )
		{
			if( meterPeakTimes[i] < now )
			{
				vuMeterPeak->SetValue( i, vuMeterPeak->GetValue( i ) * 0.9f, colorRed );
			}
			vuMeterRMS->SetValue( i, rms[i], idVec4( 0.5f, 1.0f, 0.0f, 1.0f ) );
			if( peak[i] >= vuMeterPeak->GetValue( i ) )
			{
				vuMeterPeak->SetValue( i, peak[i], colorRed );
				meterPeakTimes[i] = now + s_meterTopTime.GetInteger();
			}
		}
	}
}

idSoundVoice* idSoundHardware_Mixer::AllocateVoice( const idSoundSample* leadinSample, const idSoundSample* loopingSample )
{
	if( leadinSample == NULL || !sink.IsOpen() || gate.load( std::memory_order_seq_cst ) != 0 || freeCount == 0 )
	{
		return NULL;
	}
	//puncho - DL8b1 (DR-631, DR-632): the first free slot no winner's reservation holds (MX_SoundVoice.cpp's Reserve;
	// the head whenever none is reserved, as under a law held), or the head when every free slot is reserved
	int k = 0;
	while( k < freeCount && voices[freeSlots[( freeHead + k ) % SND_MIX_MAX_VOICES]].reserved != 0 )
	{
		k++;
	}
	k = ( k < freeCount ) ? k : 0;
	idSoundVoice* voice = &voices[freeSlots[( freeHead + k ) % SND_MIX_MAX_VOICES]];
	if( k == 0 )
	{
		freeHead = ( freeHead + 1 ) % SND_MIX_MAX_VOICES;
		freeCount--;
	}
	else
	{
		SndDistanceKept_Take( freeSlots, SND_MIX_MAX_VOICES, freeHead, freeCount, k );
	}
	voice->Create( leadinSample, loopingSample );
	return voice;
}

void idSoundHardware_Mixer::FreeVoice( idSoundVoice* voice )
{
	// the game thread frees one too, when a new sound takes the channel: the main thread's update waits for that tic
	assert( !idParallelJobList::InsideJob() );
	assert( voice != NULL && voice->slot >= 0 && voice->slot < SND_MIX_MAX_VOICES );
	assert( freeCount < SND_MIX_MAX_VOICES );
	voice->Stop();
	freeSlots[( freeHead + freeCount ) % SND_MIX_MAX_VOICES] = voice->slot;
	freeCount++;
}

unsigned int idSoundHardware_Mixer::NextGeneration()
{
	if( ++generation == 0 )
	{
		generation++;
	}
	return generation;
}

void idSoundHardware_Mixer::NoteStop()
{
	if( sink.IsOpen() && gate.load( std::memory_order_seq_cst ) == 0 )
	{
		const unsigned long long nextStop = link.Published() + 1;
		if( s_debugHardware.GetBool() && stopSequence != nextStop )
		{
			idLib::Printf( "mixer stop: sequence=%llu\n", nextStop );
		}
		stopSequence = nextStop;
	}
}

void idSoundHardware_Mixer::TracePurgeCandidate( idSoundSample* sample )
{
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer purge candidate: %s\n", sample != NULL ? sample->GetName() : "<begin pass>" );
#ifndef ID_RETAIL
		if( sample == NULL )
		{
			ReportKeptCandidates();
		}
		if( testLoadActive && sample != NULL && sample->IsLoaded() )
		{
			sample->SetMixerPurgeCandidate( true );
		}
#endif
	}
}

void idSoundHardware_Mixer::FenceSamples( const char* sampleName )
{
	assert( idLib::IsMainThread() );
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer %s: %s stop=%llu published=%llu\n", sampleName != NULL ? "free" : "purge pass end",
			sampleName != NULL ? sampleName : "<load pass>", stopSequence, link.Published() );
	}
	if( !sink.IsOpen() || gate.load( std::memory_order_seq_cst ) != 0 )
	{
		return;
	}
	fences++;
	if( link.Acknowledged() >= stopSequence )
	{
		return;
	}
	if( link.Published() < stopSequence )
	{
		PublishFrame();
	}
	const unsigned long long target = Min( stopSequence, link.Published() );
	const uint64 start = Sys_Microseconds();
	uint64 lastBlockTime = start;
	unsigned int begun = link.BlocksBegun();
	fenceWaits++;
	while( link.Acknowledged() < target )
	{
		Sys_Sleep( 1 );
		if( link.Acknowledged() >= target )
		{
			break;
		}
		const uint64 now = Sys_Microseconds();
		const unsigned int nextBegun = link.BlocksBegun();
		if( nextBegun != begun )
		{
			begun = nextBegun;
			lastBlockTime = now;
		}
		else if( now - lastBlockTime >= 250000 )
		{
			ShutAndWait();
			soundSystemLocal.SetNeedsRestart();
			stalls++;
			break;
		}
	}
	const uint64 waited = Sys_Microseconds() - start;
	maxFenceWaitUs = Max( maxFenceWaitUs, waited );
	fenceWaitUs += waited;
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer fence: sample=%s waitUs=%llu fences=%u waits=%u maxWaitUs=%llu stalls=%u stop=%llu ack=%llu\n",
			sampleName != NULL ? sampleName : "<load pass>", ( unsigned long long )waited,
			fences, fenceWaits, ( unsigned long long )maxFenceWaitUs, stalls, stopSequence, link.Acknowledged() );
	}
}

void idSoundHardware_Mixer::BeginSampleFree()
{
	assert( idLib::IsMainThread() );
#if defined( _DEBUG )
	assert( !insideSampleFree );
	insideSampleFree = true;
#endif
}

void idSoundHardware_Mixer::EndSampleFree()
{
#if defined( _DEBUG )
	assert( insideSampleFree );
	insideSampleFree = false;
#endif
}

void idSoundHardware_Mixer::AssertOutsideSampleFree() const
{
#if defined( _DEBUG )
	assert( !insideSampleFree );	// CO-22: Start and Update test this; PublishFrame must not.
#endif
}

void idSoundHardware_Mixer::PullBlock( float* out, int numOut )
{
	pulls.fetch_add( 1, std::memory_order_seq_cst );
	assert( inBlock.load( std::memory_order_seq_cst ) == 0 );
	inBlock.store( 1, std::memory_order_seq_cst );
	if( gate.load( std::memory_order_seq_cst ) != 0 || numOut != streamChannels )
	{
		//puncho - DL6 r2 (AXDL6-4): the first pull after Shutdown asked for the declick plays it (Shutdown's comment)
		// r3 (AXDL6R-4): the request's next two pulls step its gate on (idSoundMixer::GatePull): the sink's callbacks are
		// serial (PullBlock, then SubmitSourceBuffer), so the first enters after the declick's buffer was submitted, the
		// second after a pass that drained it
		//puncho - DL8b2 (AXDL6R-5): the stream's dimensions are read only once this pull has claimed an asked request
		// (gate 2 to 3): Shutdown armed it on an open stream and writes nothing while it waits. Any other closed pull (gate
		// 1: Init's or ShutAndWait's; a request already claimed) plays zeros and reads nothing more; round 3 read
		// streamChannels first, at gate 1 too, while Init could be writing it. AXDL6R2-1: the claim marks its block for the
		// sink, which witnesses that block's submission and end; a claim with nothing to fade (no energy output, other
		// outputs) has nothing to drain
		unsigned int closing = gate.load( std::memory_order_seq_cst );
		bool declick = false;
		const unsigned int next = idSoundMixer::GatePull( closing, &declick );
		bool played = false;
		if( declick && gate.compare_exchange_strong( closing, next, std::memory_order_seq_cst ) )
		{
			if( numOut == streamChannels )
			{
				const unsigned int oldCSR = _mm_getcsr();
				_mm_setcsr( oldCSR | 0x8040 );
				played = mixer.Declick( out, numOut );
				_mm_setcsr( oldCSR );
			}
			if( played )
			{
				sink.MarkClosing();
			}
			else
			{
				gate.store( SND_MIX_GATE_DRAINED, std::memory_order_seq_cst );
			}
		}
		if( !played )
		{
			memset( out, 0, SND_MIX_BLOCK * numOut * sizeof( float ) );
		}
		inBlock.store( 0, std::memory_order_seq_cst );
		return;
	}
#ifndef ID_RETAIL
	const unsigned int holdMS = testHoldMS.exchange( 0 );
	if( holdMS != 0 )
	{
		testHoldStartUs.store( Sys_Microseconds() );
		Sys_Sleep( holdMS ); // deliberate developer-only hold with inBlock set
	}
	unsigned long long zeroUntil = testZeroUntilUs.load();
	if( zeroUntil != 0 )
	{
		if( Sys_Microseconds() < zeroUntil )
		{
			memset( out, 0, SND_MIX_BLOCK * numOut * sizeof( float ) );
			if( holdMS != 0 )
			{
				testHoldEndUs.store( Sys_Microseconds() );
			}
			inBlock.store( 0, std::memory_order_seq_cst );
			return;
		}
		// Do not erase a new request published while this expired one was read.
		testZeroUntilUs.compare_exchange_strong( zeroUntil, 0 );
	}
#endif
	const unsigned int oldCSR = _mm_getcsr();
	_mm_setcsr( oldCSR | 0x8040 );
	const uint64 start = Sys_Microseconds();
	const sndMixFrame_t& frame = link.BeginBlock();
	sndMixStatus_t& status = link.WriteStatus();
	mixer.Block( frame, status, out );
	const unsigned int elapsed = ( unsigned int )( Sys_Microseconds() - start );
	mixerOutputEnergy.store( mixer.OutputEnergy() ? 1u : 0u, std::memory_order_release );	//puncho - DL8b2 (carried row 35)
	blockTimes[blockTimeIndex] = elapsed;
	blockTimeIndex = ( blockTimeIndex + 1 ) % 100;
	unsigned int maximum = 0;
	for( int i = 0; i < 100; i++ )
	{
		maximum = Max( maximum, blockTimes[i] );
	}
	lateBlocks += elapsed > 5000 ? 1 : 0;
	//puncho - R2c r2 (AXCS-5): every consumed block for the overlay's median, not one a status read
	const unsigned int blockCount = roomBlockCount.load( std::memory_order_relaxed );
	roomBlockUs[blockCount & 63].store( elapsed, std::memory_order_relaxed );
	//puncho - R2d3 (DR-524, AXCS2-8): released after its cell, so a reader that acquires the count sees the cell
	roomBlockCount.store( blockCount + 1, std::memory_order_release );
	status.blockUs = elapsed;
	status.maxBlockUs = maximum;
	status.lateBlocks = lateBlocks;
	if( frame.sequence != lastSequence )
	{
		//puncho - RM2-4: BeginBlock may adopt a frame stamped after this block's clock read.
		status.waitUs = ( unsigned int )start >= frame.publishUs ? ( unsigned int )start - frame.publishUs : 0;
		//puncho - DR-318: approximate diagnostic, a racing exchange may lose or carry a value.
		const unsigned int largestWait = maxPublishWaitUs.load( std::memory_order_relaxed );
		if( status.waitUs > largestWait )
		{
			maxPublishWaitUs.store( status.waitUs, std::memory_order_relaxed );
		}
	}
	else
	{
		status.waitUs = 0;
	}
	lastSequence = frame.sequence;
	link.EndBlock();
	// Optional lock-free stereo HUD frequency spectrum tap (zero overhead when s_showMixer == 0)
	if( specTapEnabled.load( std::memory_order_relaxed ) != 0 )
	{
		const unsigned int w = specWritePos.load( std::memory_order_relaxed );
		if( numOut == 2 )
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				specRingL[slot].store( out[n * 2], std::memory_order_relaxed );
				specRingR[slot].store( out[n * 2 + 1], std::memory_order_relaxed );
			}
		}
		else if( numOut == 1 )
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				const float s = out[n];
				specRingL[slot].store( s, std::memory_order_relaxed );
				specRingR[slot].store( s, std::memory_order_relaxed );
			}
		}
		else
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				float sumL = 0.0f, sumR = 0.0f;
				const float* src = out + n * numOut;
				for( int c = 0; c < numOut; c++ )
				{
					sumL += src[c] * recordLeftWeights[c];
					sumR += src[c] * recordRightWeights[c];
				}
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				specRingL[slot].store( sumL, std::memory_order_relaxed );
				specRingR[slot].store( sumR, std::memory_order_relaxed );
			}
		}
		specWritePos.store( w + ( unsigned int )SND_MIX_BLOCK, std::memory_order_release );
	}
	// Optional lock-free stereo WAV capture tap (zero overhead when not recording)
	// seq_cst pairs with StopAudioRecord's Dekker fence against inBlock
	if( recordActive.load( std::memory_order_seq_cst ) != 0 )
	{
		const unsigned int w = recordWritePos.load( std::memory_order_relaxed );
		const unsigned int r = recordReadPos.load( std::memory_order_acquire );
		if( RECORD_RING_FRAMES - ( w - r ) >= ( unsigned int )SND_MIX_BLOCK )
		{
			if( numOut == 2 )
			{
				for( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const unsigned int idx = ( ( w + ( unsigned int )n ) & RECORD_RING_MASK ) * 2u;
					recordRing[idx]     = out[n * 2];
					recordRing[idx + 1] = out[n * 2 + 1];
				}
			}
			else
			{
				for( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					float sumL = 0.0f, sumR = 0.0f;
					const float* src = out + n * numOut;
					for( int c = 0; c < numOut; c++ )
					{
						sumL += src[c] * recordLeftWeights[c];
						sumR += src[c] * recordRightWeights[c];
					}
					const unsigned int idx = ( ( w + ( unsigned int )n ) & RECORD_RING_MASK ) * 2u;
					recordRing[idx]     = sumL;
					recordRing[idx + 1] = sumR;
				}
			}
			recordWritePos.store( w + ( unsigned int )SND_MIX_BLOCK, std::memory_order_release );
		}
		else
		{
			recordDroppedBlocks.fetch_add( 1, std::memory_order_relaxed );
		}
	}
	_mm_setcsr( oldCSR );
#ifndef ID_RETAIL
	if( holdMS != 0 )
	{
		testHoldEndUs.store( Sys_Microseconds() );
	}
	//puncho - DL5a r3 (AXDL5AR-3): the run's block, timed from BeginBlock to here, counted and published at its end
	MixerTiming_Block( ( unsigned int )( Sys_Microseconds() - start ) );
#endif
	inBlock.store( 0, std::memory_order_seq_cst );
}

//puncho - C4-R: allocation failure removes only the room, never the bake or its occlusion.
bool idSoundHardware_Mixer::AcquireReverbCarrier()
{
	assert( idLib::IsMainThread() );
	//puncho - R2c (R-R2-37): nothing is taken here; later updates attach the pool's slots (R-R2-33)
	// with no device too: a map loaded then keeps its bake, and the Init that opens one takes the rooms up
	return true;
}

void idSoundHardware_Mixer::SubmitReverbFrame( const reverbCarrierFrame_t& frame )
{
	//puncho - C4-R: retained shared face. Update takes the plain class input directly.
}

void idSoundHardware_Mixer::BeginReverbMap( idSoundReverb* owner )
{
	reverbMapSerial++; //puncho - C4-R: records have a new lifetime.
	reverbOwner = owner;
	//puncho - R2c (R-R2-32): the pool's targets for this map. The capacity is the longest room by R1's chains, a B2 zone
	// whose plan fails counting 0 and never planned as B1, held to what a slot may hold; 0 with no bake, no zones or all
	// silent. R6b3 later closes the rooms here first; R2c keeps today's immediate gate (DR-408).
	const idSoundAcoustics* bake = owner != NULL ? owner->acoustics : NULL;
	const int numZones = bake != NULL ? bake->NumZones() : 0;
	const sndIRBakeKind_t kind = bake != NULL ? bake->GetIRBakeKind() : SND_IR_BAKE_NONE;
	int capacity = 0;
	int planFailures = 0;
	for( int z = 0; z < numZones; z++ )
	{
		sndIRPlan_t plan = {};
		if( kind == SND_IR_BAKE_B2 )
		{
			sndIRStoredView_t view;
			if( !bake->GetZoneIR( z, view ) || !idSoundIRBuilder::PlanStored( view, plan ) )
			{
				plan.numPartitions = 0;
				planFailures++;
			}
		}
		else if( kind == SND_IR_BAKE_B1 )
		{
			sndIRRecord_t record;
			memcpy( &record, &bake->GetZones()[z], sizeof( record ) );	// the record's first seven floats
			idSoundIRBuilder::PlanRecord( record, plan );
		}
		capacity = Max( capacity, plan.numPartitions );
	}
	if( planFailures > 0 )
	{
		idLib::Warning( "sound mixer: %d of %d stored rooms could not be planned; they play dry", planFailures, numZones );
	}
	roomCapacity = Min( capacity, SND_CONV_MAX_PARTITIONS );
	roomCount = idMath::ClampInt( 1, SND_MIX_MAX_ROOMS, s_acousticRooms.GetInteger() );
	roomWarned = false;
	prevOwnZone = -1;
	//puncho - R3b3 (DR-571 ruling 3): the merge record starts anew with the map, so the new map's first merge is never
	// skipped as the old map's serial (its wants would pass for that serial)
	memset( &roomMerge, 0, sizeof( roomMerge ) );
	Mem_Free( roomZoneFailed );	// NULL after the end hook; a begin hook without one leaves nothing behind
	roomZoneFailed = NULL;
	const int failedBytes = ( numZones + 7 ) / 8;
	if( failedBytes > 0 )
	{
		roomZoneFailed = ( unsigned char* )Mem_Alloc( failedBytes, TAG_AUDIO );
		if( roomZoneFailed != NULL )
		{
			memset( roomZoneFailed, 0, failedBytes );
		}
	}
	// Without its bits a map makes no wants and takes nothing: the pool rings out and the occlusion stays.
	roomPrepared = failedBytes == 0 || roomZoneFailed != NULL;
	roomBootstrap = roomPrepared && roomCapacity > 0;
	//puncho - R2c r4 (DR-526): the map's blocks now, in its load; the peak counts what the old map still holds
	roomPeakBytes = 0;
	roomUnreservedTakes = 0;
	roomLockFailures = 0;	//puncho - R2c r5 (DR-528): counted, and warned once, per map
	ReserveRooms();
}

void idSoundHardware_Mixer::EndReverbMap( bool soundCarried )
{
	reverbMix.CancelSource();	//puncho - R2c (R-R2-32): no LOADING room and no builder view outlives the bake's bytes
	reverbMapSerial++; //puncho - C4-R: a carried owner can remain, its records cannot.
	if( !soundCarried )
	{
		reverbOwner = NULL;
	}
	//puncho - R2c (R-R2-32): every slot obsolete; later updates retire them
	roomCapacity = 0;
	FreeRoomReserve();	//puncho - R2c r4 (DR-526): the blocks no take attached go now; attached ones retire as before
	Mem_Free( roomZoneFailed );
	roomZoneFailed = NULL;
	roomPrepared = true;
	roomBootstrap = false;
	roomHasZoneFoa = false;
	prevOwnZone = -1;
	//puncho - R3b3 round 3 (AXR3b3S2-4): the map's merge goes with it: no retired want is passed or shown after the end
	memset( &roomMerge, 0, sizeof( roomMerge ) );
}

//puncho - R2c r4 (DR-526): the map's blocks, made where the capacity is set (the begin hook, in the map's load, and a
// restart's Init) and every page touched here, so that a take allocates nothing and faults no page in; a slot kept
// across an equal capacity needs none. What the reserve held goes first. A refused block warns as a failed take did,
// and s_mixTestNoRoomMemory refuses every block.
//puncho - R2c r5 (DR-527): a refused block's slot gets no memory until the next reserve, the map fewer rooms
void idSoundHardware_Mixer::ReserveRooms()
{
	FreeRoomReserve();
	const uint64 startUs = Sys_Microseconds();
	const size_t bytes = roomPrepared ? idSoundReverbMix::ArenaBytes( roomCapacity ) : 0;	// 0: no takes on this map
	//puncho - R2c r5 (DR-527): the count this reserve covers, none on a map with no takes; a slot below it with no
	// block was refused
	roomReservedCount = bytes != 0 ? roomCount : 0;
	roomReserveBlockBytes = bytes;	//puncho - R2c r5 (DR-528): for the unlock
	bool refuse = false;
#ifndef ID_RETAIL
	refuse = s_mixTestNoRoomMemory.GetBool();
#endif
	for( int i = 0; i < roomCount && bytes != 0; i++ )
	{
		if( roomMemory[i] != NULL && reverbMix.Capacity( i ) == roomCapacity )
		{
			continue;
		}
		//puncho - R2c r6 (DR-529): the block over-allocated by a page; its arena, page-aligned inside it, touched and locked
		roomReserve[i] = refuse ? NULL : Mem_Alloc16( Mixer_RoomBacking( bytes ), TAG_AUDIO );
		if( roomReserve[i] != NULL )
		{
			memset( Mixer_RoomArena( roomReserve[i] ), 0, bytes );
			//puncho - R2c r5 (DR-528): every page touched, then held in memory for the block's life
			LockRoomBlock( roomReserve[i], bytes );
		}
		else if( !roomWarned )
		{
			roomWarned = true;
			idLib::Warning( "sound mixer: no memory for room slot %d (%d partitions): fewer rooms on this map; with none it plays dry",
							i, roomCapacity );
		}
	}
	roomReserveUs = ( unsigned int )( Sys_Microseconds() - startUs );
	roomPeakBytes = Max( roomPeakBytes, RoomBytes() );
}

void idSoundHardware_Mixer::FreeRoomReserve()
{
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		FreeRoomBlock( roomReserve[i], roomReserveBlockBytes );
		roomReserve[i] = NULL;
	}
}

//puncho - R2c r5 (DR-528): a pool block locked in memory for its life, so that the working-set trim at the end of a
// load (Common_load.cpp's Sys_SetPhysicalWorkMemory( -1, -1 )) leaves it resident; a failed lock is counted and the
// block used unlocked, warned at the map's first
void idSoundHardware_Mixer::LockRoomBlock( void* block, size_t bytes )
{
	//puncho - R2c r6 (DR-529): the block's arena alone, its bytes rounded up to whole pages
	if( !Sys_LockMemory( Mixer_RoomArena( block ), ( int )Mixer_RoomPages( bytes ) ) && roomLockFailures++ == 0 )
	{
		idLib::Warning( "sound mixer: room memory not locked (%d bytes): used unlocked; the load's trim may page it out", ( int )bytes );
	}
}

//puncho - R2c r5 (DR-528): every free of a pool block: unlocked first (a block whose lock failed too, harmlessly)
void idSoundHardware_Mixer::FreeRoomBlock( void* block, size_t bytes )
{
	if( block != NULL )
	{
		//puncho - R2c r6 (DR-529): the pages LockRoomBlock locked, then the block as Mem_Alloc16 made it
		Sys_UnlockMemory( Mixer_RoomArena( block ), ( int )Mixer_RoomPages( bytes ) );
		Mem_Free16( block );
	}
}

unsigned long long idSoundHardware_Mixer::RoomBytes() const
{
	unsigned long long bytes = 0;
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		bytes += reverbMix.Capacity( i ) != 0 ? idSoundReverbMix::ArenaBytes( reverbMix.Capacity( i ) ) : 0;
		bytes += roomReserve[i] != NULL ? idSoundReverbMix::ArenaBytes( roomCapacity ) : 0;
	}
	return bytes;
}

void idSoundHardware_Mixer::DetachReverb( const idSoundReverb* owner )
{
	if( reverbOwner == owner )
	{
		reverbOwner = NULL;
		if( roomZoneFailed != NULL )
		{
			Mem_Free( roomZoneFailed );
			roomZoneFailed = NULL;
		}
	}
}

//puncho - R2c (R-R2-38, DR-501, DR-507): the zone, the candidate, the targets, the latch, the update's largest time, the
// medians of the taking or loading updates, of the loading ones alone (r2, AXCS-5) and of every mixed block, and every
// slot's state/zone/capacity/inGain/tail/drained
void idSoundHardware_Mixer::FormatRoomLine( char* line, int size ) const
{
	const bool baked = reverbOwner != NULL && reverbOwner->acoustics != NULL;	//puncho - RM2-5: no bake, no displayed room.
	unsigned int workMax = 0, loadMax = 0, blockMax = 0;
	const unsigned int workMedian = Mixer_RingMedian( roomWorkUs, roomWorkCount, workMax );
	const unsigned int loadMedian = Mixer_RingMedian( roomLoadUs, roomLoadCount, loadMax );
	//puncho - R2d3 (DR-524, AXCS2-8): the count acquired before the copy, so in the first 64 blocks every counted
	// cell is a written one
	const unsigned int blockCount = roomBlockCount.load( std::memory_order_acquire );
	// a copy of the pull's ring; an entry written during the copy is the next block's, which a median may take
	unsigned int blocks[64];
	for( int i = 0; i < 64; i++ )
	{
		blocks[i] = roomBlockUs[i].load( std::memory_order_relaxed );
	}
	const unsigned int blockMedian = Mixer_RingMedian( blocks, blockCount, blockMax );
	unsigned long long bytes = 0;
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		bytes += reverbMix.Capacity( i ) != 0 ? idSoundReverbMix::ArenaBytes( reverbMix.Capacity( i ) ) : 0;
	}
	int used = idStr::snPrintf( line, size,
		"room: zone=%d candidate=%d capacity=%d count=%d usable=%d latch=%d prepared=%d prev=%d bytes=%llu takeUs=%u "
		"tickMaxUs=%u workUs=%u/%u loadUs=%u/%u blockUs=%u/%u slots",
		baked ? reverbOwner->zone : -1, baked ? reverbOwner->candidate : -1, roomCapacity, roomCount, usableSlots,
		roomBootstrap ? 1 : 0, roomPrepared ? 1 : 0, prevOwnZone, bytes, roomTakeUs, reverbMaxTickUs, workMedian, workMax,
		loadMedian, loadMax, blockMedian, blockMax );
	for( int i = 0; i < SND_MIX_MAX_ROOMS && used < size - 1; i++ )
	{
		used += idStr::snPrintf( line + used, size - used, " %d/%d/%d/%.3f/%d/%d", reverbMix.State( i ), reverbMix.Zone( i ),
			reverbMix.Capacity( i ), roomOut[i].inGain, lastStatus.rooms[i].tail, lastStatus.rooms[i].drained );
	}
	//puncho - R2c r4 (DR-526): after the slots, the last take's block and Attach apart, the last reserve's time, the bytes
	// it holds now, the largest attached and reserved since the begin hook, this map's takes with no reserve block; last,
	// where the platform has a thread clock, the last take on its thread's own clock
	if( used < size - 1 )
	{
		used += idStr::snPrintf( line + used, size - used, " allocUs=%u attachUs=%u reserveUs=%u reserveBytes=%llu peakBytes=%llu unreserved=%u",
			roomAllocUs, roomAttachUs, roomReserveUs, RoomBytes() - bytes, roomPeakBytes, roomUnreservedTakes );
	}
#if defined( MIXER_THREAD_CLOCK )
	//puncho - R2c r5 (DR-527): only for a last take whose queries succeeded and whose rate was validated
	if( used < size - 1 && roomTakeThreadValid )
	{
		used += idStr::snPrintf( line + used, size - used, " takeThreadUs=%u", roomTakeThreadUs );
	}
#endif
	//puncho - R2c r5 (DR-528): last, this map's failed locks of pool blocks
	if( used < size - 1 )
	{
		used += idStr::snPrintf( line + used, size - used, " lockFailed=%u", roomLockFailures );
	}
	//puncho - R3a3 (R-R3-88): after it, P / lastLiveP / OWN, then each slot's zone track: level dB / width deg / rho
	// ("-" for a zone with no track); the fields before are R2c's and R2d3's, unchanged
	if( used < size - 1 )
	{
		used += idStr::snPrintf( line + used, size - used, " P/lastLiveP/OWN=%d/%d/%d tracks", baked ? reverbOwner->PhysicalZone() : -1,
			prevOwnZone, baked ? reverbOwner->zone : -1 );
	}
	for( int i = 0; i < SND_MIX_MAX_ROOMS && used < size - 1; i++ )
	{
		float levelDb, alphaDeg, rho;
		if( baked && reverbOwner->GetRoomTrackView( reverbMix.Zone( i ), levelDb, alphaDeg, rho ) )
		{
			used += idStr::snPrintf( line + used, size - used, " %.1f/%.1f/%.3f", levelDb, alphaDeg, rho );
		}
		else
		{
			used += idStr::snPrintf( line + used, size - used, " -" );
		}
	}
	//puncho - R3b3 (R-R3-52): the room sends: reverb-only voices, P's fallback pending, P failed; each merged want as
	// zone kind (H F R P) score dB / candidates / source power dB / residual dB / source IR (a actual, e estimated, - none)
	const mixerRoomMerge_t& m = roomMerge;
	if( used < size - 1 )
	{
		// AXR3b2T2-2: the flood's edge inspections against 4E
		//puncho - R3b3 round 2 (AXR3b3S-8): reverbOnly the allocated wet-only voices before the slot patch, awaiting those
		// with no slot yet, heard those with one; P's outcome: f failed, s completed silent, p pending, - neither
		used += idStr::snPrintf( line + used, size - used,
			"\n rooms: reverbOnly=%d awaiting=%d heard=%d pending=%d failed=%d P=%c flood=%u/4x%d fed=%d wants", m.allocated, m.awaiting,
			m.reverbOnly, m.pending ? 1 : 0, m.pFailed ? 1 : 0, m.pFailed ? 'f' : ( m.pSilent ? 's' : ( m.pending ? 'p' : '-' ) ),
			SndOcc_FloodInspections(), baked ? reverbOwner->acoustics->NumEdges() : 0, m.numFed );
	}
	for( int k = 0; k < m.numWants && m.serial != 0 && used < size - 1; k++ )
	{
		const sndRoomWant_t& w = m.wants[k];
		bool earlyOffset = false, lateOffset = false, actual = false;
		const bool levels = baked && reverbOwner->RoomLevelFlags( w.zone, earlyOffset, lateOffset, actual );
		used += idStr::snPrintf( line + used, size - used, " %d%c%.1f/%d/%.1f/%.1f/%c", w.zone, "HFRP"[w.kind & 3], w.score, m.count[k],
			m.sumW2[k] > 0.0 ? 10.0 * log10( m.sumW2[k] ) : -999.0, m.residual[k] > 0.0 ? 10.0 * log10( m.residual[k] ) : -999.0,
			levels ? ( actual ? 'a' : 'e' ) : '-' );
	}
	//puncho - R3b3 round 2 (AXR3b3S-8): the candidate zones the wants left out, their count and the first 8 as
	// zone/candidates/score dB
	//puncho - R3b3 round 3 (AXR3b3S2-5): a page of them (page n of pages), each with a kept want's fields as zone B score
	// dB / candidates / source power dB / residual dB / source IR, the power and residual frozen by the merge
	if( m.serial != 0 && used < size - 1 )
	{
		used += idStr::snPrintf( line + used, size - used, " beyond=%d", m.numBeyond );
	}
	if( m.serial != 0 && m.numBeyond > 0 && used < size - 1 )
	{
		used += idStr::snPrintf( line + used, size - used, " page=%d/%d", m.beyondPage + 1, ( m.numBeyond + 7 ) / 8 );
	}
	for( int k = 0; k < m.numBeyondShown && m.serial != 0 && used < size - 1; k++ )
	{
		bool earlyOffset = false, lateOffset = false, actual = false;
		const bool levels = baked && reverbOwner->RoomLevelFlags( m.beyondZone[k], earlyOffset, lateOffset, actual );
		used += idStr::snPrintf( line + used, size - used, " %dB%.1f/%d/%.1f/%.1f/%c", m.beyondZone[k], m.beyondScore[k], m.beyondCount[k],
			m.beyondPower[k] > 0.0 ? 10.0 * log10( m.beyondPower[k] ) : -999.0,
			m.beyondResidual[k] > 0.0 ? 10.0 * log10( m.beyondResidual[k] ) : -999.0, levels ? ( actual ? 'a' : 'e' ) : '-' );
	}
}

void idSoundHardware_Mixer::PrintReverbVoices() const
{
	char line[2048];	//puncho - R3a3 (R-R3-88): the room line's tracks; R3b3 (R-R3-52): its wants; round 3: 2,048 B
	FormatRoomLine( line, sizeof( line ) );
	idLib::Printf( "%s\n", line );
}

bool idSoundHardware_Mixer::GetActiveVoiceCounts( uint32& sourceVoices, uint32& submixVoices ) const
{
	if( !sink.IsOpen() )
	{
		return false;
	}
	sourceVoices = lastStatus.voicesMixed;
	submixVoices = 0;
	return true;
}

static float MixerHud_LinToDb( float lin )
{
	return ( lin > 1e-6f ) ? Max( -60.0f, 20.0f * log10f( lin ) ) : -99.0f;
}

static float MixerHud_DbToFrac( float db )
{
	return idMath::ClampFloat( 0.0f, 1.0f, ( db + 60.0f ) / 60.0f );
}

void idSoundHardware_Mixer::DrawHudOverlay() const
{
	const int mode = s_showMixer.GetInteger();
	if( mode <= 0 || !sink.IsOpen() )
	{
		return;
	}

	static const ImVec4 colCyan( 0.30f, 0.85f, 0.94f, 1.00f );
	static const ImVec4 colGreen( 0.35f, 0.90f, 0.50f, 1.00f );
	static const ImVec4 colYellow( 0.96f, 0.82f, 0.28f, 1.00f );
	static const ImVec4 colOrange( 0.98f, 0.58f, 0.20f, 1.00f );
	static const ImVec4 colRed( 0.96f, 0.30f, 0.28f, 1.00f );
	static const ImVec4 colGold( 1.00f, 0.84f, 0.32f, 1.00f );
	static const ImVec4 colText( 0.90f, 0.93f, 0.96f, 1.00f );
	static const ImVec4 colDim( 0.56f, 0.62f, 0.68f, 1.00f );

	const float panelWidth = 372.0f;
	ImGui::SetNextWindowPos( ImVec2( 12.0f, 12.0f ), ImGuiCond_Always );
	ImGui::SetNextWindowSize( ImVec2( panelWidth, 0.0f ), ImGuiCond_Always );

	ImGui::PushStyleColor( ImGuiCol_WindowBg, ImVec4( 0.05f, 0.06f, 0.08f, 0.82f ) );
	ImGui::PushStyleColor( ImGuiCol_Border, ImVec4( 0.28f, 0.42f, 0.52f, 0.50f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 10.0f, 8.0f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing, ImVec2( 6.0f, 3.0f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 4.0f );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 1.0f );

	const ImGuiWindowFlags flags =
		ImGuiWindowFlags_NoDecoration |
		ImGuiWindowFlags_NoInputs |
		ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_AlwaysAutoResize;

	if( ImGui::Begin( "##AudioMixerHud", NULL, flags ) )
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const float innerWidth = panelWidth - 20.0f;
		const bool baked = ( reverbOwner != NULL && reverbOwner->acoustics != NULL );
		const bool hrtf = ( streamChannels == 2 && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() );

		// 1. Header: title + REC indicator + active audio pipeline badges
		ImGui::TextColored( colCyan, "AUDIO MIXER" );
		if( recordFile != NULL )
		{
			const float recSec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;
			const int mins = ( int )( recSec / 60.0f );
			const int secs = ( int )recSec % 60;
			ImGui::SameLine( 0.0f, 8.0f );
			ImGui::TextColored( colRed, "[REC %02d:%02d]", mins, secs );
		}
		char badge[64];
		const char* outLabel = hrtf ? "HRTF" : ( streamChannels == 2 ? "STEREO" : ( streamChannels == 6 ? "5.1" : ( streamChannels == 8 ? "7.1" : "MULTI" ) ) );
		const int edgeMode = s_occlusionEdge.GetInteger();
		const char* edgeLabel = ( edgeMode == 2 ) ? "D2" : ( ( edgeMode == 1 ) ? "D1" : "D0" );
		idStr::snPrintf( badge, sizeof( badge ), "%s%s | %s", outLabel, ( baked && roomHasZoneFoa ) ? "+FOA" : "", edgeLabel );
		const float badgeW = ImGui::CalcTextSize( badge ).x;
		ImGui::SameLine( Max( 110.0f, 10.0f + innerWidth - badgeW ) );
		ImGui::TextColored( hrtf ? colGreen : colGold, "%s", badge );

		ImGui::Separator();

		// 2. Integrated Output Level Meter (-60..0 dBFS, RMS + instant peak + peak hold)
		const float labelColW = 24.0f;
		const float dbColW = 60.0f;
		const float meterW = innerWidth - labelColW - dbColW - 12.0f;
		const float meterH = 11.0f;

		// Scale ticks header aligned to exact meter track X positions
		{
			const float scaleH = ImGui::GetTextLineHeight();
			const ImVec2 scaleStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, scaleH ) );
			const float barX0 = scaleStart.x + labelColW + 6.0f;
			const ImU32 tickTextCol = IM_COL32( 135, 150, 165, 210 );
			dl->AddText( ImVec2( scaleStart.x, scaleStart.y ), tickTextCol, "OUT" );
			static const float scaleDbs[] = { -48.0f, -24.0f, -12.0f, -6.0f, 0.0f };
			static const char* scaleLbls[] = { "-48", "-24", "-12", "-6", "0" };
			for( int t = 0; t < 5; t++ )
			{
				const float tx = barX0 + meterW * MixerHud_DbToFrac( scaleDbs[t] );
				const float tw = ImGui::CalcTextSize( scaleLbls[t] ).x;
				const float drawX = ( t == 4 ) ? ( tx - tw ) : ( tx - tw * 0.5f );
				dl->AddText( ImVec2( drawX, scaleStart.y ), tickTextCol, scaleLbls[t] );
			}
		}

		const int chCount = Min( streamChannels, SND_MIX_MAX_OUT );
		const float threshYellow = MixerHud_DbToFrac( -12.0f );	// 0.80
		const float threshRed = MixerHud_DbToFrac( -3.0f );		// 0.95
		static const float gridFracs[] = { 0.20f, 0.60f, 0.80f, 0.90f, 0.95f };	// -48, -24, -12, -6, -3 dB

		for( int ch = 0; ch < chCount; ch++ )
		{
			const float rmsVal = hudMetersValid ? hudRms[ch] : 0.0f;
			const float peakVal = hudMetersValid ? hudPeak[ch] : 0.0f;
			const float holdVal = hudMetersValid ? hudPeakHold[ch] : 0.0f;

			const float rmsDb = MixerHud_LinToDb( rmsVal );
			const float peakDb = MixerHud_LinToDb( peakVal );
			const float holdDb = MixerHud_LinToDb( holdVal );

			const float rmsFrac = MixerHud_DbToFrac( rmsDb );
			const float peakFrac = MixerHud_DbToFrac( peakDb );
			const float holdFrac = MixerHud_DbToFrac( holdDb );

			const float rowH = Max( meterH, ImGui::GetTextLineHeight() );
			const ImVec2 rowStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, rowH ) );

			const char* chName = ( hudChannelNames[ch][0] != '\0' ) ? hudChannelNames[ch] : "CH";
			dl->AddText( ImVec2( rowStart.x, rowStart.y ), IM_COL32( 185, 200, 215, 240 ), chName );

			const float bx0 = rowStart.x + labelColW + 6.0f;
			const float by0 = rowStart.y + ( rowH - meterH ) * 0.5f;
			const float bx1 = bx0 + meterW;
			const float by1 = by0 + meterH;

			// Track background
			dl->AddRectFilled( ImVec2( bx0, by0 ), ImVec2( bx1, by1 ), IM_COL32( 22, 26, 34, 240 ), 2.0f );

			// Instant transient peak backdrop (soft glow between RMS and peak)
			if( peakFrac > rmsFrac )
			{
				const float px0 = bx0 + meterW * rmsFrac;
				const float px1 = bx0 + meterW * peakFrac;
				const ImU32 peakBg = ( peakFrac >= threshRed )
					? IM_COL32( 235, 75, 65, 115 )
					: ( ( peakFrac >= threshYellow ) ? IM_COL32( 245, 200, 35, 105 ) : IM_COL32( 80, 220, 140, 95 ) );
				dl->AddRectFilled( ImVec2( px0, by0 + 1.0f ), ImVec2( px1, by1 - 1.0f ), peakBg );
			}

			// Segmented green / yellow / red RMS bar
			if( rmsFrac > 0.001f )
			{
				const float gEnd = Min( rmsFrac, threshYellow );
				dl->AddRectFilled( ImVec2( bx0, by0 + 1.0f ), ImVec2( bx0 + meterW * gEnd, by1 - 1.0f ), IM_COL32( 46, 204, 113, 235 ) );
				if( rmsFrac > threshYellow )
				{
					const float yEnd = Min( rmsFrac, threshRed );
					dl->AddRectFilled( ImVec2( bx0 + meterW * threshYellow, by0 + 1.0f ), ImVec2( bx0 + meterW * yEnd, by1 - 1.0f ), IM_COL32( 241, 196, 15, 240 ) );
				}
				if( rmsFrac > threshRed )
				{
					dl->AddRectFilled( ImVec2( bx0 + meterW * threshRed, by0 + 1.0f ), ImVec2( bx0 + meterW * rmsFrac, by1 - 1.0f ), IM_COL32( 231, 76, 60, 250 ) );
				}
			}

			// Grid hairlines
			for( int g = 0; g < 5; g++ )
			{
				const float gx = floorf( bx0 + meterW * gridFracs[g] ) + 0.5f;
				dl->AddLine( ImVec2( gx, by0 ), ImVec2( gx, by1 ), IM_COL32( 10, 12, 16, 175 ), 1.0f );
			}

			// Peak-hold marker tick
			if( holdFrac > 0.005f )
			{
				const float hx = bx0 + meterW * holdFrac;
				const ImU32 holdCol = ( holdFrac >= threshRed )
					? IM_COL32( 255, 72, 72, 255 )
					: ( ( holdFrac >= threshYellow ) ? IM_COL32( 255, 235, 90, 255 ) : IM_COL32( 235, 248, 255, 245 ) );
				dl->AddRectFilled( ImVec2( Max( bx0, hx - 1.5f ), by0 ), ImVec2( Min( bx1, hx + 1.0f ), by1 ), holdCol );
			}

			// Subtle frame outline
			dl->AddRect( ImVec2( bx0, by0 ), ImVec2( bx1, by1 ), IM_COL32( 70, 88, 104, 140 ), 2.0f );

			// Numeric peak-hold dBFS readout right-aligned
			char dbBuf[24];
			if( holdDb <= -59.9f )
			{
				idStr::snPrintf( dbBuf, sizeof( dbBuf ), " -inf dB" );
			}
			else
			{
				idStr::snPrintf( dbBuf, sizeof( dbBuf ), "%5.1f dB", holdDb );
			}
			const ImU32 dbCol = ( holdDb >= -0.5f )
				? IM_COL32( 255, 80, 75, 255 )
				: ( ( holdDb >= -6.0f ) ? IM_COL32( 250, 215, 85, 255 ) : IM_COL32( 195, 208, 220, 230 ) );
			const float dbTw = ImGui::CalcTextSize( dbBuf ).x;
			dl->AddText( ImVec2( rowStart.x + innerWidth - dbTw, rowStart.y ), dbCol, dbBuf );
		}

		// Master volume / HDR / compressor / limiter line
		const float compDb = Max( 0.0f, lastStatus.master.compSumReductionDb / SND_MASTER_PIECE );
		const float limitDb = Max( 0.0f, -LinearToDB( Max( 1e-20f, lastStatus.master.limitMinGain ) ) );
		const bool muted = soundSystem->IsMuted();
		if( muted )
		{
			ImGui::TextColored( colRed, "Vol MUTE" );
		}
		else
		{
			ImGui::TextColored( colDim, "Vol %.1fdB", s_volume_dB.GetFloat() );
		}
		ImGui::SameLine();
		if( lastStatus.sceneDb == SND_HDR_SILENT )
		{
			ImGui::TextColored( colDim, "| HDR silent" );
		}
		else
		{
			ImGui::TextColored( colText, "| HDR %.1f", lastStatus.sceneDb );
		}
		ImGui::SameLine();
		if( compDb > 0.05f )
		{
			ImGui::TextColored( colOrange, "| C -%.1f", compDb );
		}
		else
		{
			ImGui::TextColored( colDim, "| C 0.0" );
		}
		ImGui::SameLine();
		if( limitDb > 0.05f )
		{
			ImGui::TextColored( colRed, "| L -%.1f", limitDb );
		}
		else
		{
			ImGui::TextColored( colDim, "| L 0.0" );
		}

		// 2b. 32-band Log RTA Frequency Histogram (35 Hz .. 16 kHz, -60..0 dBFS)
		{
			const float specH = 54.0f;
			const float axisH = ImGui::GetTextLineHeight();
			const ImVec2 specStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, specH + axisH + 2.0f ) );

			const float sx0 = specStart.x;
			const float sy0 = specStart.y + 1.0f;
			const float sx1 = sx0 + innerWidth;
			const float sy1 = sy0 + specH;

			// Plot background & frame
			dl->AddRectFilled( ImVec2( sx0, sy0 ), ImVec2( sx1, sy1 ), IM_COL32( 16, 20, 27, 235 ), 2.0f );

			// Horizontal dB gridlines (-48, -24, -12 dB)
			static const float hGridDbs[] = { -48.0f, -24.0f, -12.0f };
			for( int g = 0; g < 3; g++ )
			{
				const float gy = floorf( sy1 - specH * MixerHud_DbToFrac( hGridDbs[g] ) ) + 0.5f;
				dl->AddLine( ImVec2( sx0 + 1.0f, gy ), ImVec2( sx1 - 1.0f, gy ), IM_COL32( 46, 58, 72, 130 ), 1.0f );
			}

			// 32 vertical bars (9 px bar + 2 px gap = 350 px centered in 352 px)
			const float gap = 2.0f;
			const float barW = floorf( ( innerWidth - 2.0f - ( SPEC_NUM_BANDS - 1 ) * gap ) / ( float )SPEC_NUM_BANDS );
			const float totalBarsW = SPEC_NUM_BANDS * barW + ( SPEC_NUM_BANDS - 1 ) * gap;
			const float bxStart = sx0 + floorf( ( innerWidth - totalBarsW ) * 0.5f );

			for( int b = 0; b < SPEC_NUM_BANDS; b++ )
			{
				const float db = specValid ? specBandDb[b] : -99.0f;
				const float pkDb = specValid ? specBandPeakDb[b] : -99.0f;
				const float frac = MixerHud_DbToFrac( db );
				const float pkFrac = MixerHud_DbToFrac( pkDb );

				const float x0 = bxStart + b * ( barW + gap );
				const float x1 = x0 + barW;

				if( frac > 0.005f )
				{
					const float gEnd = Min( frac, threshYellow );
					dl->AddRectFilled( ImVec2( x0, sy1 - specH * gEnd ), ImVec2( x1, sy1 - 1.0f ), IM_COL32( 42, 196, 118, 220 ) );
					if( frac > threshYellow )
					{
						const float yEnd = Min( frac, threshRed );
						dl->AddRectFilled( ImVec2( x0, sy1 - specH * yEnd ), ImVec2( x1, sy1 - specH * threshYellow ), IM_COL32( 241, 196, 15, 235 ) );
					}
					if( frac > threshRed )
					{
						dl->AddRectFilled( ImVec2( x0, sy1 - specH * frac ), ImVec2( x1, sy1 - specH * threshRed ), IM_COL32( 235, 76, 60, 245 ) );
					}
				}
				if( pkFrac > 0.01f )
				{
					const float py = sy1 - specH * pkFrac;
					const ImU32 pkCol = ( pkFrac >= threshRed )
						? IM_COL32( 255, 80, 75, 255 )
						: ( ( pkFrac >= threshYellow ) ? IM_COL32( 255, 235, 95, 255 ) : IM_COL32( 205, 240, 255, 225 ) );
					dl->AddRectFilled( ImVec2( x0, Max( sy0 + 1.0f, py - 1.5f ) ), ImVec2( x1, Min( sy1 - 1.0f, py + 0.5f ) ), pkCol );
				}
			}

			dl->AddRect( ImVec2( sx0, sy0 ), ImVec2( sx1, sy1 ), IM_COL32( 65, 82, 98, 145 ), 2.0f );

			// Log-frequency axis ticks (35 Hz .. 16 kHz)
			const float logMin = logf( 35.0f );
			const float logSpan = logf( 16000.0f ) - logMin;
			static const float freqTicks[] = { 63.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f };
			static const char* freqLbls[] = { "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
			const ImU32 axisCol = IM_COL32( 132, 148, 162, 215 );
			const float axisY = sy1 + 1.0f;
			for( int t = 0; t < 9; t++ )
			{
				const float u = ( logf( freqTicks[t] ) - logMin ) / logSpan;
				const float tx = bxStart + totalBarsW * u;
				const float tw = ImGui::CalcTextSize( freqLbls[t] ).x;
				const float drawX = ( t == 8 ) ? Min( sx1 - tw, tx - tw * 0.5f ) : Max( sx0, tx - tw * 0.5f );
				dl->AddText( ImVec2( drawX, axisY ), axisCol, freqLbls[t] );
			}
		}

		ImGui::Separator();

		// 3. Engine voices & audio thread timing (throttle COM GetPerformanceData query to 4 Hz)
		const int hudNowMs = Sys_Milliseconds();
		if( hudLatencyMs < 0 || ( hudNowMs - hudLatencyMs ) >= 250 )
		{
			hudLatencyFrames = sink.LatencyFrames();
			hudLatencyMs = hudNowMs;
		}
		const float blockMs = lastStatus.blockUs * 0.001f;
		const float maxMs = lastStatus.maxBlockUs * 0.001f;
		const float latMs = ( float )hudLatencyFrames * ( 1000.0f / ( float )SND_MIX_SAMPLE_RATE );

		ImGui::TextColored( colText, "Voices %3d/%d", lastStatus.voicesMixed, SND_MIX_MAX_VOICES );
		if( lastStatus.voicesSkipped > 0 )
		{
			ImGui::SameLine();
			ImGui::TextColored( colYellow, "(skip %d)", lastStatus.voicesSkipped );
		}
		ImGui::SameLine();
		ImGui::TextColored( colDim, "| Lat %.0fms | Pub %uus", latMs, publishUs );

		const ImVec4 blockCol = ( blockMs < 5.0f ) ? colGreen : ( ( blockMs < 8.0f ) ? colYellow : colRed );
		ImGui::TextColored( blockCol, "Block  %.2fms", blockMs );
		ImGui::SameLine();
		ImGui::TextColored( ( maxMs >= 8.0f ) ? colYellow : colDim, "(max %.2f)", maxMs );
		ImGui::SameLine();
		ImGui::TextColored( ( lastStatus.lateBlocks > 0 ) ? colRed : colGreen, "| Late %u", lastStatus.lateBlocks );

		ImGui::Separator();

		// 4. Baked Acoustics & Active Reverb Slots
		if( baked )
		{
			unsigned int blockMax = 0;
			const unsigned int blockCount = roomBlockCount.load( std::memory_order_acquire );
			unsigned int blocks[64];
			for( int i = 0; i < 64; i++ )
			{
				blocks[i] = roomBlockUs[i].load( std::memory_order_relaxed );
			}
			const unsigned int blockMedian = Mixer_RingMedian( blocks, blockCount, blockMax );
			const int ownZone = reverbOwner->zone;
			const int numZones = reverbOwner->acoustics->NumZones();
			const float ramMB = ( float )RoomBytes() / ( 1024.0f * 1024.0f );

			ImGui::TextColored( colCyan, "Zone   %d/%d", ownZone, numZones );
			ImGui::SameLine();
			ImGui::TextColored( colDim, "| Rev %.2f/%.2fms | %.1fMB", blockMedian * 0.001f, blockMax * 0.001f, ramMB );
			if( roomLockFailures > 0 )
			{
				ImGui::SameLine();
				ImGui::TextColored( colRed, "LOCK!" );
			}

			int shownSlots = 0;
			for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
			{
				if( reverbMix.State( i ) == 0 )
				{
					continue;
				}
				shownSlots++;
				const int st = reverbMix.State( i );
				const int z = reverbMix.Zone( i );
				const bool isLive = ( st == 3 );
				const bool isHold = ( isLive && z == ownZone && z >= 0 );
				const bool isFeed = ( isLive && roomOut[i].inGain > 0.001f );
				const bool isFoa3D = ( isLive && roomConvolverZX[i] != NULL && roomFoaWeight[i] > 0.01f );
				float levelDb = -60.0f, alphaDeg = 0.0f, rho = 0.0f;
				const bool hasTrack = isLive && reverbOwner->GetRoomTrackView( z, levelDb, alphaDeg, rho );
				const float barFrac = hasTrack
					? MixerHud_DbToFrac( levelDb )
					: ( isLive ? idMath::ClampFloat( 0.0f, 1.0f, roomOut[i].inGain * 2.0f ) : 0.0f );
				const int rawTail = lastStatus.rooms[i].tail;
				const float tailSec = ( rawTail > 0 ) ? ( rawTail * 0.01f ) : 0.0f;

				const float rowH = ImGui::GetTextLineHeight();
				const ImVec2 rowStart = ImGui::GetCursorScreenPos();
				ImGui::Dummy( ImVec2( innerWidth, rowH ) );

				char leftBuf[32];
				idStr::snPrintf( leftBuf, sizeof( leftBuf ), " #%d Z%-2d", i, z );
				dl->AddText( ImVec2( rowStart.x, rowStart.y ), IM_COL32( 210, 222, 232, 240 ), leftBuf );

				const char* roleStr = !isLive ? "STBY" : ( isHold ? "HOLD" : ( isFeed ? "FEED" : "TAIL" ) );
				const ImU32 roleCol = !isLive
					? IM_COL32( 115, 128, 142, 200 )
					: ( isHold ? IM_COL32( 76, 217, 240, 255 ) : ( isFeed ? IM_COL32( 90, 230, 128, 255 ) : IM_COL32( 140, 152, 165, 220 ) ) );
				dl->AddText( ImVec2( rowStart.x + 62.0f, rowStart.y ), roleCol, roleStr );

				// Activity bar
				const float sbx0 = rowStart.x + 104.0f;
				const float sby0 = rowStart.y + ( rowH - 8.0f ) * 0.5f;
				const float sbW = 104.0f;
				const float sbH = 8.0f;
				dl->AddRectFilled( ImVec2( sbx0, sby0 ), ImVec2( sbx0 + sbW, sby0 + sbH ), IM_COL32( 22, 26, 34, 240 ), 2.0f );
				if( barFrac > 0.01f )
				{
					const ImU32 barCol = isHold
						? IM_COL32( 64, 196, 225, 225 )
						: ( isFeed ? IM_COL32( 72, 204, 120, 220 ) : IM_COL32( 130, 145, 160, 190 ) );
					dl->AddRectFilled( ImVec2( sbx0, sby0 + 1.0f ), ImVec2( sbx0 + sbW * barFrac, sby0 + sbH - 1.0f ), barCol );
				}
				dl->AddRect( ImVec2( sbx0, sby0 ), ImVec2( sbx0 + sbW, sby0 + sbH ), IM_COL32( 65, 82, 98, 130 ), 2.0f );

				// 3D/2D FOA badge + decay tail + spread width
				dl->AddText( ImVec2( sbx0 + sbW + 8.0f, rowStart.y ),
					isFoa3D ? IM_COL32( 255, 214, 82, 255 ) : IM_COL32( 125, 136, 148, 210 ),
					isLive ? ( isFoa3D ? "3D" : "2D" ) : "--" );

				char rightBuf[40];
				if( !isLive || rawTail < 0 )
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "  --" );
				}
				else if( hasTrack && alphaDeg > 0.5f )
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "%4.1fs %2.0fdeg", tailSec, alphaDeg );
				}
				else
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "%4.1fs", tailSec );
				}
				const float rtw = ImGui::CalcTextSize( rightBuf ).x;
				dl->AddText( ImVec2( rowStart.x + innerWidth - rtw, rowStart.y ), IM_COL32( 180, 194, 208, 230 ), rightBuf );
			}
			if( shownSlots == 0 )
			{
				ImGui::TextColored( colDim, " (no active reverb slots)" );
			}
		}
		else
		{
			ImGui::TextColored( colDim, "Acoustics: unbaked / off" );
		}

		// 5. Sync / Glitch row on s_showMixer 2 (throttle COM GetPerformanceData query to 4 Hz)
		if( mode >= 2 )
		{
			ImGui::Separator();
			if( hudGlitchMs < 0 || ( hudNowMs - hudGlitchMs ) >= 250 )
			{
				idSoundSink_XAudio2::glitches_t glitches;
				sink.Glitches( glitches );
				hudGlitchTotal = glitches.Total();
				hudGlitchMs = hudNowMs;
			}
			const unsigned int gTot = hudGlitchTotal;
			ImGui::TextColored( ( stalls > 0 || gTot > 0 ) ? colRed : colDim,
				"Sync  f:%u w:%u (%lluus) | stall:%u glitch:%u",
				fences, fenceWaits, ( unsigned long long )maxFenceWaitUs, stalls, gTot );
		}
	}
	ImGui::End();

	ImGui::PopStyleVar( 4 );
	ImGui::PopStyleColor( 2 );
}

void SndMixer_DrawHudOverlay()
{
	soundSystemLocal.hardware.DrawHudOverlay();
}

/*
========================
Spectrum Analyzer (pffft 2048-point real FFT -> 32 log RTA bands)
========================
*/
void idSoundHardware_Mixer::EnsureSpectrumInit()
{
	if( specSetup != NULL && specArena != NULL )
	{
		return;
	}
	specSetup = pffft_new_setup( SPEC_FFT_SIZE, PFFFT_REAL );
	if( specSetup == NULL )
	{
		return;
	}
	specArena = ( float* )pffft_aligned_malloc( 5 * SPEC_FFT_SIZE * sizeof( float ) );
	if( specArena == NULL )
	{
		pffft_destroy_setup( specSetup );
		specSetup = NULL;
		return;
	}
	const float invNm1 = 1.0f / ( float )( SPEC_FFT_SIZE - 1 );
	for( int n = 0; n < SPEC_FFT_SIZE; n++ )
	{
		specHann[n] = 0.5f * ( 1.0f - cosf( 2.0f * idMath::PI * ( float )n * invNm1 ) );
	}
	const float fMin = 35.0f;
	const float fMax = 16000.0f;
	const float ratio = fMax / fMin;
	const float df = ( float )SND_MIX_SAMPLE_RATE / ( float )SPEC_FFT_SIZE;
	for( int b = 0; b <= SPEC_NUM_BANDS; b++ )
	{
		const float freq = fMin * powf( ratio, ( float )b / ( float )SPEC_NUM_BANDS );
		specBandEdges[b] = freq / df;
	}
}

void idSoundHardware_Mixer::FreeSpectrum()
{
	specTapEnabled.store( 0, std::memory_order_relaxed );
	if( specArena != NULL )
	{
		pffft_aligned_free( specArena );
		specArena = NULL;
	}
	if( specSetup != NULL )
	{
		pffft_destroy_setup( specSetup );
		specSetup = NULL;
	}
	specValid = false;
}

void idSoundHardware_Mixer::UpdateSpectrum( int nowMs, float dtSec, float masterGain )
{
	EnsureSpectrumInit();
	if( specSetup == NULL || specArena == NULL )
	{
		return;
	}

	const float releaseDecay = expf( -dtSec / 0.12f );
	const float attackAlpha = 1.0f - expf( -dtSec / 0.015f );
	const float peakFallDb = 24.0f * dtSec;
	const int holdMs = Max( 0, s_meterTopTime.GetInteger() );

	const unsigned int w = specWritePos.load( std::memory_order_acquire );
	if( w == specLastReadPos )
	{
		// No new audio block since last frame; decay smoothly
		for( int b = 0; b < SPEC_NUM_BANDS; b++ )
		{
			specBandDb[b] = Max( -99.0f, specBandDb[b] - 48.0f * dtSec );
			if( nowMs >= specBandPeakTimes[b] )
			{
				specBandPeakDb[b] = Max( specBandDb[b], specBandPeakDb[b] - peakFallDb );
			}
		}
		return;
	}

	float* timeInL  = specArena;
	float* timeInR  = specArena + SPEC_FFT_SIZE;
	float* freqOutL = specArena + 2 * SPEC_FFT_SIZE;
	float* freqOutR = specArena + 3 * SPEC_FFT_SIZE;
	float* work     = specArena + 4 * SPEC_FFT_SIZE;

	const unsigned int sinceEnable = w - specEnablePos;
	const unsigned int avail = Min( sinceEnable, ( unsigned int )SPEC_FFT_SIZE );
	const unsigned int pad = ( unsigned int )SPEC_FFT_SIZE - avail;
	for( unsigned int n = 0; n < pad; n++ )
	{
		timeInL[n] = 0.0f;
		timeInR[n] = 0.0f;
	}
	const unsigned int startIdx = w - avail;
	for( unsigned int n = 0; n < avail; n++ )
	{
		const unsigned int slot = ( startIdx + n ) & SPEC_RING_MASK;
		const float wGain = masterGain * specHann[pad + n];
		timeInL[pad + n] = specRingL[slot].load( std::memory_order_relaxed ) * wGain;
		timeInR[pad + n] = specRingR[slot].load( std::memory_order_relaxed ) * wGain;
	}

	// Seqlock verification: acquire fence prevents preceding ring loads from reordering past wAfter;
	// reserve one full in-flight SND_MIX_BLOCK margin so the writer cannot overwrite our oldest samples
	std::atomic_thread_fence( std::memory_order_acquire );
	const unsigned int wAfter = specWritePos.load( std::memory_order_relaxed );
	if( ( wAfter - w ) > ( unsigned int )( SPEC_RING_SIZE - SPEC_FFT_SIZE - SND_MIX_BLOCK ) )
	{
		return;
	}
	specLastReadPos = w;

	pffft_transform_ordered( specSetup, timeInL, freqOutL, work, PFFFT_FORWARD );
	pffft_transform_ordered( specSetup, timeInR, freqOutR, work, PFFFT_FORWARD );

	// Parseval-exact stereo power-averaged one-sided Hann normalization:
	// P[k] = 0.5 * (|X_L[k]|^2 + |X_R[k]|^2) * 16 / (3 * N^2).
	// Preserves anti-phase binaural/reverb energy without mono-sum comb cancellation.
	const float normScale = 8.0f / ( 3.0f * ( float )SPEC_FFT_SIZE * ( float )SPEC_FFT_SIZE );
	const int maxBin = SPEC_FFT_SIZE / 2 - 1;

	for( int b = 0; b < SPEC_NUM_BANDS; b++ )
	{
		const float lo = specBandEdges[b];
		const float hi = specBandEdges[b + 1];
		const int kLo = Max( 1, ( int )floorf( lo + 0.5f ) );
		const int kHi = Min( maxBin, ( int )ceilf( hi - 0.5f ) );
		float bandPow = 0.0f;
		for( int k = kLo; k <= kHi; k++ )
		{
			const float binLo = ( float )k - 0.5f;
			const float binHi = ( float )k + 0.5f;
			const float ovLo = Max( lo, binLo );
			const float ovHi = Min( hi, binHi );
			const float overlap = ovHi - ovLo;
			if( overlap > 0.0f )
			{
				const float reL = freqOutL[2 * k];
				const float imL = freqOutL[2 * k + 1];
				const float reR = freqOutR[2 * k];
				const float imR = freqOutR[2 * k + 1];
				bandPow += overlap * ( reL * reL + imL * imL + reR * reR + imR * imR ) * normScale;
			}
		}
		const float targetDb = ( bandPow > 1e-12f ) ? Max( -60.0f, 10.0f * log10f( bandPow ) ) : -99.0f;
		if( !specValid )
		{
			specBandDb[b] = targetDb;
			specBandPeakDb[b] = targetDb;
			specBandPeakTimes[b] = nowMs + holdMs;
		}
		else
		{
			const float cur = Max( -60.0f, specBandDb[b] );
			const float tgt = Max( -60.0f, targetDb );
			if( tgt >= cur )
			{
				specBandDb[b] = ( targetDb <= -60.0f ) ? -99.0f : ( cur + ( tgt - cur ) * attackAlpha );
			}
			else
			{
				const float next = tgt + ( cur - tgt ) * releaseDecay;
				specBandDb[b] = ( next <= -59.8f && targetDb <= -60.0f ) ? -99.0f : next;
			}
			if( specBandDb[b] >= specBandPeakDb[b] )
			{
				specBandPeakDb[b] = specBandDb[b];
				specBandPeakTimes[b] = nowMs + holdMs;
			}
			else if( nowMs >= specBandPeakTimes[b] )
			{
				specBandPeakDb[b] = Max( specBandDb[b], specBandPeakDb[b] - peakFallDb );
			}
		}
	}
	specValid = true;
}

/*
========================
Stereo 16-bit PCM WAV Audio Recorder (saves to debug/audio/)
========================
*/
static void MixerWav_PutU16LE( unsigned char* dst, unsigned short v )
{
	dst[0] = ( unsigned char )( v & 0xFFu );
	dst[1] = ( unsigned char )( ( v >> 8 ) & 0xFFu );
}

static void MixerWav_PutU32LE( unsigned char* dst, unsigned int v )
{
	dst[0] = ( unsigned char )( v & 0xFFu );
	dst[1] = ( unsigned char )( ( v >> 8 ) & 0xFFu );
	dst[2] = ( unsigned char )( ( v >> 16 ) & 0xFFu );
	dst[3] = ( unsigned char )( ( v >> 24 ) & 0xFFu );
}

static bool MixerWav_WriteHeader( idFile* file, unsigned int dataBytes )
{
	unsigned char hdr[44];
	memcpy( hdr + 0, "RIFF", 4 );
	MixerWav_PutU32LE( hdr + 4, 36u + dataBytes );
	memcpy( hdr + 8, "WAVE", 4 );
	memcpy( hdr + 12, "fmt ", 4 );
	MixerWav_PutU32LE( hdr + 16, 16u );
	MixerWav_PutU16LE( hdr + 20, 1u );								// WAVE_FORMAT_PCM
	MixerWav_PutU16LE( hdr + 22, 2u );								// Stereo
	MixerWav_PutU32LE( hdr + 24, ( unsigned int )SND_MIX_SAMPLE_RATE );
	MixerWav_PutU32LE( hdr + 28, ( unsigned int )SND_MIX_SAMPLE_RATE * 4u );
	MixerWav_PutU16LE( hdr + 32, 4u );								// Block align (2 ch * 2 bytes)
	MixerWav_PutU16LE( hdr + 34, 16u );								// Bits per sample
	memcpy( hdr + 36, "data", 4 );
	MixerWav_PutU32LE( hdr + 40, dataBytes );
	return file->Write( hdr, sizeof( hdr ) ) == ( int )sizeof( hdr );
}

bool idSoundHardware_Mixer::StartAudioRecord( const char* tag, bool applyMasterGain )
{
	assert( idLib::IsMainThread() );
	if( !sink.IsOpen() )
	{
		idLib::Warning( "s_recordAudio: sound output is not open" );
		return false;
	}
	if( recordFile != NULL )
	{
		idLib::Printf( "s_recordAudio: already recording to %s\n", recordRelPath );
		return false;
	}
	if( fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return false;
	}

	// Build prefix from current map name (when acoustics loaded) + optional user tag
	idStr mapStem = "audio";
	const char* mapName = ( reverbOwner != NULL && reverbOwner->acoustics != NULL ) ? reverbOwner->acoustics->GetMapName() : NULL;
	if( mapName != NULL && mapName[0] != '\0' )
	{
		idStr base = mapName;
		base.StripPath();
		base.StripFileExtension();
		if( base.Length() > 0 )
		{
			mapStem = va_str( "audio_%s", base.c_str() );
		}
	}
	if( tag != NULL && tag[0] != '\0' )
	{
		const idStr cleanTag = FS_SanitizeFilenameComponent( tag, "", 24 );
		if( cleanTag.Length() > 0 )
		{
			mapStem.Append( "_" );
			mapStem.Append( cleanTag );
		}
	}

	const idStr relPath = FS_BuildDebugFilePath( "audio", mapStem.c_str(), "wav", true, "fs_savepath" );
	idFile* f = fileSystem->OpenFileWrite( relPath.c_str(), "fs_savepath" );
	if( f == NULL )
	{
		idLib::Warning( "s_recordAudio: could not open '%s' for writing", relPath.c_str() );
		return false;
	}

	float* ring = ( float* )Mem_Alloc( RECORD_RING_FRAMES * 2u * sizeof( float ), TAG_AUDIO );
	if( ring == NULL )
	{
		fileSystem->CloseFile( f );
		idLib::Warning( "s_recordAudio: failed to allocate capture buffer" );
		return false;
	}

	if( !MixerWav_WriteHeader( f, 0u ) )
	{
		Mem_Free( ring );
		fileSystem->CloseFile( f );
		idLib::Warning( "s_recordAudio: failed to write WAV header to '%s'", relPath.c_str() );
		return false;
	}
	recordRing = ring;
	recordFile = f;
	recordApplyMasterGain = applyMasterGain;
	recordWriteFailed = false;
	recordFramesWritten = 0;
	recordRecentPeak = 0.0f;
	recordWritePos.store( 0, std::memory_order_relaxed );
	recordReadPos.store( 0, std::memory_order_relaxed );
	recordDroppedBlocks.store( 0, std::memory_order_relaxed );
	idStr::Copynz( recordRelPath, relPath.c_str(), sizeof( recordRelPath ) );

	// Publish last so PullBlock sees initialized ring and indices
	recordActive.store( 1, std::memory_order_seq_cst );
	idLib::Printf( "s_recordAudio: recording 44.1kHz 16-bit stereo WAV to %s\n", recordRelPath );
	return true;
}

void idSoundHardware_Mixer::DrainAudioRecord( float masterGain, bool allowAutoStop )
{
	if( recordFile == NULL || recordRing == NULL )
	{
		return;
	}
	static constexpr unsigned int CHUNK_FRAMES = 2048;
	static constexpr unsigned int MAX_RIFF_FRAMES = 0x3FFFFFF0u;	// < 4 GiB RIFF payload limit
	short pcm[CHUNK_FRAMES * 2];

	const float gain = recordApplyMasterGain ? masterGain : 1.0f;
	float peak = 0.0f;

	for( ;; )
	{
		const unsigned int w = recordWritePos.load( std::memory_order_acquire );
		const unsigned int r = recordReadPos.load( std::memory_order_relaxed );
		unsigned int avail = w - r;
		if( avail == 0 )
		{
			break;
		}
		if( avail > CHUNK_FRAMES )
		{
			avail = CHUNK_FRAMES;
		}
		if( recordFramesWritten >= MAX_RIFF_FRAMES )
		{
			if( allowAutoStop )
			{
				idLib::Warning( "s_recordAudio: reached 4 GiB WAV size limit; stopping recording" );
				StopAudioRecord();
			}
			return;
		}
		if( avail > MAX_RIFF_FRAMES - recordFramesWritten )
		{
			avail = MAX_RIFF_FRAMES - recordFramesWritten;
		}
		for( unsigned int n = 0; n < avail; n++ )
		{
			const unsigned int idx = ( ( r + n ) & RECORD_RING_MASK ) * 2u;
			float sL = recordRing[idx] * gain;
			float sR = recordRing[idx + 1] * gain;
			const float aL = fabsf( sL );
			const float aR = fabsf( sR );
			if( aL > peak ) { peak = aL; }
			if( aR > peak ) { peak = aR; }
			sL = idMath::ClampFloat( -1.0f, 1.0f, sL );
			sR = idMath::ClampFloat( -1.0f, 1.0f, sR );
			const int iL = idMath::Ftoi( sL >= 0.0f ? ( sL * 32767.0f + 0.5f ) : ( sL * 32768.0f - 0.5f ) );
			const int iR = idMath::Ftoi( sR >= 0.0f ? ( sR * 32767.0f + 0.5f ) : ( sR * 32768.0f - 0.5f ) );
			pcm[n * 2]     = ( short )idMath::ClampInt( -32768, 32767, iL );
			pcm[n * 2 + 1] = ( short )idMath::ClampInt( -32768, 32767, iR );
		}
		const int expectBytes = ( int )( avail * 4u );
		const int wroteBytes = recordFile->Write( pcm, expectBytes );
		if( wroteBytes != expectBytes )
		{
			if( wroteBytes > 0 )
			{
				recordFramesWritten += ( unsigned int )( wroteBytes / 4 );
			}
			recordReadPos.store( r + avail, std::memory_order_release );
			recordWriteFailed = true;
			if( allowAutoStop )
			{
				idLib::Warning( "s_recordAudio: disk write failed (%d/%d bytes); stopping recording", wroteBytes, expectBytes );
				StopAudioRecord();
			}
			return;
		}
		recordFramesWritten += avail;
		recordReadPos.store( r + avail, std::memory_order_release );
	}
	recordRecentPeak = ( peak >= recordRecentPeak ) ? peak : ( recordRecentPeak * 0.88f );
}

bool idSoundHardware_Mixer::StopAudioRecord()
{
	if( recordFile == NULL && recordRing == NULL )
	{
		return false;
	}
	// Dekker fence with PullBlock's inBlock so the audio thread cannot touch recordRing after we proceed
	recordActive.store( 0, std::memory_order_seq_cst );
	while( inBlock.load( std::memory_order_seq_cst ) != 0 )
	{
		Sys_Sleep( 1 );
	}

	const float masterGain = ( soundSystem != NULL && soundSystem->IsMuted() ) ? 0.0f : DBtoLinear( s_volume_dB.GetFloat() );
	if( recordFile != NULL && recordRing != NULL && !recordWriteFailed )
	{
		DrainAudioRecord( masterGain, false );
	}

	const unsigned int dataBytes = recordFramesWritten * 4u;
	const unsigned int dropped = recordDroppedBlocks.load( std::memory_order_relaxed );
	const float sec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;

	if( recordFile != NULL )
	{
		if( recordFile->Seek( 0, FS_SEEK_SET ) == 0 )
		{
			MixerWav_WriteHeader( recordFile, dataBytes );
		}
		else
		{
			idLib::Warning( "s_recordAudio: failed to seek to WAV header in '%s'", recordRelPath );
		}
		recordFile->Flush();
		if( fileSystem != NULL && fileSystem->IsInitialized() )
		{
			fileSystem->CloseFile( recordFile );
		}
		else
		{
			delete recordFile;
		}
		recordFile = NULL;
	}
	if( recordRing != NULL )
	{
		Mem_Free( recordRing );
		recordRing = NULL;
	}

	idStr::Copynz( recordLastSavedPath, recordRelPath, sizeof( recordLastSavedPath ) );
	recordRelPath[0] = '\0';
	recordRecentPeak = 0.0f;
	idLib::Printf( "s_recordAudio: saved %s (%.2f s, %.2f MB, dropped %u blocks)\n",
		recordLastSavedPath, sec, ( float )( dataBytes + 44u ) / ( 1024.0f * 1024.0f ), dropped );
	return true;
}

void idSoundHardware_Mixer::GetAudioRecordStatus( sndAudioRecordStatus_t& out ) const
{
	out.active = ( recordFile != NULL );
	out.applyMasterGain = recordApplyMasterGain;
	out.elapsedSec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;
	out.bytesWritten = ( recordFile != NULL ) ? ( recordFramesWritten * 4u + 44u ) : 0u;
	out.droppedBlocks = recordDroppedBlocks.load( std::memory_order_relaxed );
	out.peakLevel = recordRecentPeak;
	idStr::Copynz( out.path, ( recordFile != NULL ) ? recordRelPath : recordLastSavedPath, sizeof( out.path ) );
}

void idSoundHardware_Mixer::RecordAudio_f( const idCmdArgs& args )
{
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( args.Argc() < 2 )
	{
		if( hw.recordFile != NULL )
		{
			hw.StopAudioRecord();
		}
		else
		{
			hw.StartAudioRecord( NULL, true );
		}
		return;
	}
	const char* cmd = args.Argv( 1 );
	if( idStr::Icmp( cmd, "start" ) == 0 )
	{
		const bool untaggedRaw = ( args.Argc() == 3 && idStr::Icmp( args.Argv( 2 ), "raw" ) == 0 );
		const char* tag = ( args.Argc() >= 3 && !untaggedRaw ) ? args.Argv( 2 ) : NULL;
		const bool preMaster = untaggedRaw || ( args.Argc() >= 4 && idStr::Icmp( args.Argv( 3 ), "raw" ) == 0 );
		hw.StartAudioRecord( tag, !preMaster );
	}
	else if( idStr::Icmp( cmd, "stop" ) == 0 )
	{
		if( !hw.StopAudioRecord() )
		{
			idLib::Printf( "s_recordAudio: not currently recording\n" );
		}
	}
	else if( idStr::Icmp( cmd, "status" ) == 0 )
	{
		sndAudioRecordStatus_t st;
		hw.GetAudioRecordStatus( st );
		if( st.active )
		{
			idLib::Printf( "s_recordAudio: RECORDING %s (%.2f s, %.2f MB, dropped %u)\n",
				st.path, st.elapsedSec, ( float )st.bytesWritten / ( 1024.0f * 1024.0f ), st.droppedBlocks );
		}
		else if( st.path[0] != '\0' )
		{
			idLib::Printf( "s_recordAudio: idle (last saved: %s)\n", st.path );
		}
		else
		{
			idLib::Printf( "s_recordAudio: idle\n" );
		}
	}
	else
	{
		idLib::Printf( "usage: s_recordAudio [start [tag] [raw] | stop | status] (no args toggles)\n" );
	}
}

bool SndAudioRecord_Start( const char* tag, bool applyMasterGain )
{
	return soundSystemLocal.hardware.StartAudioRecord( tag, applyMasterGain );
}

bool SndAudioRecord_Stop()
{
	return soundSystemLocal.hardware.StopAudioRecord();
}

void SndAudioRecord_GetStatus( sndAudioRecordStatus_t& out )
{
	soundSystemLocal.hardware.GetAudioRecordStatus( out );
}

#endif // USE_SOUND_MIXER
