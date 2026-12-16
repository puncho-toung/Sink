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

#include "snd_local.h"
#include "snd_occlusion.h"	//puncho - SA3-E (DR-193): E1
#include "snd_acoustics.h"	//puncho - PB2b: a source's room by place (RoomOfPoint, GroupOfRoom)
#include "snd_wallmath.h"	// D1: dB-domain band-excess filter glide

#if defined( _MSC_VER )	// #pragma warning is MSVC specific; not on _DEBUG: RelWithDebInfo defines it (/MDd) and inlines (/Ob1)
	#pragma warning( 1 : 4714 )	//puncho - SB3-K (K5-1, R-SB3-24): a force-inlined body left out of line is a defect; report it
#endif

#if defined( USE_SOUND_MIXER )
//puncho - NPB: (DR-808 2) the coupled send's move an update with the place fold's step in it: section 9's gate B allows a ring 1 dB;
// 0.1 is left for what the fold's measure cannot see (the source's own level, the cushion's cut, P's track made after the emitters)
static const float SND_ROOM_PLACE_MOVE_DB = 0.9f;
#endif

idCVar s_singleEmitter( "s_singleEmitter", "0", CVAR_INTEGER, "mute all sounds but this emitter" );
idCVar s_showStartSound( "s_showStartSound", "0", CVAR_BOOL, "print a message every time a sound starts/stops" );
idCVar s_useOcclusion( "s_useOcclusion", "1", CVAR_BOOL, "Attenuate sounds based on walls" );
idCVar s_centerFractionVO( "s_centerFractionVO", "0.75", CVAR_FLOAT, "Portion of VO sounds routed to the center channel" );

extern idCVar s_playDefaultSound;
extern idCVar s_noSound;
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

//puncho - R-E6-20: declared in snd_local.h; nearest first, so the area found is the one the speaker sits against
const idVec3 soundSolidRetryOffsets[ SOUND_SOLID_RETRIES ] =
{
	idVec3( 0.0f, 0.0f, 8.0f ), idVec3( 0.0f, 0.0f, -8.0f ), idVec3( 8.0f, 0.0f, 0.0f ), idVec3( -8.0f, 0.0f, 0.0f ), idVec3( 0.0f, 8.0f, 0.0f ), idVec3( 0.0f, -8.0f, 0.0f ),
	idVec3( 0.0f, 0.0f, 16.0f ), idVec3( 0.0f, 0.0f, -16.0f ), idVec3( 16.0f, 0.0f, 0.0f ), idVec3( -16.0f, 0.0f, 0.0f ), idVec3( 0.0f, 16.0f, 0.0f ), idVec3( 0.0f, -16.0f, 0.0f ),
	idVec3( 0.0f, 0.0f, 32.0f ), idVec3( 0.0f, 0.0f, -32.0f ), idVec3( 32.0f, 0.0f, 0.0f ), idVec3( -32.0f, 0.0f, 0.0f ), idVec3( 0.0f, 32.0f, 0.0f ), idVec3( 0.0f, -32.0f, 0.0f )
};

/*
================================================================================================

	idSoundFade

================================================================================================
*/

/*
========================
idSoundFade::Clear
========================
*/
void idSoundFade::Clear()
{
	fadeStartTime = 0;
	fadeEndTime = 0;
	fadeStartVolume = 0.0f;
	fadeEndVolume = 0.0f;
}

/*
========================
idSoundFade::SetVolume
========================
*/
void idSoundFade::SetVolume( float to )
{
	fadeStartVolume = to;
	fadeEndVolume = to;
	fadeStartTime = 0;
	fadeEndTime = 0;
}

/*
========================
idSoundFade::Fade
========================
*/
void idSoundFade::Fade( float to, int length, int soundTime )
{
	int startTime = soundTime;
	// if it is already fading to this volume at this rate, don't change it
	if( fadeEndTime == startTime + length && fadeEndVolume == to )
	{
		return;
	}
	fadeStartVolume = GetVolume( soundTime );
	fadeEndVolume = to;
	fadeStartTime = startTime;
	fadeEndTime = startTime + length;
}

/*
========================
idSoundFade::GetVolume
========================
*/
float idSoundFade::GetVolume( const int soundTime ) const
{
	const float fadeDuration = ( fadeEndTime - fadeStartTime );
	const int currentTime = soundTime;
	const float playTime = ( currentTime - fadeStartTime );
	if( fadeDuration <= 0.0f )
	{
		return fadeEndVolume;
	}
	else if( currentTime >= fadeEndTime )
	{
		return fadeEndVolume;
	}
	else if( currentTime > fadeStartTime )
	{
		return fadeStartVolume + ( fadeEndVolume - fadeStartVolume ) * playTime / fadeDuration;
	}
	else
	{
		return fadeStartVolume;
	}
}

/*
================================================================================================

	idSoundSmooth

================================================================================================
*/

/*
========================
idSoundSmooth::Invalidate
========================
*/
void idSoundSmooth::Invalidate()
{
	valid = false;
}

/*
========================
idSoundSmooth::Snap
========================
*/
void idSoundSmooth::Snap( float target )
{
	value = target;
	valid = true;
}

/*
========================
idSoundSmooth::Step

//puncho - R-E6-2, in this order: snap; the fraction alpha of the gap; the cap; the move; the arrival. With alpha 1 and
maxStep = D * dtMs / R it is R-E6-36's linear ramp: the whole gap cut to maxStep, so the value moves exactly maxStep
========================
*/
float idSoundSmooth::Step( float target, float alpha, const soundSmoothParms_t& p, bool snap )
{
	if( !valid || snap )
	{
		Snap( target );
		return value;
	}
	float delta = ( target - value ) * alpha;
	if( p.maxStep >= 0.0f )
	{
		delta = idMath::ClampFloat( -p.maxStep, p.maxStep, delta );
	}
	value += delta;
	if( idMath::Fabs( target - value ) <= p.arrive )
	{
		value = target;
	}
	return value;
}

/*
========================
idSoundSmooth::Alpha

//puncho - R-E6-2: once per world update per parameter set, never per value
========================
*/
float idSoundSmooth::Alpha( float dtMs, float tauMs )
{
	if( tauMs <= 0.0f )
	{
		return 1.0f;
	}
	if( dtMs <= 0.0f )
	{
		return 0.0f;
	}
	return 1.0f - idMath::Exp( -dtMs / tauMs );
}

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
	phaseLag = 0;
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
#if defined( USE_SOUND_MIXER )
					endTime += phaseLag;
#endif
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
#if !defined( ID_RETAIL )	// the voice's GetCommand is not in a retail build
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
extern idCVar s_acousticRoomCoupled;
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
			else if( soundWorld->gainParms.maxStep < 0.0f )
			{
				// SMOOTH_NO_CAP: a cut's ramp ( s_smoothCutRampMs ) moves by its share alone, as idSoundSmooth::Step does
				placeOffDb += ( offTargetDb - placeOffDb ) * soundWorld->gainAlpha;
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

/*
================================================================================================

	idSoundEmitterLocal

================================================================================================
*/

/*
========================
idSoundEmitterLocal::idSoundEmitterLocal
========================
*/
idSoundEmitterLocal::idSoundEmitterLocal()
{
	Init( 0, NULL );
#if defined( USE_SOUND_MIXER )
	admitBorn = 0;	//puncho - DL5b r2 (AXDL5B-1): AllocSoundEmitter stamps it; Init (Reset's) keeps it
#endif
}

/*
========================
idSoundEmitterLocal::~idSoundEmitterLocal
========================
*/
idSoundEmitterLocal::~idSoundEmitterLocal()
{
	assert( channels.Num() == 0 );
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 r2 (AXDL12-2): every teardown (a map load, a restore, a freed world, a finished one-shot) ends here;
	// s_distanceCheck lets go of this emitter before its memory can be reused
	soundSystemLocal.ForgetDistanceCheck( this, NULL );
#endif
}

/*
========================
idSoundEmitterLocal::Clear
========================
*/
void idSoundEmitterLocal::Init( int i, idSoundWorldLocal* sw )
{
	index = i;
	soundWorld = sw;

	// Init should only be called on a freshly constructed sound emitter or in a Reset()
	assert( channels.Num() == 0 );

	canFree = false;
	origin.Zero();
	emitterId = 0;

	directDistance = 0.0f;
	lastValidPortalArea = -1;
	spatializedDistance = 0.0f;
	spatializedOrigin.Zero();
	portalLossDb = 0.0f;		//puncho - SA3-E (R-SA3-19): Reset calls Init too
	portalOcclusion = 0.0f;
	inSolid = false;			//puncho - R-E6-20
	noPath = false;				//puncho - V3R-4
	solidOrigin.Zero();
#if defined( USE_SOUND_MIXER )
	roomAreaOrigin.Zero();		//puncho - R3b2 (R-R3-35): no area known, no id; Reset calls Init too
	roomArea = -1;
	roomEpoch = 0;
	roomAreaKnown = false;
	roomPlace = -1;				//puncho - PB2b
	roomPlaceProbe = -1;		//puncho - PB5
	roomEmitterId = 0;
	placeOrigin.Zero();			//puncho - NPB: no place made
	placeStamp = 0;
	placeEpoch = 0;
	placeTraced = false;
	SndWalk_Clear( walk );		//puncho - DL4b (R-DL-7): not rooted
	roomDryArea = -1;			//puncho - DL5a r2 (AXDL5A-3): no dry resolved yet
	memset( legCarry, 0, sizeof( legCarry ) );	//puncho - CR3 r1 (AXCR-P-1): no route leg held
	memset( &straightCarry, 0, sizeof( straightCarry ) );	//puncho - NPC: no straight leg held, none asked
	straightAsked = 0;
	straightGranted = 0;
	straightDistSqr = 0.0f;
	straightFirst = 0;
	straightKind = 0;
	straightPad = 0;
	straightSince = 0;			//puncho - NPC: (C6) no asks begun, no straight way stood
	straightHeld = 0;
	wallCacheOcc = NULL;
	wallCacheL.Zero();
	wallCacheS.Zero();
	wallCacheStamp = 0;
	wallCacheShutSerial = 0;
	wallCacheMean[0] = wallCacheMean[1] = 0.0f;
	wallCacheCentreMean[0] = wallCacheCentreMean[1] = 0.0f;
	wallCacheCentreTraces = 0;
	wallCacheFlags = 0;
	wallCachePad = 0;
	//puncho - CR3 r5 (AXG-C-4 (1)): an unused slot's keys none (edge 0 is a real portal edge: a zeroed slot would match a route over it)
	for( int k = 0; k < 3; k++ )
	{
		legCarry[k].exitEdge = -1;
		legCarry[k].rootEdge = -1;
	}
#endif

	memset( &parms, 0, sizeof( parms ) );
}

/*
========================
idSoundEmitterLocal::Reset
========================
*/
void idSoundEmitterLocal::Reset()
{
	for( int i = 0; i < channels.Num(); i++ )
	{
		soundWorld->FreeSoundChannel( channels[i] );
	}
	channels.Clear();
	Init( index, soundWorld );
}

/*
==================
idSoundEmitterLocal::OverrideParms
==================
*/
void idSoundEmitterLocal::OverrideParms( const soundShaderParms_t* base, const soundShaderParms_t* over, soundShaderParms_t* out )
{
	if( !over )
	{
		*out = *base;
		return;
	}
	if( over->minDistance )
	{
		out->minDistance = over->minDistance;
	}
	else
	{
		out->minDistance = base->minDistance;
	}
	if( over->maxDistance )
	{
		out->maxDistance = over->maxDistance;
	}
	else
	{
		out->maxDistance = base->maxDistance;
	}
	if( over->shakes )
	{
		out->shakes = over->shakes;
	}
	else
	{
		out->shakes = base->shakes;
	}
	if( over->volume )
	{
		out->volume = over->volume;
	}
	else
	{
		out->volume = base->volume;
	}
	if( over->soundClass )
	{
		out->soundClass = over->soundClass;
	}
	else
	{
		out->soundClass = base->soundClass;
	}
	out->soundShaderFlags = base->soundShaderFlags | over->soundShaderFlags;
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-4): as the scalars above, a zero keeps the base's raw (UNCHANGED), as does any raw not above 0
	//puncho - DL2 r2 (AXDL12-9): the rule is snd_distance.h's, so that the host's dB-edit fixture runs it too
	out->energy = SndDistance_OverrideRaw( base->energy, over->energy );
#endif
}

/*
========================
idSoundEmitterLocal::CheckForCompletion

Checks to see if any of the channels have completed, removing them as they do

This will also play any postSounds on the same channel as their owner.

Returns true if the emitter should be freed.
========================
*/
bool idSoundEmitterLocal::CheckForCompletion( int currentTime )
{
	for( int i = channels.Num() - 1; i >= 0 ; i-- )
	{
		idSoundChannel* chan = channels[i];

		if( chan->CheckForCompletion( currentTime ) )
		{
#if defined( USE_SOUND_MIXER )
			//puncho - DL4b (R-DL-7): under the law a one-shot the walk served, ended before the walk found a route, counted;
			// DL4 r2 (AXDL4-9): by its own outcome (routeFound), across its emitter's roots
			if( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK )
			{
				SndWalk_ShotEnded( soundWorld->walks, chan->routeSeen && !chan->IsLooping(), chan->routeFound );
			}
#endif
			channels.RemoveIndex( i );
			soundWorld->FreeSoundChannel( chan );
		}
	}
	return ( canFree && channels.Num() == 0 );
}

/*
========================
idSoundEmitterLocal::UpdateBody

//puncho - SB3-K (R-SB3-22, R-SB3-24): today's Update, one instantiation per arm; the place E1 is SA3's
========================
*/
template< bool gated >
ID_FORCE_INLINE void idSoundEmitterLocal::UpdateBody( int currentTime )
{
	if( channels.Num() == 0 )
	{
		return;
	}

	directDistance = ( soundWorld->listener.pos - origin ).LengthFast() * DOOM_TO_METERS;

	spatializedDistance = directDistance;
	spatializedOrigin = origin;
	noPath = false;	//puncho - V3R-4: true only when the walk below runs and finds no way

	// Initialize all channels to silence
#if defined( USE_SOUND_MIXER )
	//puncho - R3b2 round 3 (AXR3b2S-3): every attached update binds, gated or not, so that the first one at an epoch
	// binds it and a later epoch takes one new channel id
	const unsigned int roomEpochNow = soundWorld->reverb.RoomSourceEpoch();
	const bool energy = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );	//puncho - DL4a (R-DL-6): the latch
	roomDryArea = -1;	//puncho - DL5a r2 (AXDL5A-3): none until the area block below (the max-range return resolves no dry)
	//puncho - DL8b2 (AXDL8B1-1): the pitch every channel's voice is given at this update (H1's), in force from now on
	extern idCVar timescale;
	const float phasePitch = soundWorld->slowmoSpeed * idMath::ClampFloat( 0.2f, 5.0f, timescale.GetFloat() );
#endif
	for( int i = 0; i < channels.Num(); i++ )
	{
		channels[i]->volumeDB = DB_SILENCE;
#if defined( USE_SOUND_MIXER )
		//puncho - DL8b2 (AXDL8B1-1): each channel's phase to now, a voice or none, before any return below
		SndDistancePhase_Tick( channels[i]->phase, currentTime, currentTime - channels[i]->startTime, phasePitch );
		if( channels[i]->endTime > 1 )
		{
			// a one-shot ends when its own phase has passed its length: slow motion and timescale move the end with it
			const int lag = SndDistancePhase_Lag( channels[i]->phase, currentTime - channels[i]->startTime );
			channels[i]->endTime = Max( 2, channels[i]->endTime + lag - channels[i]->phaseLag );	// 0 and 1 have meanings
			channels[i]->phaseLag = lag;
		}
		channels[i]->ResetRoomSend();	//puncho - R3b2 (R-R3-34): before any return below
		channels[i]->roomCap = NULL;
		channels[i]->BindRoomIdentity( roomEpochNow );
		if( energy )
		{
			channels[i]->ResetRoute( origin, directDistance );	//puncho - DL4a (R-DL-6): in view, until a resolve below
		}
#endif
	}
#if defined( USE_SOUND_MIXER )
	//puncho - R3b2 (R-R3-34, R-R3-35): the three emitter gates below, in their order, name a gated channel's capture
	// reason; the arm and the id are this update's, the physical area only for an emitter that passes them. Round 2:
	// the order is snd_occlusion.h's (AXR3b2S-10); this update's room state a local (AXR3b2S-9); every channel given
	// the emitter's gate whether or not the world is armed or the capture on (AXR3b2S-3; bound in the loop above)
	const int roomGate = SndRoomGate_Emitter( s_singleEmitter.GetInteger() > 0 && s_singleEmitter.GetInteger() != index,
						 soundWorld->listener.area == -1, soundSystemLocal.muted || soundWorld != soundSystemLocal.currentSoundWorld );
	sndRoomEmitterUpdate_t room;
	memset( &room, 0, sizeof( room ) );
	room.zone = -1;
	if( gated )
	{
		UpdateRoomArea( room, roomGate == SND_ROOMGATE_NONE );
		for( int i = 0; i < channels.Num() && roomGate != SND_ROOMGATE_NONE; i++ )
		{
			channels[i]->roomState.record.gateReason = ( unsigned char )roomGate;
			channels[i]->CaptureRoomSource( room, NULL, NULL );
		}
	}
#endif

	if( s_singleEmitter.GetInteger() > 0 && s_singleEmitter.GetInteger() != index )
	{
		return;
	}
	if( soundWorld->listener.area == -1 )
	{
		// listener is outside the world
		return;
	}
	if( soundSystemLocal.muted || soundWorld != soundSystemLocal.currentSoundWorld )
	{
		return;
	}
	float maxDistance = 0.0f;
	bool maxDistanceValid = false;
	bool useOcclusion = false;
	if( emitterId != soundWorld->listener.id )
	{
		for( int i = 0; i < channels.Num(); i++ )
		{
			idSoundChannel* chan = channels[i];
			if( ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 )
			{
				continue;
			}
			useOcclusion = useOcclusion || ( ( chan->parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0 );
			maxDistanceValid = true;
			if( maxDistance < channels[i]->parms.maxDistance )
			{
				maxDistance = channels[i]->parms.maxDistance;
			}
		}
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DL4a (R-DL-6): under the law each local channel's range is its own, its reach or its audibility bound
	// (RouteRanges); the emitter's is the largest, for the miss below, the area block and the search
	if( energy && maxDistanceValid )
	{
		//puncho - DL4 r2 (AXDL4-1): a baked map's routes add by power when it keeps more than one
		maxDistance = RouteRanges( currentTime, gated && soundWorld->occlusion->GetRoutes() > 1 );
		//puncho start - DL5a (R-DL-9): an emitter in a known foreign room on the rooms path may couple into P along any
		// path short of each channel's E (the coupled tap has no r / d), so its channels search out to E whatever their
		// dry's bound (no W-only bound tightens it)
		if( gated && room.arm && !room.lookupFailed && room.zone >= 0 && room.zone != soundWorld->reverb.PhysicalZone() &&
				( s_acousticRoomCoupled.GetFloat() > 0.0f || soundWorld->reverb.RoomCoupleSearch() ) && s_acousticReverbSend.GetFloat() > 0.0f )	//puncho - CR45 (R2): or the doorway's share; the fixed one still finds its fallback rooms
		{
			for( int i = 0; i < channels.Num(); i++ )
			{
				idSoundChannel* chan = channels[i];
				if( ( chan->parms.soundShaderFlags & SSF_GLOBAL ) == 0 )
				{
					chan->routeRangeM = Max( chan->routeRangeM, SndDistance_BoundUp( chan->distance.reachM ) );
					maxDistance = Max( maxDistance, chan->routeRangeM );
				}
			}
		}
		//puncho end
	}
#endif
	if( maxDistanceValid && directDistance >= maxDistance )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DL4a (R-DL-6): under the law every local channel is at or past its range: no path for any of them
		//puncho - DL4 r5 (AXDL4R3-3): the locals only, which the miss silences: a global keeps its own dry and state
		for( int j = 0; j < channels.Num() && energy; j++ )
		{
			if( ( channels[j]->parms.soundShaderFlags & SSF_GLOBAL ) != 0 )
			{
				continue;
			}
			channels[j]->routeNoPath = true;
			channels[j]->drySilent = true;	//puncho - DL4 r2 (AXDL4-2): it re-enters from its floor
			channels[j]->dryCarryDb = 0.0f;	//puncho - DL4 r4 (AXDL4R2-1): so no compensation survives the miss
			channels[j]->bodyKind = 3;		//puncho - DL4 r6 (AXDL4R4-1, DR-609): the miss takes the law's kind; the
											// return is the same kind, so no cut, its floor re-entry
		}
		//puncho - DL4 r6 (AXDL4R4-1, DR-609): under the stock law the miss is that law's silence, a change of kind for a
		// local the law's body had (bodyKind 3): its excess, path history and carry re-seed here, so whichever body runs
		// next starts at its own target (the stock law's: a re-seeded snap; the law's again: a cut), never from the law's
		// state before (round 4's off-room miss kept +37.02 dB of compensation). The local takes this miss's kind, the
		// stock law's positional (1); a global keeps its own dry and state
		for( int j = 0; j < channels.Num() && !energy; j++ )
		{
			idSoundChannel* chan = channels[j];
			if( ( chan->parms.soundShaderFlags & SSF_GLOBAL ) == 0 )
			{
				if( chan->bodyKind == 3 )
				{
					chan->excessDB.Invalidate();
					chan->pathExcessDB.Invalidate();
					chan->dryCarryDb = 0.0f;
				}
				chan->bodyKind = 1;		//puncho - DL4 r6 (AXDL4R4-1, DR-609): the miss takes the stock law's kind
			}
		}
		//puncho - R3b2 (R-R3-35): on the room-source path the emitter's range skips only the dry resolve below; every
		// channel still runs its gates, estimate and registration, and a global sibling keeps its own dry volume (the
		// declared fix). A local channel's dry state stays exactly as this return always left it: silent, its excess
		// smoother, target and amplitude untouched; only its room record is new
		if( gated && room.arm )
		{
			room.beyondEmitter = true;		// round 2 (AXR3b2S-4): each local's estimate freezes its dry at -60
			for( int j = 0; j < channels.Num(); j++ )
			{
				idSoundChannel* chan = channels[j];
				const float excessTarget = chan->excessTargetDB;
				const idSoundSmooth excess = chan->excessDB;
				const int dryKey = chan->dryRouteKey;	//puncho - DL4 r5 (DR-603): its kind, put back with its dry state
				const unsigned char dryKind = chan->bodyKind;	//puncho - DL4 r6 (DR-609): its kind, put back with it
				const float amplitude = chan->currentAmplitude;
				chan->UpdateVolumeGated( currentTime, &room );
				if( SndRoomDry_Restore( room.beyondEmitter, ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 ) )
				{
					chan->excessTargetDB = excessTarget;
					chan->excessDB = excess;
					chan->dryRouteKey = dryKey;
					chan->bodyKind = dryKind;	//puncho - DL4 r6 (DR-609): put back with its dry state
					chan->dryCarryDb = 0.0f;	//puncho - DL4 r4 (AXDL4R2-1): cleared, never put back
					chan->currentAmplitude = amplitude;
					chan->volumeDB = DB_SILENCE;
				}
				chan->CaptureRoomSource( room, NULL, NULL );
			}
			return;
		}
		//puncho - DL4a (R-DL-6): off the rooms path a global sibling keeps its own dry under the law (stock leaves it
		// silent on this return, as before)
		for( int j = 0; j < channels.Num() && energy; j++ )
		{
			if( ( channels[j]->parms.soundShaderFlags & SSF_GLOBAL ) == 0 )
			{
				continue;
			}
			if( gated )
			{
				channels[j]->UpdateVolumeGated( currentTime, &room );
			}
			else
			{
				channels[j]->UpdateVolume( currentTime );
			}
		}
#endif
		// too far away to possibly hear it
		return;
	}
	//puncho - R-E6-20: the area block. soundInArea stays -1 for an emitter that does not use occlusion, so the resolve
	// below runs exactly when it did before. A speaker a little inside a wall is placed in the nearest area found around
	// its own origin (never from the listener, so a new map and a loaded save agree); one that finds none plays as today.
	int soundInArea = -1;
	if( useOcclusion && s_useOcclusion.GetBool() && soundWorld->renderWorld != NULL )
	{
		const int numAreas = soundWorld->renderWorld->NumAreas();
		soundInArea = ( numAreas > 0 ) ? soundWorld->renderWorld->PointInArea( origin ) : -1;
		if( soundInArea == -1 )
		{
			soundInArea = ( lastValidPortalArea >= 0 && lastValidPortalArea < numAreas ) ? lastValidPortalArea : -1;
		}
		else
		{
			lastValidPortalArea = soundInArea;
			inSolid = false;
		}
		if( soundInArea == -1 && ( !inSolid || ( origin - solidOrigin ).LengthSqr() > 1.0f ) )
		{
			for( int i = 0; i < SOUND_SOLID_RETRIES; i++ )
			{
				soundInArea = soundWorld->renderWorld->PointInArea( origin + soundSolidRetryOffsets[i] );
				if( soundInArea != -1 )
				{
					break;
				}
			}
			if( soundInArea != -1 )
			{
				lastValidPortalArea = soundInArea;
				inSolid = false;
			}
			else
			{
				if( !inSolid )
				{
					const idSoundShader* shader = channels[0]->soundShader;
					common->DWarning( "sound emitter %d at (%s) is in solid, no area within 32 units; plays direct: %s", index, origin.ToString( 0 ), ( shader != NULL ) ? shader->GetName() : "<no shader>" );
				}
				inSolid = true;
				solidOrigin = origin;
			}
		}
	}

#if defined( USE_SOUND_MIXER )
	//puncho - DL5a r2 (AXDL5A-3): the area the dry resolves from below (the block's, a fallback too), for the coupled path
	roomDryArea = ( useOcclusion && s_useOcclusion.GetBool() && soundWorld->renderWorld != NULL ) ? soundInArea : SND_ROOMLAW_AREA_STRAIGHT;
#endif
	// E1: SA3
	if( gated )
	{
#if defined( USE_SOUND_MIXER )
		sndCostScope_t resolveCost( SND_COST_RESOLVE );		//puncho - NPC: (C's cost) the dry's resolve, either switch
		//puncho - NPC: (NP-DESIGN r2 C2) under s_occlusionWays (latched by BeginWays) the dry's ways, no area flood
		if( soundWorld->occlusion->WaysOn() )
		{
			soundWorld->occlusion->ResolveWays( *this, soundInArea, maxDistance );
		}
		else
#endif
		soundWorld->occlusion->ResolveEmitter( *this, soundInArea, maxDistance );	//puncho - SA3-E (R-SA3-12 to R-SA3-15)
	}
	else
	{
		// work out virtual origin and distance, which may be from a portal instead of the actual origin
#if defined( USE_SOUND_MIXER )
		//puncho - DL4b (R-DL-7): under the law the resumable walk (WalkRoute) in place of the stock walk below
		if( energy )
		{
			WalkRoute( soundInArea, maxDistance );
		}
		else
#endif
		if( soundInArea != -1 && soundInArea != soundWorld->listener.area )
		{
			spatializedDistance = maxDistance * METERS_TO_DOOM;
			soundWorld->ResolveOrigin( 0, NULL, soundInArea, 0.0f, origin, this );
			noPath = ( spatializedDistance >= maxDistance * METERS_TO_DOOM );	//puncho - V3R-4: ResolveOrigin lowers it only on a path
			spatializedDistance *= DOOM_TO_METERS;
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL4a (R-DL-6): under the law every channel takes this walk's one route within its own range, no loss
		if( energy )
		{
			ShareRoute( false, ( walk.sourceArea < 0 ) ? 0 : SndWalk_Key( walk ) );	//puncho - DL4 r2 (AXDL4-3)
		}
#endif
	}

	for( int j = 0; j < channels.Num(); j++ )
	{
		if( gated )
		{
			channels[j]->UpdateVolumeGated( currentTime SND_ROOM_UPDATE_ARG( &room ) );
#if defined( USE_SOUND_MIXER )
			channels[j]->CaptureRoomSource( room, NULL, NULL );	//puncho - R3b2 (R-R3-37): the record as the body left it
#endif
		}
		else
		{
			channels[j]->UpdateVolume( currentTime );
		}
	}

	return;
}

/*
========================
idSoundEmitterLocal::Update
========================
*/
void idSoundEmitterLocal::Update( int currentTime )
{
	UpdateBody< false >( currentTime );
}

/*
========================
idSoundEmitterLocal::UpdateGated

//puncho - SB3-K (R-SB3-22): the baked map's entry point
========================
*/
void idSoundEmitterLocal::UpdateGated( int currentTime )
{
	UpdateBody< true >( currentTime );
}

/*
========================
idSoundEmitterLocal::Index
========================
*/
int idSoundEmitterLocal::Index() const
{
	assert( soundWorld );
	assert( soundWorld->emitters[this->index] == this );

	return index;
}

/*
========================
idSoundEmitterLocal::Free

Doesn't free it until the next update.
========================
*/
void idSoundEmitterLocal::Free( bool immediate )
{
	assert( soundWorld );
	assert( soundWorld->emitters[this->index] == this );

	if( canFree )
	{
		// Double free
		return;
	}

	if( immediate )
	{
		Reset();
	}
	else
	{
		// one-shots play to their end, but a loop has none: it would play where its owner stood for the rest of the map.
		// A global loop ( music whose trigger is removed ) is meant to go on
		for( int i = 0; i < channels.Num(); i++ )
		{
			if( channels[i]->IsLooping() && ( channels[i]->parms.soundShaderFlags & SSF_GLOBAL ) == 0 )
			{
				channels[i]->endTime = 1;
			}
		}
	}

	canFree = true;
}

/*
========================
idSoundEmitterLocal::UpdateEmitter
========================
*/
void idSoundEmitterLocal::UpdateEmitter( const idVec3& origin, int listenerId, const soundShaderParms_t* parms )
{
	assert( soundWorld != NULL );
	assert( soundWorld->emitters[this->index] == this );

#if defined( USE_SOUND_MIXER )
	//puncho - R3b2 (R-R3-35): any change of origin, a sub-unit one too, asks for the physical area again
	if( origin != this->origin )
	{
		roomAreaKnown = false;
	}
#endif
	this->origin = origin;
	this->emitterId = listenerId;
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-4): a full speaker snapshot: its raw (0 for a missing s_energy) is the playing channels' speaker
	// layer at once. Its other fields stay future starts' only, as they always were
	const bool energyChanged = ( this->parms.energy != parms->energy );
	this->parms = *parms;
	for( int i = 0; i < channels.Num() && energyChanged; i++ )
	{
		channels[i]->ResolveDistance();
	}
#else
	this->parms = *parms;
#endif
}

#if defined( USE_SOUND_MIXER )
/*
========================
idSoundEmitterLocal::UpdateRoomArea

//puncho - R3b2 (R-R3-34, R-R3-35; C-R3-12): R-R3-34's arm: the reverb armed with its room tables and an epoch, the bake
armed with its route tables, the playing world. Then this epoch's emitter id, and on lookup the source zone. The
listener's own emitter takes listener.area and leaves no cache; any other takes its origin's area, else the 18 offsets
nearest first (at most 19 PointInArea calls), cached at that exact origin in this epoch, a failure too. No area, or an
area in no zone, falls back to P. Independent of SSF_NO_OCCLUSION, s_useOcclusion and the dry area block. Round 2: the
arm needs this update's candidate table open (RoomSerial not 0, AXR3b2S-2); one epoch for the id and the area, this
update's state in room, the map's reach once an emitter update (AXR3b2S-9)
========================
*/
static int Snd_RoomPointInArea( void* ctx, const float* point )		//puncho - R3b2 round 1b: SndRoomArea_Lookup's query
{
	return static_cast< idRenderWorld* >( ctx )->PointInArea( idVec3( point[0], point[1], point[2] ) );
}

void idSoundEmitterLocal::UpdateRoomArea( sndRoomEmitterUpdate_t& room, const bool lookup )
{
	idSoundReverb& reverb = soundWorld->reverb;
	idSoundOcclusion* const occ = soundWorld->occlusion;
	const unsigned int epoch = reverb.RoomSourceEpoch();
	room.zone = -1;
	room.lookups = 0;
	room.lookupFailed = false;
	room.arm = ( occ != NULL && reverb.armed && epoch != 0 && reverb.RoomSerial() != 0 && occ->RoomSourcesReady() &&
				 soundWorld == soundSystemLocal.currentSoundWorld );
	if( !room.arm )
	{
		return;
	}
	if( !SndRoomSend_SourceCacheValid( roomEpoch, epoch ) )
	{
		roomEmitterId = reverb.NextRoomEmitterId();		// 0 at exhaustion: the capture's snapshot is then invalid
		roomEpoch = epoch;
		roomAreaKnown = false;		// a new epoch asks again, an unchanged failed position too
	}
	if( !lookup )
	{
		return;
	}
	//puncho - R3b2 round 3 (AXR3b2S-9): read once a world update (its room serial and epoch), by the first emitter
	// that looks up; the listener does not move within an update
	const unsigned int serial = reverb.RoomSerial();
	if( soundWorld->roomMapReachSerial != serial || soundWorld->roomMapReachEpoch != epoch )
	{
		const float listener[3] = { soundWorld->listener.pos.x, soundWorld->listener.pos.y, soundWorld->listener.pos.z };
		soundWorld->roomMapReach = reverb.RoomMapReach( listener );
		soundWorld->roomMapReachSerial = serial;
		soundWorld->roomMapReachEpoch = epoch;
	}
	room.mapReach = soundWorld->roomMapReach;
	//puncho - R3b2 round 1b (R-R3-35): the plain rule the host's --source-fixtures runs (snd_occlusion.h)
	idRenderWorld* const renderWorld = soundWorld->renderWorld;
	int calls = 0;
	const int area = SndRoomArea_Lookup( roomAreaOrigin.ToFloatPtr(), roomArea, roomEpoch, roomAreaKnown, origin.ToFloatPtr(), epoch,
										 emitterId == soundWorld->listener.id, soundWorld->listener.area,
										 soundSolidRetryOffsets[0].ToFloatPtr(), SOUND_SOLID_RETRIES,
										 ( renderWorld != NULL ) ? Snd_RoomPointInArea : NULL, renderWorld, calls );
	room.lookups = calls;
	//puncho start - PB2b (D6, D8): the room by place of the origin, made with each fill of the area's cache (its calls)
	// and kept with it; the listener's own use and no query leave the cache unknown, so it is made again each update
	const idSoundAcoustics* const bake = soundWorld->acoustics;
	//puncho start - NPB: (NP-DESIGN r2 B1) under s_acousticPlace the room is the origin's place, with no area: his own emitter plays in P;
	// any other's is made again at a new place stamp (a cut, a load, a flip, the statics placed) or epoch, or once its origin
	// moved 16 units: the trace-free label (the nearest probe of its 27 cells) corrected on the planes within 160 units, which the
	// world's refresh replaces by the traced label (snd_world.cpp, nearest first, 64 traces an update). A point with no probe near
	// takes the rule before
	const bool byPlace = reverb.PlaceOn() && bake != NULL;
	//puncho - NPB r1: (AXNPB-C-1, -N-1) whether this emitter's place was made by place: off again, its room and probe are made again by
	// the rule before (a still emitter's area cache would keep them, the switch's rooms, for good)
	const bool wasByPlace = ( placeStamp != 0 );
	if( byPlace )
	{
		if( emitterId == soundWorld->listener.id )
		{
			roomPlace = reverb.PhysicalZone();
			roomPlaceProbe = bake->ProbeOfPoint( area, origin );
			placeStamp = 0;
		}
		else if( placeStamp != reverb.PlaceStamp() || placeEpoch != epoch || !( ( origin - placeOrigin ).LengthSqr() < 16.0f * 16.0f ) )
		{
			const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3) the relabel's cost and its reason
			sndPlaceCost.counts[( placeStamp == 0 ) ? SND_COUNT_NEW : ( placeStamp != reverb.PlaceStamp() ) ? SND_COUNT_STAMP :
								( placeEpoch != epoch ) ? SND_COUNT_EPOCH : SND_COUNT_MOVED]++;
#if !defined( ID_RETAIL )
			//puncho - NPB: (DR-808 3, print only) s_np0Trace 2: the first 64 relabels of a run that are not a move, which and why
			extern idCVar s_np0Trace;
			static int relabelPrints = 0;
			if( s_np0Trace.GetInteger() == 2 && relabelPrints < 64 && ( placeStamp != reverb.PlaceStamp() || placeEpoch != epoch ) )
			{
				relabelPrints++;
				common->Printf( "NPB relabel t %d e %d id %d stamp %u of %u epoch %u of %u at %.1f %.1f %.1f was %.1f %.1f %.1f channels %d\n", soundWorld->GetSoundTime(),
								index, emitterId, placeStamp, reverb.PlaceStamp(), placeEpoch, epoch, origin.x, origin.y, origin.z, placeOrigin.x, placeOrigin.y,
								placeOrigin.z, channels.Num() );
			}
#endif
			//puncho - NPB r1: (AXNPB-O-2) a sound that only moved (16 units, this stamp and epoch), its place traced, keeps its traced room
			// until the refresh traces the new origin (nearest first, under its budget): the trace-free label there could be a far room's
			// across a wall for an update. A new emitter, a new stamp or epoch, or no label at the new origin takes it at once, as before
			const bool moveOnly = ( placeStamp == reverb.PlaceStamp() && placeEpoch == epoch && placeTraced );
			int probe = -1, traces = 0;
			bool reached = true;
			const int label = bake->PlaceLabel( origin, 0, probe, traces, reached );
			if( !moveOnly || label < 0 )
			{
				//puncho - NPB r1: the correction chained (item 13)
				roomPlace = ( label >= 0 ) ? occ->PlaceCorrectChain( label, origin.ToFloatPtr() ) : bake->RoomOfPoint( area, origin );
				roomPlaceProbe = ( label >= 0 ) ? probe : bake->ProbeOfPoint( area, origin );
			}
#if !defined( ID_RETAIL )
			else if( s_np0Trace.GetInteger() != 0 )
			{
				//puncho - NPB r1: (print only, item 3's gate) the room kept and the trace-free room build 190 would have played this update
				common->Printf( "NPC move t %d e %d kept %d free %d at %.1f %.1f %.1f\n", soundWorld->GetSoundTime(), index, roomPlace,
								occ->PlaceCorrectChain( label, origin.ToFloatPtr() ), origin.x, origin.y, origin.z );
			}
#endif
			placeOrigin = origin;
			placeStamp = reverb.PlaceStamp();
			placeEpoch = epoch;
			placeTraced = ( label < 0 );		// nothing to trace
			soundWorld->NotePlaceRelabel();		//puncho - NPB: (DR-808 3) the next refresh walks the emitters
			SndCost_Add( SND_COST_RELABEL, costStart );
		}
	}
	else
	{
		placeStamp = 0;
	}
	//puncho end
	//puncho - NPB r1: (AXNPB-C-1, -N-1) and the first update off after a place of the switch's, whatever the area's cache says
	if( !byPlace && ( calls > 0 || !roomAreaKnown || wasByPlace ) )
	{
		roomPlace = ( bake != NULL ) ? bake->RoomOfPoint( area, origin ) : -1;
		roomPlaceProbe = ( bake != NULL ) ? bake->ProbeOfPoint( area, origin ) : -1;	//puncho - PB5: the source half's probe
	}
	//puncho end
	room.zone = occ->ZoneOfArea( area );
	//puncho - NPB r1: (AXNPB-N-1) by place a sound set in a wall (no area: the lookup failed) keeps the room its place names, not P
	if( room.zone == -1 && !( byPlace && roomPlace >= 0 && bake != NULL ) )
	{
		room.lookupFailed = true;
		room.zone = reverb.PhysicalZone();
	}
	//puncho start - PB2b (D6, D8): with the room sections, a room of P's group folds into P (it feeds P's room, as the
	// failed lookup above does); a room of another group is the source's own, routed by its group as before
	// (ResolveZoneRoute). Without the sections roomPlace is -1 and room.zone stays the area's zone
	else if( roomPlace >= 0 && bake != NULL )
	{
		//puncho - PB3 (D8): with openings a room of P's group is the source's own too, routed through the doorways by the
		// room flood (a fight in the hall rings the hall); a bake with none folds it into P as before
		//puncho - PB3r1 (AXPB3C-2, the director's ruling): a room of P's group the last room flood left unreached (sealed, a
		// slit, a flat or capped doorway, the label pool full, past 10 hops) folds into P too, as build 148 did, so its
		// reverb is never silent; the bake log names each room of a split zone with no opening
		const int P = reverb.PhysicalZone();
		//puncho - NPB: (B3) by place the room's own group (no area named it) and the graph's openings (A's too)
		const int group = byPlace ? bake->GroupOfRoom( roomPlace ) : room.zone;
		const int numOpenings = byPlace ? occ->NumRoomOpenings() : bake->NumOpenings();
		room.zone = ( P >= 0 && bake->GroupOfRoom( P ) == group && ( numOpenings == 0 || !occ->RoomFloodReached( P, roomPlace ) ) ) ? P : roomPlace;	//puncho - PB4r1 (AXPB4M-1): P's reach
	}
	//puncho end
}
#endif

/*
========================
idSoundEmitterLocal::StartSound

in most cases play sounds immediately, however
  intercept sounds using SSF_FINITE_SPEED_OF_SOUND
  and schedule them for playback later

return: int	- the length of the started sound in msec.
========================
*/
int idSoundEmitterLocal::StartSound( const idSoundShader* shader, const s_channelType channel, float diversity, int shaderFlags, bool allowSlow )
{
	assert( soundWorld != NULL );
	assert( soundWorld->emitters[this->index] == this );

	if( shader == NULL )
	{
		return 0;
	}

	if( s_noSound.GetBool() )
	{
		return 0;
	}

	int currentTime = soundWorld->GetSoundTime();

	bool showStartSound = s_showStartSound.GetBool();
	if( showStartSound )
	{
		idLib::Printf( "%dms: StartSound(%d:%d): %s: ", currentTime, index, channel, shader->GetName() );
	}

	// build the channel parameters by taking the shader parms and optionally overriding
	soundShaderParms_t	chanParms;
	chanParms = shader->parms;
	OverrideParms( &chanParms, &parms, &chanParms );
	chanParms.soundShaderFlags |= shaderFlags;

	if( shader->entries.Num() == 0 )
	{
		if( showStartSound )
		{
			idLib::Printf( S_COLOR_RED "No Entries\n" );
		}
		return 0;
	}

	// PLAY_ONCE sounds will never be restarted while they are running
	if( chanParms.soundShaderFlags & SSF_PLAY_ONCE )
	{
		for( int i = 0; i < channels.Num(); i++ )
		{
			idSoundChannel* chan = channels[i];
			if( chan->soundShader == shader && !chan->CheckForCompletion( currentTime ) )
			{
				if( showStartSound )
				{
					idLib::Printf( S_COLOR_YELLOW "Not started because of playOnce\n" );
				}
				return 0;
			}
		}
	}

	// never play the same sound twice with the same starting time, even
	// if they are on different channels
	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];
		if( chan->soundShader == shader && chan->startTime == currentTime && chan->endTime != 1 )
		{
			if( showStartSound )
			{
				idLib::Printf( S_COLOR_RED "Already started this frame\n" );
			}
			return 0;
		}
	}

	// kill any sound that is currently playing on this channel
	if( channel != SCHANNEL_ANY )
	{
		for( int i = 0; i < channels.Num(); i++ )
		{
			idSoundChannel* chan = channels[i];
			if( chan->soundShader && chan->logicalChannel == channel )
			{
				if( showStartSound )
				{
					idLib::Printf( S_COLOR_YELLOW "OVERRIDE %s: ", chan->soundShader->GetName() );
				}
				channels.RemoveIndex( i );
				soundWorld->FreeSoundChannel( chan );
				break;
			}
		}
	}

	idSoundSample* leadinSample = NULL;
	idSoundSample* loopingSample = NULL;

	if( shader->leadin && ( chanParms.soundShaderFlags & SSF_LOOPING ) )
	{
		leadinSample = shader->entries[0];
		loopingSample = shader->entries.Num() > 1 ? shader->entries[1] : NULL;
	}
	else
	{
		if( shader->entries.Num() == 1 )
		{
			leadinSample = shader->entries[0];
		}
		else
		{
			int choice;
			if( chanParms.soundShaderFlags & SSF_NO_DUPS )
			{
				// Don't select the most recently played entry
				int mostRecentTime = 0;
				int mostRecent = 0;
				for( int i = 0; i < shader->entries.Num(); i++ )
				{
					int entryTime = shader->entries[i]->GetLastPlayedTime();
					if( entryTime > mostRecentTime )
					{
						mostRecentTime = entryTime;
						mostRecent = i;
					}
				}
				choice = ( int )( diversity * ( shader->entries.Num() - 1 ) );
				if( choice >= mostRecent )
				{
					choice++;
				}
			}
			else
			{
				// pick a sound from the list based on the passed diversity
				choice = ( int )( diversity * shader->entries.Num() );
			}
			choice = idMath::ClampInt( 0, shader->entries.Num() - 1, choice );
			leadinSample = shader->entries[choice];
			leadinSample->SetLastPlayedTime( soundWorld->GetSoundTime() );
		}
		if( chanParms.soundShaderFlags & SSF_LOOPING )
		{
			loopingSample = leadinSample;
		}
	}

	// set all the channel parameters here,
	// a hardware voice will be allocated next update if the volume is high enough to be audible
	if( channels.Num() == channels.Max() )
	{
		CheckForCompletion( currentTime );	// as a last chance try to release finished sounds here
		if( channels.Num() == channels.Max() )
		{
			if( showStartSound )
			{
				idLib::Printf( S_COLOR_RED "No free emitter channels!\n" );
			}
			return 0;
		}
	}
	idSoundChannel* chan = soundWorld->AllocSoundChannel();
	if( chan == NULL )
	{
		if( showStartSound )
		{
			idLib::Printf( S_COLOR_RED "No free global channels!\n" );
		}
		return 0;
	}
	channels.Append( chan );
	chan->emitter = this;
	chan->parms = chanParms;
	chan->soundShader = shader;
	chan->logicalChannel = channel;
	chan->leadinSample = leadinSample;
	chan->loopingSample = loopingSample;
	chan->allowSlow = allowSlow;
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-4): the composed parms hold the speaker's or shader's raw; the channel starts with none of its own,
	// every field inherited, and DL's definition row as it stands now (DL2 r2, AXDL12-4: the first resolution reads it)
	chan->parms.energy = 0.0f;
	chan->distanceExplicit = 0;
	chan->distanceResolved = false;
	chan->ResolveDistance();
#endif

	// return length of sound in milliseconds
	int length = chan->leadinSample->LengthInMsec();

	// adjust the start time based on diversity for looping sounds, so they don't all start at the same point
	int startOffset = 0;

	if( chan->IsLooping() && !shader->leadin )
	{
		// looping sounds start at a random point...
		startOffset = soundSystemLocal.random.RandomInt( length );
	}

	chan->startTime = currentTime - startOffset;
#if defined( USE_SOUND_MIXER )
	//puncho - DL8b2 (AXDL8B1-1): the phase starts at the offset in the sample's own time, the pitch its voice gets now
	{
		extern idCVar timescale;
		SndDistancePhase_Start( chan->phase, startOffset, currentTime, soundWorld->slowmoSpeed *
								idMath::ClampFloat( 0.2f, 5.0f, timescale.GetFloat() ) );
	}
#endif

	if( ( chanParms.soundShaderFlags & SSF_LOOPING ) != 0 )
	{
		// This channel will never end!
		chan->endTime = 0;
	}
	else
	{
		// This channel will automatically end at this time
		chan->endTime = chan->startTime + length + 100;
	}
	if( showStartSound )
	{
		if( loopingSample == NULL || leadinSample == loopingSample )
		{
			idLib::Printf( "Playing %s @ %d\n", leadinSample->GetName(), startOffset );
		}
		else
		{
			idLib::Printf( "Playing %s then looping %s\n", leadinSample->GetName(), loopingSample->GetName() );
		}
	}

	return length;
}


/*
========================
idSoundEmitterLocal::OnReloadSound

This is a shortened version of StartSound, called whenever a sound shader is reloaded.
If the emitter is currently playing the given sound shader, restart it so
a change in the sound sample used for a given sound shader will be picked up.
========================
*/
void idSoundEmitterLocal::OnReloadSound( const idDecl* decl )
{
}

/*
========================
idSoundEmitterLocal::StopSound

Can pass SCHANNEL_ANY.
========================
*/
void idSoundEmitterLocal::StopSound( const s_channelType channel )
{
	assert( soundWorld != NULL );
	assert( soundWorld->emitters[this->index] == this );

	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];

		if( channel != SCHANNEL_ANY && chan->logicalChannel != channel )
		{
			continue;
		}
		if( s_showStartSound.GetBool() )
		{
			idLib::Printf( "%dms: StopSound(%d:%d): %s\n", soundWorld->GetSoundTime(), index, channel, chan->soundShader->GetName() );
		}

		// This forces CheckForCompletion to return true
		chan->endTime = 1;
	}
}

/*
========================
idSoundEmitterLocal::ModifySound
========================
*/
void idSoundEmitterLocal::ModifySound( const s_channelType channel, const soundShaderParms_t* parms )
{
	assert( soundWorld != NULL );
	assert( soundWorld->emitters[this->index] == this );

	for( int i = channels.Num() - 1; i >= 0; i-- )
	{
		idSoundChannel* chan = channels[i];
		if( channel != SCHANNEL_ANY && chan->logicalChannel != channel )
		{
			continue;
		}

		if( s_showStartSound.GetBool() )
		{
			idLib::Printf( "%dms: ModifySound(%d:%d): %s\n", soundWorld->GetSoundTime(), index, channel, chan->soundShader->GetName() );
		}

		OverrideParms( &chan->parms, parms, &chan->parms );
#if defined( USE_SOUND_MIXER )
		//puncho - DL2 (R-DL-4): a nonzero scalar is this channel's own from now on (the heartbeat's volume); zeros and a
		// zero energy leave the channel as it was
		if( parms != NULL )
		{
			chan->distanceExplicit |= ( parms->volume != 0.0f ? SND_DISTANCE_FIELD_VOLUME : 0 ) |
									  ( parms->minDistance != 0.0f ? SND_DISTANCE_FIELD_NEAR : 0 ) | ( parms->maxDistance != 0.0f ? SND_DISTANCE_FIELD_MAX : 0 );
		}
		chan->ResolveDistance();
#endif
	}
}

/*
========================
idSoundEmitterLocal::FadeSound
========================
*/
void idSoundEmitterLocal::FadeSound( const s_channelType channel, float to, float over )
{
	assert( soundWorld != NULL );
	assert( soundWorld->emitters[this->index] == this );

	int overMSec = SEC2MS( over );

	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];

		if( channel != SCHANNEL_ANY && chan->logicalChannel != channel )
		{
			continue;
		}
		if( s_showStartSound.GetBool() )
		{
			idLib::Printf( "%dms: FadeSound(%d:%d): %s to %.2fdb over %.2f seconds\n", soundWorld->GetSoundTime(), index, channel, chan->soundShader->GetName(), to, over );
		}

		// fade it
		chan->volumeFade.Fade( to - chan->parms.volume, overMSec, soundWorld->GetSoundTime() );
	}
}

/*
========================
idSoundEmitterLocal::CurrentlyPlaying
========================
*/
bool idSoundEmitterLocal::CurrentlyPlaying( const s_channelType channel ) const
{

	if( channel == SCHANNEL_ANY )
	{
		return ( channels.Num() > 0 );
	}

	for( int i = 0; i < channels.Num(); ++i )
	{
		if( channels[i] != NULL && channels[i]->logicalChannel == channel )
		{
			if( channels[i]->endTime == 1 )
			{
				return false;
			}
			else
			{
				return true;
			}
		}
	}

	return false;
}

/*
========================
idSoundEmitterLocal::CurrentAmplitude
========================
*/
float idSoundEmitterLocal::CurrentAmplitude()
{
	float amplitude = 0.0f;
	int currentTime = soundWorld->GetSoundTime();
	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];
		if( chan == NULL || chan->leadinSample == NULL || currentTime < chan->startTime || ( chan->endTime > 0 && currentTime >= chan->endTime ) )
		{
			continue;
		}
		int relativeTime = currentTime - chan->startTime;
#if defined( USE_SOUND_MIXER )
		relativeTime = Max( 0, relativeTime - chan->phaseLag );	// where a slowed one-shot stands in its sample
#endif
		int leadinLength = chan->leadinSample->LengthInMsec();
		if( relativeTime < leadinLength )
		{
			amplitude = Max( amplitude, chan->leadinSample->GetAmplitude( relativeTime ) );
		}
		else if( chan->loopingSample != NULL )
		{
			const int loopLen = chan->loopingSample->LengthInMsec();
			if( loopLen > 0 )
			{
				amplitude = Max( amplitude, chan->loopingSample->GetAmplitude( ( relativeTime - leadinLength ) % loopLen ) );
			}
		}
	}
	return amplitude;
}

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

/*
========================
idSoundEmitterLocal::ApplyDistanceSpeaker

//puncho - DL2 (R-DL-4): a checked SPEAKER edit: the emitter's own parms for future starts, then the same fields in
each playing channel that inherits them; the caller resolves afterwards
========================
*/
void idSoundEmitterLocal::ApplyDistanceSpeaker( const sndDistanceEdit_t& edit )
{
	if( edit.fields & SND_DISTANCE_FIELD_VOLUME )
	{
		parms.volume = edit.volumeDb;
	}
	if( edit.fields & SND_DISTANCE_FIELD_NEAR )
	{
		parms.minDistance = edit.nearM;
	}
	if( edit.fields & SND_DISTANCE_FIELD_MAX )
	{
		parms.maxDistance = edit.maxM;
	}
	if( edit.energy.op == SND_ENERGY_SET )
	{
		parms.energy = edit.energy.metres;
	}
	else if( edit.energy.op == SND_ENERGY_CLEAR )
	{
		parms.energy = 0.0f;
	}
	for( int i = 0; i < channels.Num(); i++ )
	{
		channels[i]->InheritDistanceFields( edit.fields );
	}
}

/*
========================
idSoundEmitterLocal::RouteRanges

//puncho - DL4a (R-DL-6): each local channel's search range under the energy law into its routeRangeM, outward to a
float: SndDistanceRoute_RangeM at this update's straight distance, its source gain the fadeDB its body sums at this
time (in its order), its carry the applied excess its body would glide down from (a voice heard last update, no snap).
Returns the largest, metres; a global's is 0. DL4 r2 (AXDL4-1): summed (a baked map keeping more than one route) for an
occluded channel, whose routes add by power: its range is E while its straight term is above F
========================
*/
float idSoundEmitterLocal::RouteRanges( const int currentTime, const bool summed )
{
	float range = 0.0f;
	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];
		chan->routeRangeM = 0.0f;
		if( ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 )
		{
			continue;
		}
		if( !chan->distanceResolved )
		{
			chan->ResolveDistance();
		}
		float fadeDB = chan->parms.volume;
		fadeDB += chan->volumeFade.GetVolume( currentTime );
		fadeDB += soundWorld->volumeFade.GetVolume( currentTime );
		fadeDB += soundWorld->pauseFade.GetVolume( currentTime );
		fadeDB += soundWorld->areaFade.GetVolume( currentTime );
		if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
		{
			fadeDB += soundWorld->soundClassFade[chan->parms.soundClass].GetVolume( currentTime );
		}
		const idSoundVoice* voice = chan->hardwareVoice;
		const bool carry = !soundWorld->smoothSnap && chan->excessDB.valid &&
						   !SndRoomDry_SilentBefore( voice != NULL, voice != NULL && voice->RoomDrySilent() );
		//puncho - DL4 r3 (AXDL4R-1): the carry is the composed excess, the law's own carry with the shared one
		const double rangeM = SndDistanceRoute_RangeM( chan->distance, directDistance, fadeDB, carry, chan->excessDB.value +
							  chan->dryCarryDb, summed && ( chan->parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0 );
		//puncho - DL4 r6 (AXDL4R4-3, DR-609): a change of the channel's body kind into the law (its last body the stock
		// law's, or a bypass's) is a cut whose dry re-seeds at the law's own target, so its search takes the law's whole
		// reach E (where the channel can be heard at all), never a range from the other body's excess (round 4: 102.4 m
		// from the stock excess). A fresh channel (0) and the law's own kind keep their range. The kind here is the law's
		// positional or bypass, from the latch and the channel's bypass status, never the route key
		const bool bypass = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 || emitterId == soundWorld->listener.id;
		const unsigned char kind = ( soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK ? 3 : 1 ) + ( unsigned char )bypass;
		const bool cut = chan->bodyKind != 0 && chan->bodyKind != kind && !( chan->bodyKind <= 2 && kind <= 2 );
		chan->routeRangeM = SndDistance_BoundUp( ( cut && rangeM > 0.0 ) ? chan->distance.reachM : rangeM );
		range = Max( range, chan->routeRangeM );
	}
	return range;
}

/*
========================
idSoundEmitterLocal::ShareRoute

//puncho - DL4a (R-DL-6): the emitter's one route of this update to each channel under the law: its bearing and metres,
with SA3-E's loss and filter (withLoss: a baked map's; in view, its walls') or none (the unbaked walk). A channel whose
range the route reaches or passes, or with no route at all, has no path. DL4 r2: key is the route's identity (AXDL4-3);
a channel not occluded (global, the listener's, SSF_NO_OCCLUSION) takes its straight path, the p its dry uses (AXDL4-10),
key 0; p is never under the straight metres (AXDL4-7); each channel's route is this gather's observation (AXDL4-10).
DL4 r3 (AXDL4R-5): a raw length (straight or the route's) not a number or negative gives no path, never p = d
========================
*/
void idSoundEmitterLocal::ShareRoute( const bool withLoss, const int key )
{
	const bool listenerOwn = ( emitterId == soundWorld->listener.id );
	const bool directValid = SndDistance_Finite( directDistance ) && directDistance >= 0.0f;	//puncho - DL4 r3 (AXDL4R-5)
	const bool routeValid = directValid && SndDistance_Finite( spatializedDistance ) && spatializedDistance >= 0.0f;
	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];
		chan->routeObserved = true;
		if( listenerOwn || ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) != 0 )
		{
			chan->routeOrigin = origin;
			chan->routeM = directDistance;
			chan->routeLossDb = 0.0f;
			chan->routePathM = chan->routeM;		//puncho - CR3 r1 (AXCR-O-1): no leg charged
			chan->routePathLossDb = chan->routeLossDb;
			chan->routeOcclusion = 0.0f;
			chan->routePathOcclusion = 0.0f;		//puncho - CR3 r2 (AXCR-O-6)
			chan->routeNoPath = !directValid;
			chan->routeKey = directValid ? 0 : -1;
			continue;
		}
		chan->routeOrigin = spatializedOrigin;
		chan->routeM = Max( spatializedDistance, directDistance );
		chan->routeLossDb = withLoss ? portalLossDb : 0.0f;
		//puncho - CR3 r1 (AXCR-O-1): the same; a baked route's pick replaces both (ResolveChannelRoutes)
		chan->routePathM = chan->routeM;
		chan->routePathLossDb = chan->routeLossDb;
		chan->routeOcclusion = withLoss ? portalOcclusion : 0.0f;
		chan->routePathOcclusion = chan->routeOcclusion;	//puncho - CR3 r2 (AXCR-O-6): the same
		chan->routeNoPath = noPath || !routeValid || !( chan->routeM < chan->routeRangeM );
		chan->routeKey = chan->routeNoPath ? -1 : key;
	}
}

extern idCVar s_doorDistanceAdd;

//puncho - DL4b (R-DL-7): snd_distance_walk.h's graph, the render world's portals at this update's poses and doors. A
// chain's length is ResolveOrigin's: at each portal the point where the line from the last point toward the listener
// meets its plane, slid into its winding (its centre for a line along the plane), plus the door increment through a
// shut one, then the last point to the listener. A chain whose portal no longer leads where it led is not evaluated.
// DL4 r2: shut gives the chain's shut portals (AXDL4-3); a length past float range is FLT_MAX (AXDL4-13). DL4 r3
// (AXDL4R-10): its legs and door increments summed in double and given in metres (SndWalk_ChainMetres)
struct sndWalkPortals_t
{
	idRenderWorld*	renderWorld;
	idVec3			source;
	idVec3			listener;
	int				listenerArea;
	float			doorAdd;

	int NumPortals( const int area ) const
	{
		return renderWorld->NumPortalsInArea( area );
	}
	int OtherArea( const int area, const int ordinal ) const
	{
		const exitPortal_t re = renderWorld->GetPortal( area, ordinal );
		return ( re.areas[0] == area ) ? re.areas[1] : re.areas[0];
	}
	bool Evaluate( const sndWalkHop_t* chain, const int hops, float& length, float point[3], unsigned int& shut ) const
	{
		idVec3 at = source;
		double dist = 0.0;
		shut = 0;
		for( int i = 0; i < hops; i++ )
		{
			if( chain[i].ordinal < 0 || chain[i].ordinal >= NumPortals( chain[i].area ) )
			{
				return false;
			}
			const exitPortal_t re = renderWorld->GetPortal( chain[i].area, chain[i].ordinal );
			const int other = ( re.areas[0] == chain[i].area ) ? re.areas[1] : re.areas[0];
			if( other != ( ( i + 1 < hops ) ? chain[i + 1].area : listenerArea ) )
			{
				return false;
			}
			idPlane pl;
			re.w->GetPlane( pl );
			float scale;
			const idVec3 dir = listener - at;
			idVec3 next;
			if( !pl.RayIntersection( at, dir, scale ) )
			{
				next = re.w->GetCenter();
			}
			else
			{
				next = at + scale * dir;
				for( int k = 0 ; k < re.w->GetNumPoints() ; k++ )
				{
					const int j = ( k + 1 ) % re.w->GetNumPoints();
					const idVec3 edgeDir = ( *( re.w ) )[j].ToVec3() - ( *( re.w ) )[k].ToVec3();
					idVec3 edgeNormal;
					edgeNormal.Cross( pl.Normal(), edgeDir );
					float d = edgeNormal * ( next - ( *( re.w ) )[j].ToVec3() );
					if( d > 0 )
					{
						d /= edgeNormal.Normalize();
						next -= d * edgeNormal;
					}
				}
			}
			const bool door = ( re.blockingBits & ( PS_BLOCK_VIEW | PS_BLOCK_AIR ) ) != 0;
			shut |= door ? ( 1u << i ) : 0u;
			dist += ( double )( next - at ).LengthFast() + ( door ? ( double )doorAdd : 0.0 );
			at = next;
		}
		dist += ( double )( at - listener ).LengthFast();
		point[0] = at.x;
		point[1] = at.y;
		point[2] = at.z;
		return SndWalk_ChainMetres( dist, length );
	}
};

/*
========================
idSoundEmitterLocal::WalkRoute

//puncho - DL4b (R-DL-7): the unbaked route under the energy law: this emitter's walk over the render world's portals,
rooted at its area and the listener's, resumed within the world's grant. Its best chain gives the emitter's route
(metres, its last portal point); none gives no path at rangeM. In view or in no area the route is direct and the walk
unrooted. A positional occluded channel's first walked update with no route held is a delayed start
========================
*/
void idSoundEmitterLocal::WalkRoute( const int soundInArea, const float rangeM )
{
	idSoundWorldLocal* world = soundWorld;
	if( soundInArea == -1 || soundInArea == world->listener.area || world->renderWorld == NULL )
	{
		walk.sourceArea = -1;
		walk.waited = 0;	//puncho - DL4 r2 (AXDL4-5): a walker in view waits for nothing
		//puncho - DL8b1 (AXDL4R-7): heard direct within the channel's own range (the walked test below, on the straight
		// metres) from its first update on: a start never later counted as delayed, and no success out of its range
		for( int i = 0; i < channels.Num(); i++ )
		{
			idSoundChannel* chan = channels[i];
			if( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 )
			{
				SndWalk_Outcome( world->walks, chan->routeSeen, chan->routeFound, false, directDistance < chan->routeRangeM );
			}
		}
		return;
	}
	sndWalkPortals_t graph;
	graph.renderWorld = world->renderWorld;
	graph.source = origin;
	graph.listener = world->listener.pos;
	graph.listenerArea = world->listener.area;
	graph.doorAdd = SndWalk_DoorAdd( s_doorDistanceAdd.GetFloat() );
	const float source[3] = { origin.x, origin.y, origin.z };
	const float listener[3] = { graph.listener.x, graph.listener.y, graph.listener.z };
	SndWalk_Root( walk, soundInArea, world->listener.area, world->walkEpoch, source, listener );
	const int allowance = SndWalk_Allowance( world->walks, walk );
	SndWalk_Charge( world->walks, walk, allowance, SndWalk_Advance( walk, graph, allowance ) );
	if( allowance < world->walks.share )
	{
		world->walkDeferred.Append( this );	//puncho - DL8b1 (AXDL4R2-2): for the second pass (WalkAgain)
	}
	if( walk.bestHops > 0 )
	{
		spatializedDistance = walk.bestLength;	//puncho - DL4 r3 (AXDL4R-10): metres already
		spatializedOrigin.Set( walk.bestPoint[0], walk.bestPoint[1], walk.bestPoint[2] );
	}
	else
	{
		spatializedDistance = rangeM;
		noPath = true;
	}
	//puncho - DL4 r2 (AXDL4-9): each channel's own outcome: routed, a route held within its range at this update
	// (ShareRoute's test); its first walked update without one is delayed; routeFound, any update since its start held one
	const float heldM = Max( spatializedDistance, directDistance );
	for( int i = 0; i < channels.Num(); i++ )
	{
		idSoundChannel* chan = channels[i];
		if( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) != 0 )
		{
			continue;
		}
		const bool routed = ( walk.bestHops > 0 ) && heldM < chan->routeRangeM;
		SndWalk_Outcome( world->walks, chan->routeSeen, chan->routeFound, true, routed );	//puncho - DL8b1 (AXDL4R-7)
	}
}

/*
========================
idSoundEmitterLocal::WalkAgain

//puncho - DL8b1 (AXDL4R2-2): the walk's second pass (snd_distance_walk.h's SndWalk_Second), from its world's WalkIdle
after every emitter's update: the walk this update's first pass deferred resumes within the rest of its share from the
edges the first pass left idle, on the graph of the same poses and doors; the route it finds is held from the next update
========================
*/
void idSoundEmitterLocal::WalkAgain()
{
	idSoundWorldLocal* world = soundWorld;
	if( world->renderWorld == NULL || walk.sourceArea < 0 )
	{
		return;
	}
	sndWalkPortals_t graph;
	graph.renderWorld = world->renderWorld;
	graph.source = origin;
	graph.listener = world->listener.pos;
	graph.listenerArea = world->listener.area;
	graph.doorAdd = SndWalk_DoorAdd( s_doorDistanceAdd.GetFloat() );
	SndWalk_Second( world->walks, walk, graph );
}
#endif
