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

// _D3XP : rename all gameLocal.time to gameLocal.slow.time for merge!

// a mover will update any gui entities in it's target list with
// a key/val pair of "mover" "state" from below.. guis can represent
// realtime info like this
// binary only
const char* guiBinaryMoverStates[] =
{
	"1",	// pos 1
	"2",	// pos 2
	"3",	// moving 1 to 2
	"4"		// moving 2 to 1
};


/*
===============================================================================

idMover

===============================================================================
*/

const idEventDef EV_FindGuiTargets( "<FindGuiTargets>", NULL );
const idEventDef EV_TeamBlocked( "<teamblocked>", "ee" );
const idEventDef EV_PartBlocked( "<partblocked>", "e" );
const idEventDef EV_ReachedPos( "<reachedpos>", NULL );
const idEventDef EV_ReachedAng( "<reachedang>", NULL );
const idEventDef EV_PostRestore( "<postrestore>", "ddddd" );
const idEventDef EV_StopMoving( "stopMoving", NULL );
const idEventDef EV_StopRotating( "stopRotating", NULL );
const idEventDef EV_Speed( "speed", "f" );
const idEventDef EV_Time( "time", "f" );
const idEventDef EV_AccelTime( "accelTime", "f" );
const idEventDef EV_DecelTime( "decelTime", "f" );
const idEventDef EV_MoveTo( "moveTo", "e" );
const idEventDef EV_MoveToPos( "moveToPos", "v" );
const idEventDef EV_Move( "move", "ff" );
const idEventDef EV_MoveAccelerateTo( "accelTo", "ff" );
const idEventDef EV_MoveDecelerateTo( "decelTo", "ff" );
const idEventDef EV_RotateDownTo( "rotateDownTo", "df" );
const idEventDef EV_RotateUpTo( "rotateUpTo", "df" );
const idEventDef EV_RotateTo( "rotateTo", "v" );
const idEventDef EV_Rotate( "rotate", "v" );
const idEventDef EV_RotateOnce( "rotateOnce", "v" );
const idEventDef EV_Bob( "bob", "ffv" );
const idEventDef EV_Sway( "sway", "ffv" );
const idEventDef EV_Mover_OpenPortal( "openPortal" );
const idEventDef EV_Mover_ClosePortal( "closePortal" );
const idEventDef EV_AccelSound( "accelSound", "s" );
const idEventDef EV_DecelSound( "decelSound", "s" );
const idEventDef EV_MoveSound( "moveSound", "s" );
const idEventDef EV_Mover_InitGuiTargets( "<initguitargets>", NULL );
const idEventDef EV_EnableSplineAngles( "enableSplineAngles", NULL );
const idEventDef EV_DisableSplineAngles( "disableSplineAngles", NULL );
const idEventDef EV_RemoveInitialSplineAngles( "removeInitialSplineAngles", NULL );
const idEventDef EV_StartSpline( "startSpline", "e" );
const idEventDef EV_StopSpline( "stopSpline", NULL );
const idEventDef EV_IsMoving( "isMoving", NULL, 'd' );
const idEventDef EV_IsRotating( "isRotating", NULL, 'd' );

CLASS_DECLARATION( idEntity, idMover )
EVENT( EV_FindGuiTargets,		idMover::Event_FindGuiTargets )
EVENT( EV_Thread_SetCallback,	idMover::Event_SetCallback )
EVENT( EV_TeamBlocked,			idMover::Event_TeamBlocked )
EVENT( EV_PartBlocked,			idMover::Event_PartBlocked )
EVENT( EV_ReachedPos,			idMover::Event_UpdateMove )
EVENT( EV_ReachedAng,			idMover::Event_UpdateRotation )
EVENT( EV_PostRestore,			idMover::Event_PostRestore )
EVENT( EV_StopMoving,			idMover::Event_StopMoving )
EVENT( EV_StopRotating,			idMover::Event_StopRotating )
EVENT( EV_Speed,				idMover::Event_SetMoveSpeed )
EVENT( EV_Time,					idMover::Event_SetMoveTime )
EVENT( EV_AccelTime,			idMover::Event_SetAccellerationTime )
EVENT( EV_DecelTime,			idMover::Event_SetDecelerationTime )
EVENT( EV_MoveTo,				idMover::Event_MoveTo )
EVENT( EV_MoveToPos,			idMover::Event_MoveToPos )
EVENT( EV_Move,					idMover::Event_MoveDir )
EVENT( EV_MoveAccelerateTo,		idMover::Event_MoveAccelerateTo )
EVENT( EV_MoveDecelerateTo,		idMover::Event_MoveDecelerateTo )
EVENT( EV_RotateDownTo,			idMover::Event_RotateDownTo )
EVENT( EV_RotateUpTo,			idMover::Event_RotateUpTo )
EVENT( EV_RotateTo,				idMover::Event_RotateTo )
EVENT( EV_Rotate,				idMover::Event_Rotate )
EVENT( EV_RotateOnce,			idMover::Event_RotateOnce )
EVENT( EV_Bob,					idMover::Event_Bob )
EVENT( EV_Sway,					idMover::Event_Sway )
EVENT( EV_Mover_OpenPortal,		idMover::Event_OpenPortal )
EVENT( EV_Mover_ClosePortal,	idMover::Event_ClosePortal )
EVENT( EV_AccelSound,			idMover::Event_SetAccelSound )
EVENT( EV_DecelSound,			idMover::Event_SetDecelSound )
EVENT( EV_MoveSound,			idMover::Event_SetMoveSound )
EVENT( EV_Mover_InitGuiTargets,	idMover::Event_InitGuiTargets )
EVENT( EV_EnableSplineAngles,	idMover::Event_EnableSplineAngles )
EVENT( EV_DisableSplineAngles,	idMover::Event_DisableSplineAngles )
EVENT( EV_RemoveInitialSplineAngles, idMover::Event_RemoveInitialSplineAngles )
EVENT( EV_StartSpline,			idMover::Event_StartSpline )
EVENT( EV_StopSpline,			idMover::Event_StopSpline )
EVENT( EV_Activate,				idMover::Event_Activate )
EVENT( EV_IsMoving,				idMover::Event_IsMoving )
EVENT( EV_IsRotating,			idMover::Event_IsRotating )
END_CLASS

CLASS_SCHEMA_KEYS( idMover, MOVER_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
================
idMover::idMover
================
*/
idMover::idMover()
{
	memset( &move, 0, sizeof( move ) );
	memset( &rot, 0, sizeof( rot ) );
	move_thread = 0;
	rotate_thread = 0;
	dest_angles.Zero();
	angle_delta.Zero();
	dest_position.Zero();
	move_delta.Zero();
	move_speed = 0.0f;
	move_time = 0;
	deceltime = 0;
	acceltime = 0;
	stopRotation = false;
	useSplineAngles = true;
	lastCommand = MOVER_NONE;
	damage = 0.0f;
	areaPortal = 0;
	fluidApertureHandle = 0u;
	fl.networkSync = true;
}

/*
================
idMover::~idMover
================
*/
idMover::~idMover()
{
	UnregisterFluidAperture();
}

/*
================
idMover::Save
================
*/
void idMover::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteStaticObject( physicsObj );

	savefile->WriteInt( move.stage );
	savefile->WriteInt( move.acceleration );
	savefile->WriteInt( move.movetime );
	savefile->WriteInt( move.deceleration );
	savefile->WriteVec3( move.dir );

	savefile->WriteInt( rot.stage );
	savefile->WriteInt( rot.acceleration );
	savefile->WriteInt( rot.movetime );
	savefile->WriteInt( rot.deceleration );
	savefile->WriteFloat( rot.rot.pitch );
	savefile->WriteFloat( rot.rot.yaw );
	savefile->WriteFloat( rot.rot.roll );

	savefile->WriteInt( move_thread );
	savefile->WriteInt( rotate_thread );

	savefile->WriteAngles( dest_angles );
	savefile->WriteAngles( angle_delta );
	savefile->WriteVec3( dest_position );
	savefile->WriteVec3( move_delta );

	savefile->WriteFloat( move_speed );
	savefile->WriteInt( move_time );
	savefile->WriteInt( deceltime );
	savefile->WriteInt( acceltime );
	savefile->WriteBool( stopRotation );
	savefile->WriteBool( useSplineAngles );
	savefile->WriteInt( lastCommand );
	savefile->WriteFloat( damage );

	savefile->WriteInt( areaPortal );
	if( areaPortal > 0 )
	{
		savefile->WriteInt( gameRenderWorld->GetPortalState( areaPortal ) );
	}

	savefile->WriteInt( guiTargets.Num() );
	for( i = 0; i < guiTargets.Num(); i++ )
	{
		guiTargets[ i ].Save( savefile );
	}

	if( splineEnt.GetEntity() && splineEnt.GetEntity()->GetSpline() )
	{
		idCurve_Spline<idVec3>* spline = physicsObj.GetSpline();

		savefile->WriteBool( true );
		splineEnt.Save( savefile );
		savefile->WriteInt( spline->GetTime( 0 ) );
		savefile->WriteInt( spline->GetTime( spline->GetNumValues() - 1 ) - spline->GetTime( 0 ) );
		savefile->WriteInt( physicsObj.GetSplineAcceleration() );
		savefile->WriteInt( physicsObj.GetSplineDeceleration() );
		savefile->WriteInt( ( int )physicsObj.UsingSplineAngles() );

	}
	else
	{
		savefile->WriteBool( false );
	}
	savefile->WriteInt( int( fluidApertureHandle ) );
}

/*
================
idMover::Restore
================
*/
void idMover::Restore( idRestoreGame* savefile )
{
	int i, num;
	bool hasSpline = false;

	savefile->ReadStaticObject( physicsObj );
	RestorePhysics( &physicsObj );

	savefile->ReadInt( ( int& )move.stage );
	savefile->ReadInt( move.acceleration );
	savefile->ReadInt( move.movetime );
	savefile->ReadInt( move.deceleration );
	savefile->ReadVec3( move.dir );

	savefile->ReadInt( ( int& )rot.stage );
	savefile->ReadInt( rot.acceleration );
	savefile->ReadInt( rot.movetime );
	savefile->ReadInt( rot.deceleration );
	savefile->ReadFloat( rot.rot.pitch );
	savefile->ReadFloat( rot.rot.yaw );
	savefile->ReadFloat( rot.rot.roll );

	savefile->ReadInt( move_thread );
	savefile->ReadInt( rotate_thread );

	savefile->ReadAngles( dest_angles );
	savefile->ReadAngles( angle_delta );
	savefile->ReadVec3( dest_position );
	savefile->ReadVec3( move_delta );

	savefile->ReadFloat( move_speed );
	savefile->ReadInt( move_time );
	savefile->ReadInt( deceltime );
	savefile->ReadInt( acceltime );
	savefile->ReadBool( stopRotation );
	savefile->ReadBool( useSplineAngles );
	savefile->ReadInt( ( int& )lastCommand );
	savefile->ReadFloat( damage );

	savefile->ReadInt( areaPortal );
	if( areaPortal > 0 )
	{
		int portalState = 0;
		savefile->ReadInt( portalState );
		gameLocal.SetPortalState( areaPortal, portalState );
	}

	guiTargets.Clear();
	savefile->ReadInt( num );
	guiTargets.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		guiTargets[ i ].Restore( savefile );
	}

	savefile->ReadBool( hasSpline );
	if( hasSpline )
	{
		int starttime;
		int totaltime;
		int accel;
		int decel;
		int useAngles;

		splineEnt.Restore( savefile );
		savefile->ReadInt( starttime );
		savefile->ReadInt( totaltime );
		savefile->ReadInt( accel );
		savefile->ReadInt( decel );
		savefile->ReadInt( useAngles );

		PostEventMS( &EV_PostRestore, 0, starttime, totaltime, accel, decel, useAngles );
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
idMover::Event_PostRestore
================
*/
void idMover::Event_PostRestore( int start, int total, int accel, int decel, int useSplineAng )
{
	idCurve_Spline<idVec3>* spline;

	idEntity* splineEntity = splineEnt.GetEntity();
	if( !splineEntity )
	{
		// We should never get this event if splineEnt is invalid
		common->Warning( "Invalid spline entity during restore\n" );
		return;
	}

	spline = splineEntity->GetSpline();

	spline->MakeUniform( total );
	spline->ShiftTime( start - spline->GetTime( 0 ) );

	physicsObj.SetSpline( spline, accel, decel, ( useSplineAng != 0 ) );
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_position, vec3_origin, vec3_origin );
}

/*
================
idMover::Spawn
================
*/
void idMover::Spawn()
{
	move_thread		= 0;
	rotate_thread	= 0;
	stopRotation	= false;
	lastCommand		= MOVER_NONE;

	acceltime		= 1000.0f * spawnArgs.GetFloat( "accel_time", "0" );	// HAND: scaled to ms
	deceltime		= 1000.0f * spawnArgs.GetFloat( "decel_time", "0" );	// HAND: scaled to ms
	move_time		= 1000.0f * spawnArgs.GetFloat( "move_time", "1" );	// HAND: scaled to ms (a safe default value)
	//puncho - P2b.2.5a: the keyed rows (Mover.h): move_speed, damage and health, read where the first of them was
	MOVER_SCHEMA( SCHEMA_SPAWN, ( *this ) )

	dest_position = GetPhysics()->GetOrigin();
	dest_angles = GetPhysics()->GetAxis().ToAngles();

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	if( !spawnArgs.GetBool( "solid", "1" ) )	// HAND: tested in place
	{
		physicsObj.SetContents( 0 );
	}
	if( !renderEntity.hModel || !spawnArgs.GetBool( "nopush" ) )	// HAND: tested in place
	{
		physicsObj.SetPusher( 0 );
	}
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_position, vec3_origin, vec3_origin );
	physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_angles, ang_zero, ang_zero );
	SetPhysics( &physicsObj );
	RegisterFluidAperture();

	// see if we are on an areaportal
	areaPortal = gameRenderWorld->FindPortal( GetPhysics()->GetAbsBounds() );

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

	if( health )
	{
		fl.takedamage = true;
	}

}

void idMover::RegisterFluidAperture()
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
		SJ_SetFluidApertureOpenState( fluidApertureHandle, IsHidden() );
	}
}

void idMover::UpdateFluidAperture()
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
	const bool open = IsHidden() || !isSolid;
	SJ_SetFluidApertureOpenState( fluidApertureHandle, open );
	if( !open )
	{
		SJ_UpdateFluidApertureTransform( fluidApertureHandle, physicsObj.GetOrigin(), physicsObj.GetAxis() );
	}
}

void idMover::UnregisterFluidAperture()
{
	if( fluidApertureHandle != 0u )
	{
		SJ_UnregisterFluidAperture( fluidApertureHandle );
		fluidApertureHandle = 0u;
	}
}

void idMover::Think()
{
	idEntity::Think();
	UpdateFluidAperture();
}

/*
================
idMover::Hide
================
*/
void idMover::Hide()
{
	idEntity::Hide();
	physicsObj.SetContents( 0 );
	UpdateFluidAperture();
}

/*
================
idMover::Show
================
*/
void idMover::Show()
{
	idEntity::Show();
	if( spawnArgs.GetBool( "solid", "1" ) )
	{
		physicsObj.SetContents( CONTENTS_SOLID );
	}
	SetPhysics( &physicsObj );
	UpdateFluidAperture();
}

/*
============
idMover::Killed
============
*/
void idMover::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	fl.takedamage = false;
	ActivateTargets( this );
}


/*
================
idMover::Event_SetCallback
================
*/
void idMover::Event_SetCallback()
{
	if( ( lastCommand == MOVER_ROTATING ) && !rotate_thread )
	{
		lastCommand	= MOVER_NONE;
		rotate_thread = idThread::CurrentThreadNum();
		idThread::ReturnInt( true );
	}
	else if( ( lastCommand == MOVER_MOVING || lastCommand == MOVER_SPLINE ) && !move_thread )
	{
		lastCommand	= MOVER_NONE;
		move_thread = idThread::CurrentThreadNum();
		idThread::ReturnInt( true );
	}
	else
	{
		idThread::ReturnInt( false );
	}
}

/*
================
idMover::VectorForDir
================
*/
void idMover::VectorForDir( float angle, idVec3& vec )
{
	idAngles ang;

	switch( ( int )angle )
	{
		case DIR_UP :
			vec.Set( 0, 0, 1 );
			break;

		case DIR_DOWN :
			vec.Set( 0, 0, -1 );
			break;

		case DIR_LEFT :
			physicsObj.GetLocalAngles( ang );
			ang.pitch	= 0;
			ang.roll	= 0;
			ang.yaw		+= 90;
			vec			= ang.ToForward();
			break;

		case DIR_RIGHT :
			physicsObj.GetLocalAngles( ang );
			ang.pitch	= 0;
			ang.roll	= 0;
			ang.yaw		-= 90;
			vec			= ang.ToForward();
			break;

		case DIR_FORWARD :
			physicsObj.GetLocalAngles( ang );
			ang.pitch	= 0;
			ang.roll	= 0;
			vec			= ang.ToForward();
			break;

		case DIR_BACK :
			physicsObj.GetLocalAngles( ang );
			ang.pitch	= 0;
			ang.roll	= 0;
			ang.yaw		+= 180;
			vec			= ang.ToForward();
			break;

		case DIR_REL_UP :
			vec.Set( 0, 0, 1 );
			break;

		case DIR_REL_DOWN :
			vec.Set( 0, 0, -1 );
			break;

		case DIR_REL_LEFT :
			physicsObj.GetLocalAngles( ang );
			ang.ToVectors( NULL, &vec );
			vec *= -1;
			break;

		case DIR_REL_RIGHT :
			physicsObj.GetLocalAngles( ang );
			ang.ToVectors( NULL, &vec );
			break;

		case DIR_REL_FORWARD :
			physicsObj.GetLocalAngles( ang );
			vec = ang.ToForward();
			break;

		case DIR_REL_BACK :
			physicsObj.GetLocalAngles( ang );
			vec = ang.ToForward() * -1;
			break;

		default:
			ang.Set( 0, angle, 0 );
			vec = GetWorldVector( ang.ToForward() );
			break;
	}
}

/*
================
idMover::FindGuiTargets
================
*/
void idMover::FindGuiTargets()
{
	gameLocal.GetTargets( spawnArgs, guiTargets, "guiTarget" );
}

/*
==============================
idMover::ClientThink
==============================
*/
void idMover::ClientThink( const int curTime, const float fraction, const bool predict )
{

	// HACK. because I'm not sure all the other stuff this will screw up.
	// There was a reason we weren't fully interpolating movers ( Which would evaluate bound objects ).
	// I just cant remember what it was.

	// Evaluating the Team will update the parts that bound to the entity.
	// but because we interpolate the master, we don't want to run evaluate on the mover itself.
	// sending in true to the interpolatePhysicsOnly will run the TeamChain Evaluate, but only on
	// Objects bound to the entity.
	if( this->name == "blueshotty_door" || this->name == "redshotty_door" ||
			this->name == "Red_blastshield_mover" || this->name == "Blue_blastshield_mover" )
	{
		InterpolatePhysicsOnly( fraction, true );
	}
	else
	{
		InterpolatePhysicsOnly( fraction );
	}

	Present();
}

/*
==============================
idMover::SetGuiState

key/val will be set to any renderEntity->gui's on the list
==============================
*/
void idMover::SetGuiState( const char* key, const char* val ) const
{
	gameLocal.Printf( "Setting %s to %s\n", key, val );
	for( int i = 0; i < guiTargets.Num(); i++ )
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
idMover::Event_InitGuiTargets
================
*/
void idMover::Event_FindGuiTargets()
{
	FindGuiTargets();
}

/*
================
idMover::SetGuiStates
================
*/
void idMover::SetGuiStates( const char* state )
{
	int i;
	if( guiTargets.Num() )
	{
		SetGuiState( "movestate", state );
	}
	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		if( renderEntity.gui[ i ] )
		{
			renderEntity.gui[ i ]->SetStateString( "movestate", state );
			renderEntity.gui[ i ]->StateChanged( gameLocal.slow.time, true );
		}
	}
}

/*
================
idMover::Event_InitGuiTargets
================
*/
void idMover::Event_InitGuiTargets()
{
	SetGuiStates( guiBinaryMoverStates[MOVER_POS1] );
}

/***********************************************************************

	Translation control functions

***********************************************************************/

/*
================
idMover::Event_StopMoving
================
*/
void idMover::Event_StopMoving()
{
	physicsObj.GetLocalOrigin( dest_position );
	DoneMoving();
}

/*
================
idMover::DoneMoving
================
*/
void idMover::DoneMoving()
{

	if( lastCommand != MOVER_SPLINE )
	{
		// set our final position so that we get rid of any numerical inaccuracy
		physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_position, vec3_origin, vec3_origin );
	}

	lastCommand	= MOVER_NONE;
	idThread::ObjectMoveDone( move_thread, this );
	move_thread = 0;

	StopSound( SND_CHANNEL_BODY, false );
	UpdateFluidAperture();
}

/*
================
idMover::UpdateMoveSound
================
*/
void idMover::UpdateMoveSound( moveStage_t stage )
{
	switch( stage )
	{
		case ACCELERATION_STAGE:
		{
			StartSound( "snd_accel", SND_CHANNEL_BODY2, 0, false, NULL );
			StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
			break;
		}
		case LINEAR_STAGE:
		{
			StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
			break;
		}
		case DECELERATION_STAGE:
		{
			StopSound( SND_CHANNEL_BODY, false );
			StartSound( "snd_decel", SND_CHANNEL_BODY2, 0, false, NULL );
			break;
		}
		case FINISHED_STAGE:
		{
			StopSound( SND_CHANNEL_BODY, false );
			break;
		}
	}
}

/*
================
idMover::Event_UpdateMove
================
*/
void idMover::Event_UpdateMove()
{
	idVec3	org;

	physicsObj.GetLocalOrigin( org );

	UpdateMoveSound( move.stage );

	switch( move.stage )
	{
		case ACCELERATION_STAGE:
		{
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_ACCELLINEAR, gameLocal.slow.time, move.acceleration, org, move.dir, vec3_origin );
			if( move.movetime > 0 )
			{
				move.stage = LINEAR_STAGE;
			}
			else if( move.deceleration > 0 )
			{
				move.stage = DECELERATION_STAGE;
			}
			else
			{
				move.stage = FINISHED_STAGE;
			}
			break;
		}
		case LINEAR_STAGE:
		{
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_LINEAR, gameLocal.slow.time, move.movetime, org, move.dir, vec3_origin );
			if( move.deceleration )
			{
				move.stage = DECELERATION_STAGE;
			}
			else
			{
				move.stage = FINISHED_STAGE;
			}
			break;
		}
		case DECELERATION_STAGE:
		{
			physicsObj.SetLinearExtrapolation( EXTRAPOLATION_DECELLINEAR, gameLocal.slow.time, move.deceleration, org, move.dir, vec3_origin );
			move.stage = FINISHED_STAGE;
			break;
		}
		case FINISHED_STAGE:
		{
			if( g_debugMover.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' move done\n", gameLocal.slow.time, name.c_str() );
			}
			DoneMoving();
			break;
		}
	}
}

/*
================
idMover::BeginMove
================
*/
void idMover::BeginMove( idThread* thread )
{
	moveStage_t stage;
	idVec3		org;
	float		dist;
	float		acceldist;
	int			totalacceltime;
	int			at;
	int			dt;

	lastCommand	= MOVER_MOVING;
	move_thread = 0;

	physicsObj.GetLocalOrigin( org );

	move_delta = dest_position - org;
	if( move_delta.Compare( vec3_zero ) )
	{
		DoneMoving();
		return;
	}

	// scale times up to whole physics frames
	at = idPhysics::SnapTimeToPhysicsFrame( acceltime );
	move_time += at - acceltime;
	acceltime = at;
	dt = idPhysics::SnapTimeToPhysicsFrame( deceltime );
	move_time += dt - deceltime;
	deceltime = dt;

	// if we're moving at a specific speed, we need to calculate the move time
	if( move_speed )
	{
		dist = move_delta.Length();

		totalacceltime = acceltime + deceltime;

		// calculate the distance we'll move during acceleration and deceleration
		acceldist = totalacceltime * 0.5f * 0.001f * move_speed;
		if( acceldist >= dist )
		{
			// going too slow for this distance to move at a constant speed
			move_time = totalacceltime;
		}
		else
		{
			// calculate move time taking acceleration into account
			move_time = totalacceltime + 1000.0f * ( dist - acceldist ) / move_speed;
		}
	}

	// scale time up to a whole physics frames
	move_time = idPhysics::SnapTimeToPhysicsFrame( move_time );

	if( acceltime )
	{
		stage = ACCELERATION_STAGE;
	}
	else if( move_time <= deceltime )
	{
		stage = DECELERATION_STAGE;
	}
	else
	{
		stage = LINEAR_STAGE;
	}

	at = acceltime;
	dt = deceltime;

	if( at + dt > move_time )
	{
		// there's no real correct way to handle this, so we just scale
		// the times to fit into the move time in the same proportions
		at = idPhysics::SnapTimeToPhysicsFrame( at * move_time / ( at + dt ) );
		dt = move_time - at;
	}

	move_delta = move_delta * ( 1000.0f / ( ( float ) move_time - ( at + dt ) * 0.5f ) );

	move.stage			= stage;
	move.acceleration	= at;
	move.movetime		= move_time - at - dt;
	move.deceleration	= dt;
	move.dir			= move_delta;

	ProcessEvent( &EV_ReachedPos );
}

/***********************************************************************

	Rotation control functions

***********************************************************************/

/*
================
idMover::Event_StopRotating
================
*/
void idMover::Event_StopRotating()
{
	physicsObj.GetLocalAngles( dest_angles );
	physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_angles, ang_zero, ang_zero );
	DoneRotating();
}

/*
================
idMover::DoneRotating
================
*/
void idMover::DoneRotating()
{
	lastCommand	= MOVER_NONE;
	idThread::ObjectMoveDone( rotate_thread, this );
	rotate_thread = 0;

	StopSound( SND_CHANNEL_BODY, false );
	UpdateFluidAperture();
}

/*
================
idMover::UpdateRotationSound
================
*/
void idMover::UpdateRotationSound( moveStage_t stage )
{
	switch( stage )
	{
		case ACCELERATION_STAGE:
		{
			StartSound( "snd_accel", SND_CHANNEL_BODY2, 0, false, NULL );
			StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
			break;
		}
		case LINEAR_STAGE:
		{
			StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
			break;
		}
		case DECELERATION_STAGE:
		{
			StopSound( SND_CHANNEL_BODY, false );
			StartSound( "snd_decel", SND_CHANNEL_BODY2, 0, false, NULL );
			break;
		}
		case FINISHED_STAGE:
		{
			StopSound( SND_CHANNEL_BODY, false );
			break;
		}
	}
}

/*
================
idMover::Event_UpdateRotation
================
*/
void idMover::Event_UpdateRotation()
{
	idAngles	ang;

	physicsObj.GetLocalAngles( ang );

	UpdateRotationSound( rot.stage );

	switch( rot.stage )
	{
		case ACCELERATION_STAGE:
		{
			physicsObj.SetAngularExtrapolation( EXTRAPOLATION_ACCELLINEAR, gameLocal.slow.time, rot.acceleration, ang, rot.rot, ang_zero );
			if( rot.movetime > 0 )
			{
				rot.stage = LINEAR_STAGE;
			}
			else if( rot.deceleration > 0 )
			{
				rot.stage = DECELERATION_STAGE;
			}
			else
			{
				rot.stage = FINISHED_STAGE;
			}
			break;
		}
		case LINEAR_STAGE:
		{
			if( !stopRotation && !rot.deceleration )
			{
				physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_LINEAR | EXTRAPOLATION_NOSTOP ), gameLocal.slow.time, rot.movetime, ang, rot.rot, ang_zero );
			}
			else
			{
				physicsObj.SetAngularExtrapolation( EXTRAPOLATION_LINEAR, gameLocal.slow.time, rot.movetime, ang, rot.rot, ang_zero );
			}

			if( rot.deceleration )
			{
				rot.stage = DECELERATION_STAGE;
			}
			else
			{
				rot.stage = FINISHED_STAGE;
			}
			break;
		}
		case DECELERATION_STAGE:
		{
			physicsObj.SetAngularExtrapolation( EXTRAPOLATION_DECELLINEAR, gameLocal.slow.time, rot.deceleration, ang, rot.rot, ang_zero );
			rot.stage = FINISHED_STAGE;
			break;
		}
		case FINISHED_STAGE:
		{
			lastCommand	= MOVER_NONE;
			if( stopRotation )
			{
				// set our final angles so that we get rid of any numerical inaccuracy
				dest_angles.Normalize360();
				physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_angles, ang_zero, ang_zero );
				stopRotation = false;
			}
			else if( physicsObj.GetAngularExtrapolationType() == EXTRAPOLATION_ACCELLINEAR )
			{
				// keep our angular velocity constant
				physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_LINEAR | EXTRAPOLATION_NOSTOP ), gameLocal.slow.time, 0, ang, rot.rot, ang_zero );
			}

			if( g_debugMover.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' rotation done\n", gameLocal.slow.time, name.c_str() );
			}

			DoneRotating();
			break;
		}
	}
}

/*
================
idMover::BeginRotation
================
*/
void idMover::BeginRotation( idThread* thread, bool stopwhendone )
{
	moveStage_t stage;
	idAngles	ang;
	int			at;
	int			dt;

	lastCommand	= MOVER_ROTATING;
	rotate_thread = 0;

	// rotation always uses move_time so that if a move was started before the rotation,
	// the rotation will take the same amount of time as the move.  If no move has been
	// started and no time is set, the rotation takes 1 second.
	if( !move_time )
	{
		move_time = 1;
	}

	physicsObj.GetLocalAngles( ang );
	angle_delta = dest_angles - ang;
	if( angle_delta == ang_zero )
	{
		// set our final angles so that we get rid of any numerical inaccuracy
		dest_angles.Normalize360();
		physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_angles, ang_zero, ang_zero );
		stopRotation = false;
		DoneRotating();
		return;
	}

	// scale times up to whole physics frames
	at = idPhysics::SnapTimeToPhysicsFrame( acceltime );
	move_time += at - acceltime;
	acceltime = at;
	dt = idPhysics::SnapTimeToPhysicsFrame( deceltime );
	move_time += dt - deceltime;
	deceltime = dt;
	move_time = idPhysics::SnapTimeToPhysicsFrame( move_time );

	if( acceltime )
	{
		stage = ACCELERATION_STAGE;
	}
	else if( move_time <= deceltime )
	{
		stage = DECELERATION_STAGE;
	}
	else
	{
		stage = LINEAR_STAGE;
	}

	at = acceltime;
	dt = deceltime;

	if( at + dt > move_time )
	{
		// there's no real correct way to handle this, so we just scale
		// the times to fit into the move time in the same proportions
		at = idPhysics::SnapTimeToPhysicsFrame( at * move_time / ( at + dt ) );
		dt = move_time - at;
	}

	angle_delta = angle_delta * ( 1000.0f / ( ( float ) move_time - ( at + dt ) * 0.5f ) );

	stopRotation = stopwhendone || ( dt != 0 );

	rot.stage			= stage;
	rot.acceleration	= at;
	rot.movetime		= move_time - at - dt;
	rot.deceleration	= dt;
	rot.rot				= angle_delta;

	ProcessEvent( &EV_ReachedAng );
}


/***********************************************************************

	Script callable routines

***********************************************************************/

/*
===============
idMover::Event_TeamBlocked
===============
*/
void idMover::Event_TeamBlocked( idEntity* blockedEntity, idEntity* blockingEntity )
{
	if( g_debugMover.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' stopped due to team member '%s' blocked by '%s'\n", gameLocal.slow.time, name.c_str(), blockedEntity->name.c_str(), blockingEntity->name.c_str() );
	}
}

/*
===============
idMover::Event_PartBlocked
===============
*/
void idMover::Event_PartBlocked( idEntity* blockingEntity )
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
	if( g_debugMover.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' blocked by '%s'\n", gameLocal.slow.time, name.c_str(), blockingEntity->name.c_str() );
	}
}

/*
================
idMover::Event_SetMoveSpeed
================
*/
void idMover::Event_SetMoveSpeed( float speed )
{
	if( speed <= 0 )
	{
		gameLocal.Error( "Cannot set speed less than or equal to 0." );
	}

	move_speed = speed;
	move_time = 0;			// move_time is calculated for each move when move_speed is non-0
}

/*
================
idMover::Event_SetMoveTime
================
*/
void idMover::Event_SetMoveTime( float time )
{
	if( time <= 0 )
	{
		gameLocal.Error( "Cannot set time less than or equal to 0." );
	}

	move_speed = 0;
	move_time = SEC2MS( time );
}

/*
================
idMover::Event_SetAccellerationTime
================
*/
void idMover::Event_SetAccellerationTime( float time )
{
	if( time < 0 )
	{
		gameLocal.Error( "Cannot set acceleration time less than 0." );
	}

	acceltime = SEC2MS( time );
}

/*
================
idMover::Event_SetDecelerationTime
================
*/
void idMover::Event_SetDecelerationTime( float time )
{
	if( time < 0 )
	{
		gameLocal.Error( "Cannot set deceleration time less than 0." );
	}

	deceltime = SEC2MS( time );
}

/*
================
idMover::Event_MoveTo
================
*/
void idMover::Event_MoveTo( idEntity* ent )
{
	if( ent == NULL )
	{
		gameLocal.Warning( "Entity not found" );
		return;
	}

	dest_position = GetLocalCoordinates( ent->GetPhysics()->GetOrigin() );
	BeginMove( idThread::CurrentThread() );
}

/*
================
idMover::MoveToPos
================
*/
void idMover::MoveToPos( const idVec3& pos )
{
	dest_position = GetLocalCoordinates( pos );
	BeginMove( NULL );
}

/*
================
idMover::Event_MoveToPos
================
*/
void idMover::Event_MoveToPos( idVec3& pos )
{
	MoveToPos( pos );
}

/*
================
idMover::Event_MoveDir
================
*/
void idMover::Event_MoveDir( float angle, float distance )
{
	idVec3 dir;
	idVec3 org;

	physicsObj.GetLocalOrigin( org );
	VectorForDir( angle, dir );
	dest_position = org + dir * distance;

	BeginMove( idThread::CurrentThread() );
}

/*
================
idMover::Event_MoveAccelerateTo
================
*/
void idMover::Event_MoveAccelerateTo( float speed, float time )
{
	float v;
	idVec3 org, dir;
	int at;

	if( time < 0 )
	{
		gameLocal.Error( "idMover::Event_MoveAccelerateTo: cannot set acceleration time less than 0." );
	}

	dir = physicsObj.GetLinearVelocity();
	v = dir.Normalize();

	// if not moving already
	if( v == 0.0f )
	{
		gameLocal.Error( "idMover::Event_MoveAccelerateTo: not moving." );
	}

	// if already moving faster than the desired speed
	if( v >= speed )
	{
		return;
	}

	at = idPhysics::SnapTimeToPhysicsFrame( SEC2MS( time ) );

	lastCommand	= MOVER_MOVING;

	physicsObj.GetLocalOrigin( org );

	move.stage			= ACCELERATION_STAGE;
	move.acceleration	= at;
	move.movetime		= 0;
	move.deceleration	= 0;

	StartSound( "snd_accel", SND_CHANNEL_BODY2, 0, false, NULL );
	StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_ACCELLINEAR, gameLocal.slow.time, move.acceleration, org, dir * ( speed - v ), dir * v );
}

/*
================
idMover::Event_MoveDecelerateTo
================
*/
void idMover::Event_MoveDecelerateTo( float speed, float time )
{
	float v;
	idVec3 org, dir;
	int dt;

	if( time < 0 )
	{
		gameLocal.Error( "idMover::Event_MoveDecelerateTo: cannot set deceleration time less than 0." );
	}

	dir = physicsObj.GetLinearVelocity();
	v = dir.Normalize();

	// if not moving already
	if( v == 0.0f )
	{
		gameLocal.Error( "idMover::Event_MoveDecelerateTo: not moving." );
	}

	// if already moving slower than the desired speed
	if( v <= speed )
	{
		return;
	}

	dt = idPhysics::SnapTimeToPhysicsFrame( SEC2MS( time ) );

	lastCommand	= MOVER_MOVING;

	physicsObj.GetLocalOrigin( org );

	move.stage			= DECELERATION_STAGE;
	move.acceleration	= 0;
	move.movetime		= 0;
	move.deceleration	= dt;

	StartSound( "snd_decel", SND_CHANNEL_BODY2, 0, false, NULL );
	StartSound( "snd_move", SND_CHANNEL_BODY, 0, false, NULL );
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_DECELLINEAR, gameLocal.slow.time, move.deceleration, org, dir * ( v - speed ), dir * speed );
}

/*
================
idMover::Event_RotateDownTo
================
*/
void idMover::Event_RotateDownTo( int axis, float angle )
{
	idAngles ang;

	if( ( axis < 0 ) || ( axis > 2 ) )
	{
		gameLocal.Error( "Invalid axis" );
	}

	physicsObj.GetLocalAngles( ang );

	dest_angles[ axis ] = angle;
	if( dest_angles[ axis ] > ang[ axis ] )
	{
		dest_angles[ axis ] -= 360;
	}

	BeginRotation( idThread::CurrentThread(), true );
}

/*
================
idMover::Event_RotateUpTo
================
*/
void idMover::Event_RotateUpTo( int axis, float angle )
{
	idAngles ang;

	if( ( axis < 0 ) || ( axis > 2 ) )
	{
		gameLocal.Error( "Invalid axis" );
	}

	physicsObj.GetLocalAngles( ang );

	dest_angles[ axis ] = angle;
	if( dest_angles[ axis ] < ang[ axis ] )
	{
		dest_angles[ axis ] += 360;
	}

	BeginRotation( idThread::CurrentThread(), true );
}

/*
================
idMover::Event_RotateTo
================
*/
void idMover::Event_RotateTo( idAngles& angles )
{
	dest_angles = angles;
	BeginRotation( idThread::CurrentThread(), true );
}

/*
================
idMover::Event_Rotate
================
*/
void idMover::Event_Rotate( idAngles& angles )
{
	idAngles ang;

	if( rotate_thread )
	{
		DoneRotating();
	}

	physicsObj.GetLocalAngles( ang );
	dest_angles = ang + angles * ( move_time - ( acceltime + deceltime ) / 2 ) * 0.001f;

	BeginRotation( idThread::CurrentThread(), false );
}

/*
================
idMover::Event_RotateOnce
================
*/
void idMover::Event_RotateOnce( idAngles& angles )
{
	idAngles ang;

	if( rotate_thread )
	{
		DoneRotating();
	}

	physicsObj.GetLocalAngles( ang );
	dest_angles = ang + angles;

	BeginRotation( idThread::CurrentThread(), true );
}

/*
================
idMover::Event_Bob
================
*/
void idMover::Event_Bob( float speed, float phase, idVec3& depth )
{
	idVec3 org;

	physicsObj.GetLocalOrigin( org );
	physicsObj.SetLinearExtrapolation( extrapolation_t( EXTRAPOLATION_DECELSINE | EXTRAPOLATION_NOSTOP ), speed * 1000 * phase, speed * 500, org, depth * 2.0f, vec3_origin );
}

/*
================
idMover::Event_Sway
================
*/
void idMover::Event_Sway( float speed, float phase, idAngles& depth )
{
	idAngles ang, angSpeed;
	float duration;

	physicsObj.GetLocalAngles( ang );
	assert( speed > 0.0f );
	duration = idMath::Sqrt( depth[0] * depth[0] + depth[1] * depth[1] + depth[2] * depth[2] ) / speed;
	angSpeed = depth / ( duration * idMath::SQRT_1OVER2 );
	physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_DECELSINE | EXTRAPOLATION_NOSTOP ), duration * 1000.0f * phase, duration * 1000.0f, ang, angSpeed, ang_zero );
}

/*
================
idMover::Event_OpenPortal

Sets the portal associtated with this mover to be open
================
*/
void idMover::Event_OpenPortal()
{
	if( areaPortal )
	{
		SetPortalState( true );
	}
}

/*
================
idMover::Event_ClosePortal

Sets the portal associtated with this mover to be closed
================
*/
void idMover::Event_ClosePortal()
{
	if( areaPortal )
	{
		SetPortalState( false );
	}
}

/*
================
idMover::Event_SetAccelSound
================
*/
void idMover::Event_SetAccelSound( const char* sound )
{
//	refSound.SetSound( "accel", sound );
}

/*
================
idMover::Event_SetDecelSound
================
*/
void idMover::Event_SetDecelSound( const char* sound )
{
//	refSound.SetSound( "decel", sound );
}

/*
================
idMover::Event_SetMoveSound
================
*/
void idMover::Event_SetMoveSound( const char* sound )
{
//	refSound.SetSound( "move", sound );
}

/*
================
idMover::Event_EnableSplineAngles
================
*/
void idMover::Event_EnableSplineAngles()
{
	useSplineAngles = true;
}

/*
================
idMover::Event_DisableSplineAngles
================
*/
void idMover::Event_DisableSplineAngles()
{
	useSplineAngles = false;
}

/*
================
idMover::Event_RemoveInitialSplineAngles
================
*/
void idMover::Event_RemoveInitialSplineAngles()
{
	idCurve_Spline<idVec3>* spline;
	idAngles ang;

	spline = physicsObj.GetSpline();
	if( !spline )
	{
		return;
	}
	ang = spline->GetCurrentFirstDerivative( 0 ).ToAngles();
	physicsObj.SetAngularExtrapolation( EXTRAPOLATION_NONE, 0, 0, -ang, ang_zero, ang_zero );
}

/*
================
idMover::Event_StartSpline
================
*/
void idMover::Event_StartSpline( idEntity* splineEntity )
{
	idCurve_Spline<idVec3>* spline;

	if( !splineEntity )
	{
		return;
	}

	// Needed for savegames
	splineEnt = splineEntity;

	spline = splineEntity->GetSpline();
	if( !spline )
	{
		return;
	}

	lastCommand = MOVER_SPLINE;
	move_thread = 0;

	if( acceltime + deceltime > move_time )
	{
		acceltime = move_time / 2;
		deceltime = move_time - acceltime;
	}
	move.stage			= FINISHED_STAGE;
	move.acceleration	= acceltime;
	move.movetime		= move_time;
	move.deceleration	= deceltime;

	spline->MakeUniform( move_time );
	spline->ShiftTime( gameLocal.slow.time - spline->GetTime( 0 ) );

	physicsObj.SetSpline( spline, move.acceleration, move.deceleration, useSplineAngles );
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, dest_position, vec3_origin, vec3_origin );
}

/*
================
idMover::Event_StopSpline
================
*/
void idMover::Event_StopSpline()
{
	physicsObj.SetSpline( NULL, 0, 0, useSplineAngles );
	splineEnt = NULL;
}

/*
================
idMover::Event_Activate
================
*/
void idMover::Event_Activate( idEntity* activator )
{
	Show();
	Event_StartSpline( this );
}

/*
================
idMover::Event_IsMoving
================
*/
void idMover::Event_IsMoving()
{
	if( physicsObj.GetLinearExtrapolationType() == EXTRAPOLATION_NONE )
	{
		idThread::ReturnInt( false );
	}
	else
	{
		idThread::ReturnInt( true );
	}
}

/*
================
idMover::Event_IsRotating
================
*/
void idMover::Event_IsRotating()
{
	if( physicsObj.GetAngularExtrapolationType() == EXTRAPOLATION_NONE )
	{
		idThread::ReturnInt( false );
	}
	else
	{
		idThread::ReturnInt( true );
	}
}

/*
================
idMover::WriteToSnapshot
================
*/
void idMover::WriteToSnapshot( idBitMsg& msg ) const
{
	physicsObj.WriteToSnapshot( msg );
	msg.WriteBits( move.stage, 3 );
	msg.WriteBits( rot.stage, 3 );
	WriteBindToSnapshot( msg );
	WriteGUIToSnapshot( msg );
}

/*
================
idMover::ReadFromSnapshot
================
*/
void idMover::ReadFromSnapshot( const idBitMsg& msg )
{
	moveStage_t oldMoveStage = move.stage;
	moveStage_t oldRotStage = rot.stage;

	physicsObj.ReadFromSnapshot( msg );
	move.stage = ( moveStage_t ) msg.ReadBits( 3 );
	rot.stage = ( moveStage_t ) msg.ReadBits( 3 );
	ReadBindFromSnapshot( msg );
	ReadGUIFromSnapshot( msg );

	if( msg.HasChanged() )
	{
		if( move.stage != oldMoveStage )
		{
			UpdateMoveSound( oldMoveStage );
		}
		if( rot.stage != oldRotStage )
		{
			UpdateRotationSound( oldRotStage );
		}
		UpdateVisuals();
	}
}

/*
================
idMover::SetPortalState
================
*/
void idMover::SetPortalState( bool open )
{
	assert( areaPortal );
	gameLocal.SetPortalState( areaPortal, open ? PS_BLOCK_NONE : PS_BLOCK_ALL );
}

/*
===============================================================================

	idSplinePath, holds a spline path to be used by an idMover

===============================================================================
*/

CLASS_DECLARATION( idEntity, idSplinePath )
END_CLASS

/*
================
idSplinePath::idSplinePath
================
*/
idSplinePath::idSplinePath()
{
}

/*
================
idSplinePath::Spawn
================
*/
void idSplinePath::Spawn()
{
}


/*
===============================================================================

idElevator

===============================================================================
*/
const idEventDef EV_PostArrival( "postArrival", NULL );
const idEventDef EV_GotoFloor( "gotoFloor", "d" );
const idEventDef EV_SetGuiStates( "setGuiStates" );

CLASS_DECLARATION( idMover, idElevator )
EVENT( EV_Activate,				idElevator::Event_Activate )
EVENT( EV_TeamBlocked,			idElevator::Event_TeamBlocked )
EVENT( EV_PartBlocked,			idElevator::Event_PartBlocked )
EVENT( EV_PostArrival,			idElevator::Event_PostFloorArrival )
EVENT( EV_GotoFloor,			idElevator::Event_GotoFloor )
EVENT( EV_Touch,				idElevator::Event_Touch )
EVENT( EV_SetGuiStates,			idElevator::Event_SetGuiStates )
END_CLASS

CLASS_SCHEMA_KEYS( idElevator, ELEVATOR_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
================
idElevator::idElevator
================
*/
idElevator::idElevator()
{
	state = INIT;
	floorInfo.Clear();
	currentFloor = 0;
	pendingFloor = 0;
	lastFloor = 0;
	controlsDisabled = false;
	lastTouchTime = 0;
	returnFloor = 0;
	returnTime = 0;
}

/*
================
idElevator::Save
================
*/
void idElevator::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteInt( ( int )state );

	savefile->WriteInt( floorInfo.Num() );
	for( i = 0; i < floorInfo.Num(); i++ )
	{
		savefile->WriteVec3( floorInfo[ i ].pos );
		savefile->WriteString( floorInfo[ i ].door );
		savefile->WriteInt( floorInfo[ i ].floor );
	}

	savefile->WriteInt( currentFloor );
	savefile->WriteInt( pendingFloor );
	savefile->WriteInt( lastFloor );
	savefile->WriteBool( controlsDisabled );
	savefile->WriteFloat( returnTime );
	savefile->WriteInt( returnFloor );
	savefile->WriteInt( lastTouchTime );
}

/*
================
idElevator::Restore
================
*/
void idElevator::Restore( idRestoreGame* savefile )
{
	int i, num;

	savefile->ReadInt( ( int& )state );

	savefile->ReadInt( num );
	for( i = 0; i < num; i++ )
	{
		floorInfo_s floor;

		savefile->ReadVec3( floor.pos );
		savefile->ReadString( floor.door );
		savefile->ReadInt( floor.floor );

		floorInfo.Append( floor );
	}

	savefile->ReadInt( currentFloor );
	savefile->ReadInt( pendingFloor );
	savefile->ReadInt( lastFloor );
	savefile->ReadBool( controlsDisabled );
	savefile->ReadFloat( returnTime );
	savefile->ReadInt( returnFloor );
	savefile->ReadInt( lastTouchTime );
}

/*
================
idElevator::Spawn
================
*/
void idElevator::Spawn()
{
	idStr str;
	int len1;

	lastFloor = 0;
	currentFloor = 0;
	//puncho - P2b.2.5a: the keyed rows (Mover.h): floor into pendingFloor, returnTime and returnFloor, read where the first
	// of them was
	ELEVATOR_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	SetGuiStates( ( pendingFloor == 1 ) ? guiBinaryMoverStates[0] : guiBinaryMoverStates[1] );

	len1 = strlen( "floorPos_" );
	const idKeyValue* kv = spawnArgs.MatchPrefix( "floorPos_", NULL );	// HAND: a prefix (floorPos_1 ...)
	while( kv )
	{
		str = kv->GetKey().Right( kv->GetKey().Length() - len1 );
		floorInfo_s fi;
		fi.floor = atoi( str );
		fi.door = spawnArgs.GetString( va( "floorDoor_%i", fi.floor ) );
		fi.pos = spawnArgs.GetVector( kv->GetKey() );
		floorInfo.Append( fi );
		kv = spawnArgs.MatchPrefix( "floorPos_", kv );	// HAND: a prefix
	}
	lastTouchTime = 0;
	state = INIT;
	BecomeActive( TH_THINK | TH_PHYSICS );
	PostEventMS( &EV_Mover_InitGuiTargets, 0 );
	controlsDisabled = false;
}

/*
==============
idElevator::Event_Touch
===============
*/
void idElevator::Event_Touch( idEntity* other, trace_t* trace )
{

	if( common->IsClient() )
	{
		return;
	}

	if( gameLocal.slow.time < lastTouchTime + 2000 )
	{
		return;
	}

	if( !other->IsType( idPlayer::Type ) )
	{
		return;
	}

	lastTouchTime = gameLocal.slow.time;

	if( GetThinkFlags() & TH_PHYSICS )
	{
		return;
	}

	int triggerFloor = spawnArgs.GetInt( "triggerFloor" );
	if( spawnArgs.GetBool( "trigger" ) && triggerFloor != currentFloor )
	{
		PostEventSec( &EV_GotoFloor, 0.25f, triggerFloor );
	}
}

/*
================
idElevator::BindDoors

The inner door rides with the elevator and is every floor door's companion. The first Think does it, or the record's
Floor when it puts the elevator at its floor before that Think runs.
================
*/
void idElevator::BindDoors()
{
	idDoor* doorent = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( doorent )
	{
		doorent->BindTeam( this );
		doorent->spawnArgs.Set( "snd_open", "" );
		doorent->spawnArgs.Set( "snd_close", "" );
		doorent->spawnArgs.Set( "snd_opened", "" );
	}
	for( int i = 0; i < floorInfo.Num(); i++ )
	{
		idDoor* door = GetDoor( floorInfo[i].door );
		if( door )
		{
			door->SetCompanion( doorent );
		}
	}
}

/*
================
idElevator::Think
================
*/
void idElevator::Think()
{
	idVec3 masterOrigin;
	idMat3 masterAxis;
	idDoor* doorent = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( state == INIT )
	{
		state = IDLE;
		BindDoors();

		Event_GotoFloor( pendingFloor );
		DisableAllDoors();
		SetGuiStates( ( pendingFloor == 1 ) ? guiBinaryMoverStates[0] : guiBinaryMoverStates[1] );
	}
	else if( state == WAITING_ON_DOORS )
	{
		state = IDLE;
		if( doorent != NULL && doorent->IsOpen() )
		{
			state = WAITING_ON_DOORS;
		}
		else
		{
			for( int i = 0; i < floorInfo.Num(); i++ )
			{
				idDoor* door = GetDoor( floorInfo[i].door );
				if( door != NULL && door->IsOpen() )
				{
					state = WAITING_ON_DOORS;
					break;
				}
			}
		}
		if( state == IDLE )
		{
			lastFloor = currentFloor;
			currentFloor = pendingFloor;
			floorInfo_s* fi = GetFloorInfo( currentFloor );
			if( fi )
			{
				MoveToPos( fi->pos );
			}
		}
	}
	RunPhysics();
	Present();
	UpdateFluidAperture();
}

/*
================
idElevator::Event_Activate
================
*/
void idElevator::Event_Activate( idEntity* activator )
{
	int triggerFloor = spawnArgs.GetInt( "triggerFloor" );
	if( spawnArgs.GetBool( "trigger" ) && triggerFloor != currentFloor )
	{
		Event_GotoFloor( triggerFloor );
	}
}

/*
================
idElevator::Event_TeamBlocked
================
*/
void idElevator::Event_TeamBlocked( idEntity* blockedEntity, idEntity* blockingEntity )
{
	if( blockedEntity == this )
	{
		Event_GotoFloor( lastFloor );
	}
	else if( blockedEntity && blockedEntity->IsType( idDoor::Type ) )
	{
		// open the inner doors if one is blocked
		idDoor* blocked = static_cast<idDoor*>( blockedEntity );
		idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
		if( door != NULL && blocked->GetMoveMaster() == door->GetMoveMaster() )
		{
			door->SetBlocked( true );
			OpenInnerDoor();
			OpenFloorDoor( currentFloor );
		}
	}
}

/*
===============
idElevator::HandleSingleGuiCommand
===============
*/
bool idElevator::HandleSingleGuiCommand( idEntity* entityGui, idLexer* src )
{
	idToken token;

	if( controlsDisabled )
	{
		return false;
	}

	if( !src->ReadToken( &token ) )
	{
		return false;
	}

	if( token == ";" )
	{
		return false;
	}

	if( token.Icmp( "changefloor" ) == 0 )
	{
		if( src->ReadToken( &token ) )
		{
			int newFloor = atoi( token );
			if( newFloor == currentFloor )
			{
				// open currentFloor and interior doors
				OpenInnerDoor();
				OpenFloorDoor( currentFloor );
			}
			else
			{
				ProcessEvent( &EV_GotoFloor, newFloor );
			}
			return true;
		}
	}

	src->UnreadToken( &token );
	return false;
}

/*
================
idElevator::OpenFloorDoor
================
*/
void idElevator::OpenFloorDoor( int floor )
{
	floorInfo_s* fi = GetFloorInfo( floor );
	if( fi )
	{
		idDoor* door = GetDoor( fi->door );
		if( door )
		{
			door->Open();
		}
	}
}

/*
================
idElevator::OpenInnerDoor
================
*/
void idElevator::OpenInnerDoor()
{
	idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( door )
	{
		door->Open();
	}
}

/*
================
idElevator::GetFloorInfo
================
*/
floorInfo_s* idElevator::GetFloorInfo( int floor )
{
	for( int i = 0; i < floorInfo.Num(); i++ )
	{
		if( floorInfo[i].floor == floor )
		{
			return &floorInfo[i];
		}
	}
	return NULL;
}

/*
================
idElevator::Event_GotoFloor
================
*/
void idElevator::Event_GotoFloor( int floor )
{
	floorInfo_s* fi = GetFloorInfo( floor );
	if( fi )
	{
		DisableAllDoors();
		CloseAllDoors();
		state = WAITING_ON_DOORS;
		pendingFloor = floor;
	}
	// If the inner door is blocked, repost this event
	idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( door )
	{
		if( door->IsBlocked() || door->IsOpen() )
		{
			PostEventSec( &EV_GotoFloor, 0.5f, floor );
		}
	}
}

/*
================
idElevator::BeginMove
================
*/
void idElevator::BeginMove( idThread* thread )
{
	controlsDisabled = true;
	CloseAllDoors();
	DisableAllDoors();
	const idKeyValue* kv = spawnArgs.MatchPrefix( "statusGui" );
	while( kv )
	{
		idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
		if( ent )
		{
			for( int j = 0; j < MAX_RENDERENTITY_GUI; j++ )
			{
				if( ent->GetRenderEntity() && ent->GetRenderEntity()->gui[ j ] )
				{
					ent->GetRenderEntity()->gui[ j ]->SetStateString( "floor", "" );
					ent->GetRenderEntity()->gui[ j ]->StateChanged( gameLocal.slow.time, true );
				}
			}
			ent->UpdateVisuals();
		}
		kv = spawnArgs.MatchPrefix( "statusGui", kv );
	}
	SetGuiStates( ( pendingFloor == 1 ) ? guiBinaryMoverStates[3] : guiBinaryMoverStates[2] );
	idMover::BeginMove( thread );
}

/*
================
idElevator::GetDoor
================
*/
idDoor* idElevator::GetDoor( const char* name )
{
	idEntity*	ent;
	idEntity*	master;
	idDoor*		doorEnt;

	doorEnt = NULL;
	if( name && *name )
	{
		ent = gameLocal.FindEntity( name );
		if( ent && ent->IsType( idDoor::Type ) )
		{
			doorEnt = static_cast<idDoor*>( ent );
			master = doorEnt->GetMoveMaster();
			if( master != doorEnt )
			{
				if( master->IsType( idDoor::Type ) )
				{
					doorEnt = static_cast<idDoor*>( master );
				}
				else
				{
					doorEnt = NULL;
				}
			}
		}
	}

	return doorEnt;
}

/*
================
idElevator::Event_PostFloorArrival
================
*/
void idElevator::Event_PostFloorArrival()
{
	OpenFloorDoor( currentFloor );
	OpenInnerDoor();
	SetGuiStates( ( currentFloor == 1 ) ? guiBinaryMoverStates[0] : guiBinaryMoverStates[1] );
	controlsDisabled = false;
	if( returnTime > 0.0f && returnFloor != currentFloor )
	{
		PostEventSec( &EV_GotoFloor, returnTime, returnFloor );
	}
}

void idElevator::Event_SetGuiStates()
{
	SetGuiStates( ( currentFloor == 1 ) ? guiBinaryMoverStates[0] : guiBinaryMoverStates[1] );
}

/*
================
idElevator::DoneMoving
================
*/
void idElevator::DoneMoving()
{
	idMover::DoneMoving();
	EnableProperDoors();
	const idKeyValue* kv = spawnArgs.MatchPrefix( "statusGui" );
	while( kv )
	{
		idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
		if( ent )
		{
			for( int j = 0; j < MAX_RENDERENTITY_GUI; j++ )
			{
				if( ent->GetRenderEntity() && ent->GetRenderEntity()->gui[ j ] )
				{
					ent->GetRenderEntity()->gui[ j ]->SetStateString( "floor", va( "%i", currentFloor ) );
					ent->GetRenderEntity()->gui[ j ]->StateChanged( gameLocal.slow.time, true );
				}
			}
			ent->UpdateVisuals();
		}
		kv = spawnArgs.MatchPrefix( "statusGui", kv );
	}
	if( spawnArgs.GetInt( "pauseOnFloor", "-1" ) == currentFloor )
	{
		PostEventSec( &EV_PostArrival, spawnArgs.GetFloat( "pauseTime" ) );
	}
	else
	{
		Event_PostFloorArrival();
	}
}

/*
================
idElevator::CloseAllDoors
================
*/
void idElevator::CloseAllDoors()
{
	idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( door )
	{
		door->Close();
	}
	for( int i = 0; i < floorInfo.Num(); i++ )
	{
		door = GetDoor( floorInfo[i].door );
		if( door )
		{
			door->Close();
		}
	}
}

/*
================
idElevator::DisableAllDoors
================
*/
void idElevator::DisableAllDoors()
{
	idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( door )
	{
		door->Enable( false );
	}
	for( int i = 0; i < floorInfo.Num(); i++ )
	{
		door = GetDoor( floorInfo[i].door );
		if( door )
		{
			door->Enable( false );
		}
	}
}

/*
================
idElevator::EnableProperDoors
================
*/
void idElevator::EnableProperDoors()
{
	idDoor* door = GetDoor( spawnArgs.GetString( "innerdoor" ) );
	if( door )
	{
		door->Enable( true );
	}
	for( int i = 0; i < floorInfo.Num(); i++ )
	{
		if( floorInfo[i].floor == currentFloor )
		{
			door = GetDoor( floorInfo[i].door );
			if( door )
			{
				door->Enable( true );
				break;
			}
		}
	}
}

/*
================
idElevator::WriteRecord

The elevator's position is its floor's, never Pose.
================
*/
void idElevator::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	rec.SkipPose();
	idMover::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_ELEVATOR, RECORD_VERSION_ELEVATOR );
	ELEVATOR_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	ELEVATOR_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idElevator::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	// the floor is checked against this elevator before any field applies, so an entry naming a floor it lacks drops
	// whole (Floor is the section's first field, one byte)
	compile_time_assert( RF_Floor == 0 );
	const int section = rec.FindSection( RECORD_SECTION_ELEVATOR );
	if( section >= 0 && ( rec.SectionMask( section ) & BIT( RF_Floor ) ) != 0 && GetFloorInfo( rec.SectionData( section )[0] ) == NULL )
	{
		return RECORD_INVALID;
	}
	const recordApply_t result = idMover::ApplyRecord( rec, frame );
	if( result != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_ELEVATOR ) )
	{
		return result;
	}
	ELEVATOR_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
	rec.EndSection();
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

bool idElevator::CheckRecordSection( idRecordIn& rec )
{
	ELEVATOR_SCHEMA( SCHEMA_RECORD_CHECK, idElevator )
	return rec.good;
}

// against the "floor" key Spawn starts it towards; a floor past a byte is not recorded
bool idElevator::RecordFloorChanged( const idRecordOut& rec ) const
{
	if( currentFloor == spawnArgs.GetInt( "floor", "1" ) )
	{
		return false;
	}
	if( currentFloor < 0 || currentFloor > 255 )
	{
		gameLocal.Warning( "record: elevator '%s' floor %d not recorded (0 - 255)", name.c_str(), currentFloor );
		return false;
	}
	return true;
}

void idElevator::WriteRecordFloor( idRecordOut& rec ) const
{
	rec.WriteByte( currentFloor );
}

// Arrived and idle at the floor: no move, door wait, arrival or return pending, the doors bound and enabled as after an
// arrival there. The doors' own rows hold whether they are open.
bool idElevator::ApplyRecordFloor( idRecordIn& rec )
{
	byte floor;
	if( !rec.ReadByte( floor ) )
	{
		return false;
	}
	floorInfo_s* fi = GetFloorInfo( floor );
	if( fi == NULL )
	{
		return false;
	}
	CancelEvents( &EV_GotoFloor );
	CancelEvents( &EV_PostArrival );
	CancelEvents( &EV_ReachedPos );
	CancelEvents( &EV_ReachedAng );
	if( state == INIT )
	{
		BindDoors();
	}
	const idVec3 position = GetLocalCoordinates( fi->pos );	// MoveToPos's destination
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, gameLocal.time, 0, position, vec3_origin, vec3_origin );
	physicsObj.SetLinearInterpolation( 0, 0, 0, 0, vec3_origin, vec3_origin );
	physicsObj.SetOrigin( position );
	UpdateVisuals();
	UpdateFluidAperture();
	currentFloor = floor;
	lastFloor = floor;
	pendingFloor = floor;
	state = IDLE;
	DisableAllDoors();
	EnableProperDoors();
	// the gui targets are found by an event at spawn, after this
	PostEventMS( &EV_SetGuiStates, 0 );
	return true;
}

bool idElevator::CheckRecordFloor( idRecordIn& rec )
{
	byte floor;
	return rec.ReadByte( floor );
}
