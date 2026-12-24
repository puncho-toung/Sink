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
#include "Mover_local.h"
#include "physics/Physics_SJWorld.h"

/*
===============================================================================

idPlat

===============================================================================
*/

CLASS_DECLARATION( idMover_Binary, idPlat )
EVENT( EV_Touch,			idPlat::Event_Touch )
EVENT( EV_TeamBlocked,		idPlat::Event_TeamBlocked )
EVENT( EV_PartBlocked,		idPlat::Event_PartBlocked )
END_CLASS

CLASS_SCHEMA_KEYS( idPlat, PLAT_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idPlat::idPlat
===============
*/
idPlat::idPlat()
{
	trigger = NULL;
	localTriggerOrigin.Zero();
	localTriggerAxis.Identity();
}

/*
===============
idPlat::~idPlat
===============
*/
idPlat::~idPlat()
{
	if( trigger )
	{
		delete trigger;
	}
}

/*
===============
idPlat::Save
===============
*/
void idPlat::Save( idSaveGame* savefile ) const
{
	savefile->WriteClipModel( trigger );
	savefile->WriteVec3( localTriggerOrigin );
	savefile->WriteMat3( localTriggerAxis );
}

/*
===============
idPlat::Restore
===============
*/
void idPlat::Restore( idRestoreGame* savefile )
{
	savefile->ReadClipModel( trigger );
	savefile->ReadVec3( localTriggerOrigin );
	savefile->ReadMat3( localTriggerAxis );
}

/*
===============
idPlat::Spawn
===============
*/
void idPlat::Spawn()
{
	float	lip;
	float	height;
	float	time;
	float	speed;
	float	accel;
	float	decel;
	bool	noTouch;

	spawnArgs.GetFloat( "speed", "100", speed );	// HAND: a local
	//puncho - P2b.2.5a: the keyed rows (Mover.h): damage and wait (the plat's default, 1), read where the first of them was
	PLAT_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	spawnArgs.GetFloat( "lip", "8", lip );	// HAND: a local
	spawnArgs.GetFloat( "accel_time", "0.25", accel );	// HAND: a local
	spawnArgs.GetFloat( "decel_time", "0.25", decel );	// HAND: a local

	// create second position
	if( !spawnArgs.GetFloat( "height", "0", height ) )	// HAND: a local, the model's height when absent
	{
		height = ( GetPhysics()->GetBounds()[1][2] - GetPhysics()->GetBounds()[0][2] ) - lip;
	}

	spawnArgs.GetBool( "no_touch", "0", noTouch );	// HAND: a local

	// pos1 is the rest (bottom) position, pos2 is the top
	pos2 = GetPhysics()->GetOrigin();
	pos1 = pos2;
	pos1[2] -= height;

	if( spawnArgs.GetFloat( "time", "1", time ) )	// HAND: a local, applied only when present
	{
		InitTime( pos1, pos2, time, accel, decel );
	}
	else
	{
		InitSpeed( pos1, pos2, speed, accel, decel );
	}

	SetMoverState( MOVER_POS1, gameLocal.slow.time );
	UpdateVisuals();

	// spawn the trigger if one hasn't been custom made
	if( !noTouch )
	{
		// spawn trigger
		SpawnPlatTrigger( pos1 );
	}
}

/*
================
idPlat::RunPhysics_NoBlocking
================
*/
void idPlat::RunPhysics_NoBlocking()
{
	int			i, startTime, endTime;
	idEntity* 	part = NULL, *blockedPart = NULL, *blockingEntity = NULL;
	trace_t		results;
	bool		moved;

	// don't run physics if not enabled
	if( !( GetThinkFlags() & TH_PHYSICS ) )
	{
		// however do update any animation controllers
		if( UpdateAnimationControllers() )
		{
			BecomeActive( TH_ANIMATE );
		}
		return;
	}

	/*
	// if this entity is a team slave don't do anything because the team master will handle everything
	if ( teamMaster && teamMaster != this ) {
		return false;
	}
	*/
	startTime = gameLocal.previousTime;
	endTime = gameLocal.time;

	gameLocal.push.InitSavingPushedEntityPositions();
	blockedPart = NULL;

	// save the physics state of the whole team and disable the team for collision detection
	for( part = this; part != NULL; part = part->GetTeamChain() )
	{
		if( part->GetPhysics() )
		{
			if( !part->fl.solidForTeam )
			{
				part->GetPhysics()->DisableClip();
			}
			part->GetPhysics()->SaveState();
		}
	}


	// move the whole team
	for( part = this; part != NULL; part = part->GetTeamChain() )
	{

		if( part->GetPhysics() )
		{

			// run physics
			moved = part->GetPhysics()->Evaluate( endTime - startTime, endTime );

			// check if the object is blocked
			blockingEntity = part->GetPhysics()->GetBlockingEntity();
			if( blockingEntity )
			{
				blockedPart = part;
				break;
			}

			// if moved or forced to update the visual position and orientation from the physics
			if( moved || part->fl.forcePhysicsUpdate )
			{
				part->UpdateVisuals();
			}

			// update any animation controllers here so an entity bound
			// to a joint of this entity gets the correct position
			if( part->UpdateAnimationControllers() )
			{
				part->BecomeActive( TH_ANIMATE );
			}
		}
	}

	// enable the whole team for collision detection
	for( part = this; part != NULL; part = part->GetTeamChain() )
	{
		if( part->GetPhysics() )
		{
			if( !part->fl.solidForTeam )
			{
				part->GetPhysics()->EnableClip();
			}
		}
	}

	// set pushed
	for( i = 0; i < gameLocal.push.GetNumPushedEntities(); i++ )
	{
		idEntity* ent = gameLocal.push.GetPushedEntity( i );
		ent->GetPhysics()->SetPushed( endTime - startTime );
	}
}

/*
================
idPlat::ClientThink
================
*/
void idPlat::ClientThink( const int curTime, const float fraction, const bool predict )
{
	InterpolatePhysicsOnly( fraction );

	Present();



	//idMover_Binary::ClientThink( curTime, fraction, predict );

	/*
	idVec3 masterOrigin;
	idMat3 masterAxis;

	// Dont bother with blocking entities on clients.. host tells us our move state.
	RunPhysics_NoBlocking();

	Present();

	if ( GetThinkFlags() & TH_PHYSICS ) {
		// update trigger position
		if ( GetMasterPosition( masterOrigin, masterAxis ) ) {
			if ( trigger ) {
				trigger->Link( gameLocal.clip, this, 0, masterOrigin + localTriggerOrigin * masterAxis, localTriggerAxis * masterAxis );
			}
		}
	}
	*/
}

/*
================
idPlat::Think
================
*/
void idPlat::Think()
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
		}
	}
}

/*
================
idPlat::PreBind
================
*/
void idPlat::PreBind()
{
	idMover_Binary::PreBind();
}

/*
================
idPlat::PostBind
================
*/
void idPlat::PostBind()
{
	idMover_Binary::PostBind();
	GetLocalTriggerPosition( trigger );
}

/*
================
idPlat::GetLocalTriggerPosition
================
*/
void idPlat::GetLocalTriggerPosition( const idClipModel* trigger )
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
==============
idPlat::SpawnPlatTrigger
===============
*/
void idPlat::SpawnPlatTrigger( idVec3& pos )
{
	idBounds		bounds;
	idVec3			tmin;
	idVec3			tmax;

	// the middle trigger will be a thin trigger just
	// above the starting position

	bounds = GetPhysics()->GetBounds();

	tmin[0] = bounds[0][0] + 33;
	tmin[1] = bounds[0][1] + 33;
	tmin[2] = bounds[0][2];

	tmax[0] = bounds[1][0] - 33;
	tmax[1] = bounds[1][1] - 33;
	tmax[2] = bounds[1][2] + 8;

	if( tmax[0] <= tmin[0] )
	{
		tmin[0] = ( bounds[0][0] + bounds[1][0] ) * 0.5f;
		tmax[0] = tmin[0] + 1;
	}
	if( tmax[1] <= tmin[1] )
	{
		tmin[1] = ( bounds[0][1] + bounds[1][1] ) * 0.5f;
		tmax[1] = tmin[1] + 1;
	}

	trigger = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( idBounds( tmin, tmax ) ) );
	trigger->Link( gameLocal.clip, this, 255, GetPhysics()->GetOrigin(), mat3_identity );
	trigger->SetContents( CONTENTS_TRIGGER );
}

/*
==============
idPlat::Event_Touch
===============
*/
void idPlat::Event_Touch( idEntity* other, trace_t* trace )
{
	if( common->IsClient() )
	{
		return;
	}

	if( !other->IsType( idPlayer::Type ) )
	{
		return;
	}

	if( ( GetMoverState() == MOVER_POS1 ) && trigger && ( trace->c.id == trigger->GetId() ) && ( other->health > 0 ) )
	{
		Use_BinaryMover( other );
	}
}

/*
================
idPlat::Event_TeamBlocked
================
*/
void idPlat::Event_TeamBlocked( idEntity* blockedEntity, idEntity* blockingEntity )
{
	// reverse direction
	Use_BinaryMover( activatedBy.GetEntity() );
}

/*
===============
idPlat::Event_PartBlocked
===============
*/
void idPlat::Event_PartBlocked( idEntity* blockingEntity )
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
===============================================================================

idMover_Periodic

===============================================================================
*/

CLASS_DECLARATION( idEntity, idMover_Periodic )
EVENT( EV_TeamBlocked,		idMover_Periodic::Event_TeamBlocked )
EVENT( EV_PartBlocked,		idMover_Periodic::Event_PartBlocked )
END_CLASS

CLASS_SCHEMA_KEYS( idMover_Periodic, MOVER_PERIODIC_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idMover_Periodic::idMover_Periodic
===============
*/
idMover_Periodic::idMover_Periodic()
{
	damage = 0.0f;
	fl.neverDormant	= false;
}

/*
===============
idMover_Periodic::Spawn
===============
*/
void idMover_Periodic::Spawn()
{
	MOVER_PERIODIC_SCHEMA( SCHEMA_SPAWN, ( *this ) )	//puncho - P2b.2.5a: damage, the keyed row (Mover.h)
	if( !spawnArgs.GetBool( "solid", "1" ) )	// HAND: tested in place
	{
		GetPhysics()->SetContents( 0 );
	}
}

/*
===============
idMover_Periodic::Save
===============
*/
void idMover_Periodic::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( damage );
	savefile->WriteStaticObject( physicsObj );
}

/*
===============
idMover_Periodic::Restore
===============
*/
void idMover_Periodic::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( damage );
	savefile->ReadStaticObject( physicsObj );
	RestorePhysics( &physicsObj );
}


/*
================
idMover_Periodic::Think
================
*/
void idMover_Periodic::Think()
{
	// if we are completely closed off from the player, don't do anything at all
	if( gameLocal.entityHot.dormancyCheckedFor != entityNumber && CheckDormant() )	//puncho - P2b.2.2b-i: unless RunEntityThink's lifted test ran it
	{
		return;
	}

	RunPhysics();
	Present();
}

/*
===============
idMover_Periodic::Event_TeamBlocked
===============
*/
void idMover_Periodic::Event_TeamBlocked( idEntity* blockedEntity, idEntity* blockingEntity )
{
}

/*
===============
idMover_Periodic::Event_PartBlocked
===============
*/
void idMover_Periodic::Event_PartBlocked( idEntity* blockingEntity )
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
idMover_Periodic::WriteToSnapshot
================
*/
void idMover_Periodic::WriteToSnapshot( idBitMsg& msg ) const
{
	physicsObj.WriteToSnapshot( msg );
	WriteBindToSnapshot( msg );
}

/*
================
idMover_Periodic::ReadFromSnapshot
================
*/
void idMover_Periodic::ReadFromSnapshot( const idBitMsg& msg )
{
	physicsObj.ReadFromSnapshot( msg );
	ReadBindFromSnapshot( msg );

	if( msg.HasChanged() )
	{
		UpdateVisuals();
	}
}


/*
===============================================================================

idRotater

===============================================================================
*/

CLASS_DECLARATION( idMover_Periodic, idRotater )
EVENT( EV_Activate,			idRotater::Event_Activate )
END_CLASS

CLASS_SCHEMA_KEYS( idRotater, ROTATER_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idRotater::idRotater
===============
*/
idRotater::idRotater()
{
	activatedBy = this;
}

/*
===============
idRotater::Spawn
===============
*/
void idRotater::Spawn()
{
	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	if( !spawnArgs.GetBool( "nopush" ) )	// HAND: tested in place
	{
		physicsObj.SetPusher( 0 );
	}
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, gameLocal.slow.time, 0, GetPhysics()->GetOrigin(), vec3_origin, vec3_origin );
	physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_LINEAR | EXTRAPOLATION_NOSTOP ), gameLocal.slow.time, 0, GetPhysics()->GetAxis().ToAngles(), ang_zero, ang_zero );
	SetPhysics( &physicsObj );

	if( spawnArgs.GetBool( "start_on" ) )	// HAND: tested in place
	{
		ProcessEvent( &EV_Activate, this );
	}
}

/*
===============
idRotater::Save
===============
*/
void idRotater::Save( idSaveGame* savefile ) const
{
	activatedBy.Save( savefile );
}

/*
===============
idRotater::Restore
===============
*/
void idRotater::Restore( idRestoreGame* savefile )
{
	activatedBy.Restore( savefile );
}

/*
===============
idRotater::Event_Activate
===============
*/
void idRotater::Event_Activate( idEntity* activator )
{
	float		speed;
	bool		x_axis;
	bool		y_axis;
	idAngles	delta;

	activatedBy = activator;

	delta.Zero();

	if( !spawnArgs.GetBool( "rotate" ) )
	{
		spawnArgs.Set( "rotate", "1" );
		spawnArgs.GetFloat( "speed", "100", speed );
		spawnArgs.GetBool( "x_axis", "0", x_axis );
		spawnArgs.GetBool( "y_axis", "0", y_axis );

		// set the axis of rotation
		if( x_axis )
		{
			delta[2] = speed;
		}
		else if( y_axis )
		{
			delta[0] = speed;
		}
		else
		{
			delta[1] = speed;
		}
	}
	else
	{
		spawnArgs.Set( "rotate", "0" );
	}

	physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_LINEAR | EXTRAPOLATION_NOSTOP ), gameLocal.slow.time, 0, physicsObj.GetAxis().ToAngles(), delta, ang_zero );
}


/*
===============================================================================

idBobber

===============================================================================
*/

CLASS_DECLARATION( idMover_Periodic, idBobber )
END_CLASS

CLASS_SCHEMA_KEYS( idBobber, BOBBER_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idBobber::idBobber
===============
*/
idBobber::idBobber()
{
}

/*
===============
idBobber::Spawn
===============
*/
void idBobber::Spawn()
{
	float	speed;
	float	height;
	float	phase;
	bool	x_axis;
	bool	y_axis;
	idVec3	delta;

	spawnArgs.GetFloat( "speed", "4", speed );	// HAND: a local
	spawnArgs.GetFloat( "height", "32", height );	// HAND: a local
	spawnArgs.GetFloat( "phase", "0", phase );	// HAND: a local
	spawnArgs.GetBool( "x_axis", "0", x_axis );	// HAND: a local
	spawnArgs.GetBool( "y_axis", "0", y_axis );	// HAND: a local

	// set the axis of bobbing
	delta = vec3_origin;
	if( x_axis )
	{
		delta[ 0 ] = height;
	}
	else if( y_axis )
	{
		delta[ 1 ] = height;
	}
	else
	{
		delta[ 2 ] = height;
	}

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	if( !spawnArgs.GetBool( "nopush" ) )	// HAND: tested in place
	{
		physicsObj.SetPusher( 0 );
	}
	physicsObj.SetLinearExtrapolation( extrapolation_t( EXTRAPOLATION_DECELSINE | EXTRAPOLATION_NOSTOP ), phase * 1000, speed * 500, GetPhysics()->GetOrigin(), delta * 2.0f, vec3_origin );
	SetPhysics( &physicsObj );
}


/*
===============================================================================

idPendulum

===============================================================================
*/

CLASS_DECLARATION( idMover_Periodic, idPendulum )
END_CLASS

CLASS_SCHEMA_KEYS( idPendulum, PENDULUM_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idPendulum::idPendulum
===============
*/
idPendulum::idPendulum()
{
}

/*
===============
idPendulum::Spawn
===============
*/
void idPendulum::Spawn()
{
	float	speed;
	float	freq;
	float	length;
	float	phase;

	spawnArgs.GetFloat( "speed", "30", speed );	// HAND: a local
	spawnArgs.GetFloat( "phase", "0", phase );	// HAND: a local

	if( spawnArgs.GetFloat( "freq", "", freq ) )	// HAND: a local, from the beam length when absent
	{
		if( freq <= 0.0f )
		{
			gameLocal.Error( "Invalid frequency on entity '%s'", GetName() );
		}
	}
	else
	{
		// find pendulum length
		length = idMath::Fabs( GetPhysics()->GetBounds()[0][2] );
		if( length < 8 )
		{
			length = 8;
		}

		freq = 1 / ( idMath::TWO_PI ) * idMath::Sqrt( g_gravity.GetFloat() / ( 3 * length ) );
	}

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( GetPhysics()->GetAxis() );
	physicsObj.SetClipMask( MASK_SOLID );
	if( !spawnArgs.GetBool( "nopush" ) )	// HAND: tested in place
	{
		physicsObj.SetPusher( 0 );
	}
	physicsObj.SetLinearExtrapolation( EXTRAPOLATION_NONE, 0, 0, GetPhysics()->GetOrigin(), vec3_origin, vec3_origin );
	physicsObj.SetAngularExtrapolation( extrapolation_t( EXTRAPOLATION_DECELSINE | EXTRAPOLATION_NOSTOP ), phase * 1000, 500 / freq, GetPhysics()->GetAxis().ToAngles(), idAngles( 0, 0, speed * 2.0f ), ang_zero );
	SetPhysics( &physicsObj );
}


/*
===============================================================================

idBobber

===============================================================================
*/

CLASS_DECLARATION( idMover_Periodic, idRiser )
EVENT( EV_Activate,				idRiser::Event_Activate )
END_CLASS

CLASS_SCHEMA_KEYS( idRiser, RISER_SCHEMA )	//puncho - P2b.2.5a: the FGD's rows and the row checks (Schema.h)

/*
===============
idRiser::idRiser
===============
*/
idRiser::idRiser()
{
}

/*
===============
idRiser::Spawn
===============
*/
void idRiser::Spawn()
{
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
	SetPhysics( &physicsObj );
}

/*
================
idRiser::Event_Activate
================
*/
void idRiser::Event_Activate( idEntity* activator )
{

	if( !IsHidden() && spawnArgs.GetBool( "hide" ) )
	{
		Hide();
	}
	else
	{
		Show();
		float	time;
		float	height;
		idVec3	delta;

		spawnArgs.GetFloat( "time", "4", time );
		spawnArgs.GetFloat( "height", "32", height );

		delta = vec3_origin;
		delta[ 2 ] = height;

		physicsObj.SetLinearExtrapolation( EXTRAPOLATION_LINEAR, gameLocal.slow.time, time * 1000, physicsObj.GetOrigin(), delta, vec3_origin );
	}
}

/*
================
idMover_Periodic::WriteRecord

No Pose: a SetOrigin resets the extrapolation base, so a func_bobbing or func_pendulum would swing about the phase it
was committed at, a little further on every revisit.
================
*/
void idMover_Periodic::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	rec.SkipPose();
	idEntity::WriteRecord( rec, frame );
}

/*
================
idShaking::WriteRecord

No Pose, for the reason idMover_Periodic has none: a parametric oscillation about its spawn origin (P2b.1.2 review,
refining the frozen table's Pose row).
================
*/
void idShaking::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	rec.SkipPose();
	idEntity::WriteRecord( rec, frame );
}
//puncho end
