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

idSpawnableEntity

A simple, spawnable entity with a model and no functionable ability of it's own.
For example, it can be used as a placeholder during development, for marking
locations on maps for script, or for simple placed models without any behavior
that can be bound to other entities.  Should not be subclassed.
===============================================================================
*/

CLASS_DECLARATION( idEntity, idSpawnableEntity )
END_CLASS

/*
======================
idSpawnableEntity::Spawn
======================
*/
void idSpawnableEntity::Spawn()
{
	// this just holds dict information
}

/*
===============================================================================

	idPlayerStart

===============================================================================
*/

const idEventDef EV_TeleportStage( "<TeleportStage>", "e" );

CLASS_DECLARATION( idEntity, idPlayerStart )
EVENT( EV_Activate,			idPlayerStart::Event_TeleportPlayer )
EVENT( EV_TeleportStage,	idPlayerStart::Event_TeleportStage )
END_CLASS

/*
===============
idPlayerStart::idPlayerStart
================
*/
idPlayerStart::idPlayerStart()
{
	teleportStage = 0;
}

/*
===============
idPlayerStart::Spawn
================
*/
void idPlayerStart::Spawn()
{
	teleportStage = 0;
}

/*
================
idPlayerStart::Save
================
*/
void idPlayerStart::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( teleportStage );
}

/*
================
idPlayerStart::Restore
================
*/
void idPlayerStart::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( teleportStage );
}

/*
================
idPlayerStart::ClientReceiveEvent
================
*/
bool idPlayerStart::ClientReceiveEvent( int event, int time, const idBitMsg& msg )
{
	int entityNumber;

	switch( event )
	{
		case EVENT_TELEPORTPLAYER:
		{
			entityNumber = msg.ReadBits( GENTITYNUM_BITS );
			idPlayer* player = static_cast<idPlayer*>( gameLocal.entities[entityNumber] );
			if( player != NULL && player->IsType( idPlayer::Type ) )
			{
				Event_TeleportPlayer( player );
			}
			return true;
		}
		default:
		{
			return idEntity::ClientReceiveEvent( event, time, msg );
		}
	}
}

/*
===============
idPlayerStart::Event_TeleportStage

FIXME: add functionality to fx system ( could be done with player scripting too )
================
*/
void idPlayerStart::Event_TeleportStage( idEntity* _player )
{
	idPlayer* player;
	if( !_player->IsType( idPlayer::Type ) )
	{
		common->Warning( "idPlayerStart::Event_TeleportStage: entity is not an idPlayer\n" );
		return;
	}
	player = static_cast<idPlayer*>( _player );
	float teleportDelay = spawnArgs.GetFloat( "teleportDelay" );
	switch( teleportStage )
	{
		case 0:
			player->playerView.Flash( colorWhite, 125 );
			player->SetInfluenceLevel( INFLUENCE_LEVEL3 );
			player->SetInfluenceView( spawnArgs.GetString( "mtr_teleportFx" ), NULL, 0.0f, NULL );
			gameSoundWorld->FadeSoundClasses( 0, -20.0f, teleportDelay );
			player->StartSound( "snd_teleport_start", SND_CHANNEL_BODY2, 0, false, NULL );
			teleportStage++;
			PostEventSec( &EV_TeleportStage, teleportDelay, player );
			break;
		case 1:
			gameSoundWorld->FadeSoundClasses( 0, 0.0f, 0.25f );
			teleportStage++;
			PostEventSec( &EV_TeleportStage, 0.25f, player );
			break;
		case 2:
			player->SetInfluenceView( NULL, NULL, 0.0f, NULL );
			TeleportPlayer( player );
			player->StopSound( SND_CHANNEL_BODY2, false );
			player->SetInfluenceLevel( INFLUENCE_NONE );
			teleportStage = 0;
			break;
		default:
			break;
	}
}

/*
===============
idPlayerStart::TeleportPlayer
================
*/
void idPlayerStart::TeleportPlayer( idPlayer* player )
{
	float pushVel = spawnArgs.GetFloat( "push", "300" );
	float f = spawnArgs.GetFloat( "visualEffect", "0" );
	const char* viewName = spawnArgs.GetString( "visualView", "" );
	idEntity* ent = viewName ? gameLocal.FindEntity( viewName ) : NULL;

	SetTimeState ts( player->GetTimeGroup() );

	if( f && ent != NULL )
	{
		// place in private camera view for some time
		// the entity needs to teleport to where the camera view is to have the PVS right
		player->Teleport( ent->GetPhysics()->GetOrigin(), ang_zero, this );
		player->StartSound( "snd_teleport_enter", SND_CHANNEL_ANY, 0, false, NULL );
		player->SetPrivateCameraView( static_cast<idCamera*>( ent ) );
		// the player entity knows where to spawn from the previous Teleport call
		if( !common->IsClient() )
		{
			player->PostEventSec( &EV_Player_ExitTeleporter, f );
		}
	}
	else
	{
		// direct to exit, Teleport will take care of the killbox
		player->Teleport( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis().ToAngles(), NULL );

		// multiplayer hijacked this entity, so only push the player in multiplayer
		if( common->IsMultiplayer() )
		{
			player->GetPhysics()->SetLinearVelocity( GetPhysics()->GetAxis()[0] * pushVel );
		}
	}
}

/*
===============
idPlayerStart::Event_TeleportPlayer
================
*/
void idPlayerStart::Event_TeleportPlayer( idEntity* activator )
{
	idPlayer* player;

	if( activator->IsType( idPlayer::Type ) )
	{
		player = static_cast<idPlayer*>( activator );
	}
	else
	{
		player = gameLocal.GetLocalPlayer();
	}
	if( player )
	{
		if( spawnArgs.GetBool( "visualFx" ) )
		{

			teleportStage = 0;
			Event_TeleportStage( player );

		}
		else
		{

			if( common->IsServer() )
			{
				idBitMsg	msg;
				byte		msgBuf[MAX_EVENT_PARAM_SIZE];

				msg.InitWrite( msgBuf, sizeof( msgBuf ) );
				msg.BeginWriting();
				msg.WriteBits( player->entityNumber, GENTITYNUM_BITS );
				ServerSendEvent( EVENT_TELEPORTPLAYER, &msg, false );
			}

			TeleportPlayer( player );
		}
	}
}

/*
===============================================================================

	idActivator

===============================================================================
*/

CLASS_DECLARATION( idEntity, idActivator )
EVENT( EV_Activate,		idActivator::Event_Activate )
END_CLASS

/*
===============
idActivator::Save
================
*/
void idActivator::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( stay_on );
}

/*
===============
idActivator::Restore
================
*/
void idActivator::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( stay_on );

	if( stay_on )
	{
		BecomeActive( TH_THINK );
	}
}

/*
===============
idActivator::Spawn
================
*/
void idActivator::Spawn()
{
	bool start_off;

	spawnArgs.GetBool( "stay_on", "0", stay_on );
	spawnArgs.GetBool( "start_off", "0", start_off );

	GetPhysics()->SetClipBox( idBounds( vec3_origin ).Expand( 4 ), 1.0f );
	GetPhysics()->SetContents( 0 );

	if( !start_off )
	{
		BecomeActive( TH_THINK );
	}
}

/*
===============
idActivator::Think
================
*/
void idActivator::Think()
{
	RunPhysics();
	if( GetThinkFlags() & TH_THINK )
	{
		if( TouchTriggers() )
		{
			if( !stay_on )
			{
				BecomeInactive( TH_THINK );
			}
		}
	}
	Present();
}

/*
===============
idActivator::Activate
================
*/
void idActivator::Event_Activate( idEntity* activator )
{
	if( GetThinkFlags() & TH_THINK )
	{
		BecomeInactive( TH_THINK );
	}
	else
	{
		BecomeActive( TH_THINK );
	}
}


/*
===============================================================================

idPathCorner

===============================================================================
*/

CLASS_DECLARATION( idEntity, idPathCorner )
EVENT( AI_RandomPath,		idPathCorner::Event_RandomPath )
END_CLASS

/*
=====================
idPathCorner::Spawn
=====================
*/
void idPathCorner::Spawn()
{
}

/*
=====================
idPathCorner::DrawDebugInfo
=====================
*/
void idPathCorner::DrawDebugInfo()
{
	idEntity* ent;
	idBounds bnds( idVec3( -4.0, -4.0f, -8.0f ), idVec3( 4.0, 4.0f, 64.0f ) );

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( !ent->IsType( idPathCorner::Type ) )
		{
			continue;
		}

		idVec3 org = ent->GetPhysics()->GetOrigin();
		gameRenderWorld->DebugBounds( colorRed, bnds, org, 0 );
	}
}

/*
============
idPathCorner::RandomPath
============
*/
idPathCorner* idPathCorner::RandomPath( const idEntity* source, const idEntity* ignore )
{
	int	i;
	int	num;
	int which;
	idEntity* ent;

	//puncho start - MP-A4 (K30): filled from targets, so it takes targets.Num() entries and needs no cap check
	idScratchScope scratch( "idPathCorner::RandomPath" );
	idPathCorner** path = scratch.Alloc< idPathCorner* >( source->targets.Num() );
	//puncho end

	num = 0;
	for( i = 0; i < source->targets.Num(); i++ )
	{
		ent = source->targets[ i ].GetEntity();
		if( ent != NULL && ( ent != ignore ) && ent->IsType( idPathCorner::Type ) )
		{
			path[ num++ ] = static_cast<idPathCorner*>( ent );
		}
	}

	if( !num )
	{
		return NULL;
	}

	which = gameLocal.random.RandomInt( num );
	return path[ which ];
}

/*
=====================
idPathCorner::Event_RandomPath
=====================
*/
void idPathCorner::Event_RandomPath()
{
	idPathCorner* path;

	path = RandomPath( this, NULL );
	idThread::ReturnEntity( path );
}

/*
===============================================================================

  idDamagable

===============================================================================
*/

const idEventDef EV_RestoreDamagable( "<RestoreDamagable>" );

CLASS_DECLARATION( idEntity, idDamagable )
EVENT( EV_Activate,			idDamagable::Event_BecomeBroken )
EVENT( EV_RestoreDamagable,	idDamagable::Event_RestoreDamagable )
END_CLASS

/*
================
idDamagable::idDamagable
================
*/
idDamagable::idDamagable()
{
	count = 0;
	nextTriggerTime = 0;
	fl.networkSync = true;	//puncho - P0-m10: the server breaks it, the clients show it (WriteToSnapshot)
}

/*
================
idDamagable::Save
================
*/
void idDamagable::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( count );
	savefile->WriteInt( nextTriggerTime );
}

/*
================
idDamagable::Restore
================
*/
void idDamagable::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( count );
	savefile->ReadInt( nextTriggerTime );
}

/*
================
idDamagable::Spawn
================
*/
void idDamagable::Spawn()
{
	idStr broken;

	health = spawnArgs.GetInt( "health", "5" );
	spawnArgs.GetInt( "count", "1", count );
	nextTriggerTime = 0;

	// make sure the model gets cached
	spawnArgs.GetString( "broken", "", broken );
	if( broken.Length() && !renderModelManager->CheckModel( broken ) )
	{
		gameLocal.Error( "idDamagable '%s' at (%s): cannot load broken model '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), broken.c_str() );
	}

	fl.takedamage = true;
	GetPhysics()->SetContents( CONTENTS_SOLID );
}

/*
================
idDamagable::BecomeBroken
================
*/
void idDamagable::BecomeBroken( idEntity* activator )
{
	float	forceState;
	int		numStates;
	int		cycle;
	float	wait;

	if( gameLocal.time < nextTriggerTime )
	{
		return;
	}

	spawnArgs.GetFloat( "wait", "0.1", wait );
	nextTriggerTime = gameLocal.time + SEC2MS( wait );
	if( count > 0 )
	{
		count--;
		if( !count )
		{
			fl.takedamage = false;
		}
		else
		{
			health = spawnArgs.GetInt( "health", "5" );
		}
	}

	idStr	broken;

	spawnArgs.GetString( "broken", "", broken );
	if( broken.Length() )
	{
		SetModel( broken );
	}

	// offset the start time of the shader to sync it to the gameLocal time
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	spawnArgs.GetInt( "numstates", "1", numStates );
	spawnArgs.GetInt( "cycle", "0", cycle );
	spawnArgs.GetFloat( "forcestate", "0", forceState );

	// set the state parm
	if( cycle )
	{
		renderEntity.shaderParms[ SHADERPARM_MODE ]++;
		if( renderEntity.shaderParms[ SHADERPARM_MODE ] > numStates )
		{
			renderEntity.shaderParms[ SHADERPARM_MODE ] = 0;
		}
	}
	else if( forceState )
	{
		renderEntity.shaderParms[ SHADERPARM_MODE ] = forceState;
	}
	else
	{
		renderEntity.shaderParms[ SHADERPARM_MODE ] = gameLocal.random.RandomInt( numStates ) + 1;
	}

	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	ActivateTargets( activator );

	if( spawnArgs.GetBool( "hideWhenBroken" ) )
	{
		Hide();
		PostEventMS( &EV_RestoreDamagable, nextTriggerTime - gameLocal.time );
		BecomeActive( TH_THINK );
	}
}

/*
================
idDamagable::Killed
================
*/
void idDamagable::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	if( gameLocal.time < nextTriggerTime )
	{
		health += damage;
		return;
	}

	BecomeBroken( attacker );
}

/*
================
idDamagable::Hide
================
*/
void idDamagable::Hide()
{
	idEntity::Hide();
	GetPhysics()->SetContents( 0 );
}

/*
================
idDamagable::Show
================
*/
void idDamagable::Show()
{
	idEntity::Show();
	GetPhysics()->SetContents( CONTENTS_SOLID );
}

/*
================
idDamagable::Event_BecomeBroken
================
*/
void idDamagable::Event_BecomeBroken( idEntity* activator )
{
	BecomeBroken( activator );
}

/*
================
idDamagable::Event_RestoreDamagable
================
*/
void idDamagable::Event_RestoreDamagable()
{
	health = spawnArgs.GetInt( "health", "5" );
	Show();
}

//puncho start - P0-m10 (plans/phase1/02-FIXES.md): the server's break as state, so a client and a late joiner show it
/*
================
idDamagable::WriteToSnapshot

What BecomeBroken and Event_RestoreDamagable leave behind: the broken model, hidden, the state parm and the break time,
which BecomeBroken stores as the shader time offset (-MS2SEC). BecomeBroken is the only writer of nextTriggerTime and
always moves it past zero, so a non-zero nextTriggerTime says it ran and set the broken model, if there is one.
================
*/
void idDamagable::WriteToSnapshot( idBitMsg& msg ) const
{
	msg.WriteBits( ( nextTriggerTime != 0 ) ? 1 : 0, 1 );
	msg.WriteBits( IsHidden() ? 1 : 0, 1 );
	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_MODE ] );
	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] );
}

/*
================
idDamagable::ReadFromSnapshot

Sets the state, never toggles it, and never calls ActivateTargets: the server fires the targets, and what they change
replicates on its own.
================
*/
void idDamagable::ReadFromSnapshot( const idBitMsg& msg )
{
	const bool broken = msg.ReadBits( 1 ) != 0;
	const bool hidden = msg.ReadBits( 1 ) != 0;
	const float mode = msg.ReadFloat();
	const float timeOffset = msg.ReadFloat();
	if( !msg.HasChanged() )
	{
		return;
	}

	const char* brokenModel = spawnArgs.GetString( "broken" );
	if( broken && brokenModel[0] != '\0' && renderEntity.hModel != renderModelManager->FindModel( brokenModel ) )
	{
		SetModel( brokenModel );
	}
	if( hidden != IsHidden() )
	{
		if( hidden )
		{
			Hide();
		}
		else
		{
			Show();
		}
	}
	renderEntity.shaderParms[ SHADERPARM_MODE ] = mode;
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = timeOffset;
	UpdateVisuals();
}
//puncho end


/*
===============================================================================

  idExplodable

===============================================================================
*/

CLASS_DECLARATION( idEntity, idExplodable )
EVENT( EV_Activate,	idExplodable::Event_Explode )
END_CLASS

/*
================
idExplodable::Spawn
================
*/
void idExplodable::Spawn()
{
	Hide();
}

/*
================
idExplodable::Event_Explode
================
*/
void idExplodable::Event_Explode( idEntity* activator )
{
	const char* temp;

	if( spawnArgs.GetString( "def_damage", "damage_explosion", &temp ) )
	{
		gameLocal.RadiusDamage( GetPhysics()->GetOrigin(), activator, activator, this, this, temp );
	}

	StartSound( "snd_explode", SND_CHANNEL_ANY, 0, false, NULL );

	// Show() calls UpdateVisuals, so we don't need to call it ourselves after setting the shaderParms
	renderEntity.shaderParms[SHADERPARM_RED]		= 1.0f;
	renderEntity.shaderParms[SHADERPARM_GREEN]		= 1.0f;
	renderEntity.shaderParms[SHADERPARM_BLUE]		= 1.0f;
	renderEntity.shaderParms[SHADERPARM_ALPHA]		= 1.0f;
	renderEntity.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
	renderEntity.shaderParms[SHADERPARM_DIVERSITY]	= 0.0f;
	Show();

	PostEventMS( &EV_Remove, 2000 );

	ActivateTargets( activator );
}


/*
===============================================================================

  idSpring

===============================================================================
*/

CLASS_DECLARATION( idEntity, idSpring )
EVENT( EV_PostSpawn,	idSpring::Event_LinkSpring )
END_CLASS

/*
================
idSpring::Think
================
*/
void idSpring::Think()
{
	idVec3 start, end, origin;
	idMat3 axis;

	// run physics
	RunPhysics();

	if( GetThinkFlags() & TH_THINK )
	{
		// evaluate force
		spring.Evaluate( gameLocal.time );

		start = p1;
		if( ent1->GetPhysics() )
		{
			axis = ent1->GetPhysics()->GetAxis();
			origin = ent1->GetPhysics()->GetOrigin();
			start = origin + start * axis;
		}

		end = p2;
		if( ent2->GetPhysics() )
		{
			axis = ent2->GetPhysics()->GetAxis();
			origin = ent2->GetPhysics()->GetOrigin();
			end = origin + p2 * axis;
		}

		gameRenderWorld->DebugLine( idVec4( 1, 1, 0, 1 ), start, end, 0, true );
	}

	Present();
}

/*
================
idSpring::Event_LinkSpring
================
*/
void idSpring::Event_LinkSpring()
{
	idStr name1, name2;

	spawnArgs.GetString( "ent1", "", name1 );
	spawnArgs.GetString( "ent2", "", name2 );

	if( name1.Length() )
	{
		ent1 = gameLocal.FindEntity( name1 );
		if( ent1 == NULL )
		{
			gameLocal.Error( "idSpring '%s' at (%s): cannot find first entity '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), name1.c_str() );
			return;
		}
	}
	else
	{
		ent1 = gameLocal.entities[ENTITYNUM_WORLD];
	}

	if( name2.Length() )
	{
		ent2 = gameLocal.FindEntity( name2 );
		if( ent2 == NULL )
		{
			gameLocal.Error( "idSpring '%s' at (%s): cannot find second entity '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), name2.c_str() );
			return;
		}
	}
	else
	{
		ent2 = gameLocal.entities[ENTITYNUM_WORLD];
	}

	spring.SetPosition( ent1->GetPhysics(), id1, p1, ent2->GetPhysics(), id2, p2 );
	BecomeActive( TH_THINK );
}

/*
================
idSpring::Spawn
================
*/
void idSpring::Spawn()
{
	float Kstretch, damping, restLength;

	spawnArgs.GetInt( "id1", "0", id1 );
	spawnArgs.GetInt( "id2", "0", id2 );
	spawnArgs.GetVector( "point1", "0 0 0", p1 );
	spawnArgs.GetVector( "point2", "0 0 0", p2 );
	spawnArgs.GetFloat( "constant", "100.0f", Kstretch );
	spawnArgs.GetFloat( "damping", "10.0f", damping );
	spawnArgs.GetFloat( "restlength", "0.0f", restLength );

	spring.InitSpring( Kstretch, 0.0f, damping, restLength );

	ent1 = ent2 = NULL;

	PostEventMS( &EV_PostSpawn, 0 );
}

/*
===============================================================================

  idForceField

===============================================================================
*/

const idEventDef EV_Toggle( "Toggle", NULL );

CLASS_DECLARATION( idEntity, idForceField )
EVENT( EV_Activate,		idForceField::Event_Activate )
EVENT( EV_Toggle,		idForceField::Event_Toggle )
EVENT( EV_FindTargets,	idForceField::Event_FindTargets )
END_CLASS

/*
===============
idForceField::Toggle
================
*/
void idForceField::Toggle()
{
	if( GetThinkFlags() & TH_THINK )
	{
		BecomeInactive( TH_THINK );
	}
	else
	{
		BecomeActive( TH_THINK );
	}
}



/*
================
idForceField::Think
================
*/
void idForceField::ClientThink( const int curTime, const float fraction, const bool predict )
{

	// evaluate force
	forceField.Evaluate( gameLocal.time );

	Present();
}

/*
================
idForceField::Think
================
*/
void idForceField::Think()
{
	if( GetThinkFlags() & TH_THINK )
	{
		// evaluate force
		forceField.Evaluate( gameLocal.time );
	}
	Present();
}

/*
================
idForceField::Save
================
*/
void idForceField::Save( idSaveGame* savefile ) const
{
	savefile->WriteStaticObject( forceField );
}

/*
================
idForceField::Restore
================
*/
void idForceField::Restore( idRestoreGame* savefile )
{
	savefile->ReadStaticObject( forceField );
}

/*
================
idForceField::Spawn
================
*/
void idForceField::Spawn()
{
	idVec3 uniform;
	float explosion, implosion, randomTorque;

	if( spawnArgs.GetVector( "uniform", "0 0 0", uniform ) )
	{
		forceField.Uniform( uniform );
	}
	else if( spawnArgs.GetFloat( "explosion", "0", explosion ) )
	{
		forceField.Explosion( explosion );
	}
	else if( spawnArgs.GetFloat( "implosion", "0", implosion ) )
	{
		forceField.Implosion( implosion );
	}

	if( spawnArgs.GetFloat( "randomTorque", "0", randomTorque ) )
	{
		forceField.RandomTorque( randomTorque );
	}

	if( spawnArgs.GetBool( "applyForce", "0" ) )
	{
		forceField.SetApplyType( FORCEFIELD_APPLY_FORCE );
	}
	else if( spawnArgs.GetBool( "applyImpulse", "0" ) )
	{
		forceField.SetApplyType( FORCEFIELD_APPLY_IMPULSE );
	}
	else
	{
		forceField.SetApplyType( FORCEFIELD_APPLY_VELOCITY );
	}

	forceField.SetPlayerOnly( spawnArgs.GetBool( "playerOnly", "0" ) );
	forceField.SetMonsterOnly( spawnArgs.GetBool( "monsterOnly", "0" ) );

	// set the collision model on the force field
	forceField.SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( GetPhysics()->GetClipModel() ) );

	// remove the collision model from the physics object
	GetPhysics()->SetClipModel( NULL, 1.0f );

	if( spawnArgs.GetBool( "start_on" ) )
	{
		BecomeActive( TH_THINK );
	}
}

/*
===============
idForceField::Event_Toggle
================
*/
void idForceField::Event_Toggle()
{
	Toggle();
}

/*
================
idForceField::Event_Activate
================
*/
void idForceField::Event_Activate( idEntity* activator )
{
	float wait;

	Toggle();
	if( spawnArgs.GetFloat( "wait", "0.01", wait ) )
	{
		PostEventSec( &EV_Toggle, wait );
	}
}

/*
================
idForceField::Event_FindTargets
================
*/
void idForceField::Event_FindTargets()
{
	FindTargets();
	RemoveNullTargets();
	if( targets.Num() )
	{
		forceField.Uniform( targets[0].GetEntity()->GetPhysics()->GetOrigin() - GetPhysics()->GetOrigin() );
	}
}


/*
===============================================================================

	idAnimated

===============================================================================
*/

const idEventDef EV_Animated_Start( "<start>" );
const idEventDef EV_LaunchMissiles( "launchMissiles", "ssssdf" );
const idEventDef EV_LaunchMissilesUpdate( "<launchMissiles>", "dddd" );
const idEventDef EV_AnimDone( "<AnimDone>", "d" );
const idEventDef EV_StartRagdoll( "startRagdoll" );
const idEventDef EV_SetAnimation( "setAnimation", "s" );
const idEventDef EV_GetAnimationLength( "getAnimationLength", NULL, 'f' );

CLASS_DECLARATION( idAFEntity_Gibbable, idAnimated )
EVENT( EV_Activate,				idAnimated::Event_Activate )
EVENT( EV_Animated_Start,		idAnimated::Event_Start )
EVENT( EV_StartRagdoll,			idAnimated::Event_StartRagdoll )
EVENT( EV_AnimDone,				idAnimated::Event_AnimDone )
EVENT( EV_Footstep,				idAnimated::Event_Footstep )
EVENT( EV_FootstepLeft,			idAnimated::Event_Footstep )
EVENT( EV_FootstepRight,		idAnimated::Event_Footstep )
EVENT( EV_LaunchMissiles,		idAnimated::Event_LaunchMissiles )
EVENT( EV_LaunchMissilesUpdate,	idAnimated::Event_LaunchMissilesUpdate )
EVENT( EV_SetAnimation,			idAnimated::Event_SetAnimation )
EVENT( EV_GetAnimationLength,	idAnimated::Event_GetAnimationLength )
END_CLASS

/*
===============
idAnimated::idAnimated
================
*/
idAnimated::idAnimated()
{
	anim = 0;
	blendFrames = 0;
	soundJoint = INVALID_JOINT;
	activated = false;
	combatModel = NULL;
	activator = NULL;
	current_anim_index = 0;
	num_anims = 0;
	achievement = -1;

}

/*
===============
idAnimated::idAnimated
================
*/
idAnimated::~idAnimated()
{
	delete combatModel;
	combatModel = NULL;
}

/*
===============
idAnimated::Save
================
*/
void idAnimated::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( current_anim_index );
	savefile->WriteInt( num_anims );
	savefile->WriteInt( anim );
	savefile->WriteInt( blendFrames );
	savefile->WriteJoint( soundJoint );
	activator.Save( savefile );
	savefile->WriteBool( activated );
}

/*
===============
idAnimated::Restore
================
*/
void idAnimated::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( current_anim_index );
	savefile->ReadInt( num_anims );
	savefile->ReadInt( anim );
	savefile->ReadInt( blendFrames );
	savefile->ReadJoint( soundJoint );
	activator.Restore( savefile );
	savefile->ReadBool( activated );
}

/*
===============
idAnimated::Spawn
================
*/
void idAnimated::Spawn()
{
	idStr		animname;
	int			anim2;
	float		wait;
	const char*	joint;

	joint = spawnArgs.GetString( "sound_bone", "origin" );
	soundJoint = animator.GetJointHandle( joint );
	if( soundJoint == INVALID_JOINT )
	{
		gameLocal.Warning( "idAnimated '%s' at (%s): cannot find joint '%s' for sound playback", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), joint );
	}

	LoadAF();

	// allow bullets to collide with a combat model
	if( spawnArgs.GetBool( "combatModel", "0" ) )
	{
		combatModel = new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( modelDefHandle );
	}

	// allow the entity to take damage
	if( spawnArgs.GetBool( "takeDamage", "0" ) )
	{
		fl.takedamage = true;
	}

	current_anim_index = 0;
	spawnArgs.GetInt( "num_anims", "0", num_anims );

	blendFrames = spawnArgs.GetInt( "blend_in" );

	animname = spawnArgs.GetString( num_anims ? "anim1" : "anim" );
	if( !animname.Length() )
	{
		anim = 0;
	}
	else
	{
		anim = animator.GetAnim( animname );
		if( !anim )
		{
			gameLocal.Error( "idAnimated '%s' at (%s): cannot find anim '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), animname.c_str() );
		}
	}

	if( spawnArgs.GetBool( "hide" ) )
	{
		Hide();

		if( !num_anims )
		{
			blendFrames = 0;
		}
	}
	else if( spawnArgs.GetString( "start_anim", "", animname ) )
	{
		anim2 = animator.GetAnim( animname );
		if( !anim2 )
		{
			gameLocal.Error( "idAnimated '%s' at (%s): cannot find anim '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), animname.c_str() );
		}
		animator.CycleAnim( ANIMCHANNEL_ALL, anim2, gameLocal.time, 0 );
	}
	else if( anim )
	{
		// init joints to the first frame of the animation
		animator.SetFrame( ANIMCHANNEL_ALL, anim, 1, gameLocal.time, 0 );

		if( !num_anims )
		{
			blendFrames = 0;
		}
	}

	spawnArgs.GetFloat( "wait", "-1", wait );

	if( wait >= 0 )
	{
		PostEventSec( &EV_Activate, wait, this );
	}
}

/*
===============
idAnimated::LoadAF
===============
*/
bool idAnimated::LoadAF()
{
	idStr fileName;

	if( !spawnArgs.GetString( "ragdoll", "*unknown*", fileName ) )
	{
		return false;
	}
	af.SetAnimator( GetAnimator() );
	return af.Load( this, fileName );
}

/*
===============
idAnimated::GetPhysicsToSoundTransform
===============
*/
bool idAnimated::GetPhysicsToSoundTransform( idVec3& origin, idMat3& axis )
{
	animator.GetJointTransform( soundJoint, gameLocal.time, origin, axis );
	axis = renderEntity.axis;
	return true;
}

/*
================
idAnimated::StartRagdoll
================
*/
bool idAnimated::StartRagdoll()
{
	// if no AF loaded
	if( !af.IsLoaded() )
	{
		return false;
	}

	// if the AF is already active
	if( af.IsActive() )
	{
		return true;
	}

	// disable any collision model used
	GetPhysics()->DisableClip();

	// start using the AF
	af.StartFromCurrentPose( spawnArgs.GetInt( "velocityTime", "0" ) );

	return true;
}

/*
=====================
idAnimated::PlayNextAnim
=====================
*/
void idAnimated::PlayNextAnim()
{
	const char* animname;
	int len;
	int cycle;

	if( current_anim_index >= num_anims )
	{
		Hide();
		if( spawnArgs.GetBool( "remove" ) )
		{
			PostEventMS( &EV_Remove, 0 );
		}
		else
		{
			current_anim_index = 0;
		}
		return;
	}

	Show();
	current_anim_index++;

	spawnArgs.GetString( va( "anim%d", current_anim_index ), NULL, &animname );
	if( !animname )
	{
		anim = 0;
		animator.Clear( ANIMCHANNEL_ALL, gameLocal.time, FRAME2MS( blendFrames ) );
		return;
	}

	anim = animator.GetAnim( animname );
	if( !anim )
	{
		gameLocal.Warning( "missing anim '%s' on %s", animname, name.c_str() );
		return;
	}

	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' start anim '%s'\n", gameLocal.framenum, GetName(), animname );
	}

	spawnArgs.GetInt( "cycle", "1", cycle );
	if( ( current_anim_index == num_anims ) && spawnArgs.GetBool( "loop_last_anim" ) )
	{
		cycle = -1;
	}

	animator.CycleAnim( ANIMCHANNEL_ALL, anim, gameLocal.time, FRAME2MS( blendFrames ) );
	animator.CurrentAnim( ANIMCHANNEL_ALL )->SetCycleCount( cycle );

	len = animator.CurrentAnim( ANIMCHANNEL_ALL )->PlayLength();
	if( len >= 0 )
	{
		PostEventMS( &EV_AnimDone, len, current_anim_index );
	}

	// offset the start time of the shader to sync it to the game time
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	animator.ForceUpdate();
	UpdateAnimation();
	UpdateVisuals();
	Present();
}

/*
===============
idAnimated::Event_StartRagdoll
================
*/
void idAnimated::Event_StartRagdoll()
{
	StartRagdoll();
}

/*
===============
idAnimated::Event_AnimDone
================
*/
void idAnimated::Event_AnimDone( int animindex )
{
	if( g_debugCinematic.GetBool() )
	{
		const idAnim* animPtr = animator.GetAnim( anim );
		gameLocal.Printf( "%d: '%s' end anim '%s'\n", gameLocal.framenum, GetName(), animPtr ? animPtr->Name() : "" );
	}

	if( ( animindex >= num_anims ) && spawnArgs.GetBool( "remove" ) )
	{
		Hide();
		PostEventMS( &EV_Remove, 0 );
	}
	else if( spawnArgs.GetBool( "auto_advance" ) )
	{
		PlayNextAnim();
	}
	else
	{
		activated = false;
	}

	ActivateTargets( activator.GetEntity() );
}

/*
===============
idAnimated::Event_Activate
================
*/
void idAnimated::Event_Activate( idEntity* _activator )
{
	if( num_anims )
	{
		PlayNextAnim();
		activator = _activator;
		return;
	}

	if( activated )
	{
		// already activated
		return;
	}

	// achievement associated with this entity (given on activation)
	achievement = spawnArgs.GetInt( "achievement", "-1" );
	if( achievement != -1 )
	{
		idPlayer* player = gameLocal.GetLocalPlayer();
		if( player != NULL )
		{
			bool shouldCountAction = true;
			// only count unlocking lockers if we're in the base game
			if( achievement == ACHIEVEMENT_OPEN_ALL_LOCKERS && player->GetExpansionType() != GAME_BASE )
			{
				shouldCountAction = false;
			}

			if( shouldCountAction )
			{
				player->GetAchievementManager().EventCompletesAchievement( ( achievement_t )achievement );
			}
		}
	}

	activated = true;
	activator = _activator;
	ProcessEvent( &EV_Animated_Start );
}

/*
===============
idAnimated::Event_Start
================
*/
void idAnimated::Event_Start()
{
	int cycle;
	int len;

	Show();

	if( num_anims )
	{
		PlayNextAnim();
		return;
	}

	if( anim )
	{
		if( g_debugCinematic.GetBool() )
		{
			const idAnim* animPtr = animator.GetAnim( anim );
			gameLocal.Printf( "%d: '%s' start anim '%s'\n", gameLocal.framenum, GetName(), animPtr ? animPtr->Name() : "" );
		}
		spawnArgs.GetInt( "cycle", "1", cycle );
		animator.CycleAnim( ANIMCHANNEL_ALL, anim, gameLocal.time, FRAME2MS( blendFrames ) );
		animator.CurrentAnim( ANIMCHANNEL_ALL )->SetCycleCount( cycle );

		len = animator.CurrentAnim( ANIMCHANNEL_ALL )->PlayLength();
		if( len >= 0 )
		{
			PostEventMS( &EV_AnimDone, len, 1 );
		}
	}

	// offset the start time of the shader to sync it to the game time
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	animator.ForceUpdate();
	UpdateAnimation();
	UpdateVisuals();
	Present();
}

/*
===============
idAnimated::Event_Footstep
===============
*/
void idAnimated::Event_Footstep()
{
	StartSound( "snd_footstep", SND_CHANNEL_BODY, 0, false, NULL );
}

/*
=====================
idAnimated::Event_LaunchMissilesUpdate
=====================
*/
void idAnimated::Event_LaunchMissilesUpdate( int launchjoint, int targetjoint, int numshots, int framedelay )
{
	idVec3			launchPos;
	idVec3			targetPos;
	idMat3			axis;
	idVec3			dir;
	idEntity* 		ent;
	idProjectile* 	projectile;
	const idDict* 	projectileDef;
	const char* 	projectilename;

	projectilename = spawnArgs.GetString( "projectilename" );
	projectileDef = gameLocal.FindEntityDefDict( projectilename, false );
	if( !projectileDef )
	{
		gameLocal.Warning( "idAnimated '%s' at (%s): 'launchMissiles' called with unknown projectile '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), projectilename );
		return;
	}

	StartSound( "snd_missile", SND_CHANNEL_WEAPON, 0, false, NULL );

	animator.GetJointTransform( ( jointHandle_t )launchjoint, gameLocal.time, launchPos, axis );
	launchPos = renderEntity.origin + launchPos * renderEntity.axis;

	animator.GetJointTransform( ( jointHandle_t )targetjoint, gameLocal.time, targetPos, axis );
	targetPos = renderEntity.origin + targetPos * renderEntity.axis;

	dir = targetPos - launchPos;
	dir.Normalize();

	gameLocal.SpawnEntityDef( *projectileDef, &ent, false );
	if( ent == NULL || !ent->IsType( idProjectile::Type ) )
	{
		gameLocal.Error( "idAnimated '%s' at (%s): in 'launchMissiles' call '%s' is not an idProjectile", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), projectilename );
		return;
	}
	projectile = ( idProjectile* )ent;
	projectile->Create( this, launchPos, dir );
	projectile->Launch( launchPos, dir, vec3_origin );

	if( numshots > 0 )
	{
		PostEventMS( &EV_LaunchMissilesUpdate, FRAME2MS( framedelay ), launchjoint, targetjoint, numshots - 1, framedelay );
	}
}

/*
=====================
idAnimated::Event_LaunchMissiles
=====================
*/
void idAnimated::Event_LaunchMissiles( const char* projectilename, const char* sound, const char* launchjoint, const char* targetjoint, int numshots, int framedelay )
{
	const idDict* 	projectileDef;
	jointHandle_t	launch;
	jointHandle_t	target;

	projectileDef = gameLocal.FindEntityDefDict( projectilename, false );
	if( !projectileDef )
	{
		gameLocal.Warning( "idAnimated '%s' at (%s): unknown projectile '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), projectilename );
		return;
	}

	launch = animator.GetJointHandle( launchjoint );
	if( launch == INVALID_JOINT )
	{
		gameLocal.Warning( "idAnimated '%s' at (%s): unknown launch joint '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), launchjoint );
		gameLocal.Error( "Unknown joint '%s'", launchjoint );
	}

	target = animator.GetJointHandle( targetjoint );
	if( target == INVALID_JOINT )
	{
		gameLocal.Warning( "idAnimated '%s' at (%s): unknown target joint '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), targetjoint );
	}

	spawnArgs.Set( "projectilename", projectilename );
	spawnArgs.Set( "missilesound", sound );

	CancelEvents( &EV_LaunchMissilesUpdate );
	ProcessEvent( &EV_LaunchMissilesUpdate, launch, target, numshots - 1, framedelay );
}

/*
=====================
idAnimated::Event_SetAnimation
=====================
*/
void idAnimated::Event_SetAnimation( const char* animName )
{

	//BSM Nerve: Need to add some error checking so we don't change the animation
	//in the middle of the existing animation
	anim = animator.GetAnim( animName );
	if( !anim )
	{
		gameLocal.Error( "idAnimated '%s' at (%s): cannot find anim '%s'", name.c_str(), GetPhysics()->GetOrigin().ToString( 0 ), animName );
	}

}

/*
=====================
idAnimated::Event_GetAnimationLength
=====================
*/
void idAnimated::Event_GetAnimationLength()
{
	float length = 0;

	if( anim )
	{
		length = ( float )( animator.AnimLength( anim ) ) / 1000.f;
	}

	idThread::ReturnFloat( length );
}

//puncho start - P2b.1.2: idDamagable's map record section (DAMAGABLE_RECORD_SCHEMA)
void idDamagable::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	idEntity::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_DAMAGABLE, RECORD_VERSION_DAMAGABLE );
	DAMAGABLE_RECORD_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	DAMAGABLE_RECORD_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idDamagable::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t result = idEntity::ApplyRecord( rec, frame );
	if( result != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_DAMAGABLE ) )
	{
		return result;
	}
	DAMAGABLE_RECORD_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
	rec.EndSection();
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

bool idDamagable::CheckRecordSection( idRecordIn& rec )
{
	DAMAGABLE_RECORD_SCHEMA( SCHEMA_RECORD_CHECK, idDamagable )
	return rec.good;
}

// the byte is always 1: the bit says broken
void idDamagable::WriteRecordBroken( idRecordOut& rec ) const
{
	rec.WriteByte( 1 );
}

// broken without its events: no targets fire, no sound, no gibs; the broken model and no more damage
bool idDamagable::ApplyRecordBroken( idRecordIn& rec )
{
	byte broken;
	if( !rec.ReadByte( broken ) )
	{
		return false;
	}
	nextTriggerTime = Max( 1, gameLocal.time );
	const char* model = spawnArgs.GetString( "broken" );
	if( model[0] != '\0' )
	{
		SetModel( model );
	}
	fl.takedamage = false;
	UpdateVisuals();
	return true;
}

bool idDamagable::CheckRecordBroken( idRecordIn& rec )
{
	byte broken;
	return rec.ReadByte( broken ) && broken == 1;
}
//puncho end
