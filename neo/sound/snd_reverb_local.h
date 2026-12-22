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

#ifndef __SND_REVERB_LOCAL_H__
#define __SND_REVERB_LOCAL_H__

// Sound-reverb private shared declarations for:
//   snd_reverb.cpp, snd_reverb_rooms.cpp, snd_reverb_echoes.cpp.
// Never include this header from snd_reverb.h or snd_local.h.

int Reverb_FirstClearProbe( const idSoundAcoustics* acoustics, int room, const idVec3& L );

#if defined( USE_SOUND_MIXER )

#include "snd_roomroute.h"

#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
#define SND_ROOM_EVIDENCE 1
#endif

//puncho start - R3a3 (R-R3-79, C-R3-8): a zone's engine track: the route's smoothed point, width and level, the plain
// track, the last valid route, the serial it was last resolved in (0 never) and the decision of the current serial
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

//puncho start - R3b1 (R-R3-40, C-R3-15): one zone's source sums of one serial, beside its level cache in the map's block
struct reverbRoomCandidate_t
{
	double				sumW2;
	unsigned int		serial;
	int					count;
	unsigned char		hasEligibleSource, pad[7];
};
static_assert( sizeof( reverbRoomCandidate_t ) + sizeof( sndRoomLevelCache_t ) <= 64, "C-R3-15: at most 64 B a zone" );
static_assert( sizeof( sndRoomChannelSlot_t ) <= 160, "C-R3-15: the channel's room record is at most 160 B" );
static_assert( SND_ROOMLEVEL_SILENT_DB == SND_IR_SILENT_DB, "R-R3-31: the plain header's silence threshold is R1b's" );
static_assert( ( int )SND_ROOMLEVEL_B1 == ( int )SND_IR_BAKE_B1 && ( int )SND_ROOMLEVEL_NONE == ( int )SND_IR_BAKE_NONE && ( int )SND_ROOMLEVEL_B2 == ( int )SND_IR_BAKE_B2,
			   "R-R3-31: the plain header's bake kinds are sndIRBakeKind_t's" );
static_assert( ( int )SND_ROOMMERGE_HOLD == ( int )SND_ROOM_WANT_HOLD && ( int )SND_ROOMMERGE_FED == ( int )SND_ROOM_WANT_FED && ( int )SND_ROOMMERGE_RING == ( int )SND_ROOM_WANT_RING &&
			   ( int )SND_ROOMMERGE_PREPARE == ( int )SND_ROOM_WANT_PREPARE, "R-R3-41: the merge's kinds are the pool's" );
static_assert( SND_ROOM_PUB_IDENTITIES == SND_MIX_MAX_ROOMS, "R-R3-41: one publication identity a room slot" );
static_assert( SND_ROOMMERGE_MAX_WANTS == SND_ROOM_MAX_WANTS, "AXR3b1S-10: the merge's cap is R2's want count" );
static_assert( sizeof( sndRoomPubIdentity_t::firstSequence ) == sizeof( sndReverbMixIn_t::published ) &&
			   sizeof( sndRoomPubIdentity_t::lastSequence ) == sizeof( sndReverbMixIn_t::statusSequence ),
			   "AXR3b1S-4: the publication identity keeps R2's 64-bit sequences" );

inline constexpr float	REVERB_PLACE_RISE_DB = 40.0f;
inline constexpr float	SND_ROOM_SILENT_DB = -120.0f;
inline constexpr float	SND_ROOM_UNITS_TO_M = 0.0254f;

extern idCVar			s_acousticRoomAperture;
extern idCVar			s_acousticRoomDebug;
extern idCVar			s_acousticEarlyPlace;
extern idCVar			s_acousticEarlyEchoes;
extern idCVar			s_acousticEarlyEchoesSmooth;
extern idCVar			s_acousticRoomGlideMs;
extern idCVar			s_acousticRoomCoupled;
extern idCVar			s_acousticPlace;
extern idCVar			s_acousticPlaceWidth;
extern idCVar			s_smoothGainRateDBs;
extern idCVar			s_smoothGainMaxStepDB;

void Reverb_MakeEchoBands();

#if defined( SND_ROOM_EVIDENCE )
void Reverb_LawTraceTake( const sndRoomCapHead_t& h, const sndRoomCapCand_t* cands, int numCands, const sndRoomCapPub_t* pubs,
						  int numPubs, const sndRoomCapZone_t* zones, int numZones, bool truncated );
#endif // SND_ROOM_EVIDENCE

#endif // USE_SOUND_MIXER

#endif // __SND_REVERB_LOCAL_H__
