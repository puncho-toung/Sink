/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2016 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

#include "snd_emitter_local.h"

#if defined( USE_SOUND_MIXER )
//puncho - NPB: (DR-808 2) the coupled send's move an update with the place fold's step in it: section 9's gate B allows a ring 1 dB;
// 0.1 is left for what the fold's measure cannot see (the source's own level, the cushion's cut, P's track made after the emitters)
static const float SND_ROOM_PLACE_MOVE_DB = 0.9f;
#endif

idCVar s_centerFractionVO( "s_centerFractionVO", "0.75", CVAR_FLOAT, "Portion of VO sounds routed to the center channel" );

extern idCVar s_playDefaultSound;
extern idCVar s_occlusionMinCutoff;
extern idCVar s_occlusionEdge;
#if defined( USE_SOUND_MIXER )
extern idCVar s_acousticRoomDebug;	//puncho - PB5: snd_reverb.cpp's, the source half's line
#endif

#if defined( USE_SOUND_MIXER )
//puncho - DL2 (R-DL-3): sound.h's public layer numbers are snd_distance.h's
static_assert( SND_DISTANCE_FROM_CHANNEL == SND_DISTANCE_LAYER_CHANNEL && SND_DISTANCE_FROM_SPEAKER == SND_DISTANCE_LAYER_SPEAKER &&
			   SND_DISTANCE_FROM_DEFINITION == SND_DISTANCE_LAYER_DEFINITION && SND_DISTANCE_FROM_SHADER == SND_DISTANCE_LAYER_SHADER &&
			   SND_DISTANCE_FROM_INFERRED == SND_DISTANCE_LAYER_INFERRED, "DL2: the layers are the law's" );
//puncho - DL7 (R-DL-12; DR-650): air absorption under the energy law, its own switch, on since the owner's listening
idCVar s_distanceAir( "s_distanceAir", "1", CVAR_SOUND | CVAR_BOOL, "1 (default): under s_distanceLaw 1 a positional sound loses highs over its path beyond its near distance (ISO 9613-1, at most 6 dB at 8 kHz)" );
#endif

/*
========================
idSoundChannel::idSoundChannel
========================
*/
idSoundChannel::idSoundChannel()
{
	emitter = NULL;
	hardwareVoice = NULL;

	startTime = 0;
	endTime = 0;
	leadinSample = NULL;
	loopingSample = NULL;
	logicalChannel = SCHANNEL_ANY;
	allowSlow = false;
	soundShader = NULL;

	volumeFade.Clear();

	volumeDB = DB_SILENCE;
	currentAmplitude = 0.0f;

	//puncho - R-E6-42: all zero, so every smoother snaps on its first step
	excessTargetDB = 0.0f;
	occTarget = 0.0f;
	memset( &excessDB, 0, sizeof( excessDB ) );
	memset( &occlusion, 0, sizeof( occlusion ) );
	memset( &occlusionDb, 0, sizeof( occlusionDb ) );
	memset( panOffset, 0, sizeof( panOffset ) );
#if defined( USE_SOUND_MIXER )
	ResetRoomSend();	//puncho - R3b2 (R-R3-34): roomState's own constructor took the channel id (R-R3-33)
	roomCap = NULL;
	roomCapSerial = 0;
	//puncho - DL2 (R-DL-4): no raw of its own, nothing set, unresolved; a restore fills parms but never the energy
	parms.energy = 0.0f;
	memset( &distance, 0, sizeof( distance ) );
	distanceRowM = 0.0f;
	distanceExplicit = 0;
	distanceResolved = false;
	ResetRoute( vec3_zero, 0.0f );	//puncho - DL4a (R-DL-6): no route until an update of the law
	memset( &coupledOcclusion, 0, sizeof( coupledOcclusion ) );	//puncho - CR3 r2 (AXCR-O-6): snaps when the pole starts
	memset( &coupledOcclusionDb, 0, sizeof( coupledOcclusionDb ) );
	memset( &airDB, 0, sizeof( airDB ) );
	memset( &coupledAirDB, 0, sizeof( coupledAirDB ) );
	routeSeen = false;
	//puncho - DL4 r2 (AXDL4-9, AXDL4-2, AXDL4-3): no route held yet, no dry the law silenced; the path excess snaps first
	routeFound = false;
	drySilent = false;
	dryRouteKey = SND_DLROUTE_KEY_UNSET;
	dryTaperDb = 0.0f;
	memset( &pathExcessDB, 0, sizeof( pathExcessDB ) );
	SndRoomWindow_Clear( roomWindow );	//puncho - DL5a r2 (AXDL5A-8, AXDL5A-1): a new allocation, no window yet
	dryCarryDb = 0.0f;	//puncho - DL4 r3 (AXDL4R-1): no carry
	memset( &pathSeen, 0, sizeof( pathSeen ) );	//puncho - DL5a r3 (AXDL5AR-2): no observation of the path excess yet
	//puncho - CR45 (R4): no share or fall glided yet; the first step snaps
	memset( &roomFallDB, 0, sizeof( roomFallDB ) );
	memset( &roomShareDB, 0, sizeof( roomShareDB ) );
	memset( &roomCoupledFallDB, 0, sizeof( roomCoupledFallDB ) );
	roomCoupleSerial = 0;
	//puncho - CR45 r1 (F2, F3): no epoch or zone yet, and the memos at 0 dB, cut 0 (unity)
	roomCoupleEpoch = 0;
	roomCoupleZone = -1;
	memset( roomCoupleMemo, 0, sizeof( roomCoupleMemo ) );
	memset( &roomShareLog, 0, sizeof( roomShareLog ) );
	placeOffDb = 0.0f;		//puncho - NPB: (DR-808 2) no fold glided yet: its first step takes its target
	placeOtherDb = 0.0f;
	placeOffSerial = 0;
	placeOffEpoch = 0;
	placeOffZone = -1;
	placeOtherValid = false;
	roomCoupledDest = -1;	//puncho - NPE
	spillPathM = 0.0f;
	spillWetPower = 0.0f;
	spillRefused = false;
	bodyKind = 0;	//puncho - DL4 r6 (AXDL4R4-1, DR-609): no body yet (fresh)
	//puncho - DL5b (R-DL-10, AXDL4-12): not yet visited by the world's admission (its serial 0 is no update's)
	dryPreDb = DB_SILENCE;
	admitKey = 0.0f;
	admitRank = -1;
	admitSerial = 0;
	placeDb = 0.0f;			//puncho - PB5: no place yet; the first one snaps
	placeRoom = -1;
	placePrintDb = 0.0f;
	echoPrintW = 0.0f;		//puncho - TE4: none printed
	admitTie = 0;	//puncho - DL5b r2 (AXDL5B-1): none yet
	memset( &phase, 0, sizeof( phase ) );	//puncho - DL8b2 (AXDL8B1-1): unset until StartSound or the first tick
#endif
}

/*
========================
idSoundChannel::~idSoundChannel
========================
*/
idSoundChannel::~idSoundChannel()
{
}

/*
========================
idSoundChannel::CanMute
Never actually mute VO because we can't restart them precisely enough for lip syncing to not fuck up
========================
*/
bool idSoundChannel::CanMute() const
{
	return true;
}

#if defined( USE_SOUND_MIXER )
//puncho start - DL7 r2 (AXDL7-1): the binding a voice slot keeps for a displaced play instance (snd_distance.h's
// sndDistanceKept_t): the logical channel, its emitter, its samples, its channel number and its start
static sndDistanceKept_t Snd_KeptLife( const idSoundChannel& channel )
{
	sndDistanceKept_t life;
	memset( &life, 0, sizeof( life ) );
	life.owner[0] = &channel;
	life.owner[1] = channel.emitter;
	life.sample[0] = channel.leadinSample;
	life.sample[1] = channel.loopingSample;
	life.instance[0] = channel.logicalChannel;
	life.instance[1] = channel.startTime;
	//puncho - DL8b1 (AXDL7R-2): and its allocation identity, never reused (every allocation's own, a restored channel's
	// too; 0 at exhaustion, which claims nothing): the tuple above recurs for a genuinely new play
	life.identity = channel.roomState.channelId;
	return life;
}
//puncho end

//puncho - DL8b1 (DR-631, DR-632): snd_local.h's ReserveKept, the world's pass for a winner without a voice
int idSoundChannel::ReserveKept( idSoundVoice*& holder ) const
{
	return idSoundVoice::Reserve( Snd_KeptLife( *this ), emitter->soundWorld->distanceLawSerial, holder );
}

//puncho start - DL7 r2 (AXDL7-2): the coupled path's pick out of the verified source area, the one call UpdateRoomSource
// makes for its record and H1 makes again for the air (the same inputs in the same update); false with no occlusion
static bool Snd_RoomPathPick( const idSoundChannel& channel, sndDistanceRoutePick_t& pick )
{
	idSoundOcclusion* const occ = channel.emitter->soundWorld->occlusion;
	if( occ == NULL )
	{
		return false;
	}
	occ->PickFrom( *channel.emitter, channel.emitter->roomArea, channel.distance, channel.routeRangeM, pick );
	return true;
}

// the metres of the coupled send's route where UpdateRoomSource picked it out of the verified source area (snd_roomsend.h's
// SND_ROOMLAW_PATH_RESOLVE: the dry's route left another area), for this update's record; -1 with none
static double Snd_CoupledRouteM( const idSoundChannel& channel, const bool bypass, const bool occluded )
{
	const idSoundEmitterLocal* const emitter = channel.emitter;
	const int zone = channel.roomState.record.sourceZone;
	const bool foreign = zone >= 0 && zone != emitter->soundWorld->reverb.PhysicalZone() && !bypass;
	if( SndRoomLaw_PathSource( occluded, emitter->roomDryArea, emitter->roomArea, foreign ) != SND_ROOMLAW_PATH_RESOLVE )
	{
		return -1.0;
	}
	sndDistanceRoutePick_t pick;
	return ( Snd_RoomPathPick( channel, pick ) && pick.best >= 0 ) ? ( double )pick.distM : -1.0;
}
//puncho end
#endif

/*
========================
idSoundChannel::Mute

A muted sound is considered still running, and can restart when a listener
gets close enough.
========================
*/
void idSoundChannel::Mute()
{
	if( hardwareVoice != NULL )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DL7 (R-DL-12): the stop carries its world's latch, the law it was made under (the admission's mute at a
		// switch releases under the switch's law); a law held gives the pair already committed
		if( emitter != NULL && emitter->soundWorld != NULL )
		{
			hardwareVoice->SetLaw( ( emitter->soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK ) ? SND_VOICE_LAW_ENERGY :
								   SND_VOICE_LAW_STOCK, emitter->soundWorld->distanceLawSerial );
		}
		//puncho - DL7 r2 (AXDL7-1): the slot keeps this play instance's binding until the mixer consumes a publication
		// without it (MX_SoundVoice.cpp's Keep, before the stop below commits the latch's pair)
		hardwareVoice->Keep( Snd_KeptLife( *this ) );
#endif
		soundSystemLocal.FreeVoice( hardwareVoice );
		hardwareVoice = NULL;
	}
}

/*
========================
idSoundChannel::IsLooping
========================
*/
bool idSoundChannel::IsLooping() const
{
	return ( parms.soundShaderFlags & SSF_LOOPING ) != 0;
}

/*
========================
idSoundChannel::CheckForCompletion
========================
*/
bool idSoundChannel::CheckForCompletion( int currentTime )
{
	if( leadinSample == NULL )
	{
		return true;
	}
	// endTime of 0 indicates a sound should loop forever
	if( endTime > 0 && endTime < currentTime )
	{
		return true;
	}
	return false;
}

/*
========================
idSoundChannel::UpdateVolumeBody

//puncho - SB3-K (R-SB3-22, R-SB3-24): today's UpdateVolume, one instantiation per arm; the place V1 is SA3's
========================
*/
template< bool gated >
ID_FORCE_INLINE void idSoundChannel::UpdateVolumeBody( int currentTime SND_ROOM_UPDATE_PARAM )
{
	idSoundWorldLocal* soundWorld = emitter->soundWorld;

	volumeDB = DB_SILENCE;
	currentAmplitude = 0.0f;
#if defined( USE_SOUND_MIXER )
	ResetRoomSend();	//puncho - R3b2 (R-R3-34): key -999, zone -1, no send, before any return; each hard gate names itself
#endif

	if( leadinSample == NULL )
	{
		SND_ROOM_GATE( SND_ROOMGATE_NO_LEADIN );
		return;
	}
	if( startTime > currentTime )
	{
		SND_ROOM_GATE( SND_ROOMGATE_NOT_STARTED );
		return;
	}
	if( endTime > 0 && endTime < currentTime )
	{
		SND_ROOM_GATE( SND_ROOMGATE_ENDED );
		return;
	}

	// if you don't want to hear all the beeps from missing sounds
	if( leadinSample->IsDefault() && !s_playDefaultSound.GetBool() )
	{
		SND_ROOM_GATE( SND_ROOMGATE_DEFAULT_SAMPLE );
		return;
	}

	bool emitterIsListener = ( emitter->emitterId == soundWorld->listener.id );

	// if it is a private sound, set the volume to zero unless we match the listener.id
	if( parms.soundShaderFlags & SSF_PRIVATE_SOUND )
	{
		if( !emitterIsListener )
		{
			SND_ROOM_GATE( SND_ROOMGATE_PRIVATE );
			return;
		}
	}
	if( parms.soundShaderFlags & SSF_ANTI_PRIVATE_SOUND )
	{
		if( emitterIsListener )
		{
			SND_ROOM_GATE( SND_ROOMGATE_ANTI_PRIVATE );
			return;
		}
	}

	// volume fading
	float fadeDB = parms.volume;
	fadeDB += volumeFade.GetVolume( currentTime );
	fadeDB += soundWorld->volumeFade.GetVolume( currentTime );
	fadeDB += soundWorld->pauseFade.GetVolume( currentTime );
	const float areaDB = soundWorld->areaFade.GetVolume( currentTime );	//puncho - R-E6-19: the listener held outside every area
	fadeDB += areaDB;
	if( parms.soundClass >= 0 && parms.soundClass < SOUND_MAX_CLASSES )
	{
		fadeDB += soundWorld->soundClassFade[parms.soundClass].GetVolume( currentTime );
	}

	bool global = ( parms.soundShaderFlags & SSF_GLOBAL ) != 0;

	//puncho - R-E6-9: only the occlusion excess is smoothed. The straight distance term follows a moving source at once;
	// the excess the portal walk adds over it glides at a bounded rate, so a door glides and an open room has no lag.
	// (a) the straight term; (b) the excess target; then the place V1; (d) the clamp; (e) the step; (f) the sum
	const bool occluded = !global && !emitterIsListener && ( parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
	float straightDB = 0.0f;
	if( !global && !emitterIsListener )
	{
		straightDB = SoundDistanceDB( emitter->directDistance, parms.minDistance, parms.maxDistance );
	}
	excessTargetDB = 0.0f;
	if( occluded && emitter->spatializedDistance != emitter->directDistance )	// equal in the listener's area: excess 0 (V3-12)
	{
		excessTargetDB = SoundDistanceDB( emitter->spatializedDistance, parms.minDistance, parms.maxDistance ) - straightDB;
	}
	// V1: SA3
	if( gated )
	{
		if( occluded )
		{
			excessTargetDB -= emitter->portalLossDb;	//puncho - SA3-E (R-SA3-20): before E6's clamp, floor and step
		}
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DL4a (R-DL-6): under the energy law the distance terms are its own, from the channel's own route (p and
	// its loss; p = d in view or not occluded): the straight term B( I( d ) ) + B( T( p ) ), not glided, so that E6's
	// floor below holds the taper and the dry re-enters from -60 there; the target B( I( p ) / I( d ) ) less the loss
	// glides as before. No path, p at or past E, or a distance not a number silence it (energyCut), the excess falling
	// to -120 from where it is. Bypass channels (global, the listener's) keep 0, as in stock
	const bool energy = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const bool energyBody = energy && !global && !emitterIsListener;	//puncho - DL4 r2: the law's positional channel
	//puncho - DL4 r6 (AXDL4R4-1, AXDL4R4-2, DR-609): this update's body kind, from the latch and the channel's bypass
	// status (global, the listener's own channel) alone, never the route key (snd_local.h's bodyKind): 0 none (fresh),
	// 1 stock positional, 2 stock bypass, 3 energy positional, 4 energy bypass
	const unsigned char kind = ( energy ? 3 : 1 ) + ( unsigned char )( global || emitterIsListener );
	bool energyCut = false;
	float energyTaperDB = 0.0f;
	float energyOpenTaperDB = 0.0f;		//puncho - DL4 r3 (AXDL4R-1): B( T( d ) ), the open path's taper
	if( energyBody )
	{
		sndDistanceDry_t dry;
		SndDistanceRoute_Dry( distance, emitter->directDistance, routeM, occluded, !routeNoPath, routeLossDb, dry );
		straightDB = dry.straightDb;
		excessTargetDB = dry.excessTargetDb;
		energyCut = dry.cut;
		energyTaperDB = dry.taperDb;
		energyOpenTaperDB = dry.openTaperDb;
	}
	//puncho - DL4 r6 (AXDL4R4-1, AXDL4R4-2, DR-609): a change of the channel's body kind is a cut (DR-603): the
	// receiving body re-seeds at its own target from its own operands (the step below snaps, past the floor's wait),
	// with no carry and no path history, so each law plays its own level at once. Within one kind every glide, bound
	// and floor is rounds 1 to 5's. The stock pair (1 and 2) glides as before, so law 0 held stays bit-identical, and
	// the law's own miss and return keep their floor re-entry (the same kind, so no cut)
	if( bodyKind != 0 && bodyKind != kind && !( bodyKind <= 2 && kind <= 2 ) )
	{
		excessDB.Invalidate();
		pathExcessDB.Invalidate();
		dryCarryDb = 0.0f;
	}
#endif
	excessTargetDB = idMath::ClampFloat( -120.0f, 0.0f, excessTargetDB );
	// R-E6-4 as amended for the gain (V3-4): the excess snaps only on its first step and on a cut (or s_smooth 0), never
	// for want of a voice, so a sound a shut door silenced rises at the cap when the door opens. Below the floor, the
	// excess at which the channel is exactly silent, nothing is heard, so a falling excess waits there and rises from it.
	// A channel silent last update whose target is still at or below the floor has no audible excess: its excess is the
	// floor itself, with no step and no cap, so a fade-in or a quick approach cannot outrun the glide (V3-4, round 3).
	// "Silent last update" is read as no voice at entry: emitter Update resets volumeDB before this runs, and the world
	// loop muted the channel last update when its volumeDB was at or below DB_SILENCE (or gave it no voice)
	const bool excessSnap = soundWorld->smoothSnap || !excessDB.valid;
	const float floorDB = Min( DB_SILENCE - fadeDB - straightDB, 0.0f );
#if defined( USE_SOUND_MIXER )
	//puncho - R3b3 round 2 (AXR3b3S-2): a wet-only voice (its channel's dry was at or below silence at its admission)
	// is no voice here, as build 109 freed it: a dry re-entry behind a closed route waits at the floor, never glides
	const bool drySilentBefore = SndRoomDry_SilentBefore( hardwareVoice != NULL, hardwareVoice != NULL && hardwareVoice->RoomDrySilent() );
	//puncho - DL4 r2 (AXDL4-2, AXDL4-3): under the law the step below starts from SndDistanceRoute_ExcessFrom's excess:
	// a dry the law silenced last update re-enters from this update's floor, and a change of route carries the composed
	// gain. A first start and the listener's snap snap as before
	//puncho - DL4 r3 (AXDL4R-1): from the composed excess (the shared one and the law's carry, ExcessStart), never above
	// the open path's level; split again below, so that excessDB holds no carry above 0
	if( energyBody && !excessSnap )
	{
		excessDB.value = SndDistanceRoute_ExcessStart( excessDB.value, dryCarryDb, floorDB, drySilent, dryRouteKey, routeKey,
						 dryTaperDb, energyTaperDB, energyOpenTaperDB );
	}
	if( !excessSnap && drySilentBefore && excessTargetDB <= floorDB )
#else
	if( !excessSnap && hardwareVoice == NULL && excessTargetDB <= floorDB )
#endif
	{
		excessDB.value = floorDB;
	}
	else
	{
#if defined( USE_SOUND_MIXER )
		if( !excessSnap && drySilentBefore )
#else
		if( !excessSnap && hardwareVoice == NULL )
#endif
		{
			// V3R-3: a silent channel has nothing to glide down from (its stored excess may be an old floor far above
			// the target); a rise still starts from the floor
			excessDB.value = Min( excessDB.value, excessTargetDB );
		}
		excessDB.Step( excessTargetDB, soundWorld->gainAlpha, soundWorld->gainParms, excessSnap );
		if( !excessSnap && excessDB.value < floorDB )
		{
			excessDB.value = floorDB;
		}
	}
	float newVolumeDB = fadeDB + straightDB + excessDB.value;
	if( !excessSnap && excessDB.value <= floorDB )
	{
		newVolumeDB = Min( newVolumeDB, DB_SILENCE );	// exactly silent, not a rounding above it
	}

	// out of range by the straight distance; an occluded channel keeps its voice while its excess glides (R-E6-10).
	// R-E6-19 (V3-11): once areaFade has reached silence the channel is silent, whatever its other fades add
#if defined( USE_SOUND_MIXER )
	//puncho - DL4a (R-DL-6): under the law no cut at maxDistance; its reach, a lost route or invalid geometry silences
	const bool rangeCut = energy ? energyCut : ( emitter->directDistance >= parms.maxDistance );
	if( ( !global && !emitterIsListener && rangeCut ) || areaDB <= DB_SILENCE )
#else
	if( ( !global && !emitterIsListener && emitter->directDistance >= parms.maxDistance ) || areaDB <= DB_SILENCE )
#endif
	{
		newVolumeDB = DB_SILENCE;
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DL4 r2 (AXDL4-2, AXDL4-3): what the next update's start reads, before the music's hard mute (no silence of
	// the law's). The physical path excess steps beside the dry's, never held at its floor nor seeded at re-entry
	if( energyBody )
	{
		SndDistanceRoute_SplitCarry( excessDB.value, dryCarryDb );	//puncho - DL4 r3 (AXDL4R-1): above 0, the law's own
		drySilent = ( newVolumeDB <= DB_SILENCE );
		dryRouteKey = routeKey;
		dryTaperDb = energyTaperDB;
		//puncho - DL5a r3 (AXDL5AR-2): the physical path excess (pathExcessDB) is no longer stepped here from the dry's own
		// route: UpdateRoomSource steps it from the coupled path's verified observation (DL5a r2's AXDL4R-4 rule kept there)
	}
	else
	{
		drySilent = false;		// the stock law's update, or a bypass: the law's next update carries nothing
		dryRouteKey = SND_DLROUTE_KEY_UNSET;
		dryCarryDb = 0.0f;		//puncho - DL4 r3 (AXDL4R-1): no carry survives a law switch or a bypass
		if( !( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK && !global && emitterIsListener && soundWorld->reverb.SpillOn() ) )
		{
			pathExcessDB.Invalidate();	//puncho - DL5a r2 (AXDL4R-4): no history kept across the stock law or a bypass (except NPE own-room listener spill)
		}
	}
	bodyKind = kind;	//puncho - DL4 r6 (AXDL4R4-1, DR-609): every body update records its kind, the silent ones too
#endif

	if( soundSystemLocal.musicMuted && ( parms.soundShaderFlags & SSF_MUSIC ) != 0 )
	{
		newVolumeDB = DB_SILENCE;
	}

	// store the new volume on the channel
	volumeDB = newVolumeDB;
#if defined( USE_SOUND_MIXER )
	//puncho - R3b2 (R-R3-34): areaFade at silence and musicMuted are late hard mutes; the range and -60 occlusion are soft
	//puncho - R3b2 round 2 (AXR3b2S-4, AXR3b2S-10): the effective dry frozen before the estimate (-60 for a local on
	// the emitter's max-range return), the late gates' order as snd_occlusion.h gives it
	if( gated && room != NULL && room->arm )
	{
		const bool musicHard = soundSystemLocal.musicMuted && ( parms.soundShaderFlags & SSF_MUSIC ) != 0;
		UpdateRoomSource( *room, SndRoomDry_Frozen( volumeDB, room->beyondEmitter, global, DB_SILENCE ), fadeDB, straightDB, global,
						  emitterIsListener, SndRoomGate_Late( areaDB <= DB_SILENCE, musicHard ) );
	}
#endif

	// the voice's amplitude, for the shake (R-E6-27: the unread currentVolumeDB is gone)
	if( hardwareVoice != NULL )
	{
		currentAmplitude = hardwareVoice->GetAmplitude();
	}
}

/*
========================
idSoundChannel::UpdateVolume
========================
*/
void idSoundChannel::UpdateVolume( int currentTime )
{
	UpdateVolumeBody< false >( currentTime SND_ROOM_UPDATE_ARG( NULL ) );
}

/*
========================
idSoundChannel::UpdateVolumeGated

//puncho - SB3-K (R-SB3-22): the baked map's entry point
========================
*/
void idSoundChannel::UpdateVolumeGated( int currentTime SND_ROOM_UPDATE_PARAM )
{
	UpdateVolumeBody< true >( currentTime SND_ROOM_UPDATE_ARG( room ) );
}

/*
========================
idSoundChannel::UpdateHardwareBody

//puncho - SB3-K (R-SB3-22, R-SB3-24): today's UpdateHardware, one instantiation per arm; the place H1 is SA3's and SB4's
========================
*/
template< bool gated >
ID_FORCE_INLINE void idSoundChannel::UpdateHardwareBody( float volumeAdd, int currentTime )
{
	//puncho - R-E6-4: tested before the allocation below; a fresh voice starts at its targets (a shot behind a shut door
	// starts muffled, panned from the portal)
	const bool firstUpdate = ( hardwareVoice == NULL );
	idSoundWorldLocal* soundWorld = emitter->soundWorld;
#if defined( USE_SOUND_MIXER )
	SndRoomSend_ResetOut( roomState.record.in.preCushionDb, roomState.record.out );	//puncho - R3b2 (R-R3-34): before any return
	//puncho - R3b2 round 3 (AXR3b2S-5): admitted at H1's entry (the world called H1 for this channel), so a channel
	// deferred before its command (no voice, a start not issued) still reports it; the command fields stay its own
	if( gated && roomCap != NULL && soundWorld != NULL && roomCapSerial == soundWorld->reverb.RoomSerial() &&
			soundWorld->reverb.RoomCaptureEnabled() )
	{
		roomCap->i[RSC_I_ADMITTED] = 1;
	}
#endif

	if( soundWorld == NULL )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	const bool energy = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );	//puncho - DL4a (R-DL-6): the latch
	//puncho - R3b3 (R-R3-46): an H1 return below, before the voice's update, leaves no earlier update's room send active
	if( gated && hardwareVoice != NULL && hardwareVoice->RoomMode() &&
			( leadinSample == NULL || startTime > currentTime || ( endTime > 0 && endTime < currentTime ) ) )
	{
		hardwareVoice->SetReverbSend( 0.0f );
		hardwareVoice->Update();
	}
#endif
	if( leadinSample == NULL )
	{
		return;
	}
	if( startTime > currentTime )
	{
		return;
	}
	if( endTime > 0 && endTime < currentTime )
	{
		return;
	}

	// convert volumes from decibels to linear
	float volume = Max( 0.0f, DBtoLinear( volumeDB + volumeAdd ) );

	if( ( parms.soundShaderFlags & SSF_UNCLAMPED ) == 0 )
	{
		volume = Min( 1.0f, volume );
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DL4a (R-DL-6, AXDLS-7): under the law the playable dry is exactly 0 at or below -60 (not the conversion's
	// 1 / 1024 there), the rooms path's DryTarget rule; else the clamped L( post + add ) above
	if( energy && volumeDB <= DB_SILENCE )
	{
		volume = 0.0f;
	}
	//puncho - DL5b r2 (AXDL5B-3): and a dry whose conversion fails (L( post + add ) not finite: a +768 dB clamped shader,
	// which the clamp above would play at 1) plays 0, as DryTarget refuses it on the rooms path and in the admission
	float lawDry = 0.0f;
	if( energy && !SndRoomSend_DryTarget( volumeDB, volumeAdd, false, ( parms.soundShaderFlags & SSF_UNCLAMPED ) != 0, lawDry ) )
	{
		volume = 0.0f;
	}
	//puncho - R3b3 (R-R3-46): the rooms path, a record R3b2's estimate made in this serial and epoch. Its stored estimate
	// is evaluated once, here, before the allocation (UpdateRoomSends, never estimated again): the dry is DryTarget's
	// (exact 0 at -60 or beyond reach, 0 and no sends when invalid), a new voice needs a valid L( key + add ) > 1e-5.
	// DR-570 ruling 3: the record test and the allocation gate are snd_roomsend.h's, which the integration host runs
	const sndRoomRecord_t& roomRec = roomState.record;
	const bool roomPath = gated && SndRoomAdmit_Current( roomRec, soundWorld->reverb.RoomSourceEpoch(), soundWorld->reverb.RoomSerial() );
	if( roomPath )
	{
		UpdateRoomSends( volumeAdd );
		volume = roomRec.out.dryGain;
	}
	// hard-gated on the armed path: no voice
	const bool hardGated = gated && !roomPath && roomRec.gateReason > SND_ROOMGATE_ELIGIBLE && soundWorld->reverb.RoomSerial() != 0;
	const bool noNewVoice = !SndRoomAdmit_NewVoice( roomPath, hardGated, roomRec.out.publishValid, roomRec.estimate.keyDb, volumeAdd,
							volume );
#endif

	bool global = ( parms.soundShaderFlags & SSF_GLOBAL ) != 0;
	bool omni = ( parms.soundShaderFlags & SSF_OMNIDIRECTIONAL ) != 0;
	bool emitterIsListener = ( emitter->emitterId == soundWorld->listener.id );

	int startOffset = 0;
	bool issueStart = false;
#if defined( USE_SOUND_MIXER )
	reverbSourceNote_t sourceNote;	//puncho - TE8: filled where this channel is a blocked sound of his room; noted after its voice's update
	bool sourceNoted = false;
#endif

	if( hardwareVoice == NULL )
	{
#if defined( USE_SOUND_MIXER )
		if( noNewVoice )
#else
		if( volume <= 0.00001f )
#endif
		{
			return;
		}

		//puncho start - DR-175: a sample missing (a default) or not loaded when its voice starts plays the noise, named once,
		// instead of a square wave or silence. Here, not at StartSound: a sound started in a level load holds a sample that
		// EndLevelLoad reads before its voice starts. The sample tests come first: a real sound reads no cvar
		idSoundSample* const noise = soundSystemLocal.defaultSample;
		const bool leadinFails = ( leadinSample != noise && ( !leadinSample->IsLoaded() || leadinSample->IsDefault() ) );
		const bool loopingFails = ( loopingSample != NULL && loopingSample != noise && ( !loopingSample->IsLoaded() || loopingSample->IsDefault() ) );
		if( ( leadinFails || loopingFails ) && !soundSystemLocal.insideLevelLoad && s_playDefaultSound.GetBool() )
		{
			//puncho - DR-175 (DR-177): unread but level-load referenced is a sample the load queued (EndLevelLoad's reads, which a
			// carry load renders between): no voice this update, so a later one starts it with its real sample, unswapped
			if( ( leadinFails && !leadinSample->IsLoaded() && leadinSample->GetLevelLoadReferenced() ) || ( loopingFails && !loopingSample->IsLoaded() && loopingSample->GetLevelLoadReferenced() ) )
			{
				return;
			}
			//puncho - DR-175 (DR-178): idLib::Warning prints without developer 1, as the XAudio2 warning this replaces did
			if( loopingFails && loopingSample != leadinSample )	// a looping shader's one sample is both: name it once
			{
				idLib::Warning( "sound sample '%s' %s, playing '%s'", loopingSample->GetName(), loopingSample->IsLoaded() ? "missing" : "not loaded", noise->GetName() );
			}
			if( loopingFails )
			{
				loopingSample = noise;
			}
			if( leadinFails )
			{
				idLib::Warning( "sound sample '%s' %s, playing '%s'", leadinSample->GetName(), leadinSample->IsLoaded() ? "missing" : "not loaded", noise->GetName() );
				leadinSample = noise;
				// StartSound's end came from the old length; endTime 0 is its mark of a channel that loops forever
				if( endTime > 0 )
				{
					endTime = startTime + leadinSample->LengthInMsec() + 100;
				}
			}
		}
		//puncho end

#if defined( USE_SOUND_MIXER )
		//puncho - DL7 r2 (AXDL7-1): this play instance's own slot first, while the mixer may still be playing it there
		// (MX_SoundVoice.cpp's Reclaim: its kept life, a law switch since that life's last commit; Start keeps the
		// generation), else a new voice as before
		hardwareVoice = idSoundVoice::Reclaim( Snd_KeptLife( *this ), soundWorld->distanceLawSerial, leadinSample, loopingSample );
		if( hardwareVoice == NULL )
		{
			hardwareVoice = soundSystemLocal.AllocateVoice( leadinSample, loopingSample );
		}
#else
		hardwareVoice = soundSystemLocal.AllocateVoice( leadinSample, loopingSample );
#endif

		if( hardwareVoice == NULL )
		{
			return;
		}

		issueStart = true;
		startOffset = currentTime - startTime;
	}

	//puncho - R-E6-11: the portal displacement glides, not the position: a moving source has no lag, a jump between a
	// portal and the origin glides, a head turn is not smoothed. A channel that is not occluded (global, the listener's,
	// SSF_NO_OCCLUSION) pans from its true origin, as its gain already does (E-SA-3)
	const bool snap = soundWorld->smoothSnap || firstUpdate;
	const bool occluded = !global && !emitterIsListener && ( parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
#if defined( USE_SOUND_MIXER )
	//puncho - DL4a (R-DL-6): under the law the channel pans by its own route's bearing and holds on its own lost route
	const idVec3& routeTo = energy ? routeOrigin : emitter->spatializedOrigin;
	const bool routeLost = energy ? routeNoPath : emitter->noPath;
	const idVec3 offsetTarget = ( occluded && !omni ) ? ( routeTo - emitter->origin ) : vec3_zero;	// omni: 0 (V3R-7)
#else
	const idVec3 offsetTarget = ( occluded && !omni ) ? ( emitter->spatializedOrigin - emitter->origin ) : vec3_zero;	// omni: 0 by rule (V3R-7)
#endif
	idVec3 offset( vec3_zero );
	if( omni || global || emitterIsListener )
	{
		// placed at the listener whatever the offset: no step (V3-12)
		hardwareVoice->SetPosition( vec3_zero );
	}
	else
	{
		// V3-2, V3R-4: no path this update, as the emitter update recorded it (noPath). The voice is kept while its excess
		// glides down, so its offset holds instead of swinging to the true origin
#if defined( USE_SOUND_MIXER )
		if( routeLost && !snap && panOffset[0].valid )
#else
		if( emitter->noPath && !snap && panOffset[0].valid )
#endif
		{
			offset.Set( panOffset[0].value, panOffset[1].value, panOffset[2].value );
		}
		else
		{
			for( int k = 0; k < 3; k++ )
			{
				offset[k] = panOffset[k].Step( offsetTarget[k], soundWorld->panAlpha, soundWorld->panParms, snap );
			}
		}
		hardwareVoice->SetPosition( ( emitter->origin + offset - soundWorld->listener.pos ) * soundWorld->listener.axis.Transpose() );
	}
	if( parms.soundShaderFlags & SSF_VO )
	{
		hardwareVoice->SetCenterChannel( s_centerFractionVO.GetFloat() );
	}
	else
	{
		hardwareVoice->SetCenterChannel( 0.0f );
	}

	extern idCVar timescale;

	hardwareVoice->SetGain( volume );
	hardwareVoice->SetInnerRadius( parms.minDistance * METERS_TO_DOOM );
	hardwareVoice->SetPitch( soundWorld->slowmoSpeed * idMath::ClampFloat( 0.2f, 5.0f, timescale.GetFloat() ) );

	//puncho - R-E6-12, the place H1, one run: the target (0.5 with the enviro suit, else 0), a later lane's line, the
	// step, the set. XAudio2 never ramps a filter change, so the low-pass glides here
	occTarget = soundWorld->enviroSuitActive ? 0.5f : 0.0f;
#if defined( USE_SOUND_MIXER )
	float coupledTarget = occTarget;	//puncho - CR3 r2 (AXCR-O-6): the coupled send's own pole's, the dry's but its route's
#endif
	//puncho - H1: SA3 takes Max( occTarget, portalOcclusion ) for occluded channels under if ( gated ) below
	// H1: SA3, then SB4
	if( gated )
	{
		if( occluded )
		{
#if defined( USE_SOUND_MIXER )
			occTarget = Max( occTarget, energy ? routeOcclusion : emitter->portalOcclusion );	//puncho - DL4a (R-DL-6)
			coupledTarget = Max( coupledTarget, energy ? routePathOcclusion : emitter->portalOcclusion );	//puncho - CR3 r2
#else
			occTarget = Max( occTarget, emitter->portalOcclusion );	//puncho - SA3-E (R-SA3-20): E6 owns the filter step
#endif
		}
#if defined( USE_SOUND_MIXER )
		//puncho - NPE: own-room spill carries the spill opening's door low-pass, never same-room wall occlusion
		if( roomPath && roomRec.in.sameRoom && roomRec.law.energy && roomRec.law.spillZonePlus1 > 0 )
		{
			const bool applyDoor = ( parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
			coupledTarget = Max( soundWorld->enviroSuitActive ? 0.5f : 0.0f, applyDoor ? soundWorld->reverb.SpillDoorOcclusion() : 0.0f );
		}
#endif
		//puncho - R-SB4-5 (SB4-C): the send commits with the start; a voice that does not list the bus returns at once
		if( issueStart )
		{
			hardwareVoice->SetReverbSend( global ? 0.0f : s_acousticReverbSend.GetFloat() );
		}
#if defined( USE_SOUND_MIXER )
		//puncho - C4-R: the whole send uses the cushion-adjusted voice volume, every gated update.
		float roomSend = 0.0f;
		if( !global )
		{
			const float v = volumeDB + volumeAdd;
			const float straight = emitterIsListener ? 0.0f : SoundDistanceDB( emitter->directDistance, parms.minDistance, parms.maxDistance );
			const float w = idMath::ClampFloat( 0.0f, 1.0f, ( v + 60.0f ) / 30.0f );
			roomSend = DBtoLinear( v - ( 1.0f - s_acousticReverbSendDistance.GetFloat() ) * straight * w );
			if( ( parms.soundShaderFlags & SSF_UNCLAMPED ) == 0 ) { roomSend = Min( 1.0f, roomSend ); }
		}
		if( roomPath )
		{
			//puncho start - PB5: the source half. The target is the emitter's probe's (made with its room by place) in the
			// sound's room; the correction snaps at a new voice, a cut, the room's snap (cut, arm, first, gap) or a new room, and
			// else glides 0.5 dB an update. Switch off: 0 at once and forgotten, so no voice carries one
			float earlyPlace = 0.0f;
			idSoundReverb& reverb = soundWorld->reverb;
			if( idSoundReverb::EarlyPlaceOn() )
			{
				const int room = roomRec.sourceZone;
				const float target = reverb.SourcePlaceDb( room, emitter->roomPlaceProbe );
				const bool placeSnap = issueStart || snap || placeRoom != room || reverb.SnappedThisUpdate( room );
				placeDb = SndRoomPlace_Glide( placeDb, target, placeSnap );
				placeRoom = room;
				earlyPlace = SndRoomPlace_Extra( placeDb );
				if( s_acousticRoomDebug.GetInteger() != 0 && fabsf( target - placePrintDb ) >= 1.0f )
				{
					placePrintDb = target;
					common->Printf( "early place: emitter %d channel %d (%s) room %d probe %d: dS %+.1f dB, now %+.1f dB, early x %.3f\n",
									emitter->index, logicalChannel, ( soundShader != NULL ) ? soundShader->GetName() : "", room, emitter->roomPlaceProbe,
									target, placeDb, 1.0f + earlyPlace );
				}
			}
			else
			{
				placeDb = 0.0f;
				placeRoom = -1;
			}
			//puncho end
			//puncho - TE4 (TE-DESIGN D7): the sound's weight in the listener's room's traced echoes, w = D / sqrt( r^2 + D^2 ),
			// r its distance from the listener (idSoundReverb::ListenerEchoWeight: 0 with the switch off, no set, or a room
			// not P). Its own room must be P: its room by place (roomPlace) is the room it plays in, so a sound folded into P
			// from another room has none; the listener's own sounds play at r 0 in his room. The coupled send never carries it
			const bool echoOwnRoom = emitterIsListener || emitter->roomPlace == roomRec.sourceZone;
			const float echoWeight = echoOwnRoom ? reverb.ListenerEchoWeight( roomRec.sourceZone, emitterIsListener ? 0.0f : emitter->directDistance ) : 0.0f;
			if( s_acousticRoomDebug.GetInteger() != 0 && fabsf( echoWeight - echoPrintW ) >= 0.1f )
			{
				echoPrintW = echoWeight;
				common->Printf( "early echoes: emitter %d channel %d (%s) room %d (by place %d): r %.1f m, w %.2f\n", emitter->index, logicalChannel,
								( soundShader != NULL ) ? soundShader->GetName() : "", roomRec.sourceZone, emitter->roomPlace,
								emitterIsListener ? 0.0f : emitter->directDistance, echoWeight );
			}
			//puncho start - TE8 (TE8-DESIGN-R1 1): a sound of his room a wall muffles (its route's loss under the energy law, the
			// same-area wall rays' in his area) with its own send routed and its dry not silent: a note for the source echoes. Its
			// dry's level with no distance, excess or carry is the dry less UpdateVolume's straight term ( B( I( d ) ) + B( T( p ) ) ),
			// excess and carry (the cushion and the add in), so the line plays the dry this sound would play at a path's length
			if( echoOwnRoom && !emitterIsListener && !global && roomRec.law.energy && routeLossDb > 0.0f && roomRec.out.sourceSend > 0.0f &&
					volumeDB > DB_SILENCE && reverb.NoteSourceEchoWanted( roomRec.sourceZone ) )
			{
				memset( &sourceNote, 0, sizeof( sourceNote ) );
				sourceNote.emitter = emitter;
				sourceNote.channel = logicalChannel;
				sourceNote.emitterIndex = emitter->index;
				sourceNote.born = emitter->admitBorn;		//puncho - TE8 r1 (AXTE8-O-5): the holder's identity with emitter and channel
				sourceNote.shader = ( soundShader != NULL ) ? soundShader->GetName() : "";
				for( int k = 0; k < 3; k++ )
				{
					sourceNote.origin[k] = emitter->origin[k];
				}
				sourceNote.lossDb = routeLossDb;
				sourceNote.send = roomRec.out.sourceSend;
				//puncho - CR45 (R10): the send before the source tap's fall (the score's, and the lines' sigma footing); with no
				// fall exactly the published one
				//puncho - CR45 r1 (F3, AXCR45B-C-3): from the cut (no exponential), and a send past float's range over F held at FLT_MAX
				const float preFall = ( roomRec.law.fallCut > 0.0f ) ? roomRec.out.sourceSend / ( 1.0f - roomRec.law.fallCut ) : roomRec.out.sourceSend;
				sourceNote.scoreSend = SndRoomSend_Finite( preFall ) ? preFall : FLT_MAX;
				const double inverseDb = 6.0 * log2( SndDistanceRoute_Inverse( distance, emitter->directDistance ) );
				sourceNote.shaderDb = ( float )( ( double )volumeDB + volumeAdd - inverseDb - dryTaperDb - excessDB.value - dryCarryDb );
				sourceNote.innerUnits = parms.minDistance * METERS_TO_DOOM;
				sourceNote.echoWeight = echoWeight;
				sourceNote.law = distance;
				sourceNote.unclamped = ( unsigned char )( ( parms.soundShaderFlags & SSF_UNCLAMPED ) != 0 );
				sourceNoted = true;
			}
			//puncho end
			//puncho - R3b3 (R-R3-47): the sends Evaluate made above; the publication picks their slots after its tick
			//puncho - R3b3 round 2 (AXR3b3S-3, AXR3b3S-2): stamped with the record's epoch and serial, and whether the
			// world admitted the channel by its wet alone (the next update's excess then starts as from no voice)
			const int coupledZone = ( roomRec.law.energy && roomRec.law.spillZonePlus1 > 0 ) ? ( ( int )roomRec.law.spillZonePlus1 - 1 ) : -1;
			hardwareVoice->SetRoomSends( roomRec.sourceZone, roomRec.out.sourceSend, roomRec.out.coupledSend, roomRec.sourceEpoch,
										 roomRec.roomSerial, SndRoomDry_WetOnly( CanMute(), roomRec.in.preCushionDb, DB_SILENCE ), earlyPlace,
										 echoWeight, coupledZone );
			//puncho - DL5a (R-DL-8): the window this voice now carries, under its record's role, zone, epoch and serial
			//puncho - DL5a r2 (AXDL5A-1, AXDL5A-4): noted on the channel's window; the publication then routes it or not
			if( roomRec.law.energy )
			{
				SndRoomLaw_Note( roomWindow, roomRec.sourceZone, roomRec.sourceEpoch, roomRec.roomSerial );
			}
		}
		else if( roomRec.eligible != 0 && soundWorld->reverb.RoomSerial() != 0 )
		{
			//puncho - R3b3 round 3 (AXR3b3S2-1): an eligible record not current on the armed path (its channel not
			// estimated in this serial or epoch) sends nothing: both sends muted, 0xff; the dry is the legacy test's above
			hardwareVoice->MuteRoomSends();
			placeRoom = -1;		//puncho - PB5: off the room path; the next place snaps
		}
		else
		{
			hardwareVoice->SetReverbSend( roomSend );
			placeRoom = -1;		//puncho - PB5
		}
#endif
	}
#if defined( USE_SOUND_MIXER )
	//puncho - R3b3 (R-R3-48): the ungated arm (no bake, s_acoustics 0) keeps no room path's sends from before it
	if( !gated && hardwareVoice->RoomMode() )
	{
		hardwareVoice->SetReverbSend( 0.0f );
	}
	//puncho - DL7 (R-DL-12, the DL6 handoff): the law pair these targets were set under (DL4a's latch), and the air's
	// ell: s_distanceAir, the energy law and a positional channel's valid path only (p as the dry's, snd_distance.h).
	// The voice commits both with the targets in Start or Update below
	hardwareVoice->SetLaw( energy ? SND_VOICE_LAW_ENERGY : SND_VOICE_LAW_STOCK, soundWorld->distanceLawSerial );
	double airPathM = 0.0;
	bool airPath = SndDistance_AirPath( emitter->directDistance, routeM, occluded, !routeNoPath, airPathM );
	const bool airDry = airPath;	//puncho - CR3 r2 (AXCR-O-6): the dry's own route gave the air
	//puncho - DL7 r2 (AXDL7-2): with the dry's route failed while the coupled send plays, the shared pole's air is that
	// send's: the route this update's record verified out of the source area (Snd_CoupledRouteM). The own send's tap stays
	// ahead of the pole
	if( !airPath && energy && s_distanceAir.GetBool() && roomPath && roomRec.out.coupledSend > 0.0f )
	{
		airPath = SndDistance_AirPathCoupled( emitter->directDistance, Snd_CoupledRouteM( *this, global || emitterIsListener,
											  occluded ), airPathM );
	}
	const float airTargetDb = ( float )SndDistance_AirLossDb( s_distanceAir.GetBool(), soundWorld->distanceLaw, global || emitterIsListener,
							  airPath, distance.nearM, airPathM );
	airDB.Step( airTargetDb, soundWorld->gainAlpha, soundWorld->gainParms, snap );
	hardwareVoice->SetAir( airDB.value );
#endif
	//puncho - NPD: (D1) glide 2.5 kHz band excess in dB domain when s_occlusionEdge >= 1; value 0 keeps legacy filter glide
	const float minCutoffHz = Max( s_occlusionMinCutoff.GetFloat(), 20.0f );
	const bool edgeGlide = s_occlusionEdge.GetInteger() >= 1;
	if( edgeGlide )
	{
		if( !occlusionDb.valid && occlusion.valid && !snap )
		{
			occlusionDb.Snap( SndWall_DeltaDbFromOcc( occlusion.value ) );
		}
		const float occTargetDb = SndWall_DeltaDbFromOcc( occTarget );
		occlusionDb.Step( occTargetDb, soundWorld->gainAlpha, soundWorld->gainParms, snap );
		occlusion.value = SndWall_OccFromDeltaDb( occlusionDb.value, minCutoffHz );
		occlusion.valid = occlusionDb.valid;
	}
	else
	{
		occlusion.Step( occTarget, soundWorld->filterAlpha, soundWorld->filterParms, snap );
		occlusionDb.Invalidate();
	}
	hardwareVoice->SetOcclusion( occlusion.value );
#if defined( USE_SOUND_MIXER )
	//puncho start - CR3 r2 (AXCR-O-6, DR-777): D4 in spectrum. With the route legs on (s_occlusionRouteWalls, a baked map)
	// under the law the coupled send takes no filter from them: its own pole glides in dB domain as the dry's
	const bool spillPole = roomPath && roomRec.in.sameRoom && roomRec.law.energy && roomRec.law.spillZonePlus1 > 0;
	const bool coupledPole = energy && soundWorld->occlusion != NULL && ( ( s_occlusionRouteWalls.GetInteger() & 3 ) != 0 || spillPole );
	float coupledAirDb = 0.0f;
	if( coupledPole )
	{
		if( edgeGlide )
		{
			if( !coupledOcclusionDb.valid && coupledOcclusion.valid && !snap )
			{
				coupledOcclusionDb.Snap( SndWall_DeltaDbFromOcc( coupledOcclusion.value ) );
			}
			const float coupledTargetDb = SndWall_DeltaDbFromOcc( coupledTarget );
			coupledOcclusionDb.Step( coupledTargetDb, soundWorld->gainAlpha, soundWorld->gainParms, snap );
			coupledOcclusion.value = SndWall_OccFromDeltaDb( coupledOcclusionDb.value, minCutoffHz );
			coupledOcclusion.valid = coupledOcclusionDb.valid;
		}
		else
		{
			coupledOcclusion.Step( coupledTarget, soundWorld->filterAlpha, soundWorld->filterParms, snap );
			coupledOcclusionDb.Invalidate();
		}
		float coupledAirTargetDb = 0.0f;
		if( spillPole )
		{
			coupledAirTargetDb = ( float )SndDistance_AirLossDb( s_distanceAir.GetBool(), soundWorld->distanceLaw, global,
								 spillPathM > 0.0f, distance.nearM, spillPathM );
		}
		else
		{
			double coupledAirM = airPathM;
			const bool coupledAir = airDry ? SndDistance_AirPath( emitter->directDistance, routePathM, occluded, !routeNoPath, coupledAirM ) :
									airPath;
			coupledAirTargetDb = ( float )SndDistance_AirLossDb( s_distanceAir.GetBool(), soundWorld->distanceLaw, global || emitterIsListener,
								 coupledAir, distance.nearM, coupledAirM );
		}
		coupledAirDB.Step( coupledAirTargetDb, soundWorld->gainAlpha, soundWorld->gainParms, snap );
		coupledAirDb = coupledAirDB.value;
	}
	else
	{
		coupledOcclusion.Invalidate();
		coupledOcclusionDb.Invalidate();
		coupledAirDB.Invalidate();
	}
	hardwareVoice->SetCoupledPole( coupledPole, coupledOcclusion.value, coupledAirDb );
	//puncho end
#endif

	if( issueStart )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DL8b2 (AXDL8B1-1): the channel's phase to now (its emitter ticked it in this update: the tick adds nothing
		// then), which an energy-law start takes in place of the age at the latest pitch; the stock law keeps the age
		SndDistancePhase_Tick( phase, currentTime, currentTime - startTime, soundWorld->slowmoSpeed *
							   idMath::ClampFloat( 0.2f, 5.0f, timescale.GetFloat() ) );
		hardwareVoice->SetPhase( phase.ms );
#endif
		hardwareVoice->Start( startOffset, parms.soundShaderFlags | ( parms.shakes == 0.0f ? SSF_NO_FLICKER : 0 ) );
	}
	else
	{
		hardwareVoice->Update();
	}
#if defined( USE_SOUND_MIXER )
	//puncho - TE8: the note after the voice's Start or Update, so the voice the publication reads is the one this update set
	//puncho - CR3 r5 (AXG-C-1, DR-786): and only a voice that can still play: started (a voice allocated past its sample's end
	// never starts), and a one-shot inside its length (the channel lives 100 ms past it)
	if( sourceNoted && hardwareVoice->HasStarted() && ( IsLooping() || currentTime - startTime < leadinSample->LengthInMsec() ) )
	{
		sourceNote.voice = hardwareVoice;
		soundWorld->reverb.NoteSourceEcho( sourceNote );
	}
	//puncho start - NP0: (DR-799, print only) s_np0Trace 1: this positional channel's update as its voice took it, one line: the
	// listener and the areas, the rooms, the dry route, the dry's glide, filter, air and pan, the sends, the share and falls, the echo
	// weight, the TE8 note, the command. Nothing here runs at 0 but the test
	extern idCVar s_np0Trace;
	if( gated && s_np0Trace.GetInteger() == 1 && !global && !emitterIsListener )	//puncho - NPB: 2 prints the world lines alone
	{
		const sndVoiceCmd_t& np0Cmd = hardwareVoice->GetCommand();
		const idVec3 np0Pan = emitter->origin + offset;
		const idVec3& np0Fwd = soundWorld->listener.axis[0];
		const float np0Echo = ( emitter->roomPlace == roomRec.sourceZone ) ? soundWorld->reverb.ListenerEchoWeight( roomRec.sourceZone, emitter->directDistance ) : 0.0f;
		const float np0AirDb = ( float )SndDistance_AirLossDb( s_distanceAir.GetBool(), soundWorld->distanceLaw, false, airPath, distance.nearM, airPathM );
		common->Printf( "NP0 ch t %d ser %u e %d %s L %.2f %.2f %.2f yaw %.1f la %d sa %d ra %d rp %d sz %d P %d key %d nopath %d d %.3f p %.3f "
						"loss %.2f occ %.4f pathp %.3f pathloss %.2f pathocc %.4f wall %.2f %.4f to %.1f %.1f %.1f pan %.1f %.1f %.1f xt %.2f xv %.2f "
						"vol %.2f dry %.5f fc %.5f occt %.4f occv %.4f air %.2f room %d own %.5f cpl %.5f share %.4f win %.4f wt %.4f tp %.4f xc %.2f "
						"fcut %.4f cfcut %.4f gsh %d %.3f gfa %d %.3f gcf %d %.3f sg %.5f cg %.5f cfc %.5f cpole %d cpo %.4f cair %.2f w %.5f wq %d "	//puncho - NPB: w to 5 places (the gates' feed)
						"te8 %d %.5f %.2f m %.4f %.4f %.4f %.4f slots %u tap %u\n",
						currentTime, soundWorld->reverb.RoomSerial(), emitter->index, ( soundShader != NULL ) ? soundShader->GetName() : "",
						soundWorld->listener.pos.x, soundWorld->listener.pos.y, soundWorld->listener.pos.z, RAD2DEG( idMath::ATan( np0Fwd.y, np0Fwd.x ) ),
						soundWorld->listener.area, emitter->roomDryArea, emitter->roomArea, emitter->roomPlace, roomRec.sourceZone,
						soundWorld->reverb.PhysicalZone(), routeKey, routeNoPath ? 1 : 0, emitter->directDistance, routeM,
						routeLossDb, routeOcclusion, routePathM, routePathLossDb, routePathOcclusion, emitter->portalLossDb, emitter->portalOcclusion,
						routeTo.x, routeTo.y, routeTo.z, np0Pan.x, np0Pan.y, np0Pan.z, excessTargetDB, excessDB.value,
						volumeDB, np0Cmd.dryGain, np0Cmd.filterCoef, occTarget, occlusion.value, np0AirDb, roomPath ? 1 : 0, roomRec.out.sourceSend,
						roomRec.out.coupledSend, roomRec.in.coupled, roomRec.law.window, roomRec.law.target, roomRec.law.taperP, roomRec.law.coupledExcessDb,
						roomRec.law.fallCut, roomRec.law.coupledFallCut, roomShareDB.valid ? 1 : 0, roomShareDB.value, roomFallDB.valid ? 1 : 0,
						roomFallDB.value, roomCoupledFallDB.valid ? 1 : 0, roomCoupledFallDB.value, np0Cmd.sendGain, np0Cmd.coupledGain,
						np0Cmd.coupledFilterCoef, ( int )np0Cmd.coupledPole, coupledOcclusion.value, coupledAirDb, np0Echo, ( int )np0Cmd.echoWeight,
						sourceNoted ? 1 : 0, sourceNoted ? sourceNote.send : 0.0f, sourceNoted ? sourceNote.lossDb : 0.0f,
						np0Cmd.matrix[0][0], np0Cmd.matrix[0][1], np0Cmd.matrix[1][0], np0Cmd.matrix[1][1], ( unsigned int )np0Cmd.sendSlots,
						( unsigned int )np0Cmd.tap );
	}
	//puncho end
#endif
#if defined( USE_SOUND_MIXER ) && !defined( ID_RETAIL )
	if( gated )
	{
		CaptureRoomCommand();	//puncho - R3b2 (R-R3-36): the command as Start or Update left it, into stage 2's evidence
	}
#endif

	//puncho - R-E6-24: E6's own s_smoothLog row, after the voice update; SB3's acoustic V row is written at L1, not here.
	// The world opened the file for this update or left smoothLog NULL
	if( soundWorld->smoothLog != NULL )
	{
		extern idCVar s_volume_dB;
		const float masterDB = soundSystemLocal.muted ? DB_SILENCE : s_volume_dB.GetFloat();	//puncho - R-E6-24: the master has no ramp
		const int written = soundWorld->smoothLog->Printf( "%d,%.3f,%d,%.2f,%d,%d,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.4f,%.4f,%d,%d\n",
							currentTime, soundWorld->updateDtMs, soundWorld->listenerCutReasons, masterDB, emitter->index, logicalChannel,
							excessTargetDB, excessDB.value, volumeDB, offsetTarget.x, offsetTarget.y, offsetTarget.z, offset.x, offset.y, offset.z,
							occTarget, occlusion.value, soundWorld->listenerAreaHeld ? 1 : 0, soundWorld->listener.area );
		if( written <= 0 )
		{
			SmoothLog_WriteFailed();	// clears s_smoothLog and every world's smoothLog
		}
	}
}

/*
========================
idSoundChannel::UpdateHardware
========================
*/
void idSoundChannel::UpdateHardware( float volumeAdd, int currentTime )
{
	UpdateHardwareBody< false >( volumeAdd, currentTime );
}

/*
========================
idSoundChannel::UpdateHardwareGated

//puncho - SB3-K (R-SB3-22): the baked map's entry point
========================
*/
void idSoundChannel::UpdateHardwareGated( float volumeAdd, int currentTime )
{
	UpdateHardwareBody< true >( volumeAdd, currentTime );
}

#if defined( USE_SOUND_MIXER )
extern idCVar s_acousticRoomAperture;
extern idCVar s_acousticRoomGlideMs;	//puncho - DL5a (R-DL-8): the doorway's glide is the room role's

//puncho - DL5a (R-DL-8, R-DL-9): T( m ) alone, I T / I: 1 through the knee, 0 at or past E or for invalid geometry
static float Snd_RoomTaper( const sndDistanceResolved_t& c, const double m )
{
	sndDistanceEval_t e;
	if( !SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, c, m, false, e, false ) || e.exactZero )
	{
		return 0.0f;
	}
	const double taper = e.amplitude / SndDistanceRoute_Inverse( c, m );
	return ( float )( ( taper < 1.0 ) ? taper : 1.0 );
}

//puncho start - CR45 r1 (F1): one glide's update and the dB it plays. A FRESH value steps the glide (seeding one it does not hold); any
// other holds the value the glide holds, or with none plays for this update alone, the glide left empty so that the next FRESH value
// seeds it at once: no stale exit ever seeds a glide or moves one
static float Snd_RoomGlide( idSoundSmooth& glide, const float target, const bool fresh, const float alpha, const soundSmoothParms_t& parms )
{
	const int action = SndRoomGlide_Action( glide.valid, fresh );
	if( action == SND_ROOMGLIDE_STEP )
	{
		glide.Step( target, alpha, parms, false );
	}
	return ( action == SND_ROOMGLIDE_PLAY ) ? target : glide.value;
}
//puncho end

/*
========================
idSoundChannel::UpdateRoomSource

//puncho - R3b2 (R-R3-34, R-R3-35; C-R3-11): the one estimate of an eligible channel, after its hard gates and its dry
smoothing, from UpdateVolumeBody< true > on the room-source path (in reach or beyond it). The frozen input is R3b1's
law's; the reach goes to the collector before the estimate; the candidate once, before the world's sort. A global has
no zone and no wet; a channel beyond its own reach keeps its dry at -60 and takes straight -120, excess 0
========================
*/
void idSoundChannel::UpdateRoomSource( const sndRoomEmitterUpdate_t& room, const float dryDB, const float fadeDB, const float straightDB,
									   const bool global, const bool emitterIsListener, const int lateGate )
{
	idSoundWorldLocal* soundWorld = emitter->soundWorld;
	idSoundReverb& reverb = soundWorld->reverb;
	idSoundOcclusion* const occ = soundWorld->occlusion;
	sndRoomRecord_t& r = roomState.record;
	const unsigned int epoch = reverb.RoomSourceEpoch();	// the emitter's loop bound the channel to it (AXR3b2S-3)
	if( lateGate != SND_ROOMGATE_NONE )
	{
		SND_ROOM_GATE( lateGate );		// the reset record: key -999, zone -1, nothing estimated or registered
		return;
	}
	// R-R3-35: the per-channel range; a distance or range that is not finite counts as beyond it (no dry estimate)
	//puncho - DL4a (R-DL-6): under the law the reach is E, not maxDistance (the dry's exact 0 past it, the record's -120)
	const bool beyond = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK ) ?
						SndDistanceRoute_Beyond( global, emitterIsListener, emitter->directDistance, distance.reachM ) :
						SndRoomSource_Beyond( global, emitterIsListener, emitter->directDistance, parms.maxDistance );
	const int P = reverb.PhysicalZone();
	//puncho - DL5a (R-DL-8): under the law a source of unknown membership (no area, or an area in no zone) has no room:
	// it sends and registers nothing fresh, its dry kept. The stock law takes P for it
	const bool energy = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const int zone = ( global || ( energy && room.lookupFailed ) ) ? -1 : room.zone;
	float srcEarly, srcLate, lisEarly, lisLate;
	int srcKind;
	unsigned int srcIncarnation;
	//puncho - R3b2 round 3 (AXR3b2S-5): RoomLevels' terms with their provenance, before the preparation's B1 refresh
	const bool srcLevels = reverb.RoomLevelSource( zone, srcEarly, srcLate, srcKind, srcIncarnation );	// false writes zeros
	reverb.RoomLevels( P, lisEarly, lisLate );
	bool earlyOffset = false, lateOffset = false, actual = false;
	const bool srcActual = srcLevels && reverb.RoomLevelFlags( zone, earlyOffset, lateOffset, actual ) && actual;
	sndRoomSendIn_t& in = r.in;
	in.preCushionDb = dryDB;	//puncho - R3b2 round 2 (AXR3b2S-4): the dry this update leaves, frozen before the estimate
	in.fadeDb = fadeDB;
	in.straightDb = beyond ? SND_ROOMSEND_BEYOND_DB : straightDB;
	in.excessDb = beyond ? 0.0f : excessDB.value;
	in.k = s_acousticReverbSendDistance.GetFloat();
	in.coupled = s_acousticRoomCoupled.GetFloat();
	in.send = s_acousticReverbSend.GetFloat();
	in.irSource = srcEarly + srcLate;
	in.irListener = lisEarly + lisLate;
	const int spillZone = ( energy && reverb.SpillOn() && zone >= 0 && zone == P && !global ) ? reverb.SpillRoom() : -1;
	const bool spillActive = ( spillZone >= 0 );
	if( spillActive )
	{
		float spillEarly = 0.0f, spillLate = 0.0f;
		reverb.RoomLevels( spillZone, spillEarly, spillLate );
		in.irListener = ( spillEarly + spillLate ) * reverb.SpillRouteEnergy();
	}
	//puncho - R3b2 round 3 (AXR3b2S2-1): a zone the last preparation's shadow pass resolved takes that pass's energy,
	// any other its live track's as before (SndRoomShadow_Energy). Round 4 (AXR3b2S3-1): P takes ZoneRouteEnergy's 1
	in.routeEnergy = 0.0f;
	if( zone >= 0 )
	{
		const float trackEnergy = reverb.ZoneRouteEnergy( zone );
		in.routeEnergy = ( occ != NULL ) ? occ->ZoneShadowEnergy( zone, P, trackEnergy ) : trackEnergy;
		// Match the doorway level blend lerp(route, 1, e_z) that the reverb slot actually plays near doorways.
		if( energy && reverb.PlaceOn() && zone != P && in.routeEnergy < 1.0f )
		{
			const float e = reverb.RoomPlaceWeight( zone );
			if( e > 0.0f )
			{
				const float a = sqrtf( idMath::ClampFloat( 0.0f, 1.0f, in.routeEnergy ) );
				const float b = a + ( 1.0f - a ) * Min( e, 1.0f );
				in.routeEnergy = b * b;
			}
		}
	}
	in.global = global;
	in.unclamped = ( parms.soundShaderFlags & SSF_UNCLAMPED ) != 0;
	in.sameRoom = ( zone >= 0 && zone == P );
	in.beyondReach = beyond;
	sndRoomCouple_t couple;		//puncho - CR45: this update's share and falls, kind -1 when none was made (the capture's)
	couple.fallDb = 0.0f;
	couple.share = -1.0f;
	couple.coupledFallDb = 0.0f;
	couple.rM = 0.0f;
	couple.kind = -1;
	//puncho start - DL5a (R-DL-8, R-DL-9): the law's room inputs (SndRoomLaw_*). The window: 1 in P at every distance
	// (past E too), T( d ) in a foreign room (SndRoomLaw_Beyond's radial test), 0 with no room; a doorway holds and
	// glides it while the channel keeps the room-path voice it was published to (SndRoomLaw_Window; no cut or arm). The
	// coupled path, to a distinct P only: T( p ) on a valid path short of E, and its excess with doors apart from the
	// dry's re-entry; an excess not a number or above 0 sends no coupled. DL4's dry terms are read here, never changed
	//puncho - DL5a r2 (AXDL5A-1 to AXDL5A-4, AXDL4R-4): the window on the channel's own roomWindow, advanced each serial
	// with or without a voice and seeded only from a routed publication; xC the valid physical path excess (pathExcessDB);
	// the coupled path only from the dry's route out of the verified source area
	bool placeFolded = false;		//puncho - NPB: (B5) the coupled tap's 1 - e_z carried by the path excess' glide below
	if( energy )
	{
		if( !distanceResolved )
		{
			ResolveDistance();
		}
		const bool bypass = global || emitterIsListener;
		const bool occluded = !bypass && ( parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
		const double dM = emitter->directDistance;
		const bool own = ( zone >= 0 && zone == P );
		//puncho start - DL5a r3 (AXDL5AR-1, AXDL5AR-2): the coupled path is the dry's route when that left the verified
		// source area (SndRoomLaw_PathSource), else for a foreign room the channel's own pick out of that area on the
		// listener's flood (PickFrom, its miss no path); the dry is kept either way. The physical excess is stepped here
		// only, from this observation, gliding only on consecutive ones from one endpoint (SndRoomLaw_PathNext)
		const int pathSource = SndRoomLaw_PathSource( occluded, emitter->roomDryArea, emitter->roomArea, zone >= 0 && !own && !bypass );
		//puncho - CR3 r1 (AXCR-O-1, CR3-DESIGN D4, DR-770): what enters his room through the doorway is the source room's
		// sound, not the ray under a wall inside either room: the route picked without the legs' loss, its p and its loss
		// (routeM and routeLossDb wherever no leg was charged)
		double pM = occluded ? ( double )routePathM : dM;
		bool pathRouted = !occluded || !routeNoPath;
		float pathLossDb = routePathLossDb;
		if( pathSource == SND_ROOMLAW_PATH_RESOLVE )
		{
			pathRouted = false;
			sndDistanceRoutePick_t pick;
			if( Snd_RoomPathPick( *this, pick ) )	//puncho - DL7 r2 (AXDL7-2): the call H1's air makes again
			{
				pathRouted = ( pick.best >= 0 );
				pM = pathRouted ? ( double )pick.distM : dM;
				pathLossDb = pick.lossDb;
			}
		}
		const bool pathCut = SndDistanceRoute_Cut( distance, dM, pM, occluded, pathRouted, pathLossDb );
		const bool pathObserved = ( pathSource != SND_ROOMLAW_PATH_NONE ) && SndRoomLaw_PathObserved( !bypass, pathCut );
		const int pathEnd = ( pathSource == SND_ROOMLAW_PATH_RESOLVE ) ? emitter->roomArea : emitter->roomDryArea;
		const int destRoom = spillActive ? spillZone : ( !own ? P : -1 );
		// Listener-own doorway swap (A -> B): own switches A -> B while spill switches B -> A; carry both smoothly.
		const bool listenerSwap = emitterIsListener && spillActive && !soundWorld->listenerCut && !soundWorld->smoothSnap &&
								  !reverb.armThisUpdate && !reverb.SpillFlippedThisUpdate() &&
								  roomCoupledDest == P && spillZone == roomCoupleZone &&
								  roomCoupleZone >= 0 && roomCoupleZone != P &&
								  roomCoupleSerial != 0 && roomCoupleSerial + 1u == reverb.RoomSerial() &&
								  roomCoupleEpoch == epoch;
		const float prevShareVal = ( listenerSwap && roomShareDB.valid )
								   ? Min( 1.0f - SndRoomGain_Cut( roomCoupleMemo[SND_ROOMMEMO_SHARE], Min( roomShareDB.value, 0.0f ) ), 1.0f )
								   : 0.0f;
		const bool prevWinNext = listenerSwap && epoch != 0 && roomWindow.epoch == epoch &&
								 reverb.RoomSerial() != 0 && roomWindow.serial + 1u == reverb.RoomSerial() &&
								 roomWindow.zone == spillZone && SndRoomSend_Unit( roomWindow.value );
		const float prevWinVal = prevWinNext ? roomWindow.value : 0.0f;
		const bool prevWinCarrying = prevWinNext && ( roomWindow.flags & SND_ROOMLAW_CARRYING ) != 0;
		const bool prevWinNoted = prevWinNext && ( roomWindow.flags & SND_ROOMLAW_NOTED ) != 0;
		// Spill continuity holds when staying on the same coupled destination (including A <-> B doorway crossing)
		// with consecutive serial and same epoch, even for emitterIsListener or beyondEmitter where pathObserved is false.
		const bool spillCont = spillActive && !soundWorld->smoothSnap && !reverb.armThisUpdate && !reverb.SpillFlippedThisUpdate() &&
							   roomCoupledDest == spillZone &&
							   pathSeen.serial != 0 && pathSeen.serial + 1u == reverb.RoomSerial() &&
							   pathSeen.epoch == epoch;
		const bool spillSwitched = spillActive && !spillCont;
		if( spillActive )
		{
			if( spillSwitched )
			{
				pathExcessDB.Invalidate();
				roomShareDB.Invalidate();
				roomCoupledFallDB.Invalidate();
				coupledOcclusion.Invalidate();
				coupledOcclusionDb.Invalidate();
				coupledAirDB.Invalidate();
			}
			pathSeen.serial = reverb.RoomSerial();
			pathSeen.epoch = epoch;
			pathSeen.area = pathObserved ? pathEnd : -1;
		}
		else
		{
			const bool pathNext = SndRoomLaw_PathNext( pathSeen, pathObserved, reverb.RoomSerial(), epoch, pathEnd );
			const bool destSwitched = ( destRoom >= 0 && roomCoupledDest != destRoom );
			if( !pathNext || destSwitched )
			{
				pathExcessDB.Invalidate();
			}
			if( destSwitched )
			{
				roomShareDB.Invalidate();
				roomCoupledFallDB.Invalidate();
				coupledOcclusion.Invalidate();
				coupledOcclusionDb.Invalidate();
				coupledAirDB.Invalidate();
			}
		}
		//puncho - NPB: (B5, DX-DOOR's D1; DR-808 2) under s_acousticPlace a foreign room's ( 1 - e_z ) is the coupled excess' too, on a
		// glide of its own after the CR45 parts below (this glide is the switch 0's again: on it the two stacked past 1 dB an update)
		const bool placeFold = reverb.PlaceOn() && zone >= 0 && !bypass && occluded;
		// Coupled room energy carries physical doorway/bend transmission loss (-pathLossDb), NOT dry's I(p)/I(d) = d/p ratio.
		const float coupledTargetDb = occluded ? idMath::ClampFloat( -120.0f, 0.0f, -pathLossDb ) : 0.0f;
		if( spillActive )
		{
			//puncho - NPE: own-room spill carries the opening's door loss (never same-room wall occlusion)
			const bool applyDoor = ( parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
			const float spillDoorDb = applyDoor ? idMath::ClampFloat( -120.0f, 0.0f, -reverb.SpillDoorLossDb() ) : 0.0f;
			pathExcessDB.Step( spillDoorDb, soundWorld->gainAlpha, soundWorld->gainParms, soundWorld->smoothSnap || spillSwitched );
		}
		else if( pathObserved )
		{
			pathExcessDB.Step( coupledTargetDb, soundWorld->gainAlpha, soundWorld->gainParms, soundWorld->smoothSnap );
		}
		placeFolded = placeFold;
		//puncho end
		sndRoomLawReach_t lawReach;
		SndRoomLaw_Beyond( bypass, dM, pM, pathRouted, distance.reachM, lawReach );
		const float taperD = ( zone >= 0 && !own && !bypass && !lawReach.foreign ) ? Snd_RoomTaper( distance, dM ) : 0.0f;
		float target = SndRoomLaw_Target( zone >= 0, own, bypass, lawReach.foreign, taperD );
		//puncho - NPB: (B5, DX-DOOR's D2) under s_acousticPlace a foreign room's window is lerp( T( d ), 1, e_z ): within 1.5 m of
		// the opening between it and P the sound rings in its own room as P's would. e_z itself: the window glides to its target as
		// it does at 0 (a glided e lagged the walk by up to 80 updates, the window still shut as P changed)
		if( reverb.PlaceOn() && zone >= 0 && !own && !bypass )
		{
			target += ( 1.0f - target ) * reverb.RoomPlaceWeight( zone );
		}
		const float glideMs = s_acousticRoomGlideMs.GetFloat();
		const float step = ( glideMs > 0.0f && reverb.dtMs >= 0.0f ) ? reverb.dtMs / glideMs : 1.0f;
		const unsigned int serial = reverb.RoomSerial();
		const bool live = !soundWorld->listenerCut && !reverb.armThisUpdate;
		unsigned int generation = 0;
		const bool published = hardwareVoice != NULL && hardwareVoice->RoomMode() && serial > 1 &&
							   Mixer_RoomWindowPublished( hardwareVoice, zone, epoch, serial - 1, generation );
		const float xC = spillActive ? ( pathExcessDB.valid ? Min( pathExcessDB.value, 0.0f ) : 0.0f ) :
						 ( occluded ? Min( pathExcessDB.value, 0.0f ) : 0.0f );
		//puncho - DL5a r3 (AXDL5AR-1): valid when this update observed the path from its source (the dry's or PickFrom's)
		const bool xValid = spillActive ? ( SndRoomSend_Finite( xC ) && xC <= 0.0f ) :
							( ( !occluded || ( pathObserved && pathExcessDB.valid ) ) && SndRoomSend_Finite( xC ) && xC <= 0.0f );
		sndRoomLawIn_t& law = r.law;
		law.energy = true;
		law.spillZonePlus1 = spillActive ? ( short )( spillZone + 1 ) : 0;
		law.target = target;
		if( listenerSwap && prevShareVal > 0.0f && prevShareVal < target )
		{
			unsigned int genOld = 0;
			const bool publishedOld = hardwareVoice != NULL && hardwareVoice->RoomMode() && serial > 1 &&
									  Mixer_RoomWindowPublished( hardwareVoice, spillZone, epoch, serial - 1, genOld );
			if( prevWinCarrying || ( publishedOld && prevWinNoted ) )
			{
				law.window = SndRoomLaw_WindowSwap( roomWindow, prevShareVal, target, zone, epoch, serial );
			}
			else
			{
				law.window = SndRoomLaw_Window( roomWindow, own, target, zone, epoch, serial, live, published, step );
			}
		}
		else
		{
			law.window = SndRoomLaw_Window( roomWindow, own, target, zone, epoch, serial, live, published, step );
		}
		law.flags = ( unsigned char )( roomWindow.flags | ( published ? SND_ROOMLAW_PUBLISHED : 0 ) );
		sndRoomCouple_t spillCouple;
		memset( &spillCouple, 0, sizeof( spillCouple ) );
		spillCouple.share = -1.0f;
		spillCouple.kind = -1;
		if( spillActive )
		{
			const idVec3 spillOrigin = emitterIsListener ? soundWorld->listener.pos : emitter->origin;
			reverb.RoomSpillCouple( spillOrigin, roomCoupleMemo[SND_ROOMMEMO_ZONE], spillCouple, spillPathM );
			law.taperP = ( xValid && SndRoomSend_Finite( spillPathM ) && spillPathM < distance.reachM ) ? Snd_RoomTaper( distance, spillPathM ) : 0.0f;
		}
		else
		{
			spillPathM = 0.0f;
			law.taperP = ( zone >= 0 && !own && !lawReach.coupled && xValid ) ? Snd_RoomTaper( distance, pM ) : 0.0f;
		}
		law.coupledExcessDb = xValid ? xC : 0.0f;
		//puncho start - CR45 (CR4, CR5; R2, R4, R5, DR-794): the doorway's share and the fall inside a room, by this update's
		// latched switches, after the window and never in it: the share where it can play (a foreign room or NPE spill, T( p ) above 0),
		// the source tap's fall where its window is above 0, the coupled tap's fall with the share
		const bool shareLaw = reverb.RoomCoupleLaw() != 0;
		const bool fallOn = reverb.RoomFallScale() > 0.0f;
		const bool wantShare = ( shareLaw || fallOn ) && zone >= 0 && ( ( !own && !bypass ) || spillActive ) && law.taperP > 0.0f;
		const bool wantFall = fallOn && zone >= 0 && !bypass && law.window > 0.0f;
		if( ( wantShare || wantFall ) && SndRoomGlide_Snap( soundWorld->smoothSnap || reverb.armThisUpdate, roomCoupleSerial, serial, roomCoupleEpoch,
				epoch, roomCoupleZone, zone ) )
		{
			roomFallDB.Invalidate();
			roomShareDB.Invalidate();
			roomCoupledFallDB.Invalidate();
		}
		if( listenerSwap && wantShare && shareLaw && prevWinVal > 0.0f && SndRoomSend_Unit( prevWinVal ) )
		{
			roomShareDB.Snap( SndRoomGain_Db( roomShareLog, prevWinVal ) );
		}
		if( wantShare || wantFall )
		{
			reverb.RoomCouple( zone, own, emitter->origin, ( float )dM, wantShare && !spillActive, roomCoupleMemo[SND_ROOMMEMO_ZONE], couple );
			const sndRoomCouple_t& cShare = spillActive ? spillCouple : couple;
			const bool freshFall = ( couple.kind == SND_ROOMEXIT_FRESH );
			const bool freshShare = ( cShare.kind == SND_ROOMEXIT_FRESH );
			if( wantFall )
			{
				const float db = Snd_RoomGlide( roomFallDB, couple.fallDb, freshFall, soundWorld->gainAlpha, soundWorld->gainParms );
				law.fallCut = SndRoomGain_Cut( roomCoupleMemo[SND_ROOMMEMO_FALL], Min( db, 0.0f ) );
			}
			if( wantShare && shareLaw && cShare.share > 0.0f )
			{
				const int action = SndRoomGlide_Action( roomShareDB.valid, freshShare );
				if( action == SND_ROOMGLIDE_PLAY )
				{
					in.coupled = Min( cShare.share, 1.0f );
				}
				else
				{
					if( action == SND_ROOMGLIDE_STEP )
					{
						roomShareDB.Step( SndRoomGain_Db( roomShareLog, cShare.share ), soundWorld->gainAlpha, soundWorld->gainParms, false );
					}
					in.coupled = Min( 1.0f - SndRoomGain_Cut( roomCoupleMemo[SND_ROOMMEMO_SHARE], Min( roomShareDB.value, 0.0f ) ), 1.0f );
				}
			}
			else if( wantShare && shareLaw )
			{
				in.coupled = 0.0f;
			}
			if( wantShare && fallOn )
			{
				const float db = Snd_RoomGlide( roomCoupledFallDB, cShare.coupledFallDb, freshShare, soundWorld->gainAlpha, soundWorld->gainParms );
				law.coupledFallCut = SndRoomGain_Cut( roomCoupleMemo[SND_ROOMMEMO_COUPLED], Min( db, 0.0f ) );
			}
			if( spillActive )
			{
				couple.share = cShare.share;
				couple.coupledFallDb = cShare.coupledFallDb;
			}
			roomCoupleSerial = serial;
			roomCoupleEpoch = epoch;
			roomCoupleZone = zone;
		}
		roomCoupledDest = destRoom;
		//puncho end
		if( !wantFall )
		{
			roomFallDB.Invalidate();
		}
		if( !wantShare || !shareLaw || !( couple.share > 0.0f ) )
		{
			roomShareDB.Invalidate();
		}
		if( !wantShare || !fallOn )
		{
			roomCoupledFallDB.Invalidate();
		}
		//puncho end
		//puncho start - NPB: (B5, DX-DOOR's D1; DR-808 2) the coupled tap's ( 1 - e_z ) in dB (snd_local.h's placeOffDb), added to the
		// coupled excess the law reads (both at most 0). Its step is the gain set's, cut so that with the move of the send's other parts
		// this update (the share, the path excess, the taper, the coupled fall: their dB against the last step's) the coupled send moves
		// at most 1 dB; none when they alone move more. A cut, the arm, a first step, a gap, a new epoch or zone: on its target at once.
		// P's own sounds too (their 1 - e is 0: -40.5 dB), so a sound that becomes foreign as P changes starts its coupled tap from silence
		//puncho - NPB r1: (AXNPB-C-3, -N-3) the 1 - e_z factor multiplies the coupled share (in.coupled) after the law's clamp, no longer
		// added to the coupled excess under it: on a clamped shader over 0 dB ( gDb + xC > 0, a +12 dB sound) the clamp at 1 swallowed
		// up to gDb of the fold, so the coupled send held at 1 while the sound's own window rose with e_z, its ring counted twice beside
		// the doorway; and at or under -40 dB the send is 0 (PlaceGainOfDb), not the 1 % the excess leaked. The other parts' measure
		// takes the clamped level too, so the glide's cap sees what plays
		if( placeFold )
		{
			const float offTargetDb = reverb.RoomPlaceOffDb( zone );
			const float clampedLevel = SndRoomLaw_Clamp( SndRoomSend_L( in.fadeDb + law.coupledExcessDb ), in.unclamped );
			const bool otherOk = law.taperP > 0.0f && in.coupled > 0.0f && law.coupledFallCut < 1.0f && clampedLevel > 0.0f;
			const float otherDb = otherOk ? 20.0f * log10f( in.coupled * law.taperP * ( 1.0f - law.coupledFallCut ) * clampedLevel ) : 0.0f;
			if( SndRoomGlide_Snap( soundWorld->smoothSnap || reverb.armThisUpdate || reverb.SpillFlippedThisUpdate(), placeOffSerial, serial, placeOffEpoch, epoch, placeOffZone, zone ) )
			{
				placeOffDb = offTargetDb;
			}
			else
			{
				const float maxStep = soundWorld->gainParms.maxStep;
				float up = maxStep, down = maxStep;
				if( otherOk && placeOtherValid && SndRoomSend_Finite( otherDb - placeOtherDb ) )
				{
					const float moved = otherDb - placeOtherDb;
					up = Max( 0.0f, Min( maxStep, SND_ROOM_PLACE_MOVE_DB - moved ) );
					down = Max( 0.0f, Min( maxStep, SND_ROOM_PLACE_MOVE_DB + moved ) );
				}
				placeOffDb = ( offTargetDb > placeOffDb ) ? Min( placeOffDb + up, offTargetDb ) : Max( placeOffDb - down, offTargetDb );
			}
			placeOtherDb = otherDb;
			placeOtherValid = otherOk;
			placeOffSerial = serial;
			placeOffEpoch = epoch;
			placeOffZone = zone;
			in.coupled *= idSoundReverb::PlaceGainOfDb( placeOffDb );	//puncho - NPB r1: after the clamp, muted at -40 dB
		}
		else
		{
			placeOffSerial = 0;		// forgotten: the next fold starts on its target
		}
		//puncho end
	}
	//puncho end
	if( !energy )
	{
		roomCoupledDest = -1;
	}
	//puncho - NPB: (B5, DX-DOOR's D1) under s_acousticPlace the coupled send of a room that is not P takes ( 1 - e_z )
	// (or 1 - e_z * (1 - g_z) under NPE, also applied on spillActive for SSF_NO_OCCLUSION continuity across A <-> B).
	if( reverb.PlaceOn() && zone >= 0 && ( zone != P || spillActive ) && !global && !emitterIsListener && !placeFolded )
	{
		in.coupled *= reverb.RoomPlaceGlidedOff( zone );		// 1 - e_z (or 1 - e_z*(1-g_z)), glided
	}
	// R-R3-40: the audibility reach of this source's wet, registered whatever it is (P: no search, route 1). H1's add is
	// exactly 0 today (snd_world.cpp calls UpdateHardwareGated( 0.0f )); an unbuilt level or a possible negative loss
	// gives the map's reach, never a guessed silence
	sndRoomWetBoundIn_t bound;
	memset( &bound, 0, sizeof( bound ) );
	sndRoomWetBoundOut_t reach;
	memset( &reach, 0, sizeof( reach ) );
	if( zone >= 0 && occ != NULL )
	{
		const float aperture = s_acousticRoomAperture.GetFloat();
		bound.fadeDb = fadeDB;
		bound.addMaxDb = 0.0f;
		bound.pathDb = beyond ? SND_ROOMSEND_BEYOND_DB : ( in.straightDb + in.excessDb );
		bound.k = in.k;
		bound.send = in.send;
		bound.sourceEnergy = in.irSource;
		bound.heldRoute = in.routeEnergy;
		bound.aperture = ( SndRoomSend_Finite( aperture ) && aperture >= 0.0f ) ? aperture : 1.0f;	// R-R3-2's sanitized aperture
		bound.maxPortalM2 = reverb.RoomMaxPortalM2();
		bound.mapReach = room.mapReach;		//puncho - R3b2 round 2 (AXR3b2S-9): RoomMapReach once an emitter update
		bound.unclamped = in.unclamped;
		bound.upperKnown = srcActual && !energy;	//puncho - DL5a (R-DL-9): under the law the map's reach, no W-only bound
		bound.lossNonnegative = occ->RouteLossNonnegative();
		occ->CollectRoomSource( zone, bound, zone != P, reach );
	}
	//puncho - DL5a (R-DL-8, R-DL-9): the law's estimate from its frozen inputs; the stock law's as before
	spillWetPower = 0.0f;
	spillRefused = false;
	if( r.law.energy )
	{
		SndRoomLaw_Estimate( in, r.law, r.estimate, &spillWetPower );
		// Enforce the engine's own audibility floor on spill candidates so inaudible shut-door rooms never become FED or evict ringing tails.
		if( !( spillWetPower > ( float )SND_ROOMWET_FLOOR_POWER ) )
		{
			spillWetPower = 0.0f;
		}
	}
	else
	{
		SndRoomSend_Estimate( in, r.estimate );
	}
	r.roomSerial = reverb.RoomSerial();
	r.sourceEpoch = epoch;
	r.sourceZone = zone;
	r.sourceArea = global ? -1 : ( emitterIsListener ? soundWorld->listener.area : emitter->roomArea );
	r.eligible = 1;
	r.beyondReach = beyond ? 1 : 0;
	SND_ROOM_GATE( SND_ROOMGATE_ELIGIBLE );
	// an invalid wet input gives no contribution (its power is 0): it is not offered. pad holds the capture's reject
	// reason: 0 added, 1 refused by the sums, 2 not offered (global, no zone, invalid estimate)
	r.pad = 2;
	if( zone >= 0 && r.estimate.valid )
	{
		r.pad = reverb.AddRoomCandidate( r.roomSerial, zone, r.estimate.sourceWetPower ) ? 0 : 1;
		//puncho - NPE: feed own-room spill energy into the spill neighbour's candidate sum so an empty hall loads & rings
		if( r.law.energy && r.law.spillZonePlus1 > 0 && spillWetPower > 0.0f )
		{
			spillRefused = !reverb.AddRoomCandidate( r.roomSerial, ( int )r.law.spillZonePlus1 - 1, spillWetPower );
		}
	}
	CaptureRoomSource( room, ( zone >= 0 ) ? &bound : NULL, ( zone >= 0 ) ? &reach : NULL );
	//puncho - R3b2 round 2 (AXR3b2S-5): the source IR's provenance, frozen with its terms and the estimate. Round 3:
	// the two terms the estimate summed, the cache's kind and incarnation (RoomLevelSource); -1 both with no levels
	if( roomCap != NULL && roomCapSerial == reverb.RoomSerial() )
	{
		roomCap->i[RSC_I_IR_VALID] = srcLevels ? 1 : 0;
		roomCap->i[RSC_I_IR_ACTUAL] = srcActual ? 1 : 0;
		roomCap->i[RSC_I_IR_KIND] = srcLevels ? srcKind : -1;
		roomCap->i[RSC_I_IR_INCARNATION] = srcLevels ? ( int )srcIncarnation : -1;
		roomCap->f[RSC_F_IR_EARLY] = srcEarly;
		roomCap->f[RSC_F_IR_LATE] = srcLate;
		roomCap->i[RSC_I_IR_EARLY_OFFSET] = ( srcLevels && earlyOffset ) ? 1 : 0;
		roomCap->i[RSC_I_IR_LATE_OFFSET] = ( srcLevels && lateOffset ) ? 1 : 0;
		//puncho - CR45 (R14): the share (law 1's as glided, -1 the fixed one), the falls and r it took and the exit it read
		// (-1 none made), only while a switch is on, so both off capture as build 185
		if( r.law.energy && ( reverb.RoomCoupleLaw() != 0 || reverb.RoomFallScale() > 0.0f ) )
		{
			roomCap->f[RSC_F_CR45_SHARE] = ( reverb.RoomCoupleLaw() != 0 ) ? in.coupled : -1.0f;
			//puncho - CR45 r1 (F3): the dB each applied cut was made from (its memo's), 0 with none
			roomCap->f[RSC_F_CR45_FALL] = ( r.law.fallCut > 0.0f ) ? roomCoupleMemo[SND_ROOMMEMO_FALL].db : 0.0f;
			roomCap->f[RSC_F_CR45_COUPLED_FALL] = ( r.law.coupledFallCut > 0.0f ) ? roomCoupleMemo[SND_ROOMMEMO_COUPLED].db : 0.0f;
			roomCap->f[RSC_F_CR45_R] = couple.rM;
			roomCap->f[RSC_F_CR45_KIND] = ( float )couple.kind;
		}
	}
}

//puncho - R3b2 round 2 (AXR3b2S-3): the channel bound to the epoch on every attached update, gated or not, capture on
// or off: the first binds it, a later epoch transition takes one new lifetime id; epoch 0 (exhausted) binds nothing
void idSoundChannel::BindRoomIdentity( const unsigned int epoch )
{
	if( epoch != 0 && SndRoomIdentity_Bind( roomState.identityEpoch, epoch ) )
	{
		roomState.channelId = idSoundReverb::NextRoomChannelId();
	}
}

/*
========================
idSoundChannel::UpdateRoomSends

//puncho - R3b2 (R-R3-36): H1, after the cushion, with the world's add: the stored estimate evaluated, never estimated
again. Only a record eligible in this serial and epoch; any other keeps the zero sends H1's entry wrote. The voice does
not take them in this stage
========================
*/
void idSoundChannel::UpdateRoomSends( const float volumeAdd )
{
	sndRoomRecord_t& r = roomState.record;
	const idSoundReverb& reverb = emitter->soundWorld->reverb;
	if( r.eligible == 0 || r.sourceEpoch == 0 || r.sourceEpoch != reverb.RoomSourceEpoch() || r.roomSerial != reverb.RoomSerial() )
	{
		return;
	}
	//puncho - DL5a (R-DL-8, R-DL-9): the law's evaluation with its frozen window and coupled path; the stock law's as before
	if( r.law.energy )
	{
		SndRoomLaw_Evaluate( r.in, r.law, r.estimate, volumeDB, volumeAdd, r.out );
	}
	else
	{
		SndRoomSend_Evaluate( r.in, r.estimate, volumeDB, volumeAdd, r.out );
	}
	if( roomCap != NULL && roomCapSerial == reverb.RoomSerial() && reverb.RoomCaptureEnabled() )
	{
		sndRoomCapCand_t& c = *roomCap;
		c.i[RSC_I_HAS_EVAL] = 1;
		c.i[RSC_I_PUBLISH_VALID] = r.out.publishValid ? 1 : 0;
		c.f[RSC_F_POST_CUSHION] = volumeDB;
		c.f[RSC_F_VOLUME_ADD] = volumeAdd;
		c.f[RSC_F_OUT_KEY] = r.out.keyDb;
		c.f[RSC_F_OUT_W] = r.out.w;
		c.f[RSC_F_OUT_SOURCE] = r.out.sourceSend;
		c.f[RSC_F_OUT_COUPLED] = r.out.coupledSend;
		c.f[RSC_F_OUT_POWER] = r.out.sourceWetPower;
		c.f[RSC_F_OUT_DRY] = r.out.dryGain;
	}
}

/*
========================
idSoundChannel::CaptureRoomSource

//puncho - R3b2 (R-R3-37): this update's candidate record on the room-source path, once a channel and serial: identity,
gate, raw distances and flags, area and lookup, the reach's inputs and result (bound NULL: none), the law's input and
its estimate. R3b3 appends admission and its commands. A full capture marks itself truncated; playback is untouched
========================
*/
void idSoundChannel::CaptureRoomSource( const sndRoomEmitterUpdate_t& room, const sndRoomWetBoundIn_t* bound,
										const sndRoomWetBoundOut_t* reach )
{
	idSoundReverb& reverb = emitter->soundWorld->reverb;
	const unsigned int serial = reverb.RoomSerial();
	if( !room.arm || serial == 0 || !reverb.RoomCaptureEnabled() || ( roomCap != NULL && roomCapSerial == serial ) )
	{
		return;
	}
	//puncho - R3b2 round 2 (AXR3b2S-3, AXR3b2S-5): appended only to the snapshot this serial and epoch opened, whose
	// stage the reverb set at its opening; the channel was bound to the epoch by the emitter's loop
	sndRoomCapHead_t* head = reverb.RoomCaptureHead();
	if( head == NULL || head->u[RSH_U_ROOM_SERIAL] != serial || head->u[RSH_U_SOURCE_EPOCH] != reverb.RoomSourceEpoch() )
	{
		return;
	}
	roomCap = reverb.AppendRoomCaptureCandidate();
	roomCapSerial = serial;
	if( roomCap == NULL )
	{
		return;
	}
	//puncho - R3b2 round 2 (AXR3b2S-6): an exhausted lifetime id (0) is no identity: the snapshot's link epoch 0 makes
	// the reader refuse it whole, and the console says why once a snapshot
	if( ( emitter->roomEmitterId == 0 || roomState.channelId == 0 ) && head->u[RSH_U_LINK_EPOCH] != 0 )
	{
		head->u[RSH_U_LINK_EPOCH] = 0;
		common->Warning( "room sends capture: a lifetime id is exhausted (emitter %llu, channel %llu); serial %u's snapshot is invalid",
						 ( unsigned long long )emitter->roomEmitterId, ( unsigned long long )roomState.channelId, serial );
	}
	const sndRoomRecord_t& r = roomState.record;
	const bool own = ( emitter->emitterId == emitter->soundWorld->listener.id );
	sndRoomCapCand_t& c = *roomCap;
	c.u[RSC_U_SOURCE_EPOCH] = reverb.RoomSourceEpoch();
	c.u[RSC_U_EMITTER_ID] = emitter->roomEmitterId;
	c.u[RSC_U_CHANNEL_ID] = roomState.channelId;
	c.u[RSC_U_ROOM_SERIAL] = serial;
	c.u[RSC_U_MAP_SERIAL] = head->u[RSH_U_MAP_SERIAL];		// 0 until the preparation writes the head's (Requests)
	c.i[RSC_I_START_TIME] = startTime;
	c.i[RSC_I_GATE_REASON] = r.gateReason;
	c.i[RSC_I_GLOBAL] = ( parms.soundShaderFlags & SSF_GLOBAL ) != 0 ? 1 : 0;
	c.i[RSC_I_UNCLAMPED] = ( parms.soundShaderFlags & SSF_UNCLAMPED ) != 0 ? 1 : 0;
	c.i[RSC_I_SAME_ROOM] = r.in.sameRoom ? 1 : 0;
	c.i[RSC_I_BEYOND_REACH] = r.beyondReach;
	c.i[RSC_I_LISTENER_OWN] = own ? 1 : 0;
	c.i[RSC_I_AREA] = r.sourceArea;
	c.i[RSC_I_LOOKUP] = room.lookups | ( room.lookupFailed ? 0x100 : 0 );	// calls; 0x100 fell back to P
	c.i[RSC_I_SOURCE_ZONE] = r.sourceZone;
	c.i[RSC_I_REJECT_REASON] = ( r.eligible != 0 ) ? r.pad : 3;		// 3: hard-gated, never offered
	c.i[RSC_I_ESTIMATE_VALID] = r.estimate.valid ? 1 : 0;
	c.i[RSC_I_HAS_LAW] = r.eligible;
	c.f[RSC_F_DISTANCE] = emitter->directDistance;
	c.f[RSC_F_MIN_DISTANCE] = parms.minDistance;
	c.f[RSC_F_MAX_DISTANCE] = parms.maxDistance;
	c.f[RSC_F_PRE_CUSHION] = r.in.preCushionDb;
	c.f[RSC_F_FADE] = r.in.fadeDb;
	c.f[RSC_F_STRAIGHT] = r.in.straightDb;
	c.f[RSC_F_EXCESS] = r.in.excessDb;
	c.f[RSC_F_K] = r.in.k;
	c.f[RSC_F_COUPLED] = r.in.coupled;
	c.f[RSC_F_SEND] = r.in.send;
	c.f[RSC_F_IR_SOURCE] = r.in.irSource;
	c.f[RSC_F_IR_LISTENER] = r.in.irListener;
	c.f[RSC_F_ROUTE_ENERGY] = r.in.routeEnergy;
	c.f[RSC_F_EST_KEY] = r.estimate.keyDb;
	c.f[RSC_F_EST_W] = r.estimate.w;
	c.f[RSC_F_EST_POWER] = r.estimate.sourceWetPower;
	//puncho - DL5a r2 (AXDL5A-6): the law's window and coupled terms of this row (all 0 under the stock law)
	if( r.law.energy )
	{
		c.i[RSC_I_LAW_FLAGS] = r.law.flags;
		c.f[RSC_F_LAW_WINDOW] = r.law.window;
		c.f[RSC_F_LAW_TARGET] = r.law.target;
		c.f[RSC_F_LAW_TAPER_P] = r.law.taperP;
		c.f[RSC_F_LAW_XC] = r.law.coupledExcessDb;
	}
	c.i[RSC_I_WET_REASON] = -1;		// no reach: gated, global or no zone
	if( bound != NULL && reach != NULL )
	{
		c.i[RSC_I_WET_REASON] = reach->reason;
		c.i[RSC_I_WB_UNCLAMPED] = bound->unclamped ? 1 : 0;
		c.i[RSC_I_WB_UPPER_KNOWN] = bound->upperKnown ? 1 : 0;
		c.i[RSC_I_WB_LOSS_NONNEGATIVE] = bound->lossNonnegative ? 1 : 0;
		c.f[RSC_F_WB_FADE] = bound->fadeDb;
		c.f[RSC_F_WB_ADD] = bound->addMaxDb;
		c.f[RSC_F_WB_PATH] = bound->pathDb;
		c.f[RSC_F_WB_K] = bound->k;
		c.f[RSC_F_WB_SEND] = bound->send;
		c.f[RSC_F_WB_ENERGY] = bound->sourceEnergy;
		c.f[RSC_F_WB_HELD] = bound->heldRoute;
		c.f[RSC_F_WB_APERTURE] = bound->aperture;
		c.f[RSC_F_WB_SMAX] = bound->maxPortalM2;
		c.f[RSC_F_WB_MAP] = bound->mapReach;
		c.f[RSC_F_WB_RANGE] = reach->rangeUnits;
		c.f[RSC_F_WB_UPPER] = reach->upperPowerAtRange;
	}
}

#if !defined( ID_RETAIL )
/*
========================
idSoundChannel::CaptureRoomCommand

//puncho - R3b2 (R-R3-36): after H1's Start or Update, the voice's actual dry and legacy send as its command holds them,
in the command fields; the shadow sends stay in the OUT fields. No publication slot is read in this stage
========================
*/
void idSoundChannel::CaptureRoomCommand()
{
	const idSoundReverb& reverb = emitter->soundWorld->reverb;
	if( roomCap == NULL || roomCapSerial != reverb.RoomSerial() || !reverb.RoomCaptureEnabled() || hardwareVoice == NULL )
	{
		return;
	}
	const sndVoiceCmd_t& cmd = hardwareVoice->GetCommand();
	sndRoomCapCand_t& c = *roomCap;
	//puncho - R3b2 round 2 (AXR3b2S-5, AXR3b2T-7): at their source, the command Start or Update left: admitted (the world
	// gave the channel this voice), the sample its start lies in (its name's hash) and that start's frame
	const idSoundSample* sample = ( cmd.startInLoop != 0 && loopingSample != NULL ) ? loopingSample : leadinSample;
	c.i[RSC_I_ADMITTED] = 1;
	c.i[RSC_I_SAMPLE_ID] = ( sample != NULL ) ? idStr::Hash( sample->GetName() ) : 0;
	c.i[RSC_I_START_SAMPLE] = cmd.startFrame;
	c.i[RSC_I_VOICE_GENERATION] = ( int )cmd.generation;
	c.i[RSC_I_VOICE_SLOT] = hardwareVoice->GetSlot();	//puncho - R3b3 round 2 (AXR3b3S-7): a command's candidate by it
	c.i[RSC_I_VOICE_STATE] = cmd.state;
	c.f[RSC_F_DRY_GAIN] = cmd.dryGain;
	c.f[RSC_F_OWN_GAIN] = cmd.sendGain;		// the legacy send, or the room path's own send before the publication's slots
	c.f[RSC_F_COUPLED_GAIN] = cmd.coupledGain;	//puncho - R3b3 (R-R3-54): the coupled send and the tap as Update left them
	c.i[RSC_I_TAP] = cmd.tap;
	c.f[RSC_F_PITCH] = cmd.pitch;
	c.f[RSC_F_FILTER] = cmd.filterCoef;
	for( int k = 0; k < 2 * SND_VOICE_MAX_OUT; k++ )
	{
		c.f[RSC_F_MATRIX_0 + k] = cmd.matrix[k / SND_VOICE_MAX_OUT][k % SND_VOICE_MAX_OUT];
	}
}
#endif
#endif

#if defined( USE_SOUND_MIXER )
/*
========================
idSoundChannel::ResolveDistanceInto

//puncho - DL2 (R-DL-1, R-DL-4): the four raws in the law's order on the channel's own legacy pair; a channel with no
emitter or no shader has none in those layers. DL2 r2 (AXDL12-4): an unresolved channel (a restored one) has no row of
its own yet, so DL's current row for its shader's name stands in for the zero the restore left
========================
*/
void idSoundChannel::ResolveDistanceInto( sndDistanceResolved_t& out ) const
{
	const char* name = ( soundShader != NULL ) ? soundShader->GetName() : NULL;
	const float rowM = distanceResolved ? distanceRowM : soundSystemLocal.DistanceRowM( name );
	const float raw[SND_DISTANCE_RAW_LAYERS] = { parms.energy, ( emitter != NULL ) ? emitter->parms.energy : 0.0f, rowM,
												 ( soundShader != NULL ) ? soundShader->parms.energy : 0.0f
											   };
	SndDistance_Resolve( parms.minDistance, parms.maxDistance, raw, out );
}

//puncho - DL2 r2 (AXDL12-4): the first resolution copies the current row (start, a restored channel's first ModifySound
// or speaker change); ResolveDistanceChannels marks every channel unresolved so that its walk copies the rows again
void idSoundChannel::ResolveDistance()
{
	if( !distanceResolved )
	{
		distanceRowM = soundSystemLocal.DistanceRowM( ( soundShader != NULL ) ? soundShader->GetName() : NULL );
		distanceResolved = true;
	}
	ResolveDistanceInto( distance );
}

/*
========================
idSoundChannel::InheritDistanceFields

//puncho - DL2 (R-DL-4): StartSound's composition (OverrideParms: the speaker's value when not 0, else the shader's) for
the given fields this channel has not set itself; sample, clock and fades untouched
========================
*/
void idSoundChannel::InheritDistanceFields( const int fields )
{
	if( emitter == NULL || soundShader == NULL )
	{
		return;
	}
	const soundShaderParms_t& over = emitter->parms;
	const soundShaderParms_t& base = soundShader->parms;
	const int inherit = fields & ~distanceExplicit;
	if( inherit & SND_DISTANCE_FIELD_VOLUME )
	{
		parms.volume = ( over.volume != 0.0f ) ? over.volume : base.volume;
	}
	if( inherit & SND_DISTANCE_FIELD_NEAR )
	{
		parms.minDistance = ( over.minDistance != 0.0f ) ? over.minDistance : base.minDistance;
	}
	if( inherit & SND_DISTANCE_FIELD_MAX )
	{
		parms.maxDistance = ( over.maxDistance != 0.0f ) ? over.maxDistance : base.maxDistance;
	}
}

/*
========================
idSoundChannel::ApplyDistanceEdit

//puncho - DL2 (R-DL-4): a checked CHANNEL edit. A field's nonzero value becomes the channel's own; its zero gives the
field back to the speaker and the shader. The caller resolves afterwards
========================
*/
void idSoundChannel::ApplyDistanceEdit( const sndDistanceEdit_t& edit )
{
	const int bits[3] = { SND_DISTANCE_FIELD_VOLUME, SND_DISTANCE_FIELD_NEAR, SND_DISTANCE_FIELD_MAX };
	const float values[3] = { edit.volumeDb, edit.nearM, edit.maxM };
	float* const fields[3] = { &parms.volume, &parms.minDistance, &parms.maxDistance };
	for( int i = 0; i < 3; i++ )
	{
		if( ( edit.fields & bits[i] ) == 0 )
		{
			continue;
		}
		if( values[i] != 0.0f )
		{
			*fields[i] = values[i];
			distanceExplicit |= bits[i];
		}
		else
		{
			distanceExplicit &= ~bits[i];
			InheritDistanceFields( bits[i] );
		}
	}
	if( edit.energy.op == SND_ENERGY_SET )
	{
		parms.energy = edit.energy.metres;
	}
	else if( edit.energy.op == SND_ENERGY_CLEAR )
	{
		parms.energy = 0.0f;
	}
}
#endif
