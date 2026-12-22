/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#include "Game_local.h"
#if defined( USE_SOUND_MIXER )
#include <float.h>
#include "../sound/snd_energyOverrides.h"	//puncho - DLE6 (R-DLE-9): the speaker edit the bridge sends, pure
#endif

/*
===============================================================================

  SOUND

===============================================================================
*/

const idEventDef EV_Speaker_On( "On", NULL );
const idEventDef EV_Speaker_Off( "Off", NULL );
const idEventDef EV_Speaker_Timer( "<timer>", NULL );

CLASS_DECLARATION( idEntity, idSound )
EVENT( EV_Activate,				idSound::Event_Trigger )
EVENT( EV_Speaker_On,			idSound::Event_On )
EVENT( EV_Speaker_Off,			idSound::Event_Off )
EVENT( EV_Speaker_Timer,		idSound::Event_Timer )
END_CLASS


/*
================
idSound::idSound
================
*/
idSound::idSound()
{
	lastSoundVol = 0.0f;
	soundVol = 0.0f;
	shakeTranslate.Zero();
	shakeRotate.Zero();
	random = 0.0f;
	wait = 0.0f;
	timerOn = false;
	playingUntilTime = 0;
#if defined( USE_SOUND_MIXER )
	dleOwned = false;	//puncho - DLE r2 (AXDLEB-14): authored playback until the editor's Play or Stop
	dleStopped = false;
	dleEditorPlaced = false;	//puncho - DLE r5 (AXDLEBR3-4): a map spawn until the sound editor marks its placement
#endif
}

/*
================
idSound::Save
================
*/
void idSound::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( lastSoundVol );
	savefile->WriteFloat( soundVol );
	savefile->WriteFloat( random );
	savefile->WriteFloat( wait );
	savefile->WriteBool( timerOn );
	savefile->WriteVec3( shakeTranslate );
	savefile->WriteAngles( shakeRotate );
	savefile->WriteInt( playingUntilTime );
}

/*
================
idSound::Restore
================
*/
void idSound::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( lastSoundVol );
	savefile->ReadFloat( soundVol );
	savefile->ReadFloat( random );
	savefile->ReadFloat( wait );
	savefile->ReadBool( timerOn );
	savefile->ReadVec3( shakeTranslate );
	savefile->ReadAngles( shakeRotate );
	savefile->ReadInt( playingUntilTime );
}

/*
================
idSound::Spawn
================
*/
void idSound::Spawn()
{
	spawnArgs.GetVector( "move", "0 0 0", shakeTranslate );
	spawnArgs.GetAngles( "rotate", "0 0 0", shakeRotate );
	spawnArgs.GetFloat( "random", "0", random );
	spawnArgs.GetFloat( "wait", "0", wait );

	if( ( wait > 0.0f ) && ( random >= wait ) )
	{
		random = wait - 0.001;
		gameLocal.Warning( "speaker '%s' at (%s) has random >= wait", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ) );
	}

	soundVol		= 0.0f;
	lastSoundVol	= 0.0f;

	if( ( shakeRotate != ang_zero ) || ( shakeTranslate != vec3_zero ) )
	{
		BecomeActive( TH_THINK );
	}

	if( !refSound.waitfortrigger && ( wait > 0.0f ) )
	{
		timerOn = true;
		PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
	}
	else
	{
		timerOn = false;
	}
}

/*
================
idSound::Event_Trigger

this will toggle the idle idSound on and off
================
*/
void idSound::Event_Trigger( idEntity* activator )
{
#if defined( USE_SOUND_MIXER )
	//puncho - DLE6 (AXDLEB-14): gameplay takes the speaker back: the editor's ownership is released on handover, so its
	// playback reads what gameplay starts or stops
	dleOwned = false;
	dleStopped = false;
#endif
	if( wait > 0.0f )
	{
		if( timerOn )
		{
			timerOn = false;
			CancelEvents( &EV_Speaker_Timer );
		}
		else
		{
			timerOn = true;
			DoSound( true );
			PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
		}
	}
	else
	{
		if( common->IsMultiplayer() )
		{
			if( refSound.referenceSound && ( gameLocal.time < playingUntilTime ) )
			{
				DoSound( false );
			}
			else
			{
				DoSound( true );
			}
		}
		else
		{
			if( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() )
			{
				DoSound( false );
			}
			else
			{
				DoSound( true );
			}
		}
	}
}

/*
================
idSound::Event_Timer
================
*/
void idSound::Event_Timer()
{
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r2 (AXDLEB-14): under the editor's Play a looping shader keeps its one voice: each start is a new
	// SND_CHANNEL_ANY loop, so the repeat starts one only once the voice ended; authored speakers repeat as before
	const int shaderFlags = ( refSound.shader != NULL ) ? refSound.shader->GetParms()->soundShaderFlags : 0;
	const bool looping = ( ( refSound.parms.soundShaderFlags | shaderFlags ) & SSF_LOOPING ) != 0;
	if( !( dleOwned && looping && refSound.referenceSound != NULL && refSound.referenceSound->CurrentlyPlaying() ) )
	{
		DoSound( true );
		dleStopped = false;	//puncho - DLE6 (AXDLEB-14): the repeat's voice is a real one, the editor's playback reads it
	}
#else
	DoSound( true );
#endif
	PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
}

/*
================
idSound::Think
================
*/
void idSound::Think()
{
	idAngles	ang;

	// run physics
	RunPhysics();

	// clear out our update visuals think flag since we never call Present
	BecomeInactive( TH_UPDATEVISUALS );
}

/*
===============
idSound::UpdateChangableSpawnArgs
===============
*/
void idSound::UpdateChangeableSpawnArgs( const idDict* source )
{

	idEntity::UpdateChangeableSpawnArgs( source );

	if( source )
	{
		FreeSoundEmitter( true );
		spawnArgs.Copy( *source );
		idSoundEmitter* saveRef = refSound.referenceSound;
		gameEdit->ParseSpawnArgsToRefSound( &spawnArgs, &refSound );
		refSound.referenceSound = saveRef;

		idVec3 origin;
		idMat3 axis;

		if( GetPhysicsToSoundTransform( origin, axis ) )
		{
			refSound.origin = GetPhysics()->GetOrigin() + origin * axis;
		}
		else
		{
			refSound.origin = GetPhysics()->GetOrigin();
		}

		spawnArgs.GetFloat( "random", "0", random );
		spawnArgs.GetFloat( "wait", "0", wait );

		if( ( wait > 0.0f ) && ( random >= wait ) )
		{
			random = wait - 0.001;
			gameLocal.Warning( "speaker '%s' at (%s) has random >= wait", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ) );
		}

		if( !refSound.waitfortrigger && ( wait > 0.0f ) )
		{
			timerOn = true;
			DoSound( false );
			CancelEvents( &EV_Speaker_Timer );
			PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
		}
		else  if( !refSound.waitfortrigger && !( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() ) )
		{
			// start it if it isn't already playing, and we aren't waitForTrigger
			DoSound( true );
			timerOn = false;
		}
	}
}

/*
===============
idSound::SetSound
===============
*/
void idSound::SetSound( const char* sound, int channel )
{
	const idSoundShader* shader = declManager->FindSound( sound );
	if( shader != refSound.shader )
	{
		FreeSoundEmitter( true );
	}
	gameEdit->ParseSpawnArgsToRefSound( &spawnArgs, &refSound );
	refSound.shader = shader;
#if defined( USE_SOUND_MIXER )
	//puncho - DLE6r2 (AXDLE6-6): a script's new sound hands the speaker back to gameplay, as Event_Trigger does
	dleOwned = false;
	dleStopped = false;
#endif
	// start it if it isn't already playing, and we aren't waitForTrigger
	if( !refSound.waitfortrigger && !( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() ) )
	{
		DoSound( true );
	}
}

/*
================
idSound::DoSound
================
*/
void idSound::DoSound( bool play )
{
	if( play )
	{
		StartSoundShader( refSound.shader, SND_CHANNEL_ANY, refSound.parms.soundShaderFlags, true, &playingUntilTime );
		playingUntilTime += gameLocal.time;
	}
	else
	{
		StopSound( SND_CHANNEL_ANY, true );
		playingUntilTime = 0;
	}
}

/*
================
idSound::Event_On
================
*/
void idSound::Event_On()
{
#if defined( USE_SOUND_MIXER )
	dleOwned = false;	//puncho - DLE6 (AXDLEB-14): the handover, as in Event_Trigger
	dleStopped = false;
#endif
	if( wait > 0.0f )
	{
		timerOn = true;
		PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
	}
	DoSound( true );
}

/*
================
idSound::Event_Off
================
*/
void idSound::Event_Off()
{
#if defined( USE_SOUND_MIXER )
	dleOwned = false;	//puncho - DLE6 (AXDLEB-14): the handover, as in Event_Trigger
	dleStopped = false;
#endif
	if( timerOn )
	{
		timerOn = false;
		CancelEvents( &EV_Speaker_Timer );
	}
	DoSound( false );
}

/*
================
idSound::EditSpeakerPlayback
================
*/
#if defined( USE_SOUND_MIXER )
//puncho - DLE r2 (AXDLEB-13): the editor's re-read of the speaker keys, as UpdateChangeableSpawnArgs reads them but
// without FreeSoundEmitter: the emitter and the listener identity the parse zeroes are kept
void idSound::DleReparse()
{
	idSoundEmitter* saveRef = refSound.referenceSound;
	const int listenerId = refSound.listenerId;
	gameEdit->ParseSpawnArgsToRefSound( &spawnArgs, &refSound );
	refSound.referenceSound = saveRef;
	refSound.listenerId = listenerId;

	idVec3 origin;
	idMat3 axis;
	if( GetPhysicsToSoundTransform( origin, axis ) )
	{
		refSound.origin = GetPhysics()->GetOrigin() + origin * axis;
	}
	else
	{
		refSound.origin = GetPhysics()->GetOrigin();
	}

	spawnArgs.GetFloat( "random", "0", random );
	spawnArgs.GetFloat( "wait", "0", wait );
	if( ( wait > 0.0f ) && ( random >= wait ) )
	{
		random = wait - 0.001;
		gameLocal.Warning( "speaker '%s' at (%s) has random >= wait", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ) );
	}
}

//puncho - DLE3e (R-DLE-3): the editor's play, stop and reconcile for the real speaker; an unknown action is
// an error the editor must not send; DLE r2 (AXDLEB-13, -14): the editor owns the playback from its first Play
// or Stop: one voice, and one repeat cancelled and reposted (a posted event timerOn does not count)
bool idSound::EditSpeakerPlayback( int action )
{
	if( action == DLE_SPEAKER_PLAY )
	{
		//puncho - DLE6 (AXDLEB-14): the takeover (the editor's first word since gameplay had the speaker) collapses voices
		// that overlap (repeats of a sound longer than its wait) to the one Play keeps: stopped, then started once; one
		// voice already playing is kept as it plays. The count is DL's ACQUIRE over the emitter's live channels
		//puncho - DLE6r2 (AXDLE6-6): kept before anything sets dleOwned: whether this Play takes the speaker over from gameplay
		const bool takeover = !dleOwned;
		int voices = 0;
		if( !dleOwned && refSound.referenceSound != NULL )
		{
			sndDistanceQuery_t q;
			memset( &q, 0, sizeof( q ) );
			q.kind = SND_DISTANCE_QUERY_ACQUIRE;
			q.mode = 1;
			q.distanceM = 1.0;
			q.world = gameSoundWorld;
			q.emitter = refSound.referenceSound;
			sndDistanceResult_t r;
			for( q.ordinal = 0; q.ordinal < 2 && soundSystem->QueryDistance( q, r ); q.ordinal++ )
			{
				voices++;
			}
		}
		if( voices > 1 )
		{
			DoSound( false );
		}
		//puncho - DLE3e (R-DLE-3): on a playing speaker, a second Play adds no voice; DLE r2 (AXDLEB-13): a voice
		// the editor stopped this turn can still read as playing, so after a Stop Play always starts one
		//puncho - DLE6r2 (AXDLE6-6): a takeover whose ACQUIRE counts no voice (a stopped or finished channel is still
		// listed, so CurrentlyPlaying() reads true) starts one; nothing else in the condition changes
		if( voices > 1 || ( takeover && voices == 0 ) || dleStopped || !( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() ) )
		{
			DoSound( true );
		}
		CancelEvents( &EV_Speaker_Timer );
		timerOn = false;
		if( wait > 0.0f )
		{
			timerOn = true;
			PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
		}
		dleOwned = true;
		dleStopped = false;
		return true;
	}

	if( action == DLE_SPEAKER_STOP )
	{
		//puncho - DLE r2 (AXDLEB-14): the voice and every posted repeat
		CancelEvents( &EV_Speaker_Timer );
		timerOn = false;
		DoSound( false );
		dleOwned = true;
		dleStopped = true;
		return true;
	}

	if( action == DLE_SPEAKER_RECONCILE )
	{
		//puncho - DLE3e (R-DLE-3): was the speaker audible or repeating? it plays again after the re-read only then
		//puncho - DLE6 (AXDLEB-14): the voice and the repeat are independent states: each comes back only if it was on, so
		// a silent speaker waiting for its repeat is not started by an edit, and a playing one without a repeat gets none
		const bool wasPlaying = !dleStopped && refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying();
		const bool wasTimer = timerOn;
		CancelEvents( &EV_Speaker_Timer );
		timerOn = false;
		DoSound( false );
		DleReparse();

		//puncho - DLE r2 (AXDLEB-13): the stopped voice still reads as playing this turn, so the restart is explicit
		if( wasPlaying )
		{
			DoSound( true );
		}
		if( wasTimer && wait > 0.0f )
		{
			timerOn = true;
			PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
		}
		dleOwned = true;
		dleStopped = !wasPlaying;
		return true;
	}

	return false;
}

//puncho - DLE r2 (AXDLEB-13): the playback a selection captures: a voice of the speaker's own (one the editor
// stopped does not count) and a posted repeat
void idSound::GetEditorPlayback( bool& playing, bool& timerPosted ) const
{
	playing = !dleStopped && refSound.referenceSound != NULL && refSound.referenceSound->CurrentlyPlaying();
	timerPosted = timerOn;
}

//puncho - DLE r2 (AXDLEB-13): a discard's playback: the keys re-read only when they changed, then the captured voice
// and repeat put back explicitly, and the speaker returned to its authored behaviour
void idSound::RestoreEditorPlayback( bool reparse, bool playing, bool timerPosted )
{
	CancelEvents( &EV_Speaker_Timer );
	timerOn = false;
	bool restart = dleStopped;
	if( reparse )
	{
		DoSound( false );
		DleReparse();
		restart = true;
	}
	if( playing )
	{
		if( restart || !( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() ) )
		{
			DoSound( true );
		}
	}
	else
	{
		DoSound( false );
	}
	if( timerPosted && wait > 0.0f )
	{
		timerOn = true;
		PostEventSec( &EV_Speaker_Timer, wait + gameLocal.random.CRandomFloat() * random );
	}
	dleOwned = false;
	dleStopped = false;
}

//puncho - DLE r5 (AXDLEBR3-4): the sound editor's placement mark, set once at its spawn and never cleared: the entity goes
// when an ordinary map spawn replaces it
void idSound::DleMarkEditorPlaced()
{
	dleEditorPlaced = true;
}

//puncho - DLE r5 (AXDLEBR3-4): the world store's test, for any entity: a speaker the sound editor placed
bool idSound::DleEditorPlaced( const idEntity* ent )
{
	return ent != NULL && ent->IsType( idSound::Type ) && static_cast<const idSound*>( ent )->dleEditorPlaced;
}

//puncho - DLE6 (R-DLE-8): the inspector's RAW inputs as a future start would compose them (OverrideParms: the speaker's
// value when not 0, else the shader's), the installed raw and dB, and the emitter a CHANNEL acquire names
void idSound::DleGetDistance( dleSpeakerDistance_t& out ) const
{
	const soundShaderParms_t* shader = ( refSound.shader != NULL ) ? refSound.shader->GetParms() : NULL;
	const soundShaderParms_t& own = refSound.parms;
	out.world = gameSoundWorld;
	out.emitter = refSound.referenceSound;
	out.legacyMinM = ( own.minDistance != 0.0f || shader == NULL ) ? own.minDistance : shader->minDistance;
	out.legacyMaxM = ( own.maxDistance != 0.0f || shader == NULL ) ? own.maxDistance : shader->maxDistance;
	out.speakerM = own.energy;
	out.shaderM = ( shader != NULL ) ? shader->energy : 0.0f;
	out.volumeDb = own.volume;
	out.shaderDb = ( shader != NULL ) ? shader->volume : 0.0f;
	out.bypass = ( ( own.soundShaderFlags | ( ( shader != NULL ) ? shader->soundShaderFlags : 0 ) ) & SSF_GLOBAL ) != 0;
	if( refSound.referenceSound != NULL )
	{
		out.origin = refSound.origin;
	}
	else
	{
		//puncho - DLE6r2 (AXDLE6-5): a stopped or unbound speaker is moved without UpdateSound refreshing refSound.origin,
		// so the readout takes the origin the refresh would give, the physics origin with the sound transform when it has one
		idVec3 origin;
		idMat3 axis;
		if( const_cast< idSound* >( this )->GetPhysicsToSoundTransform( origin, axis ) )
		{
			out.origin = GetPhysics()->GetOrigin() + origin * axis;
		}
		else
		{
			out.origin = GetPhysics()->GetOrigin();
		}
	}
	out.definition = ( refSound.shader != NULL ) ? refSound.shader->GetName() : "";
}

//puncho - DLE6 (R-DLE-9): a live reach and dB edit as the contract's model commits one: the SPEAKER edit from the keys
// as the engine reads them back, sent only for a bound emitter, then on true the keys and the refSound's two fields
// installed in the same serial turn, before any UpdateSound republishes them; no reparse and no restart, so the loop
// keeps its sample, clock and fades. On false nothing changes
bool idSound::DleEditDistance( const idDict& keys, idStr& why )
{
	// Split s_energy/s_volume (validated by SndEnergy_SpeakerEdit) from stock s_mindistance/s_maxdistance
	// so all four distance keys update smoothly in-place via RefreshDistance without restarting voices.
	idDict energyKeys;
	sndDistanceEdit_t e;
	memset( &e, 0, sizeof( e ) );
	e.target = SND_DISTANCE_EDIT_SPEAKER;
	e.energy.op = SND_ENERGY_UNCHANGED;

	bool hasStockMin = false;
	bool hasStockMax = false;
	float stockMin = 0.0f;
	float stockMax = 0.0f;

	for( int i = 0; i < keys.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = keys.GetKeyVal( i );
		const char* k = kv->GetKey().c_str();
		const char* vStr = kv->GetValue().c_str();
		if( idStr::Icmp( k, "s_mindistance" ) == 0 || idStr::Icmp( k, "s_maxdistance" ) == 0 )
		{
			float v = 0.0f;
			if( vStr[ 0 ] != '\0' )
			{
				char* endPtr = NULL;
				v = strtof( vStr, &endPtr );
				while( endPtr != NULL && ( *endPtr == ' ' || *endPtr == '\t' ) )
				{
					endPtr++;
				}
				if( endPtr == vStr || ( endPtr != NULL && *endPtr != '\0' ) || !( v >= 0.0f && v <= FLT_MAX ) )
				{
					why.Format( "%s: '%s' is not a valid non-negative distance in metres", k, vStr );
					return false;
				}
			}
			if( idStr::Icmp( k, "s_mindistance" ) == 0 )
			{
				hasStockMin = true;
				stockMin = v;
			}
			else
			{
				hasStockMax = true;
				stockMax = v;
			}
		}
		else
		{
			energyKeys.Set( k, vStr );
		}
	}

	if( energyKeys.GetNumKeyVals() > 0 )
	{
		if( !SndEnergy_SpeakerEdit( energyKeys, e, why ) )
		{
			return false;
		}
	}
	else if( !hasStockMin && !hasStockMax )
	{
		why = "no distance keys supplied";
		return false;
	}

	if( hasStockMin )
	{
		e.fields |= SND_DISTANCE_FIELD_NEAR;
		e.nearM = stockMin;
	}
	if( hasStockMax )
	{
		e.fields |= SND_DISTANCE_FIELD_MAX;
		e.maxM = stockMax;
	}

	if( refSound.referenceSound != NULL )
	{
		e.world = gameSoundWorld;
		e.emitter = refSound.referenceSound;
		if( !soundSystem->RefreshDistance( &e, 1 ) )
		{
			why = "the distance law refused the edit: nothing changed";
			return false;
		}
	}
	SndEnergy_ApplyKeys( keys, spawnArgs );
	if( e.energy.op != SND_ENERGY_UNCHANGED )
	{
		refSound.parms.energy = e.energy.metres;	// SET's metres, 0 for CLEAR: the key as the parse reads it
	}
	if( ( e.fields & SND_DISTANCE_FIELD_VOLUME ) != 0 )
	{
		refSound.parms.volume = e.volumeDb;
	}
	if( hasStockMin )
	{
		refSound.parms.minDistance = stockMin;
	}
	if( hasStockMax )
	{
		refSound.parms.maxDistance = stockMax;
	}
	return true;
}
#endif

/*
===============
idSound::ShowEditingDialog
===============
*/
void idSound::ShowEditingDialog()
{
}


void idSound::CarryTransitionSound()
{
	if( spawnArgs.GetBool( "s_global" ) && spawnArgs.GetBool( "s_transition" ) && refSound.referenceSound != NULL && gameSoundWorld->CarryEmitter( refSound.referenceSound, spawnArgs.GetString( "s_shader" ) ) )
	{
		refSound.referenceSound = NULL;
		renderEntity.referenceSound = NULL;
	}
}
