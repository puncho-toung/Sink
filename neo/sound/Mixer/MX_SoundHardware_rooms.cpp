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
#include "precompiled.h"
#pragma hdrstop
#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"
#include "../snd_acousticfile.h"
#include "../snd_acoustics.h"
#include "../snd_roomroute.h"	//puncho - R3a3 (R-R3-83): SndRoomSend_After
#include "../snd_occlusion.h"	//puncho - R3b3 (R-R3-50): RoomPrepareNeighbours
#include "MX_SoundHardware_local.h"

extern idCVar s_smoothMaxDtMs;

//puncho - R2c (R-R2-31, DR-375): the rooms a map may hold at once, read at each begin hook; not archived
idCVar s_acousticRooms( "s_acousticRooms", "4", CVAR_SOUND | CVAR_INTEGER, "Room slots of a baked map, read at map load", 1, SND_MIX_MAX_ROOMS );
idCVar s_roomHeadphones( "s_roomHeadphones", "1", CVAR_SOUND | CVAR_ARCHIVE | CVAR_BOOL, "CIPIC-124 binaural HRTF decode of 4-channel FOA room bus (1 = headphones, 0 = stereo matrix)" );
static const int ROOM_LIVE_BUDGET = 800;	//puncho - R2c (R-R2-34, DR-501): CostUnits, the pool's liveBudget
//puncho - TE7a2b (DR-718): six long rooms at s_acousticRooms 6 still fit beside the near input's one reservation
static_assert( SND_MIX_MAX_ROOMS * SND_CONV_SHORT_PARTITIONS + SND_CONV_NEAR_UNITS <= ROOM_LIVE_BUDGET,
			   "TE7a2b: 6 x 128 + 32 = 800: six long rooms and P's near input in the pool's budget" );

//puncho start - R3b3 (R-R3-49, R-R3-50, R-R3-52): the merge's record is the hardware's member roomMerge (DR-570 ruling 4,
// mixerRoomMerge_t in MX_SoundHardware.h)
extern unsigned int SndOcc_FloodInspections();		// snd_occlusion.cpp: the current flood's edge inspections (AXR3b2T2-2)

#ifndef ID_RETAIL
idCVar s_mixTestNoRoomMemory( "s_mixTestNoRoomMemory", "0", CVAR_SOUND | CVAR_BOOL, "Test a baked map with room allocation refused" );
#endif

// a zone's terminal failure, read only with the map's bits, a zone inside their extent and the map prepared
bool Mixer_ZoneFailed( const int zone, const int numZones, const unsigned char* bits )
{
	return bits != NULL && zone >= 0 && zone < numZones && ( ( bits[zone >> 3] >> ( zone & 7 ) ) & 1 ) != 0;
}

//puncho - R3b3 round 2 (AXR3b3S-1): a zone's build completed with both levels silent (a zero-partition IR) is its
// outcome, not a pending one: READY until its admission makes it LIVE, nothing waits for it meanwhile
bool Mixer_ZoneSilentDone( const idSoundReverbMix& pool, const unsigned int mapSerial, const int zone, const int numZones )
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
void Mixer_CapturePublication( sndRoomCapPub_t& pub, const sndMixFrame_t& frame, const idSoundReverbMix& pool, const sndMixRoom_t* rooms,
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

//puncho - R2c (DR-501): the middle and the largest of a ring's filled entries; main thread, at a print only
unsigned int Mixer_RingMedian( const unsigned int ring[64], unsigned int count, unsigned int& largest )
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

#endif // USE_SOUND_MIXER
