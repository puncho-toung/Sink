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
#include <cmath>


/*
===============================================================================

  idMultiModelAF

===============================================================================
*/

CLASS_DECLARATION( idEntity, idMultiModelAF )
END_CLASS

/*
================
idMultiModelAF::Spawn
================
*/
void idMultiModelAF::Spawn()
{
	physicsObj.SetSelf( this );
}

/*
================
idMultiModelAF::~idMultiModelAF
================
*/
idMultiModelAF::~idMultiModelAF()
{
	int i;

	for( i = 0; i < modelDefHandles.Num(); i++ )
	{
		if( modelDefHandles[i] != -1 )
		{
			gameRenderWorld->FreeEntityDef( modelDefHandles[i] );
			modelDefHandles[i] = -1;
		}
	}
}

/*
================
idMultiModelAF::SetModelForId
================
*/
void idMultiModelAF::SetModelForId( int id, const idStr& modelName )
{
	modelHandles.AssureSize( id + 1, NULL );
	modelDefHandles.AssureSize( id + 1, -1 );
	modelHandles[id] = renderModelManager->FindModel( modelName );
}

/*
================
idMultiModelAF::Present
================
*/
void idMultiModelAF::Present()
{
	int i;

	// don't present to the renderer if the entity hasn't changed
	if( !( GetThinkFlags() & TH_UPDATEVISUALS ) )
	{
		return;
	}
	BecomeInactive( TH_UPDATEVISUALS );

	for( i = 0; i < modelHandles.Num(); i++ )
	{

		if( !modelHandles[i] )
		{
			continue;
		}

		renderEntity.origin = physicsObj.GetOrigin( i );
		renderEntity.axis = physicsObj.GetAxis( i );
		renderEntity.hModel = modelHandles[i];
		renderEntity.bodyId = i;

		// add to refresh list
		if( modelDefHandles[i] == -1 )
		{
			modelDefHandles[i] = gameRenderWorld->AddEntityDef( &renderEntity );
		}
		else
		{
			gameRenderWorld->UpdateEntityDef( modelDefHandles[i], &renderEntity );
		}
	}
}

/*
================
idMultiModelAF::Think
================
*/
void idMultiModelAF::Think()
{
	RunPhysics();
	Present();
}


/*
===============================================================================

  idChain

===============================================================================
*/

CLASS_DECLARATION( idMultiModelAF, idChain )
END_CLASS

/*
================
idChain::BuildChain

  builds a chain hanging down from the ceiling
  the highest link is a child of the link below it etc.
  this allows an object to be attached to multiple chains while keeping a single tree structure
================
*/
void idChain::BuildChain( const idStr& name, const idVec3& origin, float linkLength, float linkWidth, float density, int numLinks, bool bindToWorld )
{
	int i;
	float halfLinkLength = linkLength * 0.5f;
	idTraceModel trm;
	idClipModel* clip;
	idAFBody* body, *lastBody;
	idAFConstraint_BallAndSocketJoint* bsj;
	idAFConstraint_UniversalJoint* uj;
	idVec3 org;

	// create a trace model
	trm = idTraceModel( linkLength, linkWidth );
	trm.Translate( -trm.offset );

	org = origin - idVec3( 0, 0, halfLinkLength );

	lastBody = NULL;
	for( i = 0; i < numLinks; i++ )
	{

		// add body
		clip = new( TAG_PHYSICS_CLIP_AF ) idClipModel( trm );
		clip->SetContents( CONTENTS_SOLID );
		clip->Link( gameLocal.clip, this, 0, org, mat3_identity );
		body = new( TAG_PHYSICS_AF ) idAFBody( name + idStr( i ), clip, density );
		physicsObj.AddBody( body );

		// visual model for body
		SetModelForId( physicsObj.GetBodyId( body ), spawnArgs.GetString( "model" ) );

		// add constraint
		if( bindToWorld )
		{
			if( !lastBody )
			{
				uj = new( TAG_PHYSICS_AF ) idAFConstraint_UniversalJoint( name + idStr( i ), body, lastBody );
				uj->SetShafts( idVec3( 0, 0, -1 ), idVec3( 0, 0, 1 ) );
				//uj->SetConeLimit( idVec3( 0, 0, -1 ), 30.0f );
				//uj->SetPyramidLimit( idVec3( 0, 0, -1 ), idVec3( 1, 0, 0 ), 90.0f, 30.0f );
			}
			else
			{
				uj = new( TAG_PHYSICS_AF ) idAFConstraint_UniversalJoint( name + idStr( i ), lastBody, body );
				uj->SetShafts( idVec3( 0, 0, 1 ), idVec3( 0, 0, -1 ) );
				//uj->SetConeLimit( idVec3( 0, 0, 1 ), 30.0f );
			}
			uj->SetAnchor( org + idVec3( 0, 0, halfLinkLength ) );
			uj->SetFriction( 0.9f );
			physicsObj.AddConstraint( uj );
		}
		else
		{
			if( lastBody )
			{
				bsj = new( TAG_PHYSICS_AF ) idAFConstraint_BallAndSocketJoint( "joint" + idStr( i ), lastBody, body );
				bsj->SetAnchor( org + idVec3( 0, 0, halfLinkLength ) );
				bsj->SetConeLimit( idVec3( 0, 0, 1 ), 60.0f, idVec3( 0, 0, 1 ) );
				physicsObj.AddConstraint( bsj );
			}
		}

		org[2] -= linkLength;

		lastBody = body;
	}
}

/*
================
idChain::Spawn
================
*/
void idChain::Spawn()
{
	int numLinks;
	float length, linkLength, linkWidth, density;
	bool drop;
	idVec3 origin;

	spawnArgs.GetBool( "drop", "0", drop );
	spawnArgs.GetInt( "links", "3", numLinks );
	spawnArgs.GetFloat( "length", idStr( numLinks * 32.0f ), length );
	spawnArgs.GetFloat( "width", "8", linkWidth );
	spawnArgs.GetFloat( "density", "0.2", density );
	linkLength = length / numLinks;
	origin = GetPhysics()->GetOrigin();

	// initialize physics
	physicsObj.SetSelf( this );
	physicsObj.SetGravity( gameLocal.GetGravity() );
	physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY );
	SetPhysics( &physicsObj );

	BuildChain( "link", origin, linkLength, linkWidth, density, numLinks, !drop );
}

/*
===============================================================================

  idAFAttachment

===============================================================================
*/

CLASS_DECLARATION( idAnimatedEntity, idAFAttachment )
END_CLASS

/*
=====================
idAFAttachment::idAFAttachment
=====================
*/
idAFAttachment::idAFAttachment()
{
	body			= NULL;
	combatModel		= NULL;
	idleAnim		= 0;
	attachJoint		= INVALID_JOINT;
}

/*
=====================
idAFAttachment::~idAFAttachment
=====================
*/
idAFAttachment::~idAFAttachment()
{

	StopSound( SND_CHANNEL_ANY, false );

	delete combatModel;
	combatModel = NULL;
}

/*
=====================
idAFAttachment::Spawn
=====================
*/
void idAFAttachment::Spawn()
{
	idleAnim = animator.GetAnim( "idle" );
}

/*
=====================
idAFAttachment::SetBody
=====================
*/
void idAFAttachment::SetBody( idEntity* bodyEnt, const char* model, jointHandle_t attachJoint )
{
	bool bleed;

	body = bodyEnt;
	this->attachJoint = attachJoint;
	SetModel( model );
	fl.takedamage = true;

	bleed = body->spawnArgs.GetBool( "bleed" );
	spawnArgs.SetBool( "bleed", bleed );
}

/*
=====================
idAFAttachment::ClearBody
=====================
*/
void idAFAttachment::ClearBody()
{
	body = NULL;
	attachJoint = INVALID_JOINT;
	Hide();
}

/*
=====================
idAFAttachment::GetBody
=====================
*/
idEntity* idAFAttachment::GetBody() const
{
	return body;
}

/*
================
idAFAttachment::Save

archive object for savegame file
================
*/
void idAFAttachment::Save( idSaveGame* savefile ) const
{
	savefile->WriteObject( body );
	savefile->WriteInt( idleAnim );
	savefile->WriteJoint( attachJoint );
}

/*
================
idAFAttachment::Restore

unarchives object from save game file
================
*/
void idAFAttachment::Restore( idRestoreGame* savefile )
{
	savefile->ReadObject( reinterpret_cast<idClass*&>( body ) );
	savefile->ReadInt( idleAnim );
	savefile->ReadJoint( attachJoint );

	SetCombatModel();
	LinkCombat();
}

/*
================
idAFAttachment::Hide
================
*/
void idAFAttachment::Hide()
{
	idEntity::Hide();
	UnlinkCombat();
}

/*
================
idAFAttachment::Show
================
*/
void idAFAttachment::Show()
{
	idEntity::Show();
	LinkCombat();
}

/*
============
idAFAttachment::Damage

Pass damage to body at the bindjoint
============
*/
void idAFAttachment::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir,
							 const char* damageDefName, const float damageScale, const int location )
{

	if( body )
	{
		body->Damage( inflictor, attacker, dir, damageDefName, damageScale, attachJoint );
	}
}

/*
================
idAFAttachment::AddDamageEffect
================
*/
void idAFAttachment::AddDamageEffect( const trace_t& collision, const idVec3& velocity, const char* damageDefName )
{
	if( body )
	{
		trace_t c = collision;
		c.c.id = JOINT_HANDLE_TO_CLIPMODEL_ID( attachJoint );
		body->AddDamageEffect( c, velocity, damageDefName );
	}
}

/*
================
idAFAttachment::GetImpactInfo
================
*/
void idAFAttachment::GetImpactInfo( idEntity* ent, int id, const idVec3& point, impactInfo_t* info )
{
	if( body )
	{
		body->GetImpactInfo( ent, JOINT_HANDLE_TO_CLIPMODEL_ID( attachJoint ), point, info );
	}
	else
	{
		idEntity::GetImpactInfo( ent, id, point, info );
	}
}

/*
================
idAFAttachment::ApplyImpulse
================
*/
void idAFAttachment::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	if( body )
	{
		body->ApplyImpulse( ent, JOINT_HANDLE_TO_CLIPMODEL_ID( attachJoint ), point, impulse );
	}
	else
	{
		idEntity::ApplyImpulse( ent, id, point, impulse );
	}
}

/*
================
idAFAttachment::AddForce
================
*/
void idAFAttachment::AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force )
{
	if( body )
	{
		body->AddForce( ent, JOINT_HANDLE_TO_CLIPMODEL_ID( attachJoint ), point, force );
	}
	else
	{
		idEntity::AddForce( ent, id, point, force );
	}
}

/*
================
idAFAttachment::PlayIdleAnim
================
*/
void idAFAttachment::PlayIdleAnim( int blendTime )
{
	if( idleAnim && ( idleAnim != animator.CurrentAnim( ANIMCHANNEL_ALL )->AnimNum() ) )
	{
		animator.CycleAnim( ANIMCHANNEL_ALL, idleAnim, gameLocal.time, blendTime );
	}
}

/*
================
idAfAttachment::Think
================
*/
void idAFAttachment::Think()
{
	idAnimatedEntity::Think();
	if( GetThinkFlags() & TH_UPDATEPARTICLES )
	{
		UpdateDamageEffects();
	}
}

/*
================
idAFAttachment::SetCombatModel
================
*/
void idAFAttachment::SetCombatModel()
{
	if( combatModel )
	{
		combatModel->Unlink();
		combatModel->LoadModel( modelDefHandle );
	}
	else
	{
		combatModel = new( TAG_PHYSICS_CLIP_AF ) idClipModel( modelDefHandle );
	}
	combatModel->SetOwner( body );
}

/*
================
idAFAttachment::GetCombatModel
================
*/
idClipModel* idAFAttachment::GetCombatModel() const
{
	return combatModel;
}

/*
================
idAFAttachment::LinkCombat
================
*/
void idAFAttachment::LinkCombat()
{
	if( fl.hidden )
	{
		return;
	}

	if( combatModel )
	{
		// a combat model is the render model: without a render entity it names nothing to collide with, and idClip would
		// take it for the world model ( idClipModel::Handle )
		if( modelDefHandle == -1 )
		{
			combatModel->Unlink();
		}
		else
		{
			combatModel->Link( gameLocal.clip, this, 0, renderEntity.origin, renderEntity.axis, modelDefHandle );
		}
	}
}

/*
================
idAFAttachment::UnlinkCombat
================
*/
void idAFAttachment::UnlinkCombat()
{
	if( combatModel )
	{
		combatModel->Unlink();
	}
}


/*
===============================================================================

  idAFEntity_Base

===============================================================================
*/

const idEventDef EV_SetConstraintPosition( "SetConstraintPosition", "sv" );

CLASS_DECLARATION( idAnimatedEntity, idAFEntity_Base )
EVENT( EV_SetConstraintPosition,	idAFEntity_Base::Event_SetConstraintPosition )
END_CLASS

static const float BOUNCE_SOUND_MIN_VELOCITY	= 80.0f;
static const float BOUNCE_SOUND_MAX_VELOCITY	= 200.0f;

/*
================
idAFEntity_Base::idAFEntity_Base
================
*/
idAFEntity_Base::idAFEntity_Base()
{
	combatModel = NULL;
	combatModelContents = 0;
	nextSoundTime = 0;
	clientAFPoseDirty = false;
	clientAFSnapSeeded = false;
	clientAFClipSolid = false;
	spawnOrigin.Zero();
	spawnAxis.Identity();
}

/*
================
idAFEntity_Base::~idAFEntity_Base
================
*/
idAFEntity_Base::~idAFEntity_Base()
{
	delete combatModel;
	combatModel = NULL;
}

/*
================
idAFEntity_Base::Save
================
*/
void idAFEntity_Base::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( combatModelContents );
	savefile->WriteClipModel( combatModel );
	savefile->WriteVec3( spawnOrigin );
	savefile->WriteMat3( spawnAxis );
	savefile->WriteInt( nextSoundTime );
	af.Save( savefile );
}

/*
================
idAFEntity_Base::Restore
================
*/
void idAFEntity_Base::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( combatModelContents );
	savefile->ReadClipModel( combatModel );
	savefile->ReadVec3( spawnOrigin );
	savefile->ReadMat3( spawnAxis );
	savefile->ReadInt( nextSoundTime );

	af.Restore( savefile );
	clientAFPoseDirty = false;
	clientAFSnapSeeded = false;
	clientAFClipSolid = false;

	if( af.IsActive() && animator.ModelHandle() )
	{
		animator.GetBounds( gameLocal.time, renderEntity.bounds );
		if( modelDefHandle != -1 )
		{
			gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
		}
		if( xrayEntityHandle != -1 )
		{
			xrayEntity.bounds = renderEntity.bounds;
			gameRenderWorld->UpdateEntityDef( xrayEntityHandle, &xrayEntity );
		}
	}

	LinkCombat();
}

/*
================
idAFEntity_Base::Spawn
================
*/
void idAFEntity_Base::Spawn()
{
	spawnOrigin = GetPhysics()->GetOrigin();
	spawnAxis = GetPhysics()->GetAxis();
	nextSoundTime = 0;
	if( !IsType( idActor::Type ) && !spawnArgs.FindKey( "networkSync" ) )
	{
		fl.networkSync = true;
	}
}

/*
================
idAFEntity_Base::LoadAF
================
*/
bool idAFEntity_Base::LoadAF()
{
	idStr fileName;

	if( !spawnArgs.GetString( "articulatedFigure", "*unknown*", fileName ) )
	{
		return false;
	}

	af.SetAnimator( GetAnimator() );
	if( !af.Load( this, fileName ) )
	{
		gameLocal.Error( "idAFEntity_Base::LoadAF: Couldn't load af file '%s' on entity '%s'", fileName.c_str(), name.c_str() );
	}
	float mass = spawnArgs.GetFloat( "mass", "-1" );
	if( mass > 0.0f )
	{
		af.GetPhysics()->SetMass( mass );
	}

	af.GetPhysics()->Rotate( spawnAxis.ToRotation() );
	af.GetPhysics()->Translate( spawnOrigin );

	LoadState( spawnArgs );

	af.Start();

	af.UpdateAnimation();
	animator.CreateFrame( gameLocal.time, true );
	UpdateVisuals();

	return true;
}

/*
================
idAFEntity_Base::GetAFNumBodies
================
*/
int idAFEntity_Base::GetAFNumBodies() const
{
	return af.GetNumBodies();
}

/*
================
idAFEntity_Base::GetAFBodyOrigin
================
*/
const idVec3& idAFEntity_Base::GetAFBodyOrigin( int id ) const
{
	return af.GetBodyOrigin( id );
}

/*
================
idAFEntity_Base::GetAFBodyAxis
================
*/
const idMat3& idAFEntity_Base::GetAFBodyAxis( int id ) const
{
	return af.GetBodyAxis( id );
}

/*
================
idAFEntity_Base::UpdateAFAnimationFromSJ
================
*/
void idAFEntity_Base::UpdateAFAnimationFromSJ()
{
	af.UpdateAnimation();
}

/*
================
idAFEntity_Base::WithdrawAFClipsForSJRestore
================
*/
bool idAFEntity_Base::WithdrawAFClipsForSJRestore()
{
	return af.WithdrawAFClipsForSJRestore();
}

/*
================
idAFEntity_Base::RestoreSJRagdoll
================
*/
bool idAFEntity_Base::RestoreSJRagdoll()
{
	return af.RestoreSJRagdoll();
}

/*
================
idAFEntity_Base::Think
================
*/
void idAFEntity_Base::Think()
{
	RunPhysics();
	UpdateAnimation();
	if( GetThinkFlags() & TH_UPDATEVISUALS )
	{
		Present();
		LinkCombat();
	}
}

/*
================
idAFEntity_Base::ClientThink
================
*/
void idAFEntity_Base::ClientThink( const int curTime, const float fraction, const bool predict )
{
	if( af.IsActive() )
	{
		bool poseChanged = false;
		if( af.UsesSJRagdoll() )
		{
			poseChanged = ( af.GetSJPhysics() != NULL && !af.GetSJPhysics()->IsAtRest() );
		}
		else
		{
			poseChanged = af.GetPhysics()->Interpolate( fraction );
			if( poseChanged && clientAFClipSolid )
			{
				af.GetPhysics()->UpdateClipModels();
			}
		}

		if( poseChanged || clientAFPoseDirty )
		{
			af.InvalidatePoseCache();
			if( af.UpdateAnimation() )
			{
				animator.CreateFrame( curTime, true );
				UpdateVisuals();
			}
			Present();
			LinkCombat();
			clientAFPoseDirty = false;
		}
		return;
	}
	idAnimatedEntity::ClientThink( curTime, fraction, predict );
}

/*
================
idAFEntity_Base::WriteToSnapshot
================
*/
void idAFEntity_Base::WriteToSnapshot( idBitMsg& msg ) const
{
	msg.WriteBits( fl.hidden ? 1 : 0, 1 );
	const bool activeAF = af.IsActive();
	msg.WriteBits( activeAF ? 1 : 0, 1 );
	if( activeAF )
	{
		const bool afClipSolid = ( GetPhysics() != NULL && GetPhysics()->GetContents( -1 ) != 0 );
		msg.WriteBits( afClipSolid ? 1 : 0, 1 );
		if( af.UsesSJRagdoll() && af.GetSJPhysics() != NULL )
		{
			af.GetSJPhysics()->WriteToSnapshot( msg );
		}
		else
		{
			af.GetPhysics()->WriteToSnapshot( msg );
		}
	}
	else
	{
		const bool hasWorldPose = ( GetBindMaster() == NULL );
		msg.WriteBits( hasWorldPose ? 1 : 0, 1 );
		if( hasWorldPose )
		{
			const idVec3 org = GetPhysics()->GetOrigin();
			const idCQuat quat = GetPhysics()->GetAxis().ToCQuat();
			msg.WriteFloat( org.x );
			msg.WriteFloat( org.y );
			msg.WriteFloat( org.z );
			msg.WriteFloat( quat.x );
			msg.WriteFloat( quat.y );
			msg.WriteFloat( quat.z );
		}
	}
}

/*
================
idAFEntity_Base::ReadFromSnapshot
================
*/
void idAFEntity_Base::ReadFromSnapshot( const idBitMsg& msg )
{
	const bool newHidden = ( msg.ReadBits( 1 ) != 0 );
	const bool activeAF = ( msg.ReadBits( 1 ) != 0 );

	if( activeAF )
	{
		const bool afClipSolid = ( msg.ReadBits( 1 ) != 0 );
		const bool shouldApply = !clientAFSnapSeeded || msg.HasChanged() || !af.IsActive() || ( newHidden != fl.hidden ) || ( afClipSolid != clientAFClipSolid );

		if( shouldApply && !af.IsLoaded() )
		{
			const char* afName = GetAFDeclName();
			if( afName != NULL && afName[0] != '\0' )
			{
				af.SetAnimator( GetAnimator() );
				af.Load( this, afName );
			}
		}

		bool clientPoseReady = af.IsActive();
		if( shouldApply )
		{
			if( newHidden != fl.hidden )
			{
				if( newHidden )
				{
					Hide();
				}
				else
				{
					Show();
				}
			}
			clientPoseReady = af.EnsureClientPoseActive( afClipSolid );
		}

		// Always consume the physics bit payload for exact cursor symmetry.
		if( af.UsesSJRagdoll() && af.GetSJPhysics() != NULL )
		{
			af.GetSJPhysics()->ReadFromSnapshot( msg );
		}
		else
		{
			af.GetPhysics()->ReadFromSnapshot( msg );
		}

		if( !shouldApply )
		{
			return;
		}

		clientAFSnapSeeded = true;
		clientAFClipSolid = afClipSolid;

		if( afClipSolid )
		{
			if( af.UsesSJRagdoll() && af.GetSJPhysics() != NULL )
			{
				af.GetSJPhysics()->EnableClip();
				af.GetSJPhysics()->LinkClip();
			}
			else if( af.GetPhysics()->GetNumBodies() > 0 )
			{
				af.GetPhysics()->EnableClip();
				af.GetPhysics()->UpdateClipModels();
			}
		}
		else
		{
			if( af.UsesSJRagdoll() && af.GetSJPhysics() != NULL )
			{
				af.GetSJPhysics()->DisableClip();
				af.GetSJPhysics()->UnlinkClip();
			}
			else
			{
				af.GetPhysics()->DisableClip();
				af.GetPhysics()->UnlinkClip();
			}
		}

		if( clientPoseReady )
		{
			clientAFPoseDirty = true;
		}
	}
	else
	{
		const bool hasWorldPose = ( msg.ReadBits( 1 ) != 0 );
		idVec3 org = vec3_origin;
		idCQuat quat( 0.0f, 0.0f, 0.0f );
		if( hasWorldPose )
		{
			org.x = msg.ReadFloat();
			org.y = msg.ReadFloat();
			org.z = msg.ReadFloat();
			quat.x = msg.ReadFloat();
			quat.y = msg.ReadFloat();
			quat.z = msg.ReadFloat();
		}

		const bool shouldApply = !clientAFSnapSeeded || msg.HasChanged() || af.IsActive() || ( newHidden != fl.hidden );
		if( !shouldApply )
		{
			return;
		}

		clientAFSnapSeeded = true;
		clientAFClipSolid = false;

		if( newHidden != fl.hidden )
		{
			if( newHidden )
			{
				Hide();
			}
			else
			{
				Show();
			}
		}

		if( af.IsActive() )
		{
			af.Stop();
		}
		clientAFPoseDirty = false;

		if( hasWorldPose && GetBindMaster() == NULL )
		{
			idPhysics* phys = GetPhysics();
			if( phys != NULL )
			{
				if( phys->IsType( idPhysics_AF::Type ) )
				{
					SetPhysics( NULL );
					phys = GetPhysics();
				}
				if( phys != NULL && std::isfinite( org.x ) && std::isfinite( org.y ) && std::isfinite( org.z ) &&
					std::isfinite( quat.x ) && std::isfinite( quat.y ) && std::isfinite( quat.z ) )
				{
					idMat3 axis = quat.ToMat3();
					axis.OrthoNormalizeSelf();
					phys->SetOrigin( org );
					phys->SetAxis( axis );
				}
			}
		}
		UpdateVisuals();
		LinkCombat();
		Present();
	}
}

/*
================
idAFEntity_Base::BodyForClipModelId
================
*/
int idAFEntity_Base::BodyForClipModelId( int id ) const
{
	return af.BodyForClipModelId( id );
}

/*
================
idAFEntity_Base::SaveState
================
*/
void idAFEntity_Base::SaveState( idDict& args ) const
{
	const idKeyValue* kv;

	// save the ragdoll pose
	af.SaveState( args );

	// save all the bind constraints
	kv = spawnArgs.MatchPrefix( "bindConstraint ", NULL );
	while( kv )
	{
		args.Set( kv->GetKey(), kv->GetValue() );
		kv = spawnArgs.MatchPrefix( "bindConstraint ", kv );
	}

	// save the bind if it exists
	kv = spawnArgs.FindKey( "bind" );
	if( kv )
	{
		args.Set( kv->GetKey(), kv->GetValue() );
	}
	kv = spawnArgs.FindKey( "bindToJoint" );
	if( kv )
	{
		args.Set( kv->GetKey(), kv->GetValue() );
	}
	kv = spawnArgs.FindKey( "bindToBody" );
	if( kv )
	{
		args.Set( kv->GetKey(), kv->GetValue() );
	}
}

/*
================
idAFEntity_Base::LoadState
================
*/
void idAFEntity_Base::LoadState( const idDict& args )
{
	af.LoadState( args );
}

/*
================
idAFEntity_Base::AddBindConstraints
================
*/
void idAFEntity_Base::AddBindConstraints()
{
	af.AddBindConstraints();
}

/*
================
idAFEntity_Base::RemoveBindConstraints
================
*/
void idAFEntity_Base::RemoveBindConstraints()
{
	af.RemoveBindConstraints();
}

/*
================
idAFEntity_Base::AddDamageEffect
================
*/
void idAFEntity_Base::AddDamageEffect( const trace_t& collision, const idVec3& velocity, const char* damageDefName )
{
	idAnimatedEntity::AddDamageEffect( collision, velocity, damageDefName );
}

/*
================
idAFEntity_Base::GetImpactInfo
================
*/
void idAFEntity_Base::GetImpactInfo( idEntity* ent, int id, const idVec3& point, impactInfo_t* info )
{
	if( af.IsActive() )
	{
		af.GetImpactInfo( ent, id, point, info );
	}
	else
	{
		idEntity::GetImpactInfo( ent, id, point, info );
	}
}

/*
================
idAFEntity_Base::ApplyImpulse
================
*/
void idAFEntity_Base::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	if( af.IsLoaded() )
	{
		af.ApplyImpulse( ent, id, point, impulse );
	}
	if( !af.IsActive() )
	{
		idEntity::ApplyImpulse( ent, id, point, impulse );
	}
}

/*
================
idAFEntity_Base::ApplyWeaponImpulse
================
*/
void idAFEntity_Base::ApplyWeaponImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& dir, float mag, float spread, float maxDeltaV, float maxDeltaW )
{
	if( af.IsActive() )
	{
		af.ApplyWeaponImpulse( ent, id, point, dir, mag, spread, maxDeltaV, maxDeltaW );
	}
}

/*
================
idAFEntity_Base::AddForce
================
*/
void idAFEntity_Base::AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force )
{
	if( af.IsLoaded() )
	{
		af.AddForce( ent, id, point, force );
	}
	if( !af.IsActive() )
	{
		idEntity::AddForce( ent, id, point, force );
	}
}

/*
================
idAFEntity_Base::Collide
================
*/
bool idAFEntity_Base::Collide( const trace_t& collision, const idVec3& velocity )
{
	float v, f;

	if( af.IsActive() )
	{
		v = -( velocity * collision.c.normal );
		if( v > BOUNCE_SOUND_MIN_VELOCITY && gameLocal.time > nextSoundTime )
		{
			f = v > BOUNCE_SOUND_MAX_VELOCITY ? 1.0f : idMath::Sqrt( v - BOUNCE_SOUND_MIN_VELOCITY ) * ( 1.0f / idMath::Sqrt( BOUNCE_SOUND_MAX_VELOCITY - BOUNCE_SOUND_MIN_VELOCITY ) );
			if( StartSound( "snd_bounce", SND_CHANNEL_ANY, 0, false, NULL ) )
			{
				// don't set the volume unless there is a bounce sound as it overrides the entire channel
				// which causes footsteps on ai's to not honor their shader parms
				SetSoundVolume( f );
			}
			nextSoundTime = gameLocal.time + 500;
		}
	}

	return false;
}

/*
================
idAFEntity_Base::GetPhysicsToVisualTransform
================
*/
bool idAFEntity_Base::GetPhysicsToVisualTransform( idVec3& origin, idMat3& axis )
{
	if( af.IsActive() )
	{
		af.GetPhysicsToVisualTransform( origin, axis );
		return true;
	}
	return idEntity::GetPhysicsToVisualTransform( origin, axis );
}

/*
================
idAFEntity_Base::UpdateAnimationControllers
================
*/
bool idAFEntity_Base::UpdateAnimationControllers()
{
	if( af.IsActive() )
	{
		if( af.UpdateAnimation() )
		{
			return true;
		}
	}
	return false;
}

/*
================
idAFEntity_Base::SetCombatModel
================
*/
void idAFEntity_Base::SetCombatModel()
{
	if( combatModel )
	{
		combatModel->Unlink();
		combatModel->LoadModel( modelDefHandle );
	}
	else
	{
		combatModel = new( TAG_PHYSICS_CLIP_AF ) idClipModel( modelDefHandle );
	}
}

/*
================
idAFEntity_Base::GetCombatModel
================
*/
idClipModel* idAFEntity_Base::GetCombatModel() const
{
	return combatModel;
}

/*
================
idAFEntity_Base::SetCombatContents
================
*/
void idAFEntity_Base::SetCombatContents( bool enable )
{
	assert( combatModel );
	if( enable && combatModelContents )
	{
		assert( !combatModel->GetContents() );
		combatModel->SetContents( combatModelContents );
		combatModelContents = 0;
	}
	else if( !enable && combatModel->GetContents() )
	{
		assert( !combatModelContents );
		combatModelContents = combatModel->GetContents();
		combatModel->SetContents( 0 );
	}
}

/*
================
idAFEntity_Base::LinkCombat
================
*/
void idAFEntity_Base::LinkCombat()
{
	if( fl.hidden )
	{
		return;
	}
	if( combatModel )
	{
		// a combat model is the render model: without a render entity it names nothing to collide with, and idClip would
		// take it for the world model ( idClipModel::Handle )
		if( modelDefHandle == -1 )
		{
			combatModel->Unlink();
		}
		else
		{
			combatModel->Link( gameLocal.clip, this, 0, renderEntity.origin, renderEntity.axis, modelDefHandle );
		}
	}
}

/*
================
idAFEntity_Base::UnlinkCombat
================
*/
void idAFEntity_Base::UnlinkCombat()
{
	if( combatModel )
	{
		combatModel->Unlink();
	}
}

/*
================
idAFEntity_Base::FreeModelDef
================
*/
void idAFEntity_Base::FreeModelDef()
{
	UnlinkCombat();
	idEntity::FreeModelDef();
}

/*
===============
idAFEntity_Base::ShowEditingDialog
===============
*/
void idAFEntity_Base::ShowEditingDialog()
{
}

/*
================
idAFEntity_Base::DropAFs

  The entity should have the following key/value pairs set:
	"def_drop<type>AF"		"af def"
	"drop<type>Skin"		"skin name"
  To drop multiple articulated figures the following key/value pairs can be used:
	"def_drop<type>AF*"		"af def"
  where * is an aribtrary string.
================
*/
void idAFEntity_Base::DropAFs( idEntity* ent, const char* type, idList<idEntity*>* list )
{
	const idKeyValue* kv;
	const char* skinName;
	idEntity* newEnt;
	idAFEntity_Base* af;
	idDict args;
	const idDeclSkin* skin;

	// drop the articulated figures
	kv = ent->spawnArgs.MatchPrefix( va( "def_drop%sAF", type ), NULL );
	while( kv )
	{

		args.Set( "classname", kv->GetValue() );
		args.SetBool( "dropped", true );
		args.SetInt( "persist_lifetime", 0 );
		gameLocal.SpawnEntityDef( args, &newEnt );

		if( newEnt && newEnt->IsType( idAFEntity_Base::Type ) )
		{
			af = static_cast<idAFEntity_Base*>( newEnt );
			af->GetPhysics()->SetOrigin( ent->GetPhysics()->GetOrigin() );
			af->GetPhysics()->SetAxis( ent->GetPhysics()->GetAxis() );
			af->af.SetupPose( ent, gameLocal.time );
			if( list )
			{
				list->Append( af );
			}
		}

		kv = ent->spawnArgs.MatchPrefix( va( "def_drop%sAF", type ), kv );
	}

	// change the skin to hide all the dropped articulated figures
	skinName = ent->spawnArgs.GetString( va( "skin_drop%s", type ) );
	if( skinName[0] )
	{
		skin = declManager->FindSkin( skinName );
		ent->SetSkin( skin );
	}
}

/*
================
idAFEntity_Base::Event_SetConstraintPosition
================
*/
void idAFEntity_Base::Event_SetConstraintPosition( const char* name, const idVec3& pos )
{
	af.SetConstraintPosition( name, pos );
}

/*
===============================================================================

idAFEntity_Gibbable

===============================================================================
*/

const idEventDef EV_Gib( "gib", "s" );
const idEventDef EV_Gibbed( "<gibbed>" );

CLASS_DECLARATION( idAFEntity_Base, idAFEntity_Gibbable )
EVENT( EV_Gib,		idAFEntity_Gibbable::Event_Gib )
EVENT( EV_Gibbed,	idAFEntity_Base::Event_Remove )
END_CLASS


/*
================
idAFEntity_Gibbable::idAFEntity_Gibbable
================
*/
idAFEntity_Gibbable::idAFEntity_Gibbable()
{
	skeletonModel = NULL;
	skeletonModelDefHandle = -1;
	gibbed = false;
	wasThrown = false;
}

/*
================
idAFEntity_Gibbable::~idAFEntity_Gibbable
================
*/
idAFEntity_Gibbable::~idAFEntity_Gibbable()
{
	if( skeletonModelDefHandle != -1 )
	{
		gameRenderWorld->FreeEntityDef( skeletonModelDefHandle );
		skeletonModelDefHandle = -1;
	}
}

/*
================
idAFEntity_Gibbable::Save
================
*/
void idAFEntity_Gibbable::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( gibbed );
	savefile->WriteBool( combatModel != NULL );
	savefile->WriteBool( wasThrown );
}

/*
================
idAFEntity_Gibbable::Restore
================
*/
void idAFEntity_Gibbable::Restore( idRestoreGame* savefile )
{
	bool hasCombatModel;

	savefile->ReadBool( gibbed );
	savefile->ReadBool( hasCombatModel );
	savefile->ReadBool( wasThrown );

	InitSkeletonModel();

	if( gibbed )
	{
		if( af.IsLoaded() && af.GetPhysics()->GetClipMask() == 0 )
		{
			af.GetPhysics()->SetContents( 0 );
			af.GetPhysics()->UnlinkClip();
		}
		// B-NOTE-1: a saved gibbed body had renderEntity.callback cleared before Present; restore callback & visuals
		UpdateVisuals();
	}

	if( hasCombatModel )
	{
		SetCombatModel();
		LinkCombat();
	}
}

/*
================
idAFEntity_Gibbable::Spawn
================
*/
void idAFEntity_Gibbable::Spawn()
{
	InitSkeletonModel();

	gibbed = false;
	wasThrown = false;
}

/*
================
idAFEntity_Gibbable::InitSkeletonModel
================
*/
void idAFEntity_Gibbable::InitSkeletonModel()
{
	const char* modelName;
	const idDeclModelDef* modelDef;

	skeletonModel = NULL;
	skeletonModelDefHandle = -1;

	modelName = spawnArgs.GetString( "model_gib" );

	modelDef = NULL;
	if( modelName[0] != '\0' )
	{
		modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, modelName, false ) );
		if( modelDef )
		{
			skeletonModel = modelDef->ModelHandle();
		}
		else
		{
			skeletonModel = renderModelManager->FindModel( modelName );
		}
		if( skeletonModel != NULL && renderEntity.hModel != NULL )
		{
			if( skeletonModel->NumJoints() != renderEntity.hModel->NumJoints() )
			{
				gameLocal.Error( "gib model '%s' has different number of joints than model '%s'",
								 skeletonModel->Name(), renderEntity.hModel->Name() );
			}
		}
	}
}

/*
================
idAFEntity_Gibbable::Present
================
*/
void idAFEntity_Gibbable::Present()
{
	renderEntity_t skeleton;

	if( !gameLocal.isNewFrame )
	{
		return;
	}

	// don't present to the renderer if the entity hasn't changed
	if( !( GetThinkFlags() & TH_UPDATEVISUALS ) )
	{
		return;
	}

	// update skeleton model
	if( gibbed && !IsHidden() && skeletonModel != NULL )
	{
		// the body and the skeleton are two defs with one animator, and the front-end model jobs would run their callbacks
		// at the same time, so neither def gets one. The pose is built here, on the game thread, and forced, as in a
		// skipped cinematic too nothing would build it later. A new pose comes with UpdateVisuals, which sets the callback
		// again and leads back here
		animator.CreateFrame( gameLocal.GetTimeGroupTime( renderEntity.timeGroup ), true );
		renderEntity.callback = NULL;
		renderEntity.poseVersionPtr = animator.PoseVersionPtr();
		renderEntity.poseVersion = 0;
		renderEntity.poseSortKey = 0;

		skeleton = renderEntity;
		skeleton.hModel = skeletonModel;
		skeleton.poseSortKey = 0;
		// add to refresh list
		if( skeletonModelDefHandle == -1 )
		{
			skeletonModelDefHandle = gameRenderWorld->AddEntityDef( &skeleton );
		}
		else
		{
			gameRenderWorld->UpdateEntityDef( skeletonModelDefHandle, &skeleton );
		}
	}

	idEntity::Present();
}

/*
================
idAFEntity_Gibbable::LinkCombat
================
*/
void idAFEntity_Gibbable::LinkCombat()
{
	if( gibbed )
	{
		UnlinkCombat();
		return;
	}
	idAFEntity_Base::LinkCombat();
}

/*
================
idAFEntity_Gibbable::WriteToSnapshot
================
*/
void idAFEntity_Gibbable::WriteToSnapshot( idBitMsg& msg ) const
{
	idAFEntity_Base::WriteToSnapshot( msg );
	msg.WriteBits( gibbed ? 1 : 0, 1 );
}

/*
================
idAFEntity_Gibbable::ReadFromSnapshot
================
*/
void idAFEntity_Gibbable::ReadFromSnapshot( const idBitMsg& msg )
{
	idAFEntity_Base::ReadFromSnapshot( msg );
	const bool newGibbed = ( msg.ReadBits( 1 ) != 0 );
	if( newGibbed != gibbed )
	{
		gibbed = newGibbed;
		if( gibbed )
		{
			noGrab = true;
			renderEntity.noShadow = true;
			renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] = gameLocal.time * 0.001f;
			UnlinkCombat();
		}
		UpdateVisuals();
	}
	if( gibbed )
	{
		OnClientGibbed();
	}
}

/*
================
idAFEntity_Gibbable::Damage
================
*/
void idAFEntity_Gibbable::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir, const char* damageDefName, const float damageScale, const int location )
{
	if( !fl.takedamage )
	{
		return;
	}
	idAFEntity_Base::Damage( inflictor, attacker, dir, damageDefName, damageScale, location );
	if( health < -20 && spawnArgs.GetBool( "gib" ) )
	{
		Gib( dir, damageDefName );
	}
}

/*
=====================
idAFEntity_Gibbable::SetThrown
=====================
*/
void idAFEntity_Gibbable::SetThrown( bool isThrown )
{

	if( isThrown )
	{
		int i, num = af.GetPhysics()->GetNumBodies();

		for( i = 0; i < num; i++ )
		{
			idAFBody* body;

			body = af.GetPhysics()->GetBody( i );
			body->SetClipMask( MASK_MONSTERSOLID );
		}
		if( af.UsesSJRagdoll() && GetPhysics() != NULL )
		{
			GetPhysics()->SetClipMask( MASK_MONSTERSOLID );
		}
	}

	wasThrown = isThrown;
}

/*
=====================
idAFEntity_Gibbable::Collide
=====================
*/
bool idAFEntity_Gibbable::Collide( const trace_t& collision, const idVec3& velocity )
{

	if( !gibbed && wasThrown )
	{

		// Everything gibs (if possible)
		if( spawnArgs.GetBool( "gib" ) )
		{
			idEntity*	ent;

			ent = gameLocal.entities[ collision.c.entityNum ];
			if( ent->fl.takedamage )
			{
				ent->Damage( this, gameLocal.GetLocalPlayer(), collision.c.normal, "damage_thrown_ragdoll", 1.f, CLIPMODEL_ID_TO_JOINT_HANDLE( collision.c.id ) );
			}

			idVec3 vel = velocity;
			vel.NormalizeFast();
			Gib( vel, "damage_gib" );
		}
	}

	return idAFEntity_Base::Collide( collision, velocity );
}

/*
=====================
idAFEntity_Gibbable::SpawnGibs
=====================
*/
void idAFEntity_Gibbable::SpawnGibs( const idVec3& dir, const char* damageDefName )
{
	int i;
	bool gibNonSolid;
	idVec3 entityCenter, velocity;
	idList<idEntity*> list;

	assert( !common->IsClient() );

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName );
	if( damageDef == NULL )
	{
		gameLocal.Error( "Unknown damageDef '%s'", damageDefName );
		return;
	}

	// spawn gib articulated figures
	idAFEntity_Base::DropAFs( this, "gib", &list );

	// spawn gib items
	idMoveableItem::DropItems( this, "gib", &list, false );

	// blow out the gibs in the given direction away from the center of the entity
	entityCenter = GetPhysics()->GetAbsBounds().GetCenter();
	gibNonSolid = damageDef->GetBool( "gibNonSolid" );
	for( i = 0; i < list.Num(); i++ )
	{
		if( gibNonSolid )
		{
			list[i]->GetPhysics()->SetContents( 0 );
			list[i]->GetPhysics()->SetClipMask( 0 );
			list[i]->GetPhysics()->UnlinkClip();
			list[i]->GetPhysics()->PutToRest();
		}
		else
		{
			list[i]->GetPhysics()->SetContents( 0 );
			list[i]->GetPhysics()->SetClipMask( CONTENTS_SOLID );
			velocity = list[i]->GetPhysics()->GetAbsBounds().GetCenter() - entityCenter;
			velocity.NormalizeFast();
			velocity += ( i & 1 ) ? dir : -dir;
			list[i]->GetPhysics()->SetLinearVelocity( velocity * 75.0f );
		}
		// Don't allow grabber to pick up temporary gibs
		list[i]->noGrab = true;
		list[i]->GetRenderEntity()->noShadow = true;
		list[i]->GetRenderEntity()->shaderParms[ SHADERPARM_TIME_OF_DEATH ] = gameLocal.time * 0.001f;
		list[i]->PostEventSec( &EV_Remove, 4.0f );
	}
}

/*
============
idAFEntity_Gibbable::Gib
============
*/
void idAFEntity_Gibbable::Gib( const idVec3& dir, const char* damageDefName )
{
	// only gib once
	if( gibbed )
	{
		return;
	}

	// Don't grab this ent after it's been gibbed (and now invisible!)
	noGrab = true;

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName );
	if( damageDef == NULL )
	{
		gameLocal.Error( "Unknown damageDef '%s'", damageDefName );
		return;
	}

	idPhysics* activeAFPhys = af.IsActive() ? GetPhysics() : GetAFPhysics();
	if( damageDef->GetBool( "gibNonSolid" ) )
	{
		activeAFPhys->SetContents( 0 );
		activeAFPhys->SetClipMask( 0 );
		activeAFPhys->UnlinkClip();
		activeAFPhys->PutToRest();
	}
	else
	{
		activeAFPhys->SetContents( CONTENTS_CORPSE );
		activeAFPhys->SetClipMask( CONTENTS_SOLID );
	}

	UnlinkCombat();

	if( g_bloodEffects.GetBool() )
	{
		if( gameLocal.time > gameLocal.GetGibTime() )
		{
			gameLocal.SetGibTime( gameLocal.time + GIB_DELAY );
			SpawnGibs( dir, damageDefName );
			renderEntity.noShadow = true;
			renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] = gameLocal.time * 0.001f;
			StartSound( "snd_gibbed", SND_CHANNEL_ANY, 0, false, NULL );
			gibbed = true;
		}
	}
	else
	{
		gibbed = true;
	}

	// a body at rest does not think: without this the skeleton and the shader parms above would never be presented
	UpdateVisuals();

	PostEventSec( &EV_Gibbed, 4.0f );
}

/*
============
idAFEntity_Gibbable::Event_Gib
============
*/
void idAFEntity_Gibbable::Event_Gib( const char* damageDefName )
{
	Gib( idVec3( 0, 0, 1 ), damageDefName );
}

/*
===============================================================================

  idAFEntity_Generic

===============================================================================
*/

CLASS_DECLARATION( idAFEntity_Gibbable, idAFEntity_Generic )
EVENT( EV_Activate,			idAFEntity_Generic::Event_Activate )
END_CLASS

/*
================
idAFEntity_Generic::idAFEntity_Generic
================
*/
idAFEntity_Generic::idAFEntity_Generic()
{
	keepRunningPhysics = false;
}

/*
================
idAFEntity_Generic::~idAFEntity_Generic
================
*/
idAFEntity_Generic::~idAFEntity_Generic()
{
}

/*
================
idAFEntity_Generic::Save
================
*/
void idAFEntity_Generic::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( keepRunningPhysics );
}

/*
================
idAFEntity_Generic::Restore
================
*/
void idAFEntity_Generic::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( keepRunningPhysics );
}

/*
================
idAFEntity_Generic::Think
================
*/
void idAFEntity_Generic::Think()
{
	idAFEntity_Base::Think();

	if( keepRunningPhysics )
	{
		BecomeActive( TH_PHYSICS );
	}
}

/*
================
idAFEntity_Generic::Spawn
================
*/
void idAFEntity_Generic::Spawn()
{
	if( !LoadAF() )
	{
		gameLocal.Error( "Couldn't load af file on entity '%s'", name.c_str() );
	}

	SetCombatModel();

	if( !af.UsesSJRagdoll() )
	{
		SetPhysics( af.GetPhysics() );
	}

	GetPhysics()->PutToRest();
	if( !spawnArgs.GetBool( "nodrop", "0" ) )
	{
		GetPhysics()->Activate();
	}

	fl.takedamage = true;
}

/*
================
idAFEntity_Generic::Event_Activate
================
*/
void idAFEntity_Generic::Event_Activate( idEntity* activator )
{
	float delay;
	idVec3 init_velocity, init_avelocity;

	Show();

	af.EnableImpact();
	GetPhysics()->Activate();

	spawnArgs.GetVector( "init_velocity", "0 0 0", init_velocity );
	spawnArgs.GetVector( "init_avelocity", "0 0 0", init_avelocity );

	delay = spawnArgs.GetFloat( "init_velocityDelay", "0" );
	if( delay == 0.0f )
	{
		GetPhysics()->SetLinearVelocity( init_velocity );
	}
	else
	{
		PostEventSec( &EV_SetLinearVelocity, delay, init_velocity );
	}

	delay = spawnArgs.GetFloat( "init_avelocityDelay", "0" );
	if( delay == 0.0f )
	{
		GetPhysics()->SetAngularVelocity( init_avelocity );
	}
	else
	{
		PostEventSec( &EV_SetAngularVelocity, delay, init_avelocity );
	}
}


/*
===============================================================================

  idAFEntity_WithAttachedHead

===============================================================================
*/

CLASS_DECLARATION( idAFEntity_Gibbable, idAFEntity_WithAttachedHead )
EVENT( EV_Gib,				idAFEntity_WithAttachedHead::Event_Gib )
EVENT( EV_Activate,			idAFEntity_WithAttachedHead::Event_Activate )
END_CLASS

/*
================
idAFEntity_WithAttachedHead::idAFEntity_WithAttachedHead
================
*/
idAFEntity_WithAttachedHead::idAFEntity_WithAttachedHead()
{
	head = NULL;
}

/*
================
idAFEntity_WithAttachedHead::~idAFEntity_WithAttachedHead
================
*/
idAFEntity_WithAttachedHead::~idAFEntity_WithAttachedHead()
{
	if( head.GetEntity() )
	{
		head.GetEntity()->ClearBody();
		head.GetEntity()->PostEventMS( &EV_Remove, 0 );
	}
}

/*
================
idAFEntity_WithAttachedHead::Spawn
================
*/
void idAFEntity_WithAttachedHead::Spawn()
{
	SetupHead();

	LoadAF();

	SetCombatModel();

	if( !af.UsesSJRagdoll() )
	{
		SetPhysics( af.GetPhysics() );
	}

	GetPhysics()->PutToRest();
	if( !spawnArgs.GetBool( "nodrop", "0" ) )
	{
		GetPhysics()->Activate();
	}

	fl.takedamage = true;

	if( head.GetEntity() )
	{
		int anim = head.GetEntity()->GetAnimator()->GetAnim( "dead" );

		if( anim )
		{
			head.GetEntity()->GetAnimator()->SetFrame( ANIMCHANNEL_ALL, anim, 0, gameLocal.time, 0 );
		}
	}
}

/*
================
idAFEntity_WithAttachedHead::Save
================
*/
void idAFEntity_WithAttachedHead::Save( idSaveGame* savefile ) const
{
	head.Save( savefile );
}

/*
================
idAFEntity_WithAttachedHead::Restore
================
*/
void idAFEntity_WithAttachedHead::Restore( idRestoreGame* savefile )
{
	head.Restore( savefile );
}

/*
================
idAFEntity_WithAttachedHead::SetupHead
================
*/
void idAFEntity_WithAttachedHead::SetupHead()
{
	idAFAttachment*		headEnt;
	idStr				jointName;
	const char*			headModel;
	jointHandle_t		joint;
	idVec3				origin;
	idMat3				axis;

	headModel = spawnArgs.GetString( "def_head", "" );
	if( headModel[ 0 ] )
	{
		jointName = spawnArgs.GetString( "head_joint" );
		joint = animator.GetJointHandle( jointName );
		if( joint == INVALID_JOINT )
		{
			gameLocal.Error( "Joint '%s' not found for 'head_joint' on '%s'", jointName.c_str(), name.c_str() );
		}

		idDict headArgs;
		headArgs.SetBool( "net_skip_replication", true );
		if( HasModelScale() )
		{
			headArgs.SetVector( "modelscale_vec", GetModelScale() );
		}
		headEnt = static_cast<idAFAttachment*>( gameLocal.SpawnEntityType( idAFAttachment::Type, &headArgs, common->IsClient() ) );
		headEnt->SetName( va( "%s_head", name.c_str() ) );
		headEnt->SetBody( this, headModel, joint );
		headEnt->SetCombatModel();
		head = headEnt;

		idStr xSkin;
		if( spawnArgs.GetString( "skin_head_xray", "", xSkin ) )
		{
			headEnt->xraySkin = declManager->FindSkin( xSkin.c_str() );
			headEnt->UpdateModel();
		}
		animator.GetJointTransform( joint, gameLocal.time, origin, axis );
		origin = renderEntity.origin + origin * renderEntity.axis;
		headEnt->SetOrigin( origin );
		headEnt->SetAxis( GetUnscaledVisualAxis() );
		headEnt->BindToJoint( this, joint, true );
	}
}

/*
================
idAFEntity_WithAttachedHead::Think
================
*/
void idAFEntity_WithAttachedHead::Think()
{
	idAFEntity_Base::Think();
}

/*
================
idAFEntity_WithAttachedHead::ClientThink
================
*/
void idAFEntity_WithAttachedHead::ClientThink( const int curTime, const float fraction, const bool predict )
{
	const bool bodyAtRest = ( af.UsesSJRagdoll() && af.GetSJPhysics() != NULL ) ? af.GetSJPhysics()->IsAtRest() : af.GetPhysics()->IsAtRest();
	const bool shouldUpdateHead = af.IsActive() && ( clientAFPoseDirty || !bodyAtRest );
	idAFEntity_Base::ClientThink( curTime, fraction, predict );
	idAFAttachment* headEnt = head.GetEntity();
	if( headEnt != NULL && shouldUpdateHead )
	{
		if( headEnt->GetPhysics() != NULL )
		{
			headEnt->GetPhysics()->Evaluate( 0, curTime );
		}
		headEnt->UpdateVisuals();
		headEnt->Present();
	}
}

/*
================
idAFEntity_WithAttachedHead::LinkCombat
================
*/
void idAFEntity_WithAttachedHead::LinkCombat()
{
	idAFAttachment* headEnt;

	if( gibbed )
	{
		UnlinkCombat();
		return;
	}

	if( fl.hidden )
	{
		return;
	}

	if( combatModel )
	{
		// a combat model is the render model: without a render entity it names nothing to collide with, and idClip would
		// take it for the world model ( idClipModel::Handle )
		if( modelDefHandle == -1 )
		{
			combatModel->Unlink();
		}
		else
		{
			combatModel->Link( gameLocal.clip, this, 0, renderEntity.origin, renderEntity.axis, modelDefHandle );
		}
	}
	headEnt = head.GetEntity();
	if( headEnt )
	{
		headEnt->LinkCombat();
	}
}

/*
================
idAFEntity_WithAttachedHead::UnlinkCombat
================
*/
void idAFEntity_WithAttachedHead::UnlinkCombat()
{
	idAFAttachment* headEnt;

	if( combatModel )
	{
		combatModel->Unlink();
	}
	headEnt = head.GetEntity();
	if( headEnt )
	{
		headEnt->UnlinkCombat();
	}
}

/*
================
idAFEntity_WithAttachedHead::Hide
================
*/
void idAFEntity_WithAttachedHead::Hide()
{
	idAFEntity_Base::Hide();
	if( head.GetEntity() )
	{
		head.GetEntity()->Hide();
	}
	UnlinkCombat();
}

/*
================
idAFEntity_WithAttachedHead::Show
================
*/
void idAFEntity_WithAttachedHead::Show()
{
	idAFEntity_Base::Show();
	if( head.GetEntity() )
	{
		head.GetEntity()->Show();
	}
	LinkCombat();
}

/*
================
idAFEntity_WithAttachedHead::ProjectOverlay
================
*/
void idAFEntity_WithAttachedHead::ProjectOverlay( const idVec3& origin, const idVec3& dir, float size, const char* material )
{

	idEntity::ProjectOverlay( origin, dir, size, material );

	if( head.GetEntity() )
	{
		head.GetEntity()->ProjectOverlay( origin, dir, size, material );
	}
}

/*
============
idAFEntity_WithAttachedHead::Gib
============
*/
void idAFEntity_WithAttachedHead::Gib( const idVec3& dir, const char* damageDefName )
{
	// only gib once
	if( gibbed )
	{
		return;
	}
	idAFEntity_Gibbable::Gib( dir, damageDefName );
	if( head.GetEntity() )
	{
		head.GetEntity()->Hide();
	}
}

/*
============
idAFEntity_WithAttachedHead::OnClientGibbed
============
*/
void idAFEntity_WithAttachedHead::OnClientGibbed()
{
	idAFAttachment* headEnt = head.GetEntity();
	if( headEnt != NULL )
	{
		headEnt->UnlinkCombat();
		headEnt->Hide();
	}
}

/*
============
idAFEntity_WithAttachedHead::Event_Gib
============
*/
void idAFEntity_WithAttachedHead::Event_Gib( const char* damageDefName )
{
	Gib( idVec3( 0, 0, 1 ), damageDefName );
}

/*
================
idAFEntity_WithAttachedHead::Event_Activate
================
*/
void idAFEntity_WithAttachedHead::Event_Activate( idEntity* activator )
{
	float delay;
	idVec3 init_velocity, init_avelocity;

	Show();

	af.EnableImpact();
	GetPhysics()->Activate();

	spawnArgs.GetVector( "init_velocity", "0 0 0", init_velocity );
	spawnArgs.GetVector( "init_avelocity", "0 0 0", init_avelocity );

	delay = spawnArgs.GetFloat( "init_velocityDelay", "0" );
	if( delay == 0.0f )
	{
		GetPhysics()->SetLinearVelocity( init_velocity );
	}
	else
	{
		PostEventSec( &EV_SetLinearVelocity, delay, init_velocity );
	}

	delay = spawnArgs.GetFloat( "init_avelocityDelay", "0" );
	if( delay == 0.0f )
	{
		GetPhysics()->SetAngularVelocity( init_avelocity );
	}
	else
	{
		PostEventSec( &EV_SetAngularVelocity, delay, init_avelocity );
	}
}
