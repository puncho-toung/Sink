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
/*

Various utility objects and functions.

*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"

/*
===============================================================================

	idShaking

===============================================================================
*/

CLASS_DECLARATION( idEntity, idShaking )
EVENT( EV_Activate,				idShaking::Event_Activate )
END_CLASS

/*
===============
idShaking::idShaking
===============
*/
idShaking::idShaking()
{
	active = false;
}

/*
===============
idShaking::Save
===============
*/
void idShaking::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( active );
	savefile->WriteStaticObject( physicsObj );
}

/*
===============
idShaking::Restore
===============
*/
void idShaking::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( active );
	savefile->ReadStaticObject( physicsObj );
	RestorePhysics( &physicsObj );
}

/*
===============
idShaking::Spawn
===============
*/
void idShaking::Spawn()
{
	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	SetPhysics( &physicsObj );

	active = false;
	if( !spawnArgs.GetBool( "start_off" ) )
	{
		BeginShaking();
	}
}

/*
================
idShaking::BeginShaking
================
*/
void idShaking::BeginShaking()
{
	int			phase;
	idAngles	shake;
	int			period;

	active = true;
	phase = gameLocal.random.RandomInt( 1000 );
	shake = spawnArgs.GetAngles( "shake", "0.5 0.5 0.5" );
	period = spawnArgs.GetFloat( "period", "0.05" ) * 1000;
	physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_DECELSINE | EXTRAPOLATION_NOSTOP ), phase, period * 0.25f, GetPhysics()->GetAxis().ToAngles(), shake, ang_zero );
}

/*
================
idShaking::Event_Activate
================
*/
void idShaking::Event_Activate( idEntity* activator )
{
	if( !active )
	{
		BeginShaking();
	}
	else
	{
		active = false;
		physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, physicsObj.GetAxis().ToAngles(), ang_zero, ang_zero );
	}
}

/*
===============================================================================

	idEarthQuake

===============================================================================
*/

CLASS_DECLARATION( idEntity, idEarthQuake )
EVENT( EV_Activate,				idEarthQuake::Event_Activate )
END_CLASS

/*
===============
idEarthQuake::idEarthQuake
===============
*/
idEarthQuake::idEarthQuake()
{
	wait = 0.0f;
	random = 0.0f;
	nextTriggerTime = 0;
	shakeStopTime = 0;
	triggered = false;
	playerOriented = false;
	disabled = false;
	shakeTime = 0.0f;
}

/*
===============
idEarthQuake::Save
===============
*/
void idEarthQuake::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( nextTriggerTime );
	savefile->WriteInt( shakeStopTime );
	savefile->WriteFloat( wait );
	savefile->WriteFloat( random );
	savefile->WriteBool( triggered );
	savefile->WriteBool( playerOriented );
	savefile->WriteBool( disabled );
	savefile->WriteFloat( shakeTime );
}

/*
===============
idEarthQuake::Restore
===============
*/
void idEarthQuake::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( nextTriggerTime );
	savefile->ReadInt( shakeStopTime );
	savefile->ReadFloat( wait );
	savefile->ReadFloat( random );
	savefile->ReadBool( triggered );
	savefile->ReadBool( playerOriented );
	savefile->ReadBool( disabled );
	savefile->ReadFloat( shakeTime );

	if( shakeStopTime > gameLocal.time )
	{
		BecomeActive( TH_THINK );
	}
}

/*
===============
idEarthQuake::Spawn
===============
*/
void idEarthQuake::Spawn()
{
	nextTriggerTime = 0;
	shakeStopTime = 0;
	wait = spawnArgs.GetFloat( "wait", "15" );
	random = spawnArgs.GetFloat( "random", "5" );
	triggered = spawnArgs.GetBool( "triggered" );
	playerOriented = spawnArgs.GetBool( "playerOriented" );
	disabled = false;
	shakeTime = spawnArgs.GetFloat( "shakeTime", "0" );

	if( !triggered )
	{
		PostEventSec( &EV_Activate, spawnArgs.GetFloat( "wait" ), this );
	}
	BecomeInactive( TH_THINK );
}

/*
================
idEarthQuake::Event_Activate
================
*/
void idEarthQuake::Event_Activate( idEntity* activator )
{

	if( nextTriggerTime > gameLocal.time )
	{
		return;
	}

	if( disabled && activator == this )
	{
		return;
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		return;
	}

	nextTriggerTime = 0;

	if( !triggered && activator != this )
	{
		// if we are not triggered ( i.e. random ), disable or enable
		disabled ^= 1;
		if( disabled )
		{
			return;
		}
		else
		{
			PostEventSec( &EV_Activate, wait + random * gameLocal.random.CRandomFloat(), this );
		}
	}

	ActivateTargets( activator );

	const idSoundShader* shader = declManager->FindSound( spawnArgs.GetString( "snd_quake" ) );
	if( playerOriented )
	{
		player->StartSoundShader( shader, SND_CHANNEL_ANY, SSF_GLOBAL, false, NULL );
	}
	else
	{
		StartSoundShader( shader, SND_CHANNEL_ANY, SSF_GLOBAL, false, NULL );
	}

	if( shakeTime > 0.0f )
	{
		shakeStopTime = gameLocal.time + SEC2MS( shakeTime );
		BecomeActive( TH_THINK );
	}

	if( wait > 0.0f )
	{
		if( !triggered )
		{
			PostEventSec( &EV_Activate, wait + random * gameLocal.random.CRandomFloat(), this );
		}
		else
		{
			nextTriggerTime = gameLocal.time + SEC2MS( wait + random * gameLocal.random.CRandomFloat() );
		}
	}
	else if( shakeTime == 0.0f )
	{
		PostEventMS( &EV_Remove, 0 );
	}
}


/*
===============
idEarthQuake::Think
================
*/
void idEarthQuake::Think()
{
	if( GetThinkFlags() & TH_THINK )
	{
		if( gameLocal.time > shakeStopTime )
		{
			BecomeInactive( TH_THINK );
			if( wait <= 0.0f )
			{
				PostEventMS( &EV_Remove, 0 );
			}
			return;
		}
		float shakeVolume = gameSoundWorld->CurrentShakeAmplitude();
		gameLocal.RadiusPush( GetPhysics()->GetOrigin(), 256, 1500 * shakeVolume, this, this, 1.0f, true );
	}
	BecomeInactive( TH_UPDATEVISUALS );
}

/*
===============================================================================

	idFuncPortal

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncPortal )
EVENT( EV_Activate,				idFuncPortal::Event_Activate )
END_CLASS

/*
===============
idFuncPortal::idFuncPortal
===============
*/
idFuncPortal::idFuncPortal()
{
	portal = 0;
	state = false;
}

/*
===============
idFuncPortal::Save
===============
*/
void idFuncPortal::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( ( int )portal );
	savefile->WriteBool( state );
}

/*
===============
idFuncPortal::Restore
===============
*/
void idFuncPortal::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( ( int& )portal );
	savefile->ReadBool( state );
	gameLocal.SetPortalState( portal, state ? PS_BLOCK_ALL : PS_BLOCK_NONE );
}

/*
===============
idFuncPortal::Spawn
===============
*/
void idFuncPortal::Spawn()
{
	portal = gameRenderWorld->FindPortal( GetPhysics()->GetAbsBounds().Expand( 32.0f ) );
	if( portal > 0 )
	{
		state = spawnArgs.GetBool( "start_on" );
		gameLocal.SetPortalState( portal, state ? PS_BLOCK_ALL : PS_BLOCK_NONE );
	}
}

/*
================
idFuncPortal::Event_Activate
================
*/
void idFuncPortal::Event_Activate( idEntity* activator )
{
	if( portal > 0 )
	{
		state = !state;
		gameLocal.SetPortalState( portal, state ? PS_BLOCK_ALL : PS_BLOCK_NONE );
	}
}

/*
===============================================================================

	idFuncAASPortal

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncAASPortal )
EVENT( EV_Activate,				idFuncAASPortal::Event_Activate )
END_CLASS

/*
===============
idFuncAASPortal::idFuncAASPortal
===============
*/
idFuncAASPortal::idFuncAASPortal()
{
	state = false;
	warnedNoAreas = false;
}

/*
===============
idFuncAASPortal::~idFuncAASPortal
===============
*/
idFuncAASPortal::~idFuncAASPortal()
{
	if( AAS_ObstacleFixActive() )
	{
		gameLocal.ReleaseAASAreaState( this );
	}
}

/*
===============
idFuncAASPortal::Save
===============
*/
void idFuncAASPortal::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( state );
}

/*
===============
idFuncAASPortal::Restore
===============
*/
void idFuncAASPortal::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( state );
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_PORTAL, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state );
	}
}

/*
===============
idFuncAASPortal::Spawn
===============
*/
void idFuncAASPortal::Spawn()
{
	state = spawnArgs.GetBool( "start_on" );
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_PORTAL, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state );
	}
}

/*
================
idFuncAASPortal::Event_Activate
================
*/
void idFuncAASPortal::Event_Activate( idEntity* activator )
{
	state ^= 1;
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_PORTAL, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, state );
	}
}

/*
===============================================================================

	idFuncAASObstacle

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncAASObstacle )
EVENT( EV_Activate,				idFuncAASObstacle::Event_Activate )
END_CLASS

/*
===============
idFuncAASObstacle::idFuncAASObstacle
===============
*/
idFuncAASObstacle::idFuncAASObstacle()
{
	state = false;
	warnedNoAreas = false;
}

/*
===============
idFuncAASObstacle::~idFuncAASObstacle
===============
*/
idFuncAASObstacle::~idFuncAASObstacle()
{
	if( AAS_ObstacleFixActive() )
	{
		gameLocal.ReleaseAASAreaState( this );
	}
}

/*
===============
idFuncAASObstacle::Save
===============
*/
void idFuncAASObstacle::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( state );
}

/*
===============
idFuncAASObstacle::Restore
===============
*/
void idFuncAASObstacle::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( state );
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_OBSTACLE, GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state );
	}
}

/*
===============
idFuncAASObstacle::Spawn
===============
*/
void idFuncAASObstacle::Spawn()
{
	state = spawnArgs.GetBool( "start_on" );
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_OBSTACLE, GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state );
	}
}

/*
================
idFuncAASObstacle::Event_Activate
================
*/
void idFuncAASObstacle::Event_Activate( idEntity* activator )
{
	state ^= 1;
	if( AAS_ObstacleFixActive() )
	{
		if( !gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_AAS_OBSTACLE, GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state ) && !warnedNoAreas )
		{
			warnedNoAreas = true;
			gameLocal.DWarning( "%s '%s' at (%s) matched 0 AAS areas", GetClassname(), GetName(), GetPhysics()->GetOrigin().ToString() );
		}
	}
	else
	{
		gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_OBSTACLE, state );
	}
}



/*
===============================================================================

idFuncRadioChatter

===============================================================================
*/

const idEventDef EV_ResetRadioHud( "<resetradiohud>", "e" );


CLASS_DECLARATION( idEntity, idFuncRadioChatter )
EVENT( EV_Activate,				idFuncRadioChatter::Event_Activate )
EVENT( EV_ResetRadioHud,		idFuncRadioChatter::Event_ResetRadioHud )
END_CLASS

/*
===============
idFuncRadioChatter::idFuncRadioChatter
===============
*/
idFuncRadioChatter::idFuncRadioChatter()
{
	time = 0.0;
}

/*
===============
idFuncRadioChatter::Save
===============
*/
void idFuncRadioChatter::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( time );
}

/*
===============
idFuncRadioChatter::Restore
===============
*/
void idFuncRadioChatter::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( time );
}

/*
===============
idFuncRadioChatter::Spawn
===============
*/
void idFuncRadioChatter::Spawn()
{
	time = spawnArgs.GetFloat( "time", "5.0" );
}

/*
================
idFuncRadioChatter::Event_Activate
================
*/
void idFuncRadioChatter::Event_Activate( idEntity* activator )
{
	idPlayer* player = gameLocal.GetLocalPlayer();

	if( player != NULL && player->hudManager )
	{
		player->hudManager->SetRadioMessage( true );
	}

	const char* sound = spawnArgs.GetString( "snd_radiochatter", "" );
	if( sound != NULL && *sound != '\0' )
	{
		const idSoundShader* shader = declManager->FindSound( sound );
		int length = 0;
		player->StartSoundShader( shader, SND_CHANNEL_RADIO, SSF_GLOBAL, false, &length );
		time = MS2SEC( length + 150 );
	}
	// we still put the hud up because this is used with no sound on
	// certain frame commands when the chatter is triggered
	PostEventSec( &EV_ResetRadioHud, time, player );
}

/*
================
idFuncRadioChatter::Event_ResetRadioHud
================
*/
void idFuncRadioChatter::Event_ResetRadioHud( idEntity* activator )
{
	idPlayer* player = ( activator->IsType( idPlayer::Type ) ) ? static_cast<idPlayer*>( activator ) : gameLocal.GetLocalPlayer();

	if( player != NULL && player->hudManager )
	{
		player->hudManager->SetRadioMessage( false );
	}

	ActivateTargets( activator );
}


/*
===============================================================================

	idPhantomObjects

===============================================================================
*/

CLASS_DECLARATION( idEntity, idPhantomObjects )
EVENT( EV_Activate,				idPhantomObjects::Event_Activate )
END_CLASS

/*
===============
idPhantomObjects::idPhantomObjects
===============
*/
idPhantomObjects::idPhantomObjects()
{
	target			= NULL;
	end_time		= 0;
	throw_time 		= 0.0f;
	shake_time 		= 0.0f;
	shake_ang.Zero();
	speed			= 0.0f;
	min_wait		= 0;
	max_wait		= 0;
	fl.neverDormant	= false;
}

/*
===============
idPhantomObjects::Save
===============
*/
void idPhantomObjects::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteInt( end_time );
	savefile->WriteFloat( throw_time );
	savefile->WriteFloat( shake_time );
	savefile->WriteVec3( shake_ang );
	savefile->WriteFloat( speed );
	savefile->WriteInt( min_wait );
	savefile->WriteInt( max_wait );
	target.Save( savefile );

	savefile->WriteInt( targetTime.Num() );
	for( i = 0; i < targetTime.Num(); i++ )
	{
		savefile->WriteInt( targetTime[ i ] );
	}
	for( i = 0; i < lastTargetPos.Num(); i++ )
	{
		savefile->WriteVec3( lastTargetPos[ i ] );
	}
}

/*
===============
idPhantomObjects::Restore
===============
*/
void idPhantomObjects::Restore( idRestoreGame* savefile )
{
	int num;
	int i;

	savefile->ReadInt( end_time );
	savefile->ReadFloat( throw_time );
	savefile->ReadFloat( shake_time );
	savefile->ReadVec3( shake_ang );
	savefile->ReadFloat( speed );
	savefile->ReadInt( min_wait );
	savefile->ReadInt( max_wait );
	target.Restore( savefile );

	savefile->ReadInt( num );
	targetTime.SetGranularity( 1 );
	targetTime.SetNum( num );
	lastTargetPos.SetGranularity( 1 );
	lastTargetPos.SetNum( num );

	for( i = 0; i < num; i++ )
	{
		savefile->ReadInt( targetTime[ i ] );
	}
	for( i = 0; i < num; i++ )
	{
		savefile->ReadVec3( lastTargetPos[ i ] );
	}
}

/*
===============
idPhantomObjects::Spawn
===============
*/
void idPhantomObjects::Spawn()
{
	throw_time = spawnArgs.GetFloat( "time", "5" );
	speed = spawnArgs.GetFloat( "speed", "1200" );
	shake_time = spawnArgs.GetFloat( "shake_time", "1" );
	throw_time -= shake_time;
	if( throw_time < 0.0f )
	{
		throw_time = 0.0f;
	}
	min_wait = SEC2MS( spawnArgs.GetFloat( "min_wait", "1" ) );
	max_wait = SEC2MS( spawnArgs.GetFloat( "max_wait", "3" ) );

	shake_ang = spawnArgs.GetVector( "shake_ang", "65 65 65" );
	Hide();
	GetPhysics()->SetContents( 0 );
}

/*
================
idPhantomObjects::Event_Activate
================
*/
void idPhantomObjects::Event_Activate( idEntity* activator )
{
	dormantWakeRequested = true;
	int i;
	float time;
	float frac;
	float scale;

	if( GetThinkFlags() & TH_THINK )
	{
		BecomeInactive( TH_THINK );
		return;
	}

	RemoveNullTargets();
	if( !targets.Num() )
	{
		return;
	}

	if( !activator || !activator->IsType( idActor::Type ) )
	{
		target = gameLocal.GetLocalPlayer();
	}
	else
	{
		target = static_cast<idActor*>( activator );
	}

	end_time = gameLocal.time + SEC2MS( spawnArgs.GetFloat( "end_time", "0" ) );

	targetTime.SetNum( targets.Num() );
	lastTargetPos.SetNum( targets.Num() );

	const idVec3& toPos = target.GetEntity()->GetEyePosition();

	// calculate the relative times of all the objects
	time = 0.0f;
	for( i = 0; i < targetTime.Num(); i++ )
	{
		targetTime[ i ] = SEC2MS( time );
		lastTargetPos[ i ] = toPos;

		frac = 1.0f - ( float )i / ( float )targetTime.Num();
		time += ( gameLocal.random.RandomFloat() + 1.0f ) * 0.5f * frac + 0.1f;
	}

	// scale up the times to fit within throw_time
	scale = throw_time / time;
	for( i = 0; i < targetTime.Num(); i++ )
	{
		targetTime[ i ] = gameLocal.time + SEC2MS( shake_time ) + targetTime[ i ] * scale;
	}

	BecomeActive( TH_THINK );
}

/*
===============
idPhantomObjects::Think
================
*/
void idPhantomObjects::Think()
{
	int			i;
	int			num;
	float		time;
	idVec3		vel;
	idVec3		ang;
	idEntity*	ent;
	idActor*		targetEnt;
	idPhysics*	entPhys;
	trace_t		tr;

	// if we are completely closed off from the player, don't do anything at all
	if( gameLocal.entityHot.dormancyCheckedFor != entityNumber && CheckDormant() )	//puncho - P2b.2.2b-i: unless RunEntityThink's lifted test ran it
	{
		return;
	}

	if( !( GetThinkFlags() & TH_THINK ) )
	{
		BecomeInactive( GetThinkFlags() & ~TH_THINK );
		return;
	}

	targetEnt = target.GetEntity();
	if( targetEnt == NULL || ( targetEnt->health <= 0 ) || ( end_time && ( gameLocal.time > end_time ) ) || gameLocal.inCinematic )
	{
		BecomeInactive( TH_THINK );
		return;
	}

	const idVec3& toPos = targetEnt->GetEyePosition();

	num = 0;
	for( i = 0; i < targets.Num(); i++ )
	{
		ent = targets[ i ].GetEntity();
		if( !ent )
		{
			continue;
		}

		if( ent->fl.hidden )
		{
			// don't throw hidden objects
			continue;
		}

		if( !targetTime[ i ] )
		{
			// already threw this object
			continue;
		}

		num++;

		time = MS2SEC( targetTime[ i ] - gameLocal.time );
		if( time > shake_time )
		{
			continue;
		}

		entPhys = ent->GetPhysics();
		const idVec3& entOrg = entPhys->GetOrigin();

		gameLocal.clip.TracePoint( tr, entOrg, toPos, MASK_OPAQUE, ent );
		if( tr.fraction >= 1.0f || ( gameLocal.GetTraceEntity( tr ) == targetEnt ) )
		{
			lastTargetPos[ i ] = toPos;
		}

		if( time < 0.0f )
		{
			idAI::PredictTrajectory( entPhys->GetOrigin(), lastTargetPos[ i ], speed, entPhys->GetGravity(),
									 entPhys->GetClipModel(), entPhys->GetClipMask(), 256.0f, ent, targetEnt, ai_debugTrajectory.GetBool() ? 1 : 0, vel );
			vel *= speed;
			entPhys->SetLinearVelocity( vel );
			if( !end_time )
			{
				targetTime[ i ] = 0;
			}
			else
			{
				targetTime[ i ] = gameLocal.time + gameLocal.random.RandomInt( max_wait - min_wait ) + min_wait;
			}
			if( ent->IsType( idMoveable::Type ) )
			{
				idMoveable* ment = static_cast<idMoveable*>( ent );
				ment->EnableDamage( true, 2.5f );
			}
		}
		else
		{
			// this is not the right way to set the angular velocity, but the effect is nice, so I'm keeping it. :)
			ang.Set( gameLocal.random.CRandomFloat() * shake_ang.x, gameLocal.random.CRandomFloat() * shake_ang.y, gameLocal.random.CRandomFloat() * shake_ang.z );
			ang *= ( 1.0f - time / shake_time );
			entPhys->SetAngularVelocity( ang );
		}
	}

	if( !num )
	{
		BecomeInactive( TH_THINK );
	}
}

/*
===============================================================================

idShockwave

===============================================================================
*/
CLASS_DECLARATION( idEntity, idShockwave )
EVENT( EV_Activate,			idShockwave::Event_Activate )
END_CLASS

/*
===============
idShockwave::idShockwave
===============
*/
idShockwave::idShockwave()
{
	isActive = false;
	startTime = 0;
	duration = 0;
	startSize = 0.f;
	endSize = 0.f;
	currentSize = 0.f;
	magnitude = 0.f;

	height = 0.0f;
	playerDamaged = false;
	playerDamageSize = 0.0f;
}

/*
===============
idShockwave::~idShockwave
===============
*/
idShockwave::~idShockwave()
{
}

/*
===============
idShockwave::Save
===============
*/
void idShockwave::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( isActive );
	savefile->WriteInt( startTime );
	savefile->WriteInt( duration );

	savefile->WriteFloat( startSize );
	savefile->WriteFloat( endSize );
	savefile->WriteFloat( currentSize );

	savefile->WriteFloat( magnitude );

	savefile->WriteFloat( height );
	savefile->WriteBool( playerDamaged );
	savefile->WriteFloat( playerDamageSize );
}

/*
===============
idShockwave::Restore
===============
*/
void idShockwave::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( isActive );
	savefile->ReadInt( startTime );
	savefile->ReadInt( duration );

	savefile->ReadFloat( startSize );
	savefile->ReadFloat( endSize );
	savefile->ReadFloat( currentSize );

	savefile->ReadFloat( magnitude );

	savefile->ReadFloat( height );
	savefile->ReadBool( playerDamaged );
	savefile->ReadFloat( playerDamageSize );

}

/*
===============
idShockwave::Spawn
===============
*/
void idShockwave::Spawn()
{

	spawnArgs.GetInt( "duration", "1000", duration );
	spawnArgs.GetFloat( "startsize", "8", startSize );
	spawnArgs.GetFloat( "endsize", "512", endSize );
	spawnArgs.GetFloat( "magnitude", "100", magnitude );

	spawnArgs.GetFloat( "height", "0", height );
	spawnArgs.GetFloat( "player_damage_size", "20", playerDamageSize );

	if( spawnArgs.GetBool( "start_on" ) )
	{
		ProcessEvent( &EV_Activate, this );
	}
}

/*
===============
idShockwave::Think
===============
*/
void idShockwave::Think()
{
	int endTime;

	if( !isActive )
	{
		BecomeInactive( TH_THINK );
		return;
	}

	endTime = startTime + duration;

	if( gameLocal.time < endTime )
	{
		float u;
		float newSize;

		// Expand shockwave
		u = ( float )( gameLocal.time - startTime ) / ( float )duration;
		newSize = startSize + u * ( endSize - startSize );

		// Find all clipmodels between currentSize and newSize
		idVec3		pos, end;
		idClipModel* clip;
		idEntity*	ent;
		int			i, listedClipModels;

		// Set bounds
		pos = GetPhysics()->GetOrigin();

		float zVal;
		if( !height )
		{
			zVal = newSize;
		}
		else
		{
			zVal = height / 2.0f;
		}

		//Expand in a sphere
		end = pos + idVec3( newSize, newSize, zVal );
		idBounds bounds( end );
		end = pos + idVec3( -newSize, -newSize, -zVal );
		bounds.AddPoint( end );

		if( g_debugShockwave.GetBool() )
		{
			gameRenderWorld->DebugBounds( colorRed,  bounds, vec3_origin );
		}

		//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
		const int maxGather = gameLocal.clip.GetMaxGatherClipModels();
		idScratchScope scratch( "idShockwave::Think" );
		idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
		listedClipModels = gameLocal.clip.ClipModelsTouchingBounds( bounds, -1, clipModelList, maxGather );
		scratch.Trim( clipModelList, listedClipModels );
		//puncho end

		for( i = 0; i < listedClipModels; i++ )
		{
			clip = clipModelList[ i ];
			ent = clip->GetEntity();

			if( ent->IsHidden() )
			{
				continue;
			}

			if( !ent->IsType( idMoveable::Type ) && !ent->IsType( idAFEntity_Base::Type ) && !ent->IsType( idPlayer::Type ) )
			{
				continue;
			}

			idVec3 point = ent->GetPhysics()->GetOrigin();
			idVec3 force = point - pos;

			float dist = force.Normalize();

			if( ent->IsType( idPlayer::Type ) )
			{

				if( ent->GetPhysics()->GetAbsBounds().IntersectsBounds( bounds ) )
				{

					//For player damage we check the current radius and a specified player damage ring size
					if( dist <= newSize && dist > newSize - playerDamageSize )
					{

						idStr damageDef = spawnArgs.GetString( "def_player_damage", "" );
						if( damageDef.Length() > 0 && !playerDamaged )
						{

							playerDamaged = true;	//Only damage once per shockwave
							idPlayer* player = static_cast< idPlayer* >( ent );
							idVec3 dir = ent->GetPhysics()->GetOrigin() - pos;
							dir.NormalizeFast();
							player->Damage( NULL, NULL, dir, damageDef, 1.0f, INVALID_JOINT );
						}
					}
				}

			}
			else
			{

				// If the object is inside the current expansion...
				if( dist <= newSize && dist > currentSize )
				{
					force.z += 4.f;
					force.NormalizeFast();

					if( ent->IsType( idAFEntity_Base::Type ) )
					{
						force = force * ( ent->GetPhysics()->GetMass() * magnitude * 0.01f );
					}
					else
					{
						force = force * ent->GetPhysics()->GetMass() * magnitude;
					}

					// Kick it up, move force point off object origin
					float rad = ent->GetPhysics()->GetBounds().GetRadius();
					point.x += gameLocal.random.CRandomFloat() * rad;
					point.y += gameLocal.random.CRandomFloat() * rad;

					int j;
					for( j = 0; j < ent->GetPhysics()->GetNumClipModels(); j++ )
					{
						ent->GetPhysics()->AddForce( j, point, force );
					}
				}
			}
		}

		// Update currentSize for next frame
		currentSize = newSize;

	}
	else
	{

		// turn off
		isActive = false;
	}
}

/*
===============
idShockwave::Event_Activate
===============
*/
void idShockwave::Event_Activate( idEntity* activator )
{

	isActive = true;
	startTime = gameLocal.time;
	playerDamaged = false;

	BecomeActive( TH_THINK );
}


/*
===============================================================================

idFuncMountedObject

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncMountedObject )
EVENT( EV_Touch,			idFuncMountedObject::Event_Touch )
EVENT( EV_Activate,			idFuncMountedObject::Event_Activate )
END_CLASS

/*
===============
idFuncMountedObject::idFuncMountedObject
===============
*/
idFuncMountedObject::idFuncMountedObject()
{
	isMounted = false;
	scriptFunction = NULL;
	mountedPlayer = NULL;
	harc = 0;
	varc = 0;
}

/*
===============
idFuncMountedObject::idFuncMountedObject
===============
*/
idFuncMountedObject::~idFuncMountedObject()
{
}

/*
===============
idFuncMountedObject::Spawn
===============
*/
void idFuncMountedObject::Spawn()
{
	// Get viewOffset
	spawnArgs.GetInt( "harc", "45", harc );
	spawnArgs.GetInt( "varc", "30", varc );

	// Get script function
	idStr funcName = spawnArgs.GetString( "call", "" );
	if( funcName.Length() )
	{
		scriptFunction = gameLocal.program.FindFunction( funcName );
		if( scriptFunction == NULL )
		{
			gameLocal.Warning( "idFuncMountedObject '%s' at (%s) calls unknown function '%s'\n", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), funcName.c_str() );
		}
	}

	BecomeActive( TH_THINK );
}

/*
================
idFuncMountedObject::Think
================
*/
void idFuncMountedObject::Think()
{

	idEntity::Think();
}

/*
================
idFuncMountedObject::GetViewInfo
================
*/
void idFuncMountedObject::GetAngleRestrictions( int& yaw_min, int& yaw_max, int& pitch )
{
	idMat3		axis;
	idAngles	angs;

	axis = GetPhysics()->GetAxis();
	angs = axis.ToAngles();

	yaw_min = angs.yaw - harc;
	yaw_min = idMath::AngleNormalize180( yaw_min );

	yaw_max = angs.yaw + harc;
	yaw_max = idMath::AngleNormalize180( yaw_max );

	pitch = varc;
}

/*
================
idFuncMountedObject::Event_Touch
================
*/
void idFuncMountedObject::Event_Touch( idEntity* other, trace_t* trace )
{
	if( common->IsClient() )
	{
		return;
	}

	ProcessEvent( &EV_Activate, other );
}

/*
================
idFuncMountedObject::Event_Activate
================
*/
void idFuncMountedObject::Event_Activate( idEntity* activator )
{
	if( !isMounted && activator->IsType( idPlayer::Type ) )
	{
		idPlayer* client = ( idPlayer* )activator;

		mountedPlayer = client;

		/*
		// Place player at path_corner targeted by mounted object
		int i;
		idPathCorner	*spot;

		for ( i = 0; i < targets.Num(); i++ ) {
		if ( targets[i]->IsType( idPathCorner::Type ) ) {
		spot = (idPathCorner*)targets[i];
		break;
		}
		}

		mountedPlayer->GetPhysics()->SetOrigin( spot->GetPhysics()->GetOrigin() );
		mountedPlayer->GetPhysics()->SetAxis( spot->GetPhysics()->GetAxis() );
		*/

		mountedPlayer->Bind( this, true );
		mountedPlayer->mountedObject = this;

		// Call a script function
		idThread*	mountthread;
		if( scriptFunction )
		{
			mountthread = new idThread( scriptFunction );
			mountthread->DelayedStart( 0 );
		}

		isMounted = true;
	}
}

/*
===============================================================================

idFuncMountedWeapon

===============================================================================
*/
CLASS_DECLARATION( idFuncMountedObject, idFuncMountedWeapon )
EVENT( EV_PostSpawn,		idFuncMountedWeapon::Event_PostSpawn )
END_CLASS

idFuncMountedWeapon::idFuncMountedWeapon()
{
	turret = NULL;
	weaponLastFireTime = 0;
	weaponFireDelay = 0;
	projectile = NULL;
}

idFuncMountedWeapon::~idFuncMountedWeapon()
{
}


void idFuncMountedWeapon::Spawn()
{

	// Get projectile info
	projectile = gameLocal.FindEntityDefDict( spawnArgs.GetString( "def_projectile" ), false );
	if( !projectile )
	{
		gameLocal.Warning( "Invalid projectile on func_mountedweapon." );
	}

	float firerate;
	spawnArgs.GetFloat( "firerate", "3", firerate );
	weaponFireDelay = 1000.f / firerate;

	// Get the firing sound
	idStr fireSound;
	spawnArgs.GetString( "snd_fire", "", fireSound );
	soundFireWeapon = declManager->FindSound( fireSound );

	PostEventMS( &EV_PostSpawn, 0 );
}

void idFuncMountedWeapon::Think()
{

	if( isMounted && turret )
	{
		idVec3		vec = mountedPlayer->viewAngles.ToForward();
		idAngles	ang = mountedPlayer->GetLocalVector( vec ).ToAngles();

		turret->GetPhysics()->SetAxis( ang.ToMat3() );
		turret->UpdateVisuals();

		// Check for firing
		if( mountedPlayer->usercmd.buttons & BUTTON_ATTACK && ( gameLocal.time > weaponLastFireTime + weaponFireDelay ) )
		{
			// FIRE!
			idEntity*		ent;
			idProjectile*	proj;
			idBounds		projBounds;
			idVec3			dir;

			gameLocal.SpawnEntityDef( *projectile, &ent );
			if( !ent || !ent->IsType( idProjectile::Type ) )
			{
				const char* projectileName = spawnArgs.GetString( "def_projectile" );
				gameLocal.Error( "'%s' is not an idProjectile", projectileName );
			}

			mountedPlayer->GetViewPos( muzzleOrigin, muzzleAxis );

			muzzleOrigin += ( muzzleAxis[0] * 128 );
			muzzleOrigin -= ( muzzleAxis[2] * 20 );

			dir = muzzleAxis[0];

			proj = static_cast<idProjectile*>( ent );
			proj->Create( this, muzzleOrigin, dir );

			projBounds = proj->GetPhysics()->GetBounds().Rotate( proj->GetPhysics()->GetAxis() );

			proj->Launch( muzzleOrigin, dir, vec3_origin );
			StartSoundShader( soundFireWeapon, SND_CHANNEL_WEAPON, SSF_GLOBAL, false, NULL );

			weaponLastFireTime = gameLocal.time;
		}
	}

	idFuncMountedObject::Think();
}

void idFuncMountedWeapon::Event_PostSpawn()
{

	if( targets.Num() >= 1 )
	{
		for( int i = 0; i < targets.Num(); i++ )
		{
			if( targets[i].GetEntity()->IsType( idStaticEntity::Type ) )
			{
				turret = targets[i].GetEntity();
				break;
			}
		}
	}
	else
	{
		gameLocal.Warning( "idFuncMountedWeapon::Spawn:  Please target one model for a turret\n" );
	}
}






/*
===============================================================================

idPortalSky

===============================================================================
*/

CLASS_DECLARATION( idEntity, idPortalSky )
EVENT( EV_PostSpawn,			idPortalSky::Event_PostSpawn )
EVENT( EV_Activate,				idPortalSky::Event_Activate )
END_CLASS

/*
===============
idPortalSky::idPortalSky
===============
*/
idPortalSky::idPortalSky()
{
	parallaxScale = 0.0f;
	parallaxOrigin.Zero();
	lastArea = -2;		// not -1: PointInArea returns -1 for a point outside every area, and that must print too
}

/*
===============
idPortalSky::~idPortalSky
===============
*/
idPortalSky::~idPortalSky()
{

}

/*
===============
idPortalSky::Spawn
===============
*/
void idPortalSky::Spawn()
{
	parallaxScale = spawnArgs.GetFloat( "parallax_scale", "0" );
	parallaxOrigin = spawnArgs.GetVector( "parallax_origin", "0 0 0" );

	if( !spawnArgs.GetBool( "triggered" ) )
	{
		PostEventMS( &EV_PostSpawn, 1 );
	}
}

/*
===============
idPortalSky::Restore

Spawn does not run on restore. Nothing is saved for this class: idEntity::Restore has already read
spawnArgs back, so the parallax keys are re-read from there and the stream is left untouched.
===============
*/
void idPortalSky::Restore( idRestoreGame* savefile )
{
	parallaxScale = spawnArgs.GetFloat( "parallax_scale", "0" );
	parallaxOrigin = spawnArgs.GetVector( "parallax_origin", "0 0 0" );
}

/*
===============
idPortalSky::SkyViewOrigin

The sky camera moves by ( eye - parallax_origin ) * parallax_scale from the entity's origin, and is
kept in the entity's own area: the multiplayer snapshot merges the PVS of the entity's areas, and
RenderScene finds the view's area from vieworg.
===============
*/
idVec3 idPortalSky::SkyViewOrigin( const idVec3& eye ) const
{
	const idVec3& origin = GetPhysics()->GetOrigin();
	if( parallaxScale == 0.0f )
	{
		return origin;
	}

	const int entityArea = gameRenderWorld->PointInArea( origin );
	if( entityArea < 0 )
	{
		// an entity outside every area has no area to clamp to, so keep the stock fixed camera
		return origin;
	}

	const idVec3 target = origin + ( eye - parallaxOrigin ) * parallaxScale;
	const int targetArea = gameRenderWorld->PointInArea( target );
	if( targetArea != lastArea )
	{
		gameLocal.DPrintf( "portal sky '%s': sky camera area %d, entity area %d%s\n", name.c_str(), targetArea, entityArea, ( targetArea != entityArea ) ? ", clamped" : "" );
		lastArea = targetArea;
	}

	if( targetArea == entityArea )
	{
		return target;
	}

	// bisect toward the origin, which is in the area; inside is always the last point found in it
	idVec3 inside = origin;
	idVec3 outside = target;
	for( int i = 0; i < 8; i++ )
	{
		const idVec3 mid = ( inside + outside ) * 0.5f;
		if( gameRenderWorld->PointInArea( mid ) == entityArea )
		{
			inside = mid;
		}
		else
		{
			outside = mid;
		}
	}

	return inside;
}

/*
================
idPortalSky::Event_PostSpawn
================
*/
void idPortalSky::Event_PostSpawn()
{
	gameLocal.SetPortalSkyEnt( this );
}

/*
================
idPortalSky::Event_Activate
================
*/
void idPortalSky::Event_Activate( idEntity* activator )
{
	gameLocal.SetPortalSkyEnt( this );
}
