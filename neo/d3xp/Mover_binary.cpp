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
#include "FluidAperture.h"
#include "Mover_local.h"
#include "physics/Physics_SJWorld.h"

/*
===============================================================================

idMover_Binary

Doors, plats, and buttons are all binary (two position) movers
Pos1 is "at rest", pos2 is "activated"

===============================================================================
*/

const idEventDef EV_Mover_ReturnToPos1( "<returntopos1>", NULL );
const idEventDef EV_Mover_MatchTeam( "<matchteam>", "dd" );
const idEventDef EV_Mover_Enable( "enable", NULL );
const idEventDef EV_Mover_Disable( "disable", NULL );

CLASS_DECLARATION( idEntity, idMover_Binary )
EVENT( EV_FindGuiTargets,			idMover_Binary::Event_FindGuiTargets )
EVENT( EV_Thread_SetCallback,		idMover_Binary::Event_SetCallback )
EVENT( EV_Mover_ReturnToPos1,		idMover_Binary::Event_ReturnToPos1 )
EVENT( EV_Activate,					idMover_Binary::Event_Use_BinaryMover )
EVENT( EV_ReachedPos,				idMover_Binary::Event_Reached_BinaryMover )
EVENT( EV_Mover_MatchTeam,			idMover_Binary::Event_MatchActivateTeam )
EVENT( EV_Mover_Enable,				idMover_Binary::Event_Enable )
EVENT( EV_Mover_Disable,			idMover_Binary::Event_Disable )
EVENT( EV_Mover_OpenPortal,			idMover_Binary::Event_OpenPortal )
EVENT( EV_Mover_ClosePortal,		idMover_Binary::Event_ClosePortal )
EVENT( EV_Mover_InitGuiTargets,		idMover_Binary::Event_InitGuiTargets )
END_CLASS

CLASS_SCHEMA_KEYS( idMover_Binary, MOVER_BINARY_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
================
idMover_Binary::idMover_Binary()
================
*/
idMover_Binary::idMover_Binary()
{
	pos1.Zero();
	pos2.Zero();
	moverState = MOVER_POS1;
	moveMaster = NULL;
	activateChain = NULL;
	soundPos1 = 0;
	sound1to2 = 0;
	sound2to1 = 0;
	soundPos2 = 0;
	soundLoop = 0;
	wait = 0.0f;
	damage = 0.0f;
	duration = 0;
	accelTime = 0;
	decelTime = 0;
	activatedBy = this;
	stateStartTime = 0;
	team.Clear();
	enabled = false;
	move_thread = 0;
	updateStatus = 0;
	areaPortal = 0;
	fluidApertureHandle = 0u;
	blocked = false;
	playerOnly = false;
	fl.networkSync = true;
}

/*
================
idMover_Binary::~idMover_Binary
================
*/
idMover_Binary::~idMover_Binary()
{
	UnregisterFluidAperture();

	if( AAS_ObstacleFixActive() )
	{
		gameLocal.ReleaseAASAreaState( this );
	}

	idMover_Binary* mover;

	// if this is the mover master
	if( this == moveMaster )
	{
		// make the next mover in the chain the move master
		for( mover = moveMaster; mover; mover = mover->activateChain )
		{
			mover->moveMaster = this->activateChain;
		}
	}
	else
	{
		// remove mover from the activate chain
		for( mover = moveMaster; mover; mover = mover->activateChain )
		{
			if( mover->activateChain == this )
			{
				mover->activateChain = this->activateChain;
				break;
			}
		}
	}
}

/*
================
idMover_Binary::Save
================
*/
void idMover_Binary::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteVec3( pos1 );
	savefile->WriteVec3( pos2 );
	savefile->WriteInt( ( moverState_t )moverState );

	savefile->WriteObject( moveMaster );
	savefile->WriteObject( activateChain );

	savefile->WriteInt( soundPos1 );
	savefile->WriteInt( sound1to2 );
	savefile->WriteInt( sound2to1 );
	savefile->WriteInt( soundPos2 );
	savefile->WriteInt( soundLoop );

	savefile->WriteFloat( wait );
	savefile->WriteFloat( damage );

	savefile->WriteInt( duration );
	savefile->WriteInt( accelTime );
	savefile->WriteInt( decelTime );

	activatedBy.Save( savefile );

	savefile->WriteInt( stateStartTime );
	savefile->WriteString( team );
	savefile->WriteBool( enabled );

	savefile->WriteInt( move_thread );
	savefile->WriteInt( updateStatus );

	savefile->WriteInt( buddies.Num() );
	for( i = 0; i < buddies.Num(); i++ )
	{
		savefile->WriteString( buddies[ i ] );
	}

	savefile->WriteStaticObject( physicsObj );

	savefile->WriteInt( areaPortal );
	if( areaPortal )
	{
		savefile->WriteInt( gameRenderWorld->GetPortalState( areaPortal ) );
	}
	savefile->WriteBool( blocked );
	savefile->WriteBool( playerOnly );

	savefile->WriteInt( guiTargets.Num() );
	for( i = 0; i < guiTargets.Num(); i++ )
	{
		guiTargets[ i ].Save( savefile );
	}
	savefile->WriteInt( int( fluidApertureHandle ) );
}

/*
================
idMover_Binary::Restore
================
*/
void idMover_Binary::Restore( idRestoreGame* savefile )
{
	int		i, num, portalState;
	idStr	temp;

	savefile->ReadVec3( pos1 );
	savefile->ReadVec3( pos2 );
	savefile->ReadInt( ( int& )moverState );

	savefile->ReadObject( reinterpret_cast<idClass*&>( moveMaster ) );
	savefile->ReadObject( reinterpret_cast<idClass*&>( activateChain ) );

	savefile->ReadInt( soundPos1 );
	savefile->ReadInt( sound1to2 );
	savefile->ReadInt( sound2to1 );
	savefile->ReadInt( soundPos2 );
	savefile->ReadInt( soundLoop );

	savefile->ReadFloat( wait );
	savefile->ReadFloat( damage );

	savefile->ReadInt( duration );
	savefile->ReadInt( accelTime );
	savefile->ReadInt( decelTime );

	activatedBy.Restore( savefile );

	savefile->ReadInt( stateStartTime );

	savefile->ReadString( team );
	savefile->ReadBool( enabled );

	savefile->ReadInt( move_thread );
	savefile->ReadInt( updateStatus );

	savefile->ReadInt( num );
	for( i = 0; i < num; i++ )
	{
		savefile->ReadString( temp );
		buddies.Append( temp );
	}

	savefile->ReadStaticObject( physicsObj );
	RestorePhysics( &physicsObj );

	savefile->ReadInt( areaPortal );
	if( areaPortal )
	{
		savefile->ReadInt( portalState );
		gameLocal.SetPortalState( areaPortal, portalState );
	}
	savefile->ReadBool( blocked );
	savefile->ReadBool( playerOnly );

	guiTargets.Clear();
	savefile->ReadInt( num );
	guiTargets.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		guiTargets[ i ].Restore( savefile );
	}

	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		int handleInt = 0;
		savefile->ReadInt( handleInt );
		fluidApertureHandle = static_cast<uint32_t>( handleInt );
	}
	else
	{
		fluidApertureHandle = 0u;
		if( !common->IsClient() )
		{
			UpdateFluidAperture();
		}
	}
}

/*
================
idMover_Binary::Spawn

Base class for all movers.

"wait"		wait before returning (3 default, -1 = never return)
"speed"		movement speed
================
*/
void idMover_Binary::Spawn()
{
	idEntity*	ent;
	const char*	temp;

	move_thread		= 0;
	enabled			= true;
	areaPortal		= 0;

	activateChain = NULL;

	//puncho - P2b.2.5a: the keyed rows (Mover.h): wait and updateStatus, read where the first of them was
	MOVER_BINARY_SCHEMA( SCHEMA_SPAWN, ( *this ) )

	const idKeyValue* kv = spawnArgs.MatchPrefix( "buddy", NULL );	// HAND: a prefix (buddy, buddy1 ...)
	while( kv )
	{
		buddies.Append( kv->GetValue() );
		kv = spawnArgs.MatchPrefix( "buddy", kv );	// HAND: a prefix
	}

	spawnArgs.GetString( "team", "", &temp );	// HAND: a local, then the member and the team search
	team = temp;

	if( !team.Length() )
	{
		ent = this;
	}
	else
	{
		// find the first entity spawned on this team (which could be us)
		for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->IsType( idMover_Binary::Type ) && !idStr::Icmp( static_cast<idMover_Binary*>( ent )->team.c_str(), temp ) )
			{
				break;
			}
		}
		if( !ent )
		{
			ent = this;
		}
	}
	moveMaster = static_cast<idMover_Binary*>( ent );

	// create a physics team for the binary mover parts
	if( ent != this )
	{
		JoinTeam( ent );
	}

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	if( !spawnArgs.GetBool( "solid", "1" ) )	// HAND: tested in place
	{
		physicsObj.SetContents( 0 );
	}
	if( !spawnArgs.GetBool( "nopush" ) )	// HAND: tested in place
	{
		physicsObj.SetPusher( 0 );
	}
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, GetPhysics()->GetOrigin(), vec3_origin, vec3_origin );
	physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, GetPhysics()->GetAxis().ToAngles(), ang_zero, ang_zero );
	SetPhysics( &physicsObj );
	RegisterFluidAperture();

	if( moveMaster != this )
	{
		JoinActivateTeam( moveMaster );
	}

	idBounds soundOrigin;
	idMover_Binary* slave;

	soundOrigin.Clear();
	for( slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		soundOrigin += slave->GetPhysics()->GetAbsBounds();
	}
	moveMaster->refSound.origin = soundOrigin.GetCenter();

	if( spawnArgs.MatchPrefix( "guiTarget" ) )	// HAND: a prefix (guiTarget, guiTarget1 ...)
	{
		if( gameLocal.GameState() == GAMESTATE_STARTUP )
		{
			PostEventMS( &EV_FindGuiTargets, 0 );
		}
		else
		{
			// not during spawn, so it's ok to get the targets
			FindGuiTargets();
		}
	}
}

/*
===============
idMover_Binary::GetMovedir

The editor only specifies a single value for angles (yaw),
but we have special constants to generate an up or down direction.
Angles will be cleared, because it is being used to represent a direction
instead of an orientation.
===============
*/
void idMover_Binary::GetMovedir( float angle, idVec3& movedir )
{
	if( angle == -1 )
	{
		movedir.Set( 0, 0, 1 );
	}
	else if( angle == -2 )
	{
		movedir.Set( 0, 0, -1 );
	}
	else
	{
		movedir = idAngles( 0, angle, 0 ).ToForward();
	}
}

/*
================
idMover_Binary::Event_SetCallback
================
*/
void idMover_Binary::Event_SetCallback()
{
	if( ( moverState == MOVER_1TO2 ) || ( moverState == MOVER_2TO1 ) )
	{
		move_thread = idThread::CurrentThreadNum();
		idThread::ReturnInt( true );
	}
	else
	{
		idThread::ReturnInt( false );
	}
}

/*
===============
idMover_Binary::UpdateMoverSound
===============
*/
void idMover_Binary::UpdateMoverSound( moverState_t state )
{
	if( moveMaster == this )
	{
		switch( state )
		{
			case MOVER_POS1:
				break;
			case MOVER_POS2:
				break;
			case MOVER_1TO2:
				StartSound( "snd_open", SND_CHANNEL_ANY, 0, false, NULL );
				break;
			case MOVER_2TO1:
				StartSound( "snd_close", SND_CHANNEL_ANY, 0, false, NULL );
				break;
		}
	}
}

/*
===============
idMover_Binary::SetMoverState
===============
*/
void idMover_Binary::SetMoverState( moverState_t newstate, int time )
{
	idVec3 	delta;

	moverState = newstate;
	move_thread = 0;

	UpdateMoverSound( newstate );

	stateStartTime = time;
	switch( moverState )
	{
		case MOVER_POS1:
		{
			Signal( SIG_MOVER_POS1 );
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, time, 0, pos1, vec3_origin, vec3_origin );
			break;
		}
		case MOVER_POS2:
		{
			Signal( SIG_MOVER_POS2 );
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, time, 0, pos2, vec3_origin, vec3_origin );
			break;
		}
		case MOVER_1TO2:
		{
			Signal( SIG_MOVER_1TO2 );
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_LINEAR, time, duration, pos1, ( pos2 - pos1 ) * 1000.0f / duration, vec3_origin );
			if( accelTime != 0 || decelTime != 0 )
			{
				physicsObj.SetLinearInterpolation( time, accelTime, decelTime, duration, pos1, pos2 );
			}
			else
			{
				physicsObj.SetLinearInterpolation( 0, 0, 0, 0, pos1, pos2 );
			}
			break;
		}
		case MOVER_2TO1:
		{
			Signal( SIG_MOVER_2TO1 );
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_LINEAR, time, duration, pos2, ( pos1 - pos2 ) * 1000.0f / duration, vec3_origin );
			if( accelTime != 0 || decelTime != 0 )
			{
				physicsObj.SetLinearInterpolation( time, accelTime, decelTime, duration, pos2, pos1 );
			}
			else
			{
				physicsObj.SetLinearInterpolation( 0, 0, 0, 0, pos1, pos2 );
			}
			break;
		}
	}
	UpdateFluidAperture();
}

void idMover_Binary::RegisterFluidAperture()
{
	if( fluidApertureHandle != 0u || common->IsClient() )
	{
		return;
	}
	if( ( physicsObj.GetContents() & CONTENTS_SOLID ) == 0 )
	{
		return;
	}
	const idClipModel* clip = physicsObj.GetClipModel();
	if( clip == NULL )
	{
		return;
	}
	const idBounds localBounds = clip->GetBounds();
	if( localBounds.IsCleared() )
	{
		return;
	}
	const idVec3 ext = localBounds[1] - localBounds[0];
	int thinAxis = -1;
	if( ext.x < 16.0f && ext.y >= 16.0f )
	{
		thinAxis = 0;
	}
	else if( ext.y < 16.0f && ext.x >= 16.0f )
	{
		thinAxis = 1;
	}
	fluidApertureHandle = SJ_RegisterFluidAperture(
		entityNumber,
		gameLocal.GetSpawnId( this ),
		0,
		physicsObj.GetOrigin(),
		physicsObj.GetAxis(),
		localBounds,
		-1,
		0,
		thinAxis );
	if( fluidApertureHandle != 0u )
	{
		const bool doorOpen = IsType( idDoor::Type ) &&
			( static_cast<const idDoor*>( this )->StartOpenSwapped() ? ( moverState == MOVER_POS1 ) : ( moverState == MOVER_POS2 ) );
		SJ_SetFluidApertureOpenState( fluidApertureHandle, IsHidden() || doorOpen );
	}
}

void idMover_Binary::UpdateFluidAperture()
{
	if( common->IsClient() )
	{
		return;
	}
	const bool isSolid = ( physicsObj.GetContents() & CONTENTS_SOLID ) != 0;
	if( fluidApertureHandle == 0u )
	{
		if( isSolid )
		{
			RegisterFluidAperture();
		}
		return;
	}
	const bool doorOpen = IsType( idDoor::Type ) &&
		( static_cast<const idDoor*>( this )->StartOpenSwapped() ? ( moverState == MOVER_POS1 ) : ( moverState == MOVER_POS2 ) );
	const bool open = IsHidden() || !isSolid || doorOpen;
	SJ_SetFluidApertureOpenState( fluidApertureHandle, open );
	if( !open )
	{
		SJ_UpdateFluidApertureTransform( fluidApertureHandle, physicsObj.GetOrigin(), physicsObj.GetAxis() );
	}
}

void idMover_Binary::UnregisterFluidAperture()
{
	if( fluidApertureHandle != 0u )
	{
		SJ_UnregisterFluidAperture( fluidApertureHandle );
		fluidApertureHandle = 0u;
	}
}

void idMover_Binary::Think()
{
	idEntity::Think();
	UpdateFluidAperture();
}

void idMover_Binary::Hide()
{
	idEntity::Hide();
	UpdateFluidAperture();
}

void idMover_Binary::Show()
{
	idEntity::Show();
	UpdateFluidAperture();
}

/*
================
idMover_Binary::MatchActivateTeam

All entities in a mover team will move from pos1 to pos2
in the same amount of time
================
*/
void idMover_Binary::MatchActivateTeam( moverState_t newstate, int time )
{
	idMover_Binary* slave;

	for( slave = this; slave != NULL; slave = slave->activateChain )
	{
		slave->SetMoverState( newstate, time );
	}
}

/*
================
idMover_Binary::Enable
================
*/
void idMover_Binary::Enable( bool b )
{
	enabled = b;
}

/*
================
idMover_Binary::Event_MatchActivateTeam
================
*/
void idMover_Binary::Event_MatchActivateTeam( moverState_t newstate, int time )
{
	MatchActivateTeam( newstate, time );
}

/*
================
idMover_Binary::BindTeam

All entities in a mover team will be bound
================
*/
void idMover_Binary::BindTeam( idEntity* bindTo )
{
	idMover_Binary* slave;

	for( slave = this; slave != NULL; slave = slave->activateChain )
	{
		slave->Bind( bindTo, true );
	}
}

/*
================
idMover_Binary::JoinActivateTeam

Set all entities in a mover team to be enabled
================
*/
void idMover_Binary::JoinActivateTeam( idMover_Binary* master )
{
	this->activateChain = master->activateChain;
	master->activateChain = this;
}

/*
================
idMover_Binary::Event_Enable

Set all entities in a mover team to be enabled
================
*/
void idMover_Binary::Event_Enable()
{
	idMover_Binary* slave;

	for( slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		slave->Enable( false );
	}
}

/*
================
idMover_Binary::Event_Disable

Set all entities in a mover team to be disabled
================
*/
void idMover_Binary::Event_Disable()
{
	idMover_Binary* slave;

	for( slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		slave->Enable( false );
	}
}

/*
================
idMover_Binary::Event_OpenPortal

Sets the portal associtated with this mover to be open
================
*/
void idMover_Binary::Event_OpenPortal()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;

	for( slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		if( slave->areaPortal )
		{
			slave->SetPortalState( true );
		}
		if( slave->playerOnly )
		{
			if( AAS_ObstacleFixActive() )
			{
				gameLocal.SetAASAreaStateOwned( slave, AAS_OWNER_PLAYERONLY, slave->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, false );
			}
			else
			{
				gameLocal.SetAASAreaState( slave->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, false );
			}
		}
	}
}

/*
================
idMover_Binary::Event_ClosePortal

Sets the portal associtated with this mover to be closed
================
*/
void idMover_Binary::Event_ClosePortal()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;

	for( slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		if( !slave->IsHidden() )
		{
			if( slave->areaPortal )
			{
				slave->SetPortalState( false );
			}
			if( slave->playerOnly )
			{
				if( AAS_ObstacleFixActive() )
				{
					gameLocal.SetAASAreaStateOwned( slave, AAS_OWNER_PLAYERONLY, slave->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
				}
				else
				{
					gameLocal.SetAASAreaState( slave->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
				}
			}
		}
	}
}

/*
================
idMover_Binary::Event_ReturnToPos1
================
*/
void idMover_Binary::Event_ReturnToPos1()
{
	MatchActivateTeam( MOVER_2TO1, gameLocal.slow.time );
}

/*
================
idMover_Binary::Event_Reached_BinaryMover
================
*/
void idMover_Binary::Event_Reached_BinaryMover()
{

	if( moverState == MOVER_1TO2 )
	{
		// reached pos2
		idThread::ObjectMoveDone( move_thread, this );
		move_thread = 0;

		if( moveMaster == this )
		{
			StartSound( "snd_opened", SND_CHANNEL_ANY, 0, false, NULL );
		}

		SetMoverState( MOVER_POS2, gameLocal.slow.time );

		SetGuiStates( guiBinaryMoverStates[MOVER_POS2] );

		UpdateBuddies( 1 );

		if( enabled && wait >= 0 && !spawnArgs.GetBool( "toggle" ) )
		{
			// return to pos1 after a delay
			PostEventSec( &EV_Mover_ReturnToPos1, wait );
		}

		// fire targets
		ActivateTargets( moveMaster->GetActivator() );

		SetBlocked( false );
	}
	else if( moverState == MOVER_2TO1 )
	{
		// reached pos1
		idThread::ObjectMoveDone( move_thread, this );
		move_thread = 0;

		SetMoverState( MOVER_POS1, gameLocal.slow.time );

		SetGuiStates( guiBinaryMoverStates[MOVER_POS1] );

		UpdateBuddies( 0 );

		// close areaportals
		if( moveMaster == this )
		{
			ProcessEvent( &EV_Mover_ClosePortal );
		}

		if( enabled && wait >= 0 && spawnArgs.GetBool( "continuous" ) )
		{
			PostEventSec( &EV_Activate, wait, this );
		}
		SetBlocked( false );
	}
	else
	{
		gameLocal.Error( "Event_Reached_BinaryMover: bad moverState" );
	}
}

/*
================
idMover_Binary::GotoPosition1
================
*/
void idMover_Binary::GotoPosition1()
{
	idMover_Binary* slave;
	int	partial;

	// only the master should control this
	if( moveMaster != this )
	{
		moveMaster->GotoPosition1();
		return;
	}

	SetGuiStates( guiBinaryMoverStates[MOVER_2TO1] );

	if( ( moverState == MOVER_POS1 ) || ( moverState == MOVER_2TO1 ) )
	{
		// already there, or on the way
		return;
	}

	if( moverState == MOVER_POS2 )
	{
		for( slave = this; slave != NULL; slave = slave->activateChain )
		{
			slave->CancelEvents( &EV_Mover_ReturnToPos1 );
		}
		ProcessEvent( &EV_Mover_ReturnToPos1 );
		return;
	}

	// only partway up before reversing
	if( moverState == MOVER_1TO2 )
	{
		// use the physics times because this might be executed during the physics simulation
		partial = physicsObj.GetLinearEndTime() - physicsObj.GetTime();
		assert( partial >= 0 );
		if( partial < 0 )
		{
			partial = 0;
		}
		MatchActivateTeam( MOVER_2TO1, physicsObj.GetTime() - partial );
		// if already at at position 1 (partial == duration) execute the reached event
		if( partial >= duration )
		{
			Event_Reached_BinaryMover();
		}
	}
}

/*
================
idMover_Binary::GotoPosition2
================
*/
void idMover_Binary::GotoPosition2()
{
	int	partial;

	// only the master should control this
	if( moveMaster != this )
	{
		moveMaster->GotoPosition2();
		return;
	}

	SetGuiStates( guiBinaryMoverStates[MOVER_1TO2] );

	if( ( moverState == MOVER_POS2 ) || ( moverState == MOVER_1TO2 ) )
	{
		// already there, or on the way
		return;
	}

	if( moverState == MOVER_POS1 )
	{
		MatchActivateTeam( MOVER_1TO2, gameLocal.slow.time );

		// open areaportal
		ProcessEvent( &EV_Mover_OpenPortal );
		return;
	}


	// only partway up before reversing
	if( moverState == MOVER_2TO1 )
	{
		// use the physics times because this might be executed during the physics simulation
		partial = physicsObj.GetLinearEndTime() - physicsObj.GetTime();
		assert( partial >= 0 );
		if( partial < 0 )
		{
			partial = 0;
		}
		MatchActivateTeam( MOVER_1TO2, physicsObj.GetTime() - partial );
		// if already at at position 2 (partial == duration) execute the reached event
		if( partial >= duration )
		{
			Event_Reached_BinaryMover();
		}
	}
}

/*
================
idMover_Binary::UpdateBuddies
================
*/
void idMover_Binary::UpdateBuddies( int val )
{
	int i, c;

	if( updateStatus == 2 )
	{
		c = buddies.Num();
		for( i = 0; i < c; i++ )
		{
			idEntity* buddy = gameLocal.FindEntity( buddies[i] );
			if( buddy )
			{
				buddy->SetShaderParm( SHADERPARM_MODE, val );
				buddy->UpdateVisuals();
			}
		}
	}
}

/*
================
idMover_Binary::SetGuiStates
================
*/
void idMover_Binary::SetGuiStates( const char* state )
{
	if( guiTargets.Num() )
	{
		SetGuiState( "movestate", state );
	}

	idMover_Binary* mb = activateChain;
	while( mb )
	{
		if( mb->guiTargets.Num() )
		{
			mb->SetGuiState( "movestate", state );
		}
		mb = mb->activateChain;
	}
}

/*
================
idMover_Binary::Use_BinaryMover
================
*/
void idMover_Binary::Use_BinaryMover( idEntity* activator )
{
	// only the master should be used
	if( moveMaster != this )
	{
		moveMaster->Use_BinaryMover( activator );
		return;
	}

	if( !enabled )
	{
		return;
	}

	activatedBy = activator;

	if( moverState == MOVER_POS1 )
	{
		// FIXME: start moving 1 ms later, because if this was player
		// triggered, gameLocal.time hasn't been advanced yet
		MatchActivateTeam( MOVER_1TO2, gameLocal.slow.time + 1 );

		SetGuiStates( guiBinaryMoverStates[MOVER_1TO2] );
		// open areaportal
		ProcessEvent( &EV_Mover_OpenPortal );
		return;
	}

	// if all the way up, just delay before coming down
	if( moverState == MOVER_POS2 )
	{
		idMover_Binary* slave;

		if( wait == -1 )
		{
			return;
		}

		SetGuiStates( guiBinaryMoverStates[MOVER_2TO1] );

		for( slave = this; slave != NULL; slave = slave->activateChain )
		{
			slave->CancelEvents( &EV_Mover_ReturnToPos1 );
			slave->PostEventSec( &EV_Mover_ReturnToPos1, spawnArgs.GetBool( "toggle" ) ? 0 : wait );
		}
		return;
	}

	// only partway down before reversing
	if( moverState == MOVER_2TO1 )
	{
		GotoPosition2();
		return;
	}

	// only partway up before reversing
	if( moverState == MOVER_1TO2 )
	{
		GotoPosition1();
		return;
	}
}

/*
================
idMover_Binary::Event_Use_BinaryMover
================
*/
void idMover_Binary::Event_Use_BinaryMover( idEntity* activator )
{
	Use_BinaryMover( activator );
}

/*
================
idMover_Binary::PreBind
================
*/
void idMover_Binary::PreBind()
{
	pos1 = GetWorldCoordinates( pos1 );
	pos2 = GetWorldCoordinates( pos2 );
}

/*
================
idMover_Binary::PostBind
================
*/
void idMover_Binary::PostBind()
{
	pos1 = GetLocalCoordinates( pos1 );
	pos2 = GetLocalCoordinates( pos2 );
}

/*
================
idMover_Binary::FindGuiTargets
================
*/
void idMover_Binary::FindGuiTargets()
{
	gameLocal.GetTargets( spawnArgs, guiTargets, "guiTarget" );
}

/*
==============================
idMover_Binary::SetGuiState

key/val will be set to any renderEntity->gui's on the list
==============================
*/
void idMover_Binary::SetGuiState( const char* key, const char* val ) const
{
	int i;

	for( i = 0; i < guiTargets.Num(); i++ )
	{
		idEntity* ent = guiTargets[ i ].GetEntity();
		if( ent )
		{
			for( int j = 0; j < MAX_RENDERENTITY_GUI; j++ )
			{
				if( ent->GetRenderEntity() && ent->GetRenderEntity()->gui[ j ] )
				{
					ent->GetRenderEntity()->gui[ j ]->SetStateString( key, val );
					ent->GetRenderEntity()->gui[ j ]->StateChanged( gameLocal.slow.time, true );
				}
			}
			ent->UpdateVisuals();
		}
	}
}

/*
================
idMover_Binary::Event_InitGuiTargets
================
*/
void idMover_Binary::Event_FindGuiTargets()
{
	FindGuiTargets();
}

/*
================
idMover_Binary::Event_InitGuiTargets
================
*/
void idMover_Binary::Event_InitGuiTargets()
{
	if( guiTargets.Num() )
	{
		SetGuiState( "movestate", guiBinaryMoverStates[MOVER_POS1] );
	}
}

/*
================
idMover_Binary::InitSpeed

pos1, pos2, and speed are passed in so the movement delta can be calculated
================
*/
void idMover_Binary::InitSpeed( idVec3& mpos1, idVec3& mpos2, float mspeed, float maccelTime, float mdecelTime )
{
	idVec3		move;
	float		distance;
	float		speed;

	pos1		= mpos1;
	pos2		= mpos2;

	accelTime	= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( maccelTime ) );
	decelTime	= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( mdecelTime ) );

	speed		= mspeed ? mspeed : 100;

	// calculate time to reach second position from speed
	move = pos2 - pos1;
	distance = move.Length();
	duration = idPhysics::SnapTimeToPhysicsFrame( distance * 1000 / speed );
	if( duration <= 0 )
	{
		duration = 1;
	}

	moverState = MOVER_POS1;

	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, pos1, vec3_origin, vec3_origin );
	physicsObj.SetLinearInterpolation( 0, 0, 0, 0, vec3_origin, vec3_origin );
	SetOrigin( pos1 );
	UpdateFluidAperture();

	PostEventMS( &EV_Mover_InitGuiTargets, 0 );
}

/*
================
idMover_Binary::InitTime

pos1, pos2, and time are passed in so the movement delta can be calculated
================
*/
void idMover_Binary::InitTime( idVec3& mpos1, idVec3& mpos2, float mtime, float maccelTime, float mdecelTime )
{

	pos1		= mpos1;
	pos2		= mpos2;

	accelTime	= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( maccelTime ) );
	decelTime	= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( mdecelTime ) );

	duration	= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( mtime ) );
	if( duration <= 0 )
	{
		duration = 1;
	}

	moverState = MOVER_POS1;

	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, pos1, vec3_origin, vec3_origin );
	physicsObj.SetLinearInterpolation( 0, 0, 0, 0, vec3_origin, vec3_origin );
	SetOrigin( pos1 );
	UpdateFluidAperture();

	PostEventMS( &EV_Mover_InitGuiTargets, 0 );
}

/*
================
idMover_Binary::SetBlocked
================
*/
void idMover_Binary::SetBlocked( bool b )
{
	for( idMover_Binary* slave = moveMaster; slave != NULL; slave = slave->activateChain )
	{
		slave->blocked = b;
		if( b )
		{
			const idKeyValue* kv = slave->spawnArgs.MatchPrefix( "triggerBlocked" );
			while( kv )
			{
				idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
				if( ent )
				{
					ent->PostEventMS( &EV_Activate, 0, moveMaster->GetActivator() );
				}
				kv = slave->spawnArgs.MatchPrefix( "triggerBlocked", kv );
			}
		}
	}
}

/*
================
idMover_Binary::IsBlocked
================
*/
bool idMover_Binary::IsBlocked()
{
	return blocked;
}

/*
================
idMover_Binary::GetActivator
================
*/
idEntity* idMover_Binary::GetActivator() const
{
	return activatedBy.GetEntity();
}

/*
================
idMover_Binary::WriteToSnapshot
================
*/
void idMover_Binary::WriteToSnapshot( idBitMsg& msg ) const
{
	physicsObj.WriteToSnapshot( msg );
	msg.WriteBits( moverState, 3 );
	WriteBindToSnapshot( msg );
}

/*
================
idMover_Binary::ReadFromSnapshot
================
*/
void idMover_Binary::ReadFromSnapshot( const idBitMsg& msg )
{
	moverState_t oldMoverState = moverState;

	physicsObj.ReadFromSnapshot( msg );
	moverState = ( moverState_t ) msg.ReadBits( 3 );
	ReadBindFromSnapshot( msg );

	if( msg.HasChanged() )
	{
		if( moverState != oldMoverState )
		{
			UpdateMoverSound( moverState );
			MatchActivateTeam( moverState, gameLocal.slow.time );
		}
		UpdateVisuals();
	}
}

/*
================
idMover_Binary::SetPortalState
================
*/
void idMover_Binary::SetPortalState( bool open )
{
	assert( areaPortal );
	gameLocal.SetPortalState( areaPortal, open ? PS_BLOCK_NONE : PS_BLOCK_ALL );
}

/*
===============================================================================

idDoor

A use can be triggered either by a touch function, by being shot, or by being
targeted by another entity.

===============================================================================
*/

const idEventDef EV_Door_StartOpen( "<startOpen>", NULL );
const idEventDef EV_Door_SpawnDoorTrigger( "<spawnDoorTrigger>", NULL );
const idEventDef EV_Door_SpawnSoundTrigger( "<spawnSoundTrigger>", NULL );
const idEventDef EV_Door_Open( "open", NULL );
const idEventDef EV_Door_Close( "close", NULL );
const idEventDef EV_Door_Lock( "lock", "d" );
const idEventDef EV_Door_IsOpen( "isOpen", NULL, 'f' );
const idEventDef EV_Door_IsLocked( "isLocked", NULL, 'f' );

CLASS_DECLARATION( idMover_Binary, idDoor )
EVENT( EV_TeamBlocked,				idDoor::Event_TeamBlocked )
EVENT( EV_PartBlocked,				idDoor::Event_PartBlocked )
EVENT( EV_Touch,					idDoor::Event_Touch )
EVENT( EV_Activate,					idDoor::Event_Activate )
EVENT( EV_Door_StartOpen,			idDoor::Event_StartOpen )
EVENT( EV_Door_SpawnDoorTrigger,	idDoor::Event_SpawnDoorTrigger )
EVENT( EV_Door_SpawnSoundTrigger,	idDoor::Event_SpawnSoundTrigger )
EVENT( EV_Door_Open,				idDoor::Event_Open )
EVENT( EV_Door_Close,				idDoor::Event_Close )
EVENT( EV_Door_Lock,				idDoor::Event_Lock )
EVENT( EV_Door_IsOpen,				idDoor::Event_IsOpen )
EVENT( EV_Door_IsLocked,			idDoor::Event_Locked )
EVENT( EV_ReachedPos,				idDoor::Event_Reached_BinaryMover )
EVENT( EV_SpectatorTouch,			idDoor::Event_SpectatorTouch )
EVENT( EV_Mover_OpenPortal,			idDoor::Event_OpenPortal )
EVENT( EV_Mover_ClosePortal,		idDoor::Event_ClosePortal )
END_CLASS

CLASS_SCHEMA_KEYS( idDoor, DOOR_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
================
idDoor::idDoor
================
*/
idDoor::idDoor()
{
	triggersize = 1.0f;
	crusher = false;
	noTouch = false;
	aas_area_closed = false;
	buddyStr.Clear();
	trigger = NULL;
	sndTrigger = NULL;
	nextSndTriggerTime = 0;
	localTriggerOrigin.Zero();
	localTriggerAxis.Identity();
	requires.Clear();
	removeItem = 0;
	syncLock.Clear();
	companionDoor = NULL;
	normalAxisIndex = 0;
	startOpenSwapped = false;
}

/*
================
idDoor::~idDoor
================
*/
idDoor::~idDoor()
{
	if( AAS_ObstacleFixActive() )
	{
		gameLocal.ReleaseAASAreaState( this );
	}
	if( trigger )
	{
		delete trigger;
	}
	if( sndTrigger )
	{
		delete sndTrigger;
	}
}

/*
================
idDoor::Save
================
*/
void idDoor::Save( idSaveGame* savefile ) const
{

	savefile->WriteFloat( triggersize );
	savefile->WriteBool( crusher );
	savefile->WriteBool( noTouch );
	savefile->WriteBool( aas_area_closed );
	savefile->WriteString( buddyStr );
	savefile->WriteInt( nextSndTriggerTime );

	savefile->WriteVec3( localTriggerOrigin );
	savefile->WriteMat3( localTriggerAxis );

	savefile->WriteString( requires );
	savefile->WriteInt( removeItem );
	savefile->WriteString( syncLock );
	savefile->WriteInt( normalAxisIndex );

	savefile->WriteClipModel( trigger );
	savefile->WriteClipModel( sndTrigger );

	savefile->WriteObject( companionDoor );
}

/*
================
idDoor::Restore
================
*/
void idDoor::Restore( idRestoreGame* savefile )
{

	savefile->ReadFloat( triggersize );
	savefile->ReadBool( crusher );
	savefile->ReadBool( noTouch );
	savefile->ReadBool( aas_area_closed );
	//puncho - P2b.1.2 (review): a save comes after the 1 ms Event_StartOpen, so a start_open door's pos1 and pos2 are the
	// swapped pair (assigned before OD-6 PLAYERONLY check so RecordAtPosition2() is accurate — Carbon M2 / Fable Minor 4)
	startOpenSwapped = spawnArgs.GetBool( "start_open" );
	if( startOpenSwapped && savefile->GetBuildNumber() < BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 && !common->IsClient() )
	{
		UpdateFluidAperture();
	}
	SetAASAreaState( aas_area_closed );
	if( AAS_ObstacleFixActive() && playerOnly && !IsHidden() && !RecordAtPosition2() )
	{
		gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_PLAYERONLY, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
	}
	savefile->ReadString( buddyStr );
	savefile->ReadInt( nextSndTriggerTime );

	savefile->ReadVec3( localTriggerOrigin );
	savefile->ReadMat3( localTriggerAxis );

	savefile->ReadString( requires );
	savefile->ReadInt( removeItem );
	savefile->ReadString( syncLock );
	savefile->ReadInt( normalAxisIndex );

	savefile->ReadClipModel( trigger );
	savefile->ReadClipModel( sndTrigger );

	savefile->ReadObject( reinterpret_cast<idClass*&>( companionDoor ) );
}

/*
================
idDoor::Spawn
================
*/
void idDoor::Spawn()
{
	idVec3		abs_movedir;
	float		distance;
	idVec3		size;
	idVec3		movedir;
	float		dir;
	float		lip;
	bool		start_open;
	float		time;
	float		speed;

	// get the direction to move
	if( !spawnArgs.GetFloat( "movedir", "0", dir ) )	// HAND: a local, angle's when absent
	{
		// no movedir, so angle defines movement direction and not orientation,
		// a la oldschool Quake
		SetAngles( ang_zero );
		spawnArgs.GetFloat( "angle", "0", dir );	// HAND: a local
	}
	GetMovedir( dir, movedir );

	// default speed of 400
	spawnArgs.GetFloat( "speed", "400", speed );	// HAND: a local

	//puncho - P2b.2.5a: DOOR_SCHEMA's keyed rows (Mover.h), wait with the door's default (3) over idMover_Binary's, read
	// where wait was
	DOOR_SCHEMA( SCHEMA_SPAWN, ( *this ) )

	// default lip of 8 units
	spawnArgs.GetFloat( "lip", "8", lip );	// HAND: a local

	spawnArgs.GetBool( "start_open", "0", start_open );	// HAND: a local

	// ever separate piece of a door is considered solid when other team mates push entities
	fl.solidForTeam = true;

	// first position at start
	pos1 = GetPhysics()->GetOrigin();

	// calculate second position
	abs_movedir[0] = idMath::Fabs( movedir[ 0 ] );
	abs_movedir[1] = idMath::Fabs( movedir[ 1 ] );
	abs_movedir[2] = idMath::Fabs( movedir[ 2 ] );
	size = GetPhysics()->GetAbsBounds()[1] - GetPhysics()->GetAbsBounds()[0];
	distance = ( abs_movedir * size ) - lip;
	pos2 = pos1 + distance * movedir;

	// if "start_open", reverse position 1 and 2
	if( start_open )
	{
		// post it after EV_SpawnBind
		PostEventMS( &EV_Door_StartOpen, 1 );
	}

	if( spawnArgs.GetFloat( "time", "1", time ) )	// HAND: a local, applied only when present
	{
		InitTime( pos1, pos2, time, 0, 0 );
	}
	else
	{
		InitSpeed( pos1, pos2, speed, 0, 0 );
	}

	if( moveMaster == this )
	{
		if( health )
		{
			fl.takedamage = true;
		}
		if( noTouch || health )
		{
			// non touch/shoot doors
			PostEventMS( &EV_Mover_MatchTeam, 0, moverState, gameLocal.slow.time );

			const char* sndtemp = spawnArgs.GetString( "snd_locked" );	// HAND: a local, read late (a master that is not touched)
			if( spawnArgs.GetInt( "locked" ) && sndtemp && *sndtemp )	// HAND: tested in place
			{
				PostEventMS( &EV_Door_SpawnSoundTrigger, 0 );
			}
		}
		else
		{
			// spawn trigger
			PostEventMS( &EV_Door_SpawnDoorTrigger, 0 );
		}
	}

	// see if we are on an areaportal
	areaPortal = gameRenderWorld->FindPortal( GetPhysics()->GetAbsBounds() );
	if( !start_open )
	{
		// start closed
		ProcessEvent( &EV_Mover_ClosePortal );

		if( playerOnly )
		{
			if( AAS_ObstacleFixActive() )
			{
				if( !IsHidden() )
				{
					gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_PLAYERONLY, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
				}
			}
			else
			{
				gameLocal.SetAASAreaState( GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
			}
		}
	}

	int locked = spawnArgs.GetInt( "locked" );	// HAND: a local
	if( locked )
	{
		// make sure all members of the team get locked
		PostEventMS( &EV_Door_Lock, 0, locked );
	}

	if( spawnArgs.GetBool( "continuous" ) )	// HAND: tested in place
	{
		PostEventSec( &EV_Activate, spawnArgs.GetFloat( "delay" ), this );	// HAND: an argument
	}

	// sounds have a habit of stuttering when portals close, so make them unoccluded
	refSound.parms.soundShaderFlags |= SSF_NO_OCCLUSION;

	companionDoor = NULL;

	enabled = true;
	blocked = false;
}

/*
================
idDoor::Think
================
*/
void idDoor::ClientThink( const int curTime, const float fraction, const bool predict )
{
	idVec3 masterOrigin;
	idMat3 masterAxis;

	idMover_Binary::ClientThink( curTime, fraction, predict );

	if( GetThinkFlags() & TH_PHYSICS )
	{
		// update trigger position
		if( GetMasterPosition( masterOrigin, masterAxis ) )
		{
			if( trigger )
			{
				trigger->Link( gameLocal.clip, this, 0, masterOrigin + localTriggerOrigin * masterAxis, localTriggerAxis * masterAxis );
			}
			if( sndTrigger )
			{
				sndTrigger->Link( gameLocal.clip, this, 0, masterOrigin + localTriggerOrigin * masterAxis, localTriggerAxis * masterAxis );
			}
		}
	}
}

/*
================
idDoor::Think
================
*/
void idDoor::Think()
{
	idVec3 masterOrigin;
	idMat3 masterAxis;

	idMover_Binary::Think();

	if( GetThinkFlags() & TH_PHYSICS )
	{
		// update trigger position
		if( GetMasterPosition( masterOrigin, masterAxis ) )
		{
			if( trigger )
			{
				trigger->Link( gameLocal.clip, this, 0, masterOrigin + localTriggerOrigin * masterAxis, localTriggerAxis * masterAxis );
			}
			if( sndTrigger )
			{
				sndTrigger->Link( gameLocal.clip, this, 0, masterOrigin + localTriggerOrigin * masterAxis, localTriggerAxis * masterAxis );
			}
		}
	}
}

/*
================
idDoor::PreBind
================
*/
void idDoor::PreBind()
{
	idMover_Binary::PreBind();
}

/*
================
idDoor::PostBind
================
*/
void idDoor::PostBind()
{
	idMover_Binary::PostBind();
	GetLocalTriggerPosition( trigger ? trigger : sndTrigger );
}

/*
================
idDoor::SetAASAreaState
================
*/
void idDoor::SetAASAreaState( bool closed )
{
	aas_area_closed = closed;
	if( AAS_ObstacleFixActive() )
	{
		gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_LOCK, physicsObj.GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL | AREACONTENTS_OBSTACLE, closed );
	}
	else
	{
		gameLocal.SetAASAreaState( physicsObj.GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL | AREACONTENTS_OBSTACLE, closed );
	}
}

/*
================
idDoor::Hide
================
*/
void idDoor::Hide()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;
	idMover_Binary* master;
	idDoor* slaveDoor;
	idDoor* companion;

	master = GetMoveMaster();
	if( this != master )
	{
		master->Hide();
	}
	else
	{
		for( slave = this; slave != NULL; slave = slave->GetActivateChain() )
		{
			if( slave->IsType( idDoor::Type ) )
			{
				slaveDoor = static_cast<idDoor*>( slave );
				companion = slaveDoor->companionDoor;
				if( companion && ( companion != master ) && ( companion->GetMoveMaster() != master ) )
				{
					companion->Hide();
				}
				if( slaveDoor->trigger )
				{
					slaveDoor->trigger->Disable();
				}
				if( slaveDoor->sndTrigger )
				{
					slaveDoor->sndTrigger->Disable();
				}
				if( slaveDoor->areaPortal )
				{
					slaveDoor->SetPortalState( true );
				}
				slaveDoor->SetAASAreaState( false );
				if( AAS_ObstacleFixActive() && slaveDoor->playerOnly )
				{
					gameLocal.SetAASAreaStateOwned( slaveDoor, AAS_OWNER_PLAYERONLY, slaveDoor->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, false );
				}
			}
			slave->GetPhysics()->GetClipModel()->Disable();
			slave->idMover_Binary::Hide();
		}
	}
}

/*
================
idDoor::Show
================
*/
void idDoor::Show()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;
	idMover_Binary* master;
	idDoor* slaveDoor;
	idDoor* companion;

	master = GetMoveMaster();
	if( this != master )
	{
		master->Show();
	}
	else
	{
		for( slave = this; slave != NULL; slave = slave->GetActivateChain() )
		{
			if( slave->IsType( idDoor::Type ) )
			{
				slaveDoor = static_cast<idDoor*>( slave );
				companion = slaveDoor->companionDoor;
				if( companion && ( companion != master ) && ( companion->GetMoveMaster() != master ) )
				{
					companion->Show();
				}
				if( slaveDoor->trigger )
				{
					slaveDoor->trigger->Enable();
				}
				if( slaveDoor->sndTrigger )
				{
					slaveDoor->sndTrigger->Enable();
				}
				if( slaveDoor->areaPortal && ( slaveDoor->moverState == MOVER_POS1 ) )
				{
					slaveDoor->SetPortalState( false );
				}
				slaveDoor->SetAASAreaState( IsLocked() || IsNoTouch() );
				if( AAS_ObstacleFixActive() && slaveDoor->playerOnly && !slaveDoor->RecordAtPosition2() )
				{
					gameLocal.SetAASAreaStateOwned( slaveDoor, AAS_OWNER_PLAYERONLY, slaveDoor->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
				}
			}
			slave->GetPhysics()->GetClipModel()->Enable();
			slave->idMover_Binary::Show();
		}
	}
}

/*
================
idDoor::GetLocalTriggerPosition
================
*/
void idDoor::GetLocalTriggerPosition( const idClipModel* trigger )
{
	idVec3 origin;
	idMat3 axis;

	if( !trigger )
	{
		return;
	}

	GetMasterPosition( origin, axis );
	localTriggerOrigin = ( trigger->GetOrigin() - origin ) * axis.Transpose();
	localTriggerAxis = trigger->GetAxis() * axis.Transpose();
}

/*
================
idDoor::Use
================
*/
void idDoor::Use( idEntity* other, idEntity* activator )
{
	if( gameLocal.RequirementMet( activator, requires, removeItem ) )
	{
		if( syncLock.Length() )
		{
			idEntity* sync = gameLocal.FindEntity( syncLock );
			if( sync != NULL && sync->IsType( idDoor::Type ) )
			{
				if( static_cast<idDoor*>( sync )->IsOpen() )
				{
					return;
				}
			}
		}
		ActivateTargets( activator );
		Use_BinaryMover( activator );
	}
}

/*
================
idDoor::Open
================
*/
void idDoor::Open()
{
	GotoPosition2();
}

/*
================
idDoor::Close
================
*/
void idDoor::Close()
{
	GotoPosition1();
}

/*
================
idDoor::Lock
================
*/
void idDoor::Lock( int f )
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* other;

	// lock all the doors on the team
	for( other = moveMaster; other != NULL; other = other->GetActivateChain() )
	{
		if( other->IsType( idDoor::Type ) )
		{
			idDoor* door = static_cast<idDoor*>( other );
			if( other == moveMaster )
			{
				if( door->sndTrigger == NULL )
				{
					// in this case the sound trigger never got spawned
					const char* sndtemp = door->spawnArgs.GetString( "snd_locked" );
					if( sndtemp != NULL && *sndtemp != '\0' )
					{
						door->PostEventMS( &EV_Door_SpawnSoundTrigger, 0 );
					}
				}
				if( !f && ( door->spawnArgs.GetInt( "locked" ) != 0 ) )
				{
					door->StartSound( "snd_unlocked", SND_CHANNEL_ANY, 0, false, NULL );
				}
			}
			door->spawnArgs.SetInt( "locked", f );
			if( ( f == 0 ) || ( !IsHidden() && ( door->moverState == MOVER_POS1 ) ) )
			{
				door->SetAASAreaState( f != 0 );
			}
		}
	}

	if( f )
	{
		Close();
	}
}

/*
================
idDoor::IsLocked
================
*/
int idDoor::IsLocked()
{
	return spawnArgs.GetInt( "locked" );
}

/*
================
idDoor::IsOpen
================
*/
bool idDoor::IsOpen()
{
	return ( moverState != MOVER_POS1 );
}

/*
================
idDoor::IsNoTouch
================
*/
bool idDoor::IsNoTouch()
{
	return noTouch;
}

/*
================
idDoor::AllowPlayerOnly
================
*/
bool idDoor::AllowPlayerOnly( idEntity* ent )
{
	if( playerOnly && !ent->IsType( idPlayer::Type ) )
	{
		return false;
	}

	return true;
}

/*
======================
idDoor::CalcTriggerBounds

Calcs bounds for a trigger.
======================
*/
void idDoor::CalcTriggerBounds( float size, idBounds& bounds )
{
	idMover_Binary*	other;
	int				i;
	int				best;

	// find the bounds of everything on the team
	bounds = GetPhysics()->GetAbsBounds();

	fl.takedamage = true;
	for( other = activateChain; other != NULL; other = other->GetActivateChain() )
	{
		if( other->IsType( idDoor::Type ) )
		{
			// find the bounds of everything on the team
			bounds.AddBounds( other->GetPhysics()->GetAbsBounds() );

			// set all of the slaves as shootable
			other->fl.takedamage = true;
		}
	}

	// find the thinnest axis, which will be the one we expand
	best = 0;
	for( i = 1 ; i < 3 ; i++ )
	{
		if( bounds[1][ i ] - bounds[0][ i ] < bounds[1][ best ] - bounds[0][ best ] )
		{
			best = i;
		}
	}
	normalAxisIndex = best;
	bounds[0][ best ] -= size;
	bounds[1][ best ] += size;
	bounds[0] -= GetPhysics()->GetOrigin();
	bounds[1] -= GetPhysics()->GetOrigin();
}

/*
======================
idDoor::Event_StartOpen

if "start_open", reverse position 1 and 2
======================
*/
void idDoor::Event_StartOpen()
{
	float time;
	float speed;

	// if "start_open", reverse position 1 and 2
	pos1 = pos2;
	pos2 = GetPhysics()->GetOrigin();
	startOpenSwapped = true;	//puncho - P2b.1.2 (review)

	spawnArgs.GetFloat( "speed", "400", speed );

	if( spawnArgs.GetFloat( "time", "1", time ) )
	{
		InitTime( pos1, pos2, time, 0, 0 );
	}
	else
	{
		InitSpeed( pos1, pos2, speed, 0, 0 );
	}
	UpdateFluidAperture();
}

/*
======================
idDoor::Event_SpawnDoorTrigger

All of the parts of a door have been spawned, so create
a trigger that encloses all of them.
======================
*/
void idDoor::Event_SpawnDoorTrigger()
{
	idBounds		bounds;
	idMover_Binary*	other;
	bool			toggle;

	if( trigger )
	{
		// already have a trigger, so don't spawn a new one.
		return;
	}

	// check if any of the doors are marked as toggled
	toggle = false;
	for( other = moveMaster; other != NULL; other = other->GetActivateChain() )
	{
		if( other->IsType( idDoor::Type ) && other->spawnArgs.GetBool( "toggle" ) )
		{
			toggle = true;
			break;
		}
	}

	if( toggle )
	{
		// mark them all as toggled
		for( other = moveMaster; other != NULL; other = other->GetActivateChain() )
		{
			if( other->IsType( idDoor::Type ) )
			{
				other->spawnArgs.Set( "toggle", "1" );
			}
		}
		// don't spawn trigger
		return;
	}

	const char* sndtemp = spawnArgs.GetString( "snd_locked" );
	if( spawnArgs.GetInt( "locked" ) && sndtemp != NULL && *sndtemp != '\0' )
	{
		PostEventMS( &EV_Door_SpawnSoundTrigger, 0 );
	}

	CalcTriggerBounds( triggersize, bounds );

	// create a trigger clip model
	trigger = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( bounds ) );
	trigger->Link( gameLocal.clip, this, 255, GetPhysics()->GetOrigin(), mat3_identity );
	trigger->SetContents( CONTENTS_TRIGGER );

	GetLocalTriggerPosition( trigger );

	MatchActivateTeam( moverState, gameLocal.slow.time );
}

/*
======================
idDoor::Event_SpawnSoundTrigger

Spawn a sound trigger to activate locked sound if it exists.
======================
*/
void idDoor::Event_SpawnSoundTrigger()
{
	idBounds bounds;

	if( sndTrigger )
	{
		return;
	}

	CalcTriggerBounds( triggersize * 0.5f, bounds );

	// create a trigger clip model
	sndTrigger = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( bounds ) );
	sndTrigger->Link( gameLocal.clip, this, 254, GetPhysics()->GetOrigin(), mat3_identity );
	sndTrigger->SetContents( CONTENTS_TRIGGER );

	GetLocalTriggerPosition( sndTrigger );
}

/*
================
idDoor::Event_Reached_BinaryMover
================
*/
void idDoor::Event_Reached_BinaryMover()
{
	if( moverState == MOVER_2TO1 )
	{
		SetBlocked( false );
		const idKeyValue* kv = spawnArgs.MatchPrefix( "triggerClosed" );
		while( kv )
		{
			idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
			if( ent )
			{
				ent->PostEventMS( &EV_Activate, 0, moveMaster->GetActivator() );
			}
			kv = spawnArgs.MatchPrefix( "triggerClosed", kv );
		}
	}
	else if( moverState == MOVER_1TO2 )
	{
		const idKeyValue* kv = spawnArgs.MatchPrefix( "triggerOpened" );
		while( kv )
		{
			idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
			if( ent )
			{
				ent->PostEventMS( &EV_Activate, 0, moveMaster->GetActivator() );
			}
			kv = spawnArgs.MatchPrefix( "triggerOpened", kv );
		}
	}
	idMover_Binary::Event_Reached_BinaryMover();
}

/*
================
idDoor::Blocked_Door
================
*/
void idDoor::Event_TeamBlocked( idEntity* blockedEntity, idEntity* blockingEntity )
{
	SetBlocked( true );

	if( crusher )
	{
		return;		// crushers don't reverse
	}

	// reverse direction
	Use_BinaryMover( moveMaster->GetActivator() );

	if( companionDoor )
	{
		companionDoor->ProcessEvent( &EV_TeamBlocked, blockedEntity, blockingEntity );
	}
}

/*
===============
idDoor::SetCompanion
===============
*/
void idDoor::SetCompanion( idDoor* door )
{
	companionDoor = door;
}

/*
===============
idDoor::Event_PartBlocked
===============
*/
void idDoor::Event_PartBlocked( idEntity* blockingEntity )
{
	if( SJ_RigidBackendActive() && blockingEntity != NULL &&
		blockingEntity->GetPhysics() != NULL && blockingEntity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) &&
		static_cast<idPhysics_RigidBody*>( blockingEntity->GetPhysics() )->UsesSunkJolt() &&
		blockingEntity->GetPhysics()->IsPushable() &&
		!blockingEntity->spawnArgs.GetBool( "sx_blocksMover", "0" ) )
	{
		return;
	}
	if( damage > 0.0f )
	{
		blockingEntity->Damage( this, this, vec3_origin, "damage_moverCrush", damage, INVALID_JOINT );
	}
}

/*
================
idDoor::Event_Touch
================
*/
void idDoor::Event_Touch( idEntity* other, trace_t* trace )
{
	idVec3		contact, translate;
	idVec3		planeaxis1, planeaxis2, normal;
	idBounds	bounds;

	if( common->IsClient() )
	{
		return;
	}

	if( !enabled )
	{
		return;
	}

	if( trigger && trace->c.id == trigger->GetId() )
	{
		if( !IsNoTouch() && !IsLocked() && GetMoverState() != MOVER_1TO2 )
		{
			if( AllowPlayerOnly( other ) )
			{
				Use( this, other );
			}
		}
	}
	else if( sndTrigger && trace->c.id == sndTrigger->GetId() )
	{
		if( other && other->IsType( idPlayer::Type ) && IsLocked() && gameLocal.slow.time > nextSndTriggerTime )
		{
			StartSound( "snd_locked", SND_CHANNEL_ANY, 0, false, NULL );
			nextSndTriggerTime = gameLocal.slow.time + 10000;
		}
	}
}

/*
================
idDoor::Event_SpectatorTouch
================
*/
void idDoor::Event_SpectatorTouch( idEntity* other, trace_t* trace )
{
	idVec3		contact, translate, normal;
	idBounds	bounds;
	idPlayer*	p;

	assert( other && other->IsType( idPlayer::Type ) && static_cast< idPlayer* >( other )->spectating );

	p = static_cast< idPlayer* >( other );
	// avoid flicker when stopping right at clip box boundaries
	if( p->lastSpectateTeleport > gameLocal.slow.time - 1000 )
	{
		return;
	}
	if( trigger && !IsOpen() )
	{
		// teleport to the other side, center to the middle of the trigger brush
		bounds = trigger->GetAbsBounds();
		contact = trace->endpos - bounds.GetCenter();
		translate = bounds.GetCenter();
		normal.Zero();
		normal[ normalAxisIndex ] = 1.0f;
		if( normal * contact > 0 )
		{
			translate[ normalAxisIndex ] += ( bounds[ 0 ][ normalAxisIndex ] - translate[ normalAxisIndex ] ) * 0.5f;
		}
		else
		{
			translate[ normalAxisIndex ] += ( bounds[ 1 ][ normalAxisIndex ] - translate[ normalAxisIndex ] ) * 0.5f;
		}
		p->SetOrigin( translate );
		p->lastSpectateTeleport = gameLocal.slow.time;
	}
}

/*
================
idDoor::Event_Activate
================
*/
void idDoor::Event_Activate( idEntity* activator )
{
	int old_lock;

	if( spawnArgs.GetInt( "locked" ) )
	{
		if( !trigger )
		{
			PostEventMS( &EV_Door_SpawnDoorTrigger, 0 );
		}
		if( buddyStr.Length() )
		{
			idEntity* buddy = gameLocal.FindEntity( buddyStr );
			if( buddy )
			{
				buddy->SetShaderParm( SHADERPARM_MODE, 1 );
				buddy->UpdateVisuals();
			}
		}

		old_lock = spawnArgs.GetInt( "locked" );
		Lock( 0 );
		if( old_lock == 2 )
		{
			return;
		}
	}

	if( syncLock.Length() )
	{
		idEntity* sync = gameLocal.FindEntity( syncLock );
		if( sync != NULL && sync->IsType( idDoor::Type ) )
		{
			if( static_cast<idDoor*>( sync )->IsOpen() )
			{
				return;
			}
		}
	}

	ActivateTargets( activator );

	renderEntity.shaderParms[ SHADERPARM_MODE ] = 1;
	UpdateVisuals();

	Use_BinaryMover( activator );
}

/*
================
idDoor::Event_Open
================
*/
void idDoor::Event_Open()
{
	Open();
}

/*
================
idDoor::Event_Close
================
*/
void idDoor::Event_Close()
{
	Close();
}

/*
================
idDoor::Event_Lock
================
*/
void idDoor::Event_Lock( int f )
{
	Lock( f );
}

/*
================
idDoor::Event_IsOpen
================
*/
void idDoor::Event_IsOpen()
{
	bool state;

	state = IsOpen();
	idThread::ReturnFloat( state );
}

/*
================
idDoor::Event_Locked
================
*/
void idDoor::Event_Locked()
{
	idThread::ReturnFloat( spawnArgs.GetInt( "locked" ) );
}

/*
================
idDoor::Event_OpenPortal

Sets the portal associtated with this door to be open
================
*/
void idDoor::Event_OpenPortal()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;
	idDoor* slaveDoor;

	for( slave = this; slave != NULL; slave = slave->GetActivateChain() )
	{
		if( slave->IsType( idDoor::Type ) )
		{
			slaveDoor = static_cast<idDoor*>( slave );
			if( slaveDoor->areaPortal )
			{
				slaveDoor->SetPortalState( true );
			}
			slaveDoor->SetAASAreaState( false );
			if( AAS_ObstacleFixActive() && slaveDoor->playerOnly )
			{
				gameLocal.SetAASAreaStateOwned( slaveDoor, AAS_OWNER_PLAYERONLY, slaveDoor->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, false );
			}
		}
	}
}

/*
================
idDoor::Event_ClosePortal

Sets the portal associtated with this door to be closed
================
*/
void idDoor::Event_ClosePortal()
{
	scopedAASBatch_t aasBatch;
	idMover_Binary* slave;
	idDoor* slaveDoor;

	for( slave = this; slave != NULL; slave = slave->GetActivateChain() )
	{
		if( !slave->IsHidden() )
		{
			if( slave->IsType( idDoor::Type ) )
			{
				slaveDoor = static_cast<idDoor*>( slave );
				if( slaveDoor->areaPortal )
				{
					slaveDoor->SetPortalState( false );
				}
				slaveDoor->SetAASAreaState( IsLocked() || IsNoTouch() );
				if( AAS_ObstacleFixActive() && slaveDoor->playerOnly )
				{
					gameLocal.SetAASAreaStateOwned( slaveDoor, AAS_OWNER_PLAYERONLY, slaveDoor->GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, true );
				}
			}
		}
	}
}

// Record replay snaps directly: no signals, sounds, target activation or events.
//puncho - P2b.1.2 (review): at pos2 of the spawn frame, moving there counting as there. A start_open door plays with pos1
// and pos2 swapped once its Event_StartOpen (posted at its spawn) or ApplyRecordState has made the swap
// (idDoor::StartOpenSwapped), so its live end is then the other one. The record's MoverState and its baseline are in the
// spawn frame, where a start_open door is at position 2 at spawn
bool idMover_Binary::RecordAtPosition2() const
{
	const bool swapped = IsType( idDoor::Type ) && static_cast<const idDoor*>( this )->StartOpenSwapped();
	return ( moverState == MOVER_POS2 || moverState == MOVER_1TO2 ) != swapped;
}

//puncho - P2b.1.2 (review): spawnPosition2 is in the spawn frame, for the record's apply on a fresh spawn and for the
// director's on a fresh spawn or a restored door alike. A start_open door whose Event_StartOpen is still pending (the
// record and the director apply before a fresh spawn's events run) gets the event's swap here, then sits at the live end
// of the spawn-frame position. The portal follows the door's opening as Spawn sets it, open unless the door is shut, so a
// start_open door whose lock alone changed keeps its open portal; the AAS block is ApplyRecordLock's
void idMover_Binary::ApplyRecordState( bool spawnPosition2, bool locked )
{
	scopedAASBatch_t aasBatch;
	CancelEvents( &EV_Mover_ReturnToPos1 );
	CancelEvents( &EV_Mover_MatchTeam );
	CancelEvents( &EV_ReachedPos );
	CancelEvents( &EV_Activate );
	bool swapped = false;
	if( IsType( idDoor::Type ) )
	{
		CancelEvents( &EV_Door_StartOpen );
		CancelEvents( &EV_Door_Lock );
		swapped = static_cast<idDoor*>( this )->ApplyRecordStartOpen();
		// the AAS block Spawn's ClosePortal set at the bounds the door leaves, cleared before it moves (a map-locked or
		// no_touch door left unlocked and open no longer blocks its doorway); ApplyRecordLock sets it again below
		static_cast<idDoor*>( this )->ApplyRecordLock( false );
	}
	if( AAS_ObstacleFixActive() && playerOnly )
	{
		// WP-AD4 (Carbon M2 / Fable M3): Release PLAYERONLY at pre-move bounds before snapping origin
		gameLocal.ReleaseAASAreaStateChannel( this, AAS_OWNER_PLAYERONLY );
	}
	const bool live2 = spawnPosition2 != swapped;
	moverState = live2 ? MOVER_POS2 : MOVER_POS1;
	move_thread = 0;
	stateStartTime = gameLocal.time;
	physicsObj.SetLinearInterpolation( 0, 0, 0, 0, pos1, pos2 );
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, gameLocal.time, 0, live2 ? pos2 : pos1, vec3_origin, vec3_origin );
	physicsObj.SetOrigin( live2 ? pos2 : pos1 );
	physicsObj.PutToRest();
	spawnArgs.SetInt( "locked", locked ? 1 : 0 );
	if( areaPortal )
	{
		SetPortalState( spawnPosition2 );
	}
	if( IsType( idDoor::Type ) )
	{
		static_cast<idDoor*>( this )->ApplyRecordLock( locked );
	}
	if( AAS_ObstacleFixActive() && playerOnly )
	{
		// WP-AD4 (Carbon M2 / Fable M3 / OD-6): Re-derive PLAYERONLY channel at snapped pose
		gameLocal.SetAASAreaStateOwned( this, AAS_OWNER_PLAYERONLY, GetPhysics()->GetAbsBounds(), AREACONTENTS_CLUSTERPORTAL, !spawnPosition2 && !IsHidden() );
	}
	UpdateVisuals();
	UpdateFluidAperture();
}

//puncho - P2b.1.2 (review): pos1 and pos2 moved with the master a mover binds to at spawn, as the store moves the mover
// itself (RecordCarryBindChildren), so the PostBind of that bind makes them local where they belong
void idMover_Binary::CarryRecordPositions( const idVec3& fromOrigin, const idMat3& rotation, const idVec3& toOrigin, bool rotate )
{
	pos1 = rotate ? toOrigin + ( pos1 - fromOrigin ) * rotation : pos1 + ( toOrigin - fromOrigin );
	pos2 = rotate ? toOrigin + ( pos2 - fromOrigin ) * rotation : pos2 + ( toOrigin - fromOrigin );
}

//puncho - P2b.1.2 (review): the AAS area is blocked while the door is locked at its live pos1, and while a swapped
// start_open door is locked at either end, so a start_open exit sealed shut at its live pos2 is not routable either
void idDoor::ApplyRecordLock( bool locked )
{
	spawnArgs.SetInt( "locked", locked ? 1 : 0 );
	SetAASAreaState( locked && ( startOpenSwapped || ( moverState != MOVER_POS2 && moverState != MOVER_1TO2 ) ) );
}

//puncho - P2b.1.2 (review): the swap Event_StartOpen makes, for a start_open door whose event is still pending (cancelled
// by the caller); the frame the door is in after it
bool idDoor::ApplyRecordStartOpen()
{
	if( !startOpenSwapped && spawnArgs.GetBool( "start_open" ) )
	{
		SwapValues( pos1, pos2 );
		startOpenSwapped = true;
	}
	return startOpenSwapped;
}

//puncho start - P2b.1.2: the map record sections of the binary movers, the elevator and the periodic movers

/*
================
idMover_Binary::WriteRecord

The position is this section's row, never Pose: a SetOrigin would take a mover's position off its pos1 and pos2.
================
*/
void idMover_Binary::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	rec.SkipPose();
	idEntity::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_MOVER_BINARY, RECORD_VERSION_MOVER_BINARY );
	MOVER_BINARY_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	MOVER_BINARY_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idMover_Binary::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t result = idEntity::ApplyRecord( rec, frame );
	if( result != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_MOVER_BINARY ) )
	{
		return result;
	}
	MOVER_BINARY_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
	rec.EndSection();
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

bool idMover_Binary::CheckRecordSection( idRecordIn& rec )
{
	MOVER_BINARY_SCHEMA( SCHEMA_RECORD_CHECK, idMover_Binary )
	return rec.good;
}

// against the map dict: spawnArgs "locked" is the live lock (idDoor::Lock writes it). A created mover has no baseline
bool idMover_Binary::RecordMoverStateChanged( const idRecordOut& rec ) const
{
	const idRecordMapArgs& map = rec.MapArgs();
	if( !map.IsValid() )
	{
		return true;
	}
	const bool startOpen = IsType( idDoor::Type ) && map.GetBool( "start_open" );
	return RecordAtPosition2() != startOpen || ( spawnArgs.GetInt( "locked" ) != 0 ) != ( map.GetInt( "locked" ) != 0 );
}

void idMover_Binary::WriteRecordMoverState( idRecordOut& rec ) const
{
	rec.WriteByte( RecordAtPosition2() ? 1 : 0 );
	rec.WriteByte( spawnArgs.GetInt( "locked" ) != 0 ? 1 : 0 );
}

// the spawn-frame position, as ApplyRecordState takes it (it makes a pending start_open swap itself)
bool idMover_Binary::ApplyRecordMoverState( idRecordIn& rec )
{
	byte position, locked;
	if( !rec.ReadByte( position ) || !rec.ReadByte( locked ) )
	{
		return false;
	}
	ApplyRecordState( position != 0, locked != 0 );
	return true;
}

bool idMover_Binary::CheckRecordMoverState( idRecordIn& rec )
{
	byte position, locked;
	return rec.ReadByte( position ) && position <= 1 && rec.ReadByte( locked ) && locked <= 1;
}
