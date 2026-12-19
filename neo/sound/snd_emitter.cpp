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

idCVar s_singleEmitter( "s_singleEmitter", "0", CVAR_INTEGER, "mute all sounds but this emitter" );
idCVar s_showStartSound( "s_showStartSound", "0", CVAR_BOOL, "print a message every time a sound starts/stops" );
idCVar s_useOcclusion( "s_useOcclusion", "1", CVAR_BOOL, "Attenuate sounds based on walls" );

extern idCVar s_noSound;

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
			else if( s_np0Trace.GetInteger() != 0 )
			{
				//puncho - NPB r1: (print only, item 3's gate) the room kept and the trace-free room build 190 would have played this update
				common->Printf( "NPC move t %d e %d kept %d free %d at %.1f %.1f %.1f\n", soundWorld->GetSoundTime(), index, roomPlace,
								occ->PlaceCorrectChain( label, origin.ToFloatPtr() ), origin.x, origin.y, origin.z );
			}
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
