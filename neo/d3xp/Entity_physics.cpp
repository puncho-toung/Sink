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
#include "Entity_local.h"
#include "physics/Physics_SJWorld.h"

/***********************************************************************

  Sound

***********************************************************************/

/*
================
idEntity::CanPlayChatterSounds

Used for playing chatter sounds on monsters.
================
*/
bool idEntity::CanPlayChatterSounds() const
{
	return true;
}

/*
================
idEntity::StartSound
================
*/
bool idEntity::StartSound( const char* soundName, const s_channelType channel, int soundShaderFlags, bool broadcast, int* length )
{
	const idSoundShader* shader;
	const char* sound;

	if( length )
	{
		*length = 0;
	}

	// we should ALWAYS be playing sounds from the def.
	// hardcoded sounds MUST be avoided at all times because they won't get precached.
	assert( idStr::Icmpn( soundName, "snd_", 4 ) == 0 );

	if( !spawnArgs.GetString( soundName, "", &sound ) )
	{
		return false;
	}

	if( sound[0] == '\0' )
	{
		return false;
	}

	if( !gameLocal.isNewFrame )
	{
		// don't play the sound, but don't report an error
		return true;
	}

	shader = declManager->FindSound( sound );
	return StartSoundShader( shader, channel, soundShaderFlags, broadcast, length );
}

/*
================
idEntity::StartSoundShader
================
*/
bool idEntity::StartSoundShader( const idSoundShader* shader, const s_channelType channel, int soundShaderFlags, bool broadcast, int* length )
{
	float diversity;
	int len;

	if( length )
	{
		*length = 0;
	}

	if( !shader )
	{
		return false;
	}

	if( !gameLocal.isNewFrame )
	{
		return true;
	}

	if( common->IsServer() && broadcast )
	{
		idBitMsg	msg;
		byte		msgBuf[MAX_EVENT_PARAM_SIZE];

		msg.InitWrite( msgBuf, sizeof( msgBuf ) );
		msg.BeginWriting();
		msg.WriteLong( gameLocal.ServerRemapDecl( -1, DECL_SOUND, shader->Index() ) );
		msg.WriteByte( channel );
		ServerSendEvent( EVENT_STARTSOUNDSHADER, &msg, false );
	}

	// set a random value for diversity unless one was parsed from the entity
	if( refSound.diversity < 0.0f )
	{
		diversity = gameLocal.random.RandomFloat();
	}
	else
	{
		diversity = refSound.diversity;
	}

	// if we don't have a soundEmitter allocated yet, get one now
	if( !refSound.referenceSound )
	{
		refSound.referenceSound = gameSoundWorld->AllocSoundEmitter();
	}

	UpdateSound();

	len = refSound.referenceSound->StartSound( shader, channel, diversity, soundShaderFlags, !timeGroup /*_D3XP*/ );
	if( length )
	{
		*length = len;
	}

	// set reference to the sound for shader synced effects
	renderEntity.referenceSound = refSound.referenceSound;

	return true;
}

/*
================
idEntity::StopSound
================
*/
void idEntity::StopSound( const s_channelType channel, bool broadcast )
{
	if( !gameLocal.isNewFrame )
	{
		return;
	}

	if( common->IsServer() && broadcast )
	{
		idBitMsg	msg;
		byte		msgBuf[MAX_EVENT_PARAM_SIZE];

		msg.InitWrite( msgBuf, sizeof( msgBuf ) );
		msg.BeginWriting();
		msg.WriteByte( channel );
		ServerSendEvent( EVENT_STOPSOUNDSHADER, &msg, false );
	}

	if( refSound.referenceSound )
	{
		refSound.referenceSound->StopSound( channel );
	}
}

/*
================
idEntity::SetSoundVolume

  Must be called before starting a new sound.
================
*/
void idEntity::SetSoundVolume( float volume )
{
	refSound.parms.volume = volume;
}

/*
================
idEntity::UpdateSound
================
*/
void idEntity::UpdateSound()
{
	if( refSound.referenceSound )
	{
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

		refSound.referenceSound->UpdateEmitter( refSound.origin, refSound.listenerId, &refSound.parms );
	}
}

/*
================
idEntity::GetListenerId
================
*/
int idEntity::GetListenerId() const
{
	return refSound.listenerId;
}

/*
================
idEntity::GetSoundEmitter
================
*/
idSoundEmitter* idEntity::GetSoundEmitter() const
{
	return refSound.referenceSound;
}

/*
================
idEntity::FreeSoundEmitter
================
*/
void idEntity::FreeSoundEmitter( bool immediate )
{
	if( refSound.referenceSound )
	{
		refSound.referenceSound->Free( immediate );
		refSound.referenceSound = NULL;
	}
}

/***********************************************************************

  entity binding

***********************************************************************/

/*
================
idEntity::PreBind
================
*/
void idEntity::PreBind()
{
}

/*
================
idEntity::PostBind
================
*/
void idEntity::PostBind()
{
}

/*
================
idEntity::PreUnbind
================
*/
void idEntity::PreUnbind()
{
}

/*
================
idEntity::PostUnbind
================
*/
void idEntity::PostUnbind()
{
}

/*
================
idEntity::InitBind
================
*/
bool idEntity::InitBind( idEntity* master )
{

	if( master == this )
	{
		gameLocal.Error( "Tried to bind an object to itself." );
		return false;
	}

	if( this == gameLocal.world )
	{
		gameLocal.Error( "Tried to bind world to another entity" );
		return false;
	}

	// unbind myself from my master
	Unbind();

	// add any bind constraints to an articulated figure
	if( master && IsType( idAFEntity_Base::Type ) )
	{
		static_cast<idAFEntity_Base*>( this )->AddBindConstraints();
	}

	if( !master || master == gameLocal.world )
	{
		// this can happen in scripts, so safely exit out.
		return false;
	}

	return true;
}

/*
================
idEntity::FinishBind
================
*/
void idEntity::FinishBind()
{

	// set the master on the physics object
	physics->SetMaster( bindMaster, fl.bindOrientated );
	SJ_EntityClipsChanged( this );

	// We are now separated from our previous team and are either
	// an individual, or have a team of our own.  Now we can join
	// the new bindMaster's team.  Bindmaster must be set before
	// joining the team, or we will be placed in the wrong position
	// on the team.
	JoinTeam( bindMaster );

	// if our bindMaster is enabled during a cinematic, we must be, too
	SetCinematic( bindMaster->cinematic );	//puncho - P2b.2.1a

	// make sure the team master is active so that physics get run
	teamMaster->BecomeActive( TH_PHYSICS );
}

/*
================
idEntity::Bind

  bind relative to the visual position of the master
================
*/
void idEntity::Bind( idEntity* master, bool orientated )
{

	if( !InitBind( master ) )
	{
		return;
	}

	PreBind();

	bindJoint = INVALID_JOINT;
	bindBody = -1;
	bindMaster = master;
	fl.bindOrientated = orientated;

	FinishBind();

	PostBind();
}

/*
================
idEntity::BindToJoint

  bind relative to a joint of the md5 model used by the master
================
*/
void idEntity::BindToJoint( idEntity* master, const char* jointname, bool orientated )
{
	jointHandle_t	jointnum;
	idAnimator*		masterAnimator;

	if( !InitBind( master ) )
	{
		return;
	}

	masterAnimator = master->GetAnimator();
	if( !masterAnimator )
	{
		gameLocal.Warning( "idEntity::BindToJoint: entity '%s' cannot support skeletal models.", master->GetName() );
		return;
	}

	jointnum = masterAnimator->GetJointHandle( jointname );
	if( jointnum == INVALID_JOINT )
	{
		gameLocal.Warning( "idEntity::BindToJoint: joint '%s' not found on entity '%s'.", jointname, master->GetName() );
	}

	PreBind();

	bindJoint = jointnum;
	bindBody = -1;
	bindMaster = master;
	fl.bindOrientated = orientated;

	FinishBind();

	PostBind();
}

/*
================
idEntity::BindToJoint

  bind relative to a joint of the md5 model used by the master
================
*/
void idEntity::BindToJoint( idEntity* master, jointHandle_t jointnum, bool orientated )
{

	if( !InitBind( master ) )
	{
		return;
	}

	PreBind();

	bindJoint = jointnum;
	bindBody = -1;
	bindMaster = master;
	fl.bindOrientated = orientated;

	FinishBind();

	PostBind();
}

/*
================
idEntity::BindToBody

  bind relative to a collision model used by the physics of the master
================
*/
void idEntity::BindToBody( idEntity* master, int bodyId, bool orientated )
{

	if( !InitBind( master ) )
	{
		return;
	}

	if( bodyId < 0 )
	{
		gameLocal.Warning( "idEntity::BindToBody: body '%d' not found.", bodyId );
	}

	PreBind();

	bindJoint = INVALID_JOINT;
	bindBody = bodyId;
	bindMaster = master;
	fl.bindOrientated = orientated;

	FinishBind();

	PostBind();
}

/*
================
idEntity::Unbind
================
*/
void idEntity::Unbind()
{
	idEntity* 	prev;
	idEntity* 	next;
	idEntity* 	last;
	idEntity* 	ent;

	// remove any bind constraints from an articulated figure
	if( IsType( idAFEntity_Base::Type ) )
	{
		static_cast<idAFEntity_Base*>( this )->RemoveBindConstraints();
	}

	if( !bindMaster )
	{
		return;
	}

	if( !teamMaster )
	{
		// Teammaster already has been freed
		bindMaster = NULL;
		SJ_EntityClipsChanged( this );
		return;
	}

	PreUnbind();

	if( physics )
	{
		physics->SetMaster( NULL, fl.bindOrientated );
	}

	// We're still part of a team, so that means I have to extricate myself
	// and any entities that are bound to me from the old team.
	// Find the node previous to me in the team
	prev = teamMaster;
	for( ent = teamMaster->teamChain; ent && ( ent != this ); ent = ent->teamChain )
	{
		prev = ent;
	}

	assert( ent == this ); // If ent is not pointing to this, then something is very wrong.

	// Find the last node in my team that is bound to me.
	// Also find the first node not bound to me, if one exists.
	last = this;
	for( next = teamChain; next != NULL; next = next->teamChain )
	{
		if( !next->IsBoundTo( this ) )
		{
			break;
		}

		// Tell them I'm now the teamMaster
		next->teamMaster = this;
		last = next;
	}

	// disconnect the last member of our team from the old team
	last->teamChain = NULL;

	// connect up the previous member of the old team to the node that
	// follow the last node bound to me (if one exists).
	if( teamMaster != this )
	{
		prev->teamChain = next;
		if( !next && ( teamMaster == prev ) )
		{
			prev->teamMaster = NULL;
		}
	}
	else if( next )
	{
		// If we were the teamMaster, then the nodes that were not bound to me are now
		// a disconnected chain.  Make them into their own team.
		for( ent = next; ent->teamChain != NULL; ent = ent->teamChain )
		{
			ent->teamMaster = next;
		}
		next->teamMaster = next;
	}

	// If we don't have anyone on our team, then clear the team variables.
	if( teamChain )
	{
		// make myself my own team
		teamMaster = this;
	}
	else
	{
		// no longer a team
		teamMaster = NULL;
	}

	bindJoint = INVALID_JOINT;
	bindBody = -1;
	bindMaster = NULL;
	SJ_EntityClipsChanged( this );

	PostUnbind();
}

/*
================
idEntity::RemoveBinds
================
*/
void idEntity::RemoveBinds()
{
	idEntity* ent;
	idEntity* next;

	for( ent = teamChain; ent != NULL; ent = next )
	{
		next = ent->teamChain;
		if( ent->bindMaster == this )
		{
			ent->Unbind();
			ent->PostEventMS( &EV_Remove, 0 );
			next = teamChain;
		}
	}
}

/*
================
idEntity::IsBound
================
*/
bool idEntity::IsBound() const
{
	if( bindMaster )
	{
		return true;
	}
	return false;
}

/*
================
idEntity::IsBoundTo
================
*/
bool idEntity::IsBoundTo( idEntity* master ) const
{
	idEntity* ent;

	if( !bindMaster )
	{
		return false;
	}

	for( ent = bindMaster; ent != NULL; ent = ent->bindMaster )
	{
		if( ent == master )
		{
			return true;
		}
	}

	return false;
}

/*
================
idEntity::GetBindMaster
================
*/
idEntity* idEntity::GetBindMaster() const
{
	return bindMaster;
}

/*
================
idEntity::GetBindJoint
================
*/
jointHandle_t idEntity::GetBindJoint() const
{
	return bindJoint;
}

/*
================
idEntity::GetBindBody
================
*/
int idEntity::GetBindBody() const
{
	return bindBody;
}

/*
================
idEntity::GetTeamMaster
================
*/
idEntity* idEntity::GetTeamMaster() const
{
	return teamMaster;
}

/*
================
idEntity::GetNextTeamEntity
================
*/
idEntity* idEntity::GetNextTeamEntity() const
{
	return teamChain;
}

/*
=====================
idEntity::ConvertLocalToWorldTransform
=====================
*/
void idEntity::ConvertLocalToWorldTransform( idVec3& offset, idMat3& axis )
{
	UpdateModelTransform();

	offset = renderEntity.origin + offset * renderEntity.axis;
	axis *= GetUnscaledVisualAxis();
}

/*
================
idEntity::GetLocalVector

Takes a vector in worldspace and transforms it into the parent
object's localspace.

Note: Does not take origin into acount.  Use getLocalCoordinate to
convert coordinates.
================
*/
idVec3 idEntity::GetLocalVector( const idVec3& vec ) const
{
	idVec3	pos;

	if( !bindMaster )
	{
		return vec;
	}

	idVec3	masterOrigin;
	idMat3	masterAxis;

	GetMasterPosition( masterOrigin, masterAxis );
	masterAxis.ProjectVector( vec, pos );

	return pos;
}

/*
================
idEntity::GetLocalCoordinates

Takes a vector in world coordinates and transforms it into the parent
object's local coordinates.
================
*/
idVec3 idEntity::GetLocalCoordinates( const idVec3& vec ) const
{
	idVec3	pos;

	if( !bindMaster )
	{
		return vec;
	}

	idVec3	masterOrigin;
	idMat3	masterAxis;

	GetMasterPosition( masterOrigin, masterAxis );
	masterAxis.ProjectVector( vec - masterOrigin, pos );

	return pos;
}

/*
================
idEntity::GetWorldVector

Takes a vector in the parent object's local coordinates and transforms
it into world coordinates.

Note: Does not take origin into acount.  Use getWorldCoordinate to
convert coordinates.
================
*/
idVec3 idEntity::GetWorldVector( const idVec3& vec ) const
{
	idVec3	pos;

	if( !bindMaster )
	{
		return vec;
	}

	idVec3	masterOrigin;
	idMat3	masterAxis;

	GetMasterPosition( masterOrigin, masterAxis );
	masterAxis.UnprojectVector( vec, pos );

	return pos;
}

/*
================
idEntity::GetWorldCoordinates

Takes a vector in the parent object's local coordinates and transforms
it into world coordinates.
================
*/
idVec3 idEntity::GetWorldCoordinates( const idVec3& vec ) const
{
	idVec3	pos;

	if( !bindMaster )
	{
		return vec;
	}

	idVec3	masterOrigin;
	idMat3	masterAxis;

	GetMasterPosition( masterOrigin, masterAxis );
	masterAxis.UnprojectVector( vec, pos );
	pos += masterOrigin;

	return pos;
}

/*
================
idEntity::GetMasterPosition
================
*/
bool idEntity::GetMasterPosition( idVec3& masterOrigin, idMat3& masterAxis ) const
{
	idVec3		localOrigin;
	idMat3		localAxis;
	idAnimator*	masterAnimator;

	if( bindMaster )
	{
		// if bound to a joint of an animated model
		if( bindJoint != INVALID_JOINT )
		{
			masterAnimator = bindMaster->GetAnimator();
			if( !masterAnimator )
			{
				masterOrigin = vec3_origin;
				masterAxis = mat3_identity;
				return false;
			}
			else
			{
				if( !masterAnimator->GetJointTransform( bindJoint, gameLocal.time, masterOrigin, masterAxis ) )
				{
					masterOrigin = vec3_origin;
					masterAxis = mat3_identity;
				}
				masterAxis *= bindMaster->GetUnscaledVisualAxis();
				masterOrigin = bindMaster->renderEntity.origin + masterOrigin * bindMaster->renderEntity.axis;
			}
		}
		else if( bindBody >= 0 && bindMaster->GetPhysics() )
		{
			masterOrigin = bindMaster->GetPhysics()->GetOrigin( bindBody );
			masterAxis = bindMaster->GetPhysics()->GetAxis( bindBody );
		}
		else
		{
			masterOrigin = bindMaster->renderEntity.origin;
			masterAxis = bindMaster->GetUnscaledVisualAxis();
		}
		return true;
	}
	else
	{
		masterOrigin = vec3_origin;
		masterAxis = mat3_identity;
		return false;
	}
}

/*
================
idEntity::GetWorldVelocities
================
*/
void idEntity::GetWorldVelocities( idVec3& linearVelocity, idVec3& angularVelocity ) const
{

	linearVelocity = physics->GetLinearVelocity();
	angularVelocity = physics->GetAngularVelocity();

	// The rigid adapter already samples bound COM motion in world space.
	if( bindMaster && physics->IsType( idPhysics_RigidBody::Type ) &&
		static_cast<idPhysics_RigidBody*>( physics )->UsesSunkJolt() )
	{
		return;
	}

	if( bindMaster )
	{
		idVec3 masterOrigin, masterLinearVelocity, masterAngularVelocity;
		idMat3 masterAxis;

		// get position of master
		GetMasterPosition( masterOrigin, masterAxis );

		// get master velocities
		bindMaster->GetWorldVelocities( masterLinearVelocity, masterAngularVelocity );

		// linear velocity relative to master plus master linear and angular velocity
		linearVelocity = linearVelocity * masterAxis + masterLinearVelocity +
						 masterAngularVelocity.Cross( GetPhysics()->GetOrigin() - masterOrigin );
	}
}

/*
================
idEntity::JoinTeam
================
*/
void idEntity::JoinTeam( idEntity* teammember )
{
	idEntity* ent;
	idEntity* master;
	idEntity* prev;
	idEntity* next;

	// if we're already on a team, quit it so we can join this one
	if( teamMaster && ( teamMaster != this ) )
	{
		QuitTeam();
	}

	assert( teammember );

	if( teammember == this )
	{
		teamMaster = this;
		return;
	}

	// check if our new team mate is already on a team
	master = teammember->teamMaster;
	if( !master )
	{
		// he's not on a team, so he's the new teamMaster
		master = teammember;
		teammember->teamMaster = teammember;
		teammember->teamChain = this;

		// make anyone who's bound to me part of the new team
		for( ent = teamChain; ent != NULL; ent = ent->teamChain )
		{
			ent->teamMaster = master;
		}
	}
	else
	{
		// skip past the chain members bound to the entity we're teaming up with
		prev = teammember;
		next = teammember->teamChain;
		if( bindMaster )
		{
			// if we have a bindMaster, join after any entities bound to the entity
			// we're joining
			while( next && next->IsBoundTo( teammember ) )
			{
				prev = next;
				next = next->teamChain;
			}
		}
		else
		{
			// if we're not bound to someone, then put us at the end of the team
			while( next )
			{
				prev = next;
				next = next->teamChain;
			}
		}

		// make anyone who's bound to me part of the new team and
		// also find the last member of my team
		for( ent = this; ent->teamChain != NULL; ent = ent->teamChain )
		{
			ent->teamChain->teamMaster = master;
		}

		prev->teamChain = this;
		ent->teamChain = next;
	}

	teamMaster = master;

	// reorder the active entity list
	gameLocal.sortTeamMasters = true;
}

/*
================
idEntity::QuitTeam
================
*/
void idEntity::QuitTeam()
{
	idEntity* ent;

	if( !teamMaster )
	{
		return;
	}

	// check if I'm the teamMaster
	if( teamMaster == this )
	{
		// do we have more than one teammate?
		if( !teamChain->teamChain )
		{
			// no, break up the team
			teamChain->teamMaster = NULL;
		}
		else
		{
			// yes, so make the first teammate the teamMaster
			for( ent = teamChain; ent; ent = ent->teamChain )
			{
				ent->teamMaster = teamChain;
			}
		}
	}
	else
	{
		assert( teamMaster );
		assert( teamMaster->teamChain );

		// find the previous member of the teamChain
		ent = teamMaster;
		while( ent->teamChain != this )
		{
			assert( ent->teamChain ); // this should never happen
			ent = ent->teamChain;
		}

		// remove this from the teamChain
		ent->teamChain = teamChain;

		// if no one is left on the team, break it up
		if( !teamMaster->teamChain )
		{
			teamMaster->teamMaster = NULL;
		}
	}

	teamMaster = NULL;
	teamChain = NULL;
}

/***********************************************************************

  Physics.

***********************************************************************/

/*
================
idEntity::InitDefaultPhysics
================
*/
void idEntity::InitDefaultPhysics( const idVec3& origin, const idMat3& axis, const idDeclEntityDef* def )
{
	const char* temp;
	idClipModel* clipModel = NULL;

	// check if a clipmodel key/value pair is set
	if( spawnArgs.GetString( "clipmodel", "", &temp ) )
	{
		const idStr scaledClipModel = ScaledCollisionModelName( temp );
		if( idClipModel::CheckModel( scaledClipModel.c_str() ) )
		{
			clipModel = new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( scaledClipModel.c_str() );
		}
	}

	if( !spawnArgs.GetBool( "noclipmodel", "0" ) )
	{

		// check if mins/maxs or size key/value pairs are set
		if( !clipModel )
		{
			idVec3 size;
			idBounds bounds;
			bool setClipModel = false;

			if( spawnArgs.GetVector( "mins", NULL, bounds[0] ) &&
					spawnArgs.GetVector( "maxs", NULL, bounds[1] ) )
			{
				setClipModel = true;
				if( bounds[0][0] > bounds[1][0] || bounds[0][1] > bounds[1][1] || bounds[0][2] > bounds[1][2] )
				{
					gameLocal.Error( "Invalid bounds '%s'-'%s' on entity '%s'", bounds[0].ToString(), bounds[1].ToString(), name.c_str() );
				}
			}
			else if( spawnArgs.GetVector( "size", NULL, size ) )
			{
				if( ( size.x < 0.0f ) || ( size.y < 0.0f ) || ( size.z < 0.0f ) )
				{
					gameLocal.Error( "Invalid size '%s' on entity '%s'", size.ToString(), name.c_str() );
				}
				bounds[0].Set( size.x * -0.5f, size.y * -0.5f, 0.0f );
				bounds[1].Set( size.x * 0.5f, size.y * 0.5f, size.z );
				setClipModel = true;
			}

			if( setClipModel )
			{
				if( HasModelScale() )
				{
					for( int k = 0; k < 3; k++ )
					{
						bounds[0][k] *= modelScale[k];
						bounds[1][k] *= modelScale[k];
					}
				}
				int numSides;
				idTraceModel trm;

				if( spawnArgs.GetInt( "cylinder", "0", numSides ) && numSides > 0 )
				{
					trm.SetupCylinder( bounds, numSides < 3 ? 3 : numSides );
				}
				else if( spawnArgs.GetInt( "cone", "0", numSides ) && numSides > 0 )
				{
					trm.SetupCone( bounds, numSides < 3 ? 3 : numSides );
				}
				else
				{
					trm.SetupBox( bounds );
				}
				clipModel = new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( trm );
			}
		}

		// check if the visual model can be used as collision model
		if( !clipModel )
		{
			temp = spawnArgs.GetString( "model" );
			if( ( temp != NULL ) && ( *temp != 0 ) )
			{
				const idStr scaledModel = ScaledCollisionModelName( temp );
				if( idClipModel::CheckModel( scaledModel.c_str() ) )
				{
					clipModel = new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( scaledModel.c_str() );
				}
			}
			// RB: TrenchBroom interop
			else if( def != NULL )
			{
				// if the name starts with genmodel_ it means that it was generated by exportModelsToTrenchBroom
				// and we have a special entityDef for it in base/def/_tb_models.def
				if( idStr::Icmpn( name.c_str(), "genmodel_", 9 ) == 0 )
				{
					// grab the model key from the definition instead
					temp = def->dict.GetString( "model" );
					if( ( temp != NULL ) && ( *temp != 0 ) )
					{
						const idStr scaledModel = ScaledCollisionModelName( temp );
						if( idClipModel::CheckModel( scaledModel.c_str() ) )
						{
							clipModel = new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( scaledModel.c_str() );
						}
					}
				}
			}
			// RB end
		}
	}

	defaultPhysicsObj.SetSelf( this );
	defaultPhysicsObj.SetClipModel( clipModel, 1.0f );
	defaultPhysicsObj.SetOrigin( origin );
	defaultPhysicsObj.SetAxis( axis );

	physics = &defaultPhysicsObj;
}

/*
================
idEntity::SetPhysics
================
*/
void idEntity::SetPhysics( idPhysics* phys )
{
	// clear any contacts the current physics object has
	if( physics )
	{
		physics->ClearContacts();
	}
	// set new physics object or set the default physics if NULL
	if( phys != NULL )
	{
		defaultPhysicsObj.SetClipModel( NULL, 1.0f );
		physics = phys;
		physics->Activate();
	}
	else
	{
		physics = &defaultPhysicsObj;
	}
	physics->UpdateTime( gameLocal.time );
	physics->SetMaster( bindMaster, fl.bindOrientated );
	SJ_EntityClipsChanged( this );
}

/*
================
idEntity::RestorePhysics
================
*/
void idEntity::RestorePhysics( idPhysics* phys )
{
	assert( phys != NULL );
	// restore physics pointer
	physics = phys;
	SJ_EntityClipsChanged( this );
}

/*
================
idEntity::GetPhysics
================
*/
idPhysics* idEntity::GetPhysics() const
{
	return physics;
}

/*
================
idEntity::RunPhysics
================
*/
bool idEntity::RunPhysics()
{
	return RunPhysicsRange( gameLocal.previousTime, gameLocal.time );
}

/*
================
idEntity::RunPhysicsRange
================
*/
bool idEntity::RunPhysicsRange( int startTime, int endTime )
{
	int			i, reachedTime;
	idEntity* 	part = NULL, *blockedPart = NULL, *blockingEntity = NULL;
	trace_t		results;
	bool		moved;

	// don't run physics if not enabled
	if( !( thinkFlags & TH_PHYSICS ) )
	{
		// however do update any animation controllers
		if( UpdateAnimationControllers() )
		{
			BecomeActive( TH_ANIMATE );
		}
		return false;
	}

	// if this entity is a team slave don't do anything because the team master will handle everything
	if( teamMaster && teamMaster != this )
	{
		return false;
	}

	const bool isDefaultStep = ( startTime == gameLocal.previousTime && endTime == gameLocal.time );
	const int stepMs = isDefaultStep ? GetPhysicsTimeStep() : Max( 1, endTime - startTime );

	gameLocal.push.InitSavingPushedEntityPositions();
	blockedPart = NULL;

	// save the physics state of the whole team and disable the team for collision detection
	for( part = this; part != NULL; part = part->teamChain )
	{
		if( part->physics )
		{
			if( !part->fl.solidForTeam )
			{
				part->physics->DisableClip();
			}
			part->physics->SaveState();
		}
	}

	// move the whole team
	for( part = this; part != NULL; part = part->teamChain )
	{

		if( part->physics )
		{

			// run physics
			moved = part->physics->Evaluate( stepMs, endTime );

			// check if the object is blocked
			blockingEntity = part->physics->GetBlockingEntity();
			if( blockingEntity )
			{
				blockedPart = part;
				break;
			}

			// if moved or forced to update the visual position and orientation from the physics
			if( moved || part->fl.forcePhysicsUpdate )
			{
				part->UpdateFromPhysics( false );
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
	for( part = this; part != NULL; part = part->teamChain )
	{
		if( part->physics )
		{
			if( !part->fl.solidForTeam )
			{
				part->physics->EnableClip();
			}
		}
	}

	// if one of the team entities is a pusher and blocked
	if( blockedPart )
	{
		// move the parts back to the previous position
		for( part = this; part != blockedPart; part = part->teamChain )
		{

			if( part->physics )
			{

				// restore the physics state
				part->physics->RestoreState();

				// move back the visual position and orientation
				part->UpdateFromPhysics( true );
			}
		}
		for( part = this; part != NULL; part = part->teamChain )
		{
			if( part->physics )
			{
				// update the physics time without moving
				part->physics->UpdateTime( endTime );
			}
		}

		// restore the positions of any pushed entities
		gameLocal.push.RestorePushedEntityPositions();

		if( common->IsClient() )
		{
			return false;
		}

		// if the master pusher has a "blocked" function, call it
		Signal( SIG_BLOCKED );
		ProcessEvent( &EV_TeamBlocked, blockedPart, blockingEntity );
		// call the blocked function on the blocked part
		blockedPart->ProcessEvent( &EV_PartBlocked, blockingEntity );
		return false;
	}

	// This is to hack around an issue when reloading a game saved on certain movers would
	// eject the player randomly through the world due to the first couple of frames imparting
	// large pushVelocities.
	const bool useAbnormalVelocityHack = ( idStr::Cmp( name, "houndola" ) == 0 );

	// Disable motion blur if this object pushes the local player
	renderEntity.skipMotionBlur = false;

	// set pushed
	const int pushDeltaMs = isDefaultStep ? ( endTime - startTime ) : stepMs;
	for( i = 0; i < gameLocal.push.GetNumPushedEntities(); i++ )
	{
		idEntity* ent = gameLocal.push.GetPushedEntity( i );
		if( ent->physics->IsType( idPhysics_Player::Type ) )
		{
			if( gameLocal.GetLocalClientNum() == ent->entityNumber )
			{
				renderEntity.skipMotionBlur = true;
			}
			if( useAbnormalVelocityHack )
			{
				idPhysics_Player* physics = static_cast< idPhysics_Player* >( ent->physics );
				physics->SetPushedWithAbnormalVelocityHack( stepMs );
			}
			else
			{
				ent->physics->SetPushed( pushDeltaMs );
			}
		}
		else
		{
			ent->physics->SetPushed( pushDeltaMs );
		}
	}

	// Propogate skipMotionBlur to all team members
	for( part = this; part != NULL; part = part->teamChain )
	{
		part->renderEntity.skipMotionBlur = renderEntity.skipMotionBlur;
	}

	if( common->IsClient() )
	{
		return true;
	}

	// post reached event if the current time is at or past the end point of the motion
	for( part = this; part != NULL; part = part->teamChain )
	{

		if( part->physics )
		{

			reachedTime = part->physics->GetLinearEndTime();
			if( startTime < reachedTime && endTime >= reachedTime )
			{
				part->ProcessEvent( &EV_ReachedPos );
			}
			reachedTime = part->physics->GetAngularEndTime();
			if( startTime < reachedTime && endTime >= reachedTime )
			{
				part->ProcessEvent( &EV_ReachedAng );
			}
		}
	}

	return true;
}

/*
================
idEntity::InterpolatePhysics
================
*/
void idEntity::InterpolatePhysics( const float fraction )
{

	int			i, startTime, endTime;
	idEntity* 	part = NULL, *blockedPart = NULL, *blockingEntity = NULL;
	trace_t		results;
	bool		moved;

	// don't run physics if not enabled
	if( !( thinkFlags & TH_PHYSICS ) )
	{
		// however do update any animation controllers
		if( UpdateAnimationControllers() )
		{
			BecomeActive( TH_ANIMATE );
		}
		return;
	}
	// if this entity is a team slave, we still need to interpolate it's current position from the snapshot.
	// The team master probably depends on the current physics state, and may be unaware of prev/next or interpolation.
	if( teamMaster && teamMaster != this )
	{
		if( physics != NULL && useClientInterpolation )
		{
			if( physics->Interpolate( fraction ) )
			{
				UpdateFromPhysics( false );
			}
		}
		return;
	}

	startTime = gameLocal.previousTime;
	endTime = gameLocal.time;

	gameLocal.push.InitSavingPushedEntityPositions();
	blockedPart = NULL;

	// save the physics state of the whole team and disable the team for collision detection
	for( part = this; part != NULL; part = part->teamChain )
	{
		if( part->physics )
		{
			if( !part->fl.solidForTeam )
			{
				part->physics->DisableClip();
			}
			part->physics->SaveState();
		}
	}

	// move the whole team
	for( part = this; part != NULL; part = part->teamChain )
	{

		if( part->physics )
		{

			// run physics
			moved = part->physics->Evaluate( GetPhysicsTimeStep(), endTime );

			// check if the object is blocked
			blockingEntity = part->physics->GetBlockingEntity();
			if( blockingEntity )
			{
				blockedPart = part;
				break;
			}

			// if moved or forced to update the visual position and orientation from the physics
			if( moved || part->fl.forcePhysicsUpdate )
			{
				part->UpdateFromPhysics( false );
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
	for( part = this; part != NULL; part = part->teamChain )
	{
		if( part->physics )
		{
			if( !part->fl.solidForTeam )
			{
				part->physics->EnableClip();
			}
		}
	}

	// if one of the team entities is a pusher and blocked
	if( blockedPart )
	{
		// move the parts back to the previous position
		for( part = this; part != blockedPart; part = part->teamChain )
		{

			if( part->physics )
			{

				// restore the physics state
				part->physics->RestoreState();

				// move back the visual position and orientation
				part->UpdateFromPhysics( true );
			}
		}
		for( part = this; part != NULL; part = part->teamChain )
		{
			if( part->physics )
			{
				// update the physics time without moving
				part->physics->UpdateTime( endTime );
			}
		}

		// restore the positions of any pushed entities
		gameLocal.push.RestorePushedEntityPositions();
	}

	// set pushed
	for( i = 0; i < gameLocal.push.GetNumPushedEntities(); i++ )
	{
		idEntity* ent = gameLocal.push.GetPushedEntity( i );
		ent->physics->SetPushed( GetPhysicsTimeStep() );
	}

	if( physics && useClientInterpolation )
	{
		if( physics->Interpolate( fraction ) )
		{
			UpdateFromPhysics( false );
		}
	}
}

/*
================
idEntity::InterpolatePhysicsOnly
================
*/
void idEntity::InterpolatePhysicsOnly( const float fraction, bool updateTeam )
{
	if( physics && useClientInterpolation )
	{
		if( physics->Interpolate( fraction ) )
		{
			UpdateFromPhysics( false );
		}
	}

	if( updateTeam )
	{

		int endTime = gameLocal.time;

		// move the whole team
		for( idEntity* part = this; part != NULL; part = part->teamChain )
		{

			if( part->physics && part != this )
			{

				// run physics
				bool moved = part->physics->Evaluate( GetPhysicsTimeStep(), endTime );

				// if moved or forced to update the visual position and orientation from the physics
				if( moved || part->fl.forcePhysicsUpdate )
				{
					part->UpdateFromPhysics( false );
				}

				// update any animation controllers here so an entity bound
				// to a joint of this entity gets the correct position
				if( part->UpdateAnimationControllers() )
				{
					part->BecomeActive( TH_ANIMATE );
				}
			}
		}
	}
}

/*
================
idEntity::UpdateFromPhysics
================
*/
void idEntity::UpdateFromPhysics( bool moveBack )
{

	if( IsType( idActor::Type ) )
	{
		idActor* actor = static_cast<idActor*>( this );

		// set master delta angles for actors
		if( GetBindMaster() )
		{
			idAngles delta = actor->GetDeltaViewAngles();
			if( moveBack )
			{
				delta.yaw -= static_cast<idPhysics_Actor*>( physics )->GetMasterDeltaYaw();
			}
			else
			{
				delta.yaw += static_cast<idPhysics_Actor*>( physics )->GetMasterDeltaYaw();
			}
			actor->SetDeltaViewAngles( delta );
		}
	}

	UpdateVisuals();
}

/*
================
idEntity::GetPhysicsTimeStep
================
*/
int idEntity::GetPhysicsTimeStep() const
{
	return gameLocal.time - gameLocal.previousTime;
}

/*
================
idEntity::SetOrigin
================
*/
void idEntity::SetOrigin( const idVec3& org )
{

	GetPhysics()->SetOrigin( org );

	UpdateVisuals();
}

/*
================
idEntity::SetAxis
================
*/
void idEntity::SetAxis( const idMat3& axis )
{

	if( GetPhysics()->IsType( idPhysics_Actor::Type ) )
	{
		static_cast<idActor*>( this )->viewAxis = axis;
	}
	else
	{
		GetPhysics()->SetAxis( axis );
	}

	UpdateVisuals();
}

/*
================
idEntity::SetAngles
================
*/
void idEntity::SetAngles( const idAngles& ang )
{
	SetAxis( ang.ToMat3() );
}

/*
================
idEntity::GetFloorPos
================
*/
bool idEntity::GetFloorPos( float max_dist, idVec3& floorpos ) const
{
	trace_t result;

	if( !GetPhysics()->HasGroundContacts() )
	{
		GetPhysics()->ClipTranslation( result, GetPhysics()->GetGravityNormal() * max_dist, NULL );
		if( result.fraction < 1.0f )
		{
			floorpos = result.endpos;
			return true;
		}
		else
		{
			floorpos = GetPhysics()->GetOrigin();
			return false;
		}
	}
	else
	{
		floorpos = GetPhysics()->GetOrigin();
		return true;
	}
}

/*
================
idEntity::GetPhysicsToVisualTransform
================
*/
bool idEntity::GetPhysicsToVisualTransform( idVec3& origin, idMat3& axis )
{
	return false;
}

/*
================
idEntity::GetPhysicsToSoundTransform
================
*/
bool idEntity::GetPhysicsToSoundTransform( idVec3& origin, idMat3& axis )
{
	// by default play the sound at the center of the bounding box of the first clip model
	if( GetPhysics()->GetNumClipModels() > 0 )
	{
		origin = GetPhysics()->GetBounds().GetCenter();
		axis = GetPhysics()->GetAxis();	//puncho - R-E6-34: the bounds are model space, so the centre turns with the entity
		return true;
	}
	return false;
}

/*
================
idEntity::Collide
================
*/
bool idEntity::Collide( const trace_t& collision, const idVec3& velocity )
{
	// this entity collides with collision.c.entityNum
	return false;
}

/*
================
idEntity::GetImpactInfo
================
*/
void idEntity::GetImpactInfo( idEntity* ent, int id, const idVec3& point, impactInfo_t* info )
{
	GetPhysics()->GetImpactInfo( id, point, info );
}

/*
================
idEntity::ApplyImpulse
================
*/
void idEntity::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	GetPhysics()->ApplyImpulse( id, point, impulse );
}

/*
================
idEntity::AddForce
================
*/
void idEntity::AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force )
{
	GetPhysics()->AddForce( id, point, force );
}

/*
================
idEntity::ActivatePhysics
================
*/
void idEntity::ActivatePhysics( idEntity* ent )
{
	GetPhysics()->Activate();
}

/*
================
idEntity::IsAtRest
================
*/
bool idEntity::IsAtRest() const
{
	return GetPhysics()->IsAtRest();
}

/*
================
idEntity::GetRestStartTime
================
*/
int idEntity::GetRestStartTime() const
{
	return GetPhysics()->GetRestStartTime();
}

/*
================
idEntity::AddContactEntity
================
*/
void idEntity::AddContactEntity( idEntity* ent )
{
	GetPhysics()->AddContactEntity( ent );
}

/*
================
idEntity::RemoveContactEntity
================
*/
void idEntity::RemoveContactEntity( idEntity* ent )
{
	GetPhysics()->RemoveContactEntity( ent );
}



/***********************************************************************

	Damage

***********************************************************************/

//puncho start - MP-C7 (plans/phase1/02-FIXES.md P0-M2)
/*
============
idEntity::MayDamageHere

A client's own projectiles, beams and splash run on the client (net_skip_replication), and so do KillBox and the
grabber. Damage on the client's copy of a monster or a breakable would kill it and fire its targets where the server
never did, so every such site asks this first. A head is an idAFAttachment whose Damage passes to its body.
============
*/
bool idEntity::MayDamageHere( const idEntity* victim )
{
	if( !common->IsClient() )
	{
		return true;
	}
	if( victim != NULL && victim->IsType( idAFAttachment::Type ) && static_cast< const idAFAttachment* >( victim )->GetBody() != NULL )
	{
		victim = static_cast< const idAFAttachment* >( victim )->GetBody();
	}
	return victim != NULL && victim->IsType( idPlayer::Type );
}
//puncho end

/*
============
idEntity::CanDamage

Returns true if the inflictor can directly damage the target.  Used for
explosions and melee attacks.
============
*/
bool idEntity::CanDamage( const idVec3& origin, idVec3& damagePoint ) const
{
	idVec3 	dest;
	trace_t	tr;
	idVec3 	midpoint;

	// use the midpoint of the bounds instead of the origin, because
	// bmodels may have their origin at 0,0,0
	midpoint = ( GetPhysics()->GetAbsBounds()[0] + GetPhysics()->GetAbsBounds()[1] ) * 0.5;

	dest = midpoint;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	// this should probably check in the plane of projection, rather than in world coordinate
	dest = midpoint;
	dest[0] += 15.0;
	dest[1] += 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	dest = midpoint;
	dest[0] += 15.0;
	dest[1] -= 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	dest = midpoint;
	dest[0] -= 15.0;
	dest[1] += 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	dest = midpoint;
	dest[0] -= 15.0;
	dest[1] -= 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	dest = midpoint;
	dest[2] += 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	dest = midpoint;
	dest[2] -= 15.0;
	gameLocal.clip.TracePoint( tr, origin, dest, MASK_SOLID, NULL );
	if( tr.fraction == 1.0 || ( gameLocal.GetTraceEntity( tr ) == this ) )
	{
		damagePoint = tr.endpos;
		return true;
	}

	return false;
}

/*
================
idEntity::DamageFeedback

callback function for when another entity received damage from this entity.  damage can be adjusted and returned to the caller.
================
*/
void idEntity::DamageFeedback( idEntity* victim, idEntity* inflictor, int& damage )
{
	// implemented in subclasses
}

/*
============
Damage

this		entity that is being damaged
inflictor	entity that is causing the damage
attacker	entity that caused the inflictor to damage targ
	example: this=monster, inflictor=rocket, attacker=player

dir			direction of the attack for knockback in global space
point		point at which the damage is being inflicted, used for headshots
damage		amount of damage being inflicted

inflictor, attacker, dir, and point can be NULL for environmental effects

============
*/
void idEntity::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir,
					   const char* damageDefName, const float damageScale, const int location )
{
	if( !fl.takedamage )
	{
		return;
	}

	SetTimeState ts( timeGroup );

	if( !inflictor )
	{
		inflictor = gameLocal.world;
	}

	if( !attacker )
	{
		attacker = gameLocal.world;
	}

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName );
	if( damageDef == NULL )
	{
		gameLocal.Error( "Unknown damageDef '%s'\n", damageDefName );
		return;
	}

	int	damage = damageDef->GetInt( "damage" );

	// inform the attacker that they hit someone
	attacker->DamageFeedback( this, inflictor, damage );
	if( damage )
	{
		// do the damage
		health -= damage;
		if( health <= 0 )
		{
			if( health < -999 )
			{
				health = -999;
			}

			Killed( inflictor, attacker, damage, dir, location );
		}
		else
		{
			Pain( inflictor, attacker, damage, dir, location );
		}
	}
}

/*
================
idEntity::AddDamageEffect
================
*/
void idEntity::AddDamageEffect( const trace_t& collision, const idVec3& velocity, const char* damageDefName )
{
	const char* sound, *decal;

	const idDeclEntityDef* def = gameLocal.FindEntityDef( damageDefName, false );
	if( def == NULL )
	{
		return;
	}

	const surfTypes_t surfType = ( collision.c.material != NULL ) ? collision.c.material->GetSurfaceType() : SURFTYPE_NONE;
	const bool isRicochet = ( collision.c.material != NULL ) && ( ( collision.c.material->GetSurfaceFlags() & SURF_RICOCHET ) != 0 );

	// start impact sound based on material type (with SURF_RICOCHET + legacySurfType fallback)
	sound = "";
	if( isRicochet )
	{
		sound = spawnArgs.GetString( "snd_ricochet" );
		if( *sound == '\0' )
		{
			sound = def->dict.GetString( "snd_ricochet" );
		}
	}
	if( *sound == '\0' )
	{
		sound = gameLocal.GetSurfaceTypeString( spawnArgs, def->dict, "snd_", surfType );
	}
	if( *sound != '\0' )
	{
		StartSoundShader( declManager->FindSound( sound ), SND_CHANNEL_BODY, 0, false, NULL );
	}

	if( g_decals.GetBool() )
	{
		// place a wound overlay on the model
		decal = gameLocal.RandomSurfaceTypePrefix( spawnArgs, def->dict, "mtr_wound_", surfType );
		if( *decal != '\0' )
		{
			idVec3 dir = velocity;
			dir.Normalize();
			ProjectOverlay( collision.c.point, dir, 20.0f, decal );
		}
	}
}

/*
============
idEntity::Pain

Called whenever an entity recieves damage.  Returns whether the entity responds to the pain.
This is a virtual function that subclasses are expected to implement.
============
*/
bool idEntity::Pain( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	return false;
}

/*
============
idEntity::Killed

Called whenever an entity's health is reduced to 0 or less.
This is a virtual function that subclasses are expected to implement.
============
*/
void idEntity::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
}
