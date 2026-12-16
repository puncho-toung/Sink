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

#include "../Game_local.h"

static const char* moveCommandString[ NUM_MOVE_COMMANDS ] =
{
	"MOVE_NONE",
	"MOVE_FACE_ENEMY",
	"MOVE_FACE_ENTITY",
	"MOVE_TO_ENEMY",
	"MOVE_TO_ENEMYHEIGHT",
	"MOVE_TO_ENTITY",
	"MOVE_OUT_OF_RANGE",
	"MOVE_TO_ATTACK_POSITION",
	"MOVE_TO_COVER",
	"MOVE_TO_POSITION",
	"MOVE_TO_POSITION_DIRECT",
	"MOVE_SLIDE_TO_POSITION",
	"MOVE_WANDER"
};

/*
=====================
idMoveState::idMoveState
=====================
*/
idMoveState::idMoveState()
{
	moveType			= MOVETYPE_ANIM;
	moveCommand			= MOVE_NONE;
	moveStatus			= MOVE_STATUS_DONE;
	moveDest.Zero();
	moveDir.Set( 1.0f, 0.0f, 0.0f );
	goalEntity			= NULL;
	goalEntityOrigin.Zero();
	toAreaNum			= 0;
	startTime			= 0;
	duration			= 0;
	speed				= 0.0f;
	range				= 0.0f;
	wanderYaw			= 0;
	nextWanderTime		= 0;
	blockTime			= 0;
	obstacle			= NULL;
	lastMoveOrigin		= vec3_origin;
	lastMoveTime		= 0;
	anim				= 0;
}

/*
=====================
idMoveState::Save
=====================
*/
void idMoveState::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( ( int )moveType );
	savefile->WriteInt( ( int )moveCommand );
	savefile->WriteInt( ( int )moveStatus );
	savefile->WriteVec3( moveDest );
	savefile->WriteVec3( moveDir );
	goalEntity.Save( savefile );
	savefile->WriteVec3( goalEntityOrigin );
	savefile->WriteInt( toAreaNum );
	savefile->WriteInt( startTime );
	savefile->WriteInt( duration );
	savefile->WriteFloat( speed );
	savefile->WriteFloat( range );
	savefile->WriteFloat( wanderYaw );
	savefile->WriteInt( nextWanderTime );
	savefile->WriteInt( blockTime );
	obstacle.Save( savefile );
	savefile->WriteVec3( lastMoveOrigin );
	savefile->WriteInt( lastMoveTime );
	savefile->WriteInt( anim );
}

/*
=====================
idMoveState::Restore
=====================
*/
void idMoveState::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( ( int& )moveType );
	savefile->ReadInt( ( int& )moveCommand );
	savefile->ReadInt( ( int& )moveStatus );
	savefile->ReadVec3( moveDest );
	savefile->ReadVec3( moveDir );
	goalEntity.Restore( savefile );
	savefile->ReadVec3( goalEntityOrigin );
	savefile->ReadInt( toAreaNum );
	savefile->ReadInt( startTime );
	savefile->ReadInt( duration );
	savefile->ReadFloat( speed );
	savefile->ReadFloat( range );
	savefile->ReadFloat( wanderYaw );
	savefile->ReadInt( nextWanderTime );
	savefile->ReadInt( blockTime );
	obstacle.Restore( savefile );
	savefile->ReadVec3( lastMoveOrigin );
	savefile->ReadInt( lastMoveTime );
	savefile->ReadInt( anim );
}

/*
============
idAASFindCover::idAASFindCover
============
*/
idAASFindCover::idAASFindCover( const idVec3& hideFromPos )
{
	int			numPVSAreas;
	idBounds	bounds( hideFromPos - idVec3( 16, 16, 0 ), hideFromPos + idVec3( 16, 16, 64 ) );

	// setup PVS
	numPVSAreas = gameLocal.pvs.GetPVSAreas( bounds, PVSAreas, idEntity::MAX_PVS_AREAS );
	hidePVS		= gameLocal.pvs.SetupCurrentPVS( PVSAreas, numPVSAreas );
}

/*
============
idAASFindCover::~idAASFindCover
============
*/
idAASFindCover::~idAASFindCover()
{
	gameLocal.pvs.FreeCurrentPVS( hidePVS );
}

/*
============
idAASFindCover::TestArea
============
*/
bool idAASFindCover::TestArea( const idAAS* aas, int areaNum )
{
	idVec3	areaCenter;
	int		numPVSAreas;
	int		PVSAreas[ idEntity::MAX_PVS_AREAS ];

	areaCenter = aas->AreaCenter( areaNum );
	areaCenter[ 2 ] += 1.0f;

	numPVSAreas = gameLocal.pvs.GetPVSAreas( idBounds( areaCenter ).Expand( 16.0f ), PVSAreas, idEntity::MAX_PVS_AREAS );
	if( !gameLocal.pvs.InCurrentPVS( hidePVS, PVSAreas, numPVSAreas ) )
	{
		return true;
	}

	return false;
}

/*
============
idAASFindAreaOutOfRange::idAASFindAreaOutOfRange
============
*/
idAASFindAreaOutOfRange::idAASFindAreaOutOfRange( const idVec3& targetPos, float maxDist )
{
	this->targetPos		= targetPos;
	this->maxDistSqr	= maxDist * maxDist;
}

/*
============
idAASFindAreaOutOfRange::TestArea
============
*/
bool idAASFindAreaOutOfRange::TestArea( const idAAS* aas, int areaNum )
{
	const idVec3& areaCenter = aas->AreaCenter( areaNum );
	trace_t	trace;
	float dist;

	dist = ( targetPos.ToVec2() - areaCenter.ToVec2() ).LengthSqr();

	if( ( maxDistSqr > 0.0f ) && ( dist < maxDistSqr ) )
	{
		return false;
	}

	gameLocal.clip.TracePoint( trace, targetPos, areaCenter + idVec3( 0.0f, 0.0f, 1.0f ), MASK_OPAQUE, NULL );
	if( trace.fraction < 1.0f )
	{
		return false;
	}

	return true;
}

/*
============
idAASFindAttackPosition::idAASFindAttackPosition
============
*/
idAASFindAttackPosition::idAASFindAttackPosition( const idAI* self, const idMat3& gravityAxis, idEntity* target, const idVec3& targetPos, const idVec3& fireOffset )
{
	int	numPVSAreas;

	this->target		= target;
	this->targetPos		= targetPos;
	this->fireOffset	= fireOffset;
	this->self			= self;
	this->gravityAxis	= gravityAxis;

	excludeBounds		= idBounds( idVec3( -64.0, -64.0f, -8.0f ), idVec3( 64.0, 64.0f, 64.0f ) );
	excludeBounds.TranslateSelf( self->GetPhysics()->GetOrigin() );

	// setup PVS
	idBounds bounds( targetPos - idVec3( 16, 16, 0 ), targetPos + idVec3( 16, 16, 64 ) );
	numPVSAreas = gameLocal.pvs.GetPVSAreas( bounds, PVSAreas, idEntity::MAX_PVS_AREAS );
	targetPVS	= gameLocal.pvs.SetupCurrentPVS( PVSAreas, numPVSAreas );
}

/*
============
idAASFindAttackPosition::~idAASFindAttackPosition
============
*/
idAASFindAttackPosition::~idAASFindAttackPosition()
{
	gameLocal.pvs.FreeCurrentPVS( targetPVS );
}

/*
============
idAASFindAttackPosition::TestArea
============
*/
bool idAASFindAttackPosition::TestArea( const idAAS* aas, int areaNum )
{
	idVec3	dir;
	idVec3	local_dir;
	idVec3	fromPos;
	idMat3	axis;
	idVec3	areaCenter;
	int		numPVSAreas;
	int		PVSAreas[ idEntity::MAX_PVS_AREAS ];

	areaCenter = aas->AreaCenter( areaNum );
	areaCenter[ 2 ] += 1.0f;

	if( excludeBounds.ContainsPoint( areaCenter ) )
	{
		// too close to where we already are
		return false;
	}

	numPVSAreas = gameLocal.pvs.GetPVSAreas( idBounds( areaCenter ).Expand( 16.0f ), PVSAreas, idEntity::MAX_PVS_AREAS );
	if( !gameLocal.pvs.InCurrentPVS( targetPVS, PVSAreas, numPVSAreas ) )
	{
		return false;
	}

	// calculate the world transform of the launch position
	dir = targetPos - areaCenter;
	gravityAxis.ProjectVector( dir, local_dir );
	local_dir.z = 0.0f;
	local_dir.ToVec2().Normalize();
	axis = local_dir.ToMat3();
	fromPos = areaCenter + fireOffset * axis;

	return self->GetAimDir( fromPos, target, self, MASK_SHOT_RENDERMODEL, dir );	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B): the attack position aims as the launch does
}

/*
=====================
idAI::idAI
=====================
*/
idAI::idAI()
{
	aas					= NULL;
	travelFlags			= TFL_WALK | TFL_AIR;

	kickForce			= 2048.0f;
	ignore_obstacles	= false;
	blockedRadius		= 0.0f;
	blockedMoveTime		= 750;
	blockedAttackTime	= 750;
	//puncho start - ai-avoidance
	avoidPlanTic		= -1;
	avoidMoveStart		= 0;
	avoidDir.Zero();
	avoidDetour			= false;
	avoidBlocked		= false;
	avoidPlanWasBlocked	= false;
	avoidStepWasBlocked	= false;
	avoidTier			= AVOID_TIER_UNSEEN;
	avoidHeldInPath		= false;
	avoidTierTic		= -1;
	avoidHeldStatus		= MOVE_STATUS_MOVING;
	avoidHeldObstacle	= NULL;
	sepLastDir.Zero();
	sepCorrection.Zero();
	sepDeltaScale		= 1.0f;
	minionRole			= MINION_ROLE_ELITE;
	avoidClass			= AVOID_CLASS_BY_ROLE;
	flowStuckTics		= 0;
	flowOnField			= false;
	aiSquad				= -1;
	flowAreaNum			= 0;
	flowPromotedUntil	= 0;
	//puncho end
	turnRate			= 360.0f;
	turnVel				= 0.0f;
	anim_turn_yaw		= 0.0f;
	anim_turn_amount	= 0.0f;
	anim_turn_angles	= 0.0f;
	fly_offset			= 0;
	fly_seek_scale		= 1.0f;
	fly_roll_scale		= 0.0f;
	fly_roll_max		= 0.0f;
	fly_roll			= 0.0f;
	fly_pitch_scale		= 0.0f;
	fly_pitch_max		= 0.0f;
	fly_pitch			= 0.0f;
	allowMove			= false;
	allowHiddenMovement	= false;
	fly_speed			= 0.0f;
	fly_bob_strength	= 0.0f;
	fly_bob_vert		= 0.0f;
	fly_bob_horz		= 0.0f;
	lastHitCheckResult	= false;
	fireNearFriends		= false;	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B): Spawn reads fire_near_friends
	shooterSniper		= false;	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): ReadCombatLevers sets it
	accuracyScale		= 1.0f;		//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §C): ReadCombatLevers sets it
	lastHitCheckTime	= 0;
	canHitFailTime		= -1;		//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §A): no failed test yet
	shooterAskTime		= -1;		//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): never asked
	shooterPassTime		= -1;		//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): no test said yes yet
	shooterTokenGen		= -1;		//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): no token
	shooterTokenTime	= -1;		//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): no hold
	lastAttackTime		= 0;
	melee_range			= 0.0f;
	projectile_height_to_distance_ratio = 1.0f;
	projectileDef		= NULL;
	projectile			= NULL;
	projectileClipModel	= NULL;
	projectileRadius	= 0.0f;
	projectileVelocity	= vec3_origin;
	projectileGravity	= vec3_origin;
	projectileSpeed		= 0.0f;
	chat_snd			= NULL;
	chat_min			= 0;
	chat_max			= 0;
	chat_time			= 0;
	talk_state			= TALK_NEVER;
	talkTarget			= NULL;

	particles.Clear();
	restartParticles	= true;
	useBoneAxis			= false;

	wakeOnFlashlight	= false;
	memset( &worldMuzzleFlash, 0, sizeof( worldMuzzleFlash ) );
	worldMuzzleFlashHandle = -1;

	enemy				= NULL;
	lastVisibleEnemyPos.Zero();
	lastVisibleEnemyEyeOffset.Zero();
	lastVisibleReachableEnemyPos.Zero();
	lastReachableEnemyPos.Zero();
	fl.neverDormant		= false;		// AI's can go dormant
	current_yaw			= 0.0f;
	ideal_yaw			= 0.0f;

	spawnClearMoveables	= false;
	harvestEnt			= NULL;

	num_cinematics		= 0;
	current_cinematic	= 0;

	allowEyeFocus		= true;
	allowPain			= true;
	allowJointMod		= true;
	focusEntity			= NULL;
	focusTime			= 0;
	alignHeadTime		= 0;
	forceAlignHeadTime	= 0;

	currentFocusPos.Zero();
	eyeAng.Zero();
	lookAng.Zero();
	destLookAng.Zero();
	lookMin.Zero();
	lookMax.Zero();

	eyeMin.Zero();
	eyeMax.Zero();
	muzzleFlashEnd		= 0;
	flashTime			= 0;
	flashJointWorld		= INVALID_JOINT;

	focusJoint			= INVALID_JOINT;
	orientationJoint	= INVALID_JOINT;
	flyTiltJoint		= INVALID_JOINT;

	eyeVerticalOffset	= 0.0f;
	eyeHorizontalOffset = 0.0f;
	eyeFocusRate		= 0.0f;
	headFocusRate		= 0.0f;
	focusAlignTime		= 0;

	memset( &lastThinkStats, 0, sizeof( lastThinkStats ) );	//puncho - ai-harness
	thinkBranch = AI_THINK_NONE;	//puncho - P2b.2.6
}

/*
=====================
idAI::~idAI
=====================
*/
idAI::~idAI()
{
	delete projectileClipModel;
	DeconstructScriptObject();
	scriptObject.Free();
	if( worldMuzzleFlashHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( worldMuzzleFlashHandle );
		worldMuzzleFlashHandle = -1;
	}

	if( harvestEnt.GetEntity() )
	{
		harvestEnt.GetEntity()->PostEventMS( &EV_Remove, 0 );
	}
}

/*
=====================
idAI::Save
=====================
*/
void idAI::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteInt( travelFlags );
	move.Save( savefile );
	savedMove.Save( savefile );
	savefile->WriteFloat( kickForce );
	savefile->WriteBool( ignore_obstacles );
	savefile->WriteFloat( blockedRadius );
	savefile->WriteInt( blockedMoveTime );
	savefile->WriteInt( blockedAttackTime );

	savefile->WriteFloat( ideal_yaw );
	savefile->WriteFloat( current_yaw );
	savefile->WriteFloat( turnRate );
	savefile->WriteFloat( turnVel );
	savefile->WriteFloat( anim_turn_yaw );
	savefile->WriteFloat( anim_turn_amount );
	savefile->WriteFloat( anim_turn_angles );

	savefile->WriteStaticObject( physicsObj );

	savefile->WriteFloat( fly_speed );
	savefile->WriteFloat( fly_bob_strength );
	savefile->WriteFloat( fly_bob_vert );
	savefile->WriteFloat( fly_bob_horz );
	savefile->WriteInt( fly_offset );
	savefile->WriteFloat( fly_seek_scale );
	savefile->WriteFloat( fly_roll_scale );
	savefile->WriteFloat( fly_roll_max );
	savefile->WriteFloat( fly_roll );
	savefile->WriteFloat( fly_pitch_scale );
	savefile->WriteFloat( fly_pitch_max );
	savefile->WriteFloat( fly_pitch );

	savefile->WriteBool( allowMove );
	savefile->WriteBool( allowHiddenMovement );
	savefile->WriteBool( disableGravity );
	savefile->WriteBool( af_push_moveables );

	savefile->WriteBool( lastHitCheckResult );
	savefile->WriteInt( lastHitCheckTime );
	savefile->WriteInt( lastAttackTime );
	savefile->WriteFloat( melee_range );
	savefile->WriteFloat( projectile_height_to_distance_ratio );

	savefile->WriteInt( missileLaunchOffset.Num() );
	for( i = 0; i < missileLaunchOffset.Num(); i++ )
	{
		savefile->WriteVec3( missileLaunchOffset[ i ] );
	}

	idStr projectileName;
	spawnArgs.GetString( "def_projectile", "", projectileName );
	savefile->WriteString( projectileName );
	savefile->WriteFloat( projectileRadius );
	savefile->WriteFloat( projectileSpeed );
	savefile->WriteVec3( projectileVelocity );
	savefile->WriteVec3( projectileGravity );
	projectile.Save( savefile );
	savefile->WriteString( attack );

	savefile->WriteSoundShader( chat_snd );
	savefile->WriteInt( chat_min );
	savefile->WriteInt( chat_max );
	savefile->WriteInt( chat_time );
	savefile->WriteInt( talk_state );
	talkTarget.Save( savefile );

	savefile->WriteInt( num_cinematics );
	savefile->WriteInt( current_cinematic );

	savefile->WriteBool( allowJointMod );
	focusEntity.Save( savefile );
	savefile->WriteVec3( currentFocusPos );
	savefile->WriteInt( focusTime );
	savefile->WriteInt( alignHeadTime );
	savefile->WriteInt( forceAlignHeadTime );
	savefile->WriteAngles( eyeAng );
	savefile->WriteAngles( lookAng );
	savefile->WriteAngles( destLookAng );
	savefile->WriteAngles( lookMin );
	savefile->WriteAngles( lookMax );

	savefile->WriteInt( lookJoints.Num() );
	for( i = 0; i < lookJoints.Num(); i++ )
	{
		savefile->WriteJoint( lookJoints[ i ] );
		savefile->WriteAngles( lookJointAngles[ i ] );
	}

	savefile->WriteInt( particles.Num() );
	for( i = 0; i < particles.Num(); i++ )
	{
		savefile->WriteParticle( particles[i].particle );
		savefile->WriteInt( particles[i].time );
		savefile->WriteJoint( particles[i].joint );
	}
	savefile->WriteBool( restartParticles );
	savefile->WriteBool( useBoneAxis );

	enemy.Save( savefile );
	savefile->WriteVec3( lastVisibleEnemyPos );
	savefile->WriteVec3( lastVisibleEnemyEyeOffset );
	savefile->WriteVec3( lastVisibleReachableEnemyPos );
	savefile->WriteVec3( lastReachableEnemyPos );
	savefile->WriteBool( wakeOnFlashlight );

	savefile->WriteAngles( eyeMin );
	savefile->WriteAngles( eyeMax );

	savefile->WriteFloat( eyeVerticalOffset );
	savefile->WriteFloat( eyeHorizontalOffset );
	savefile->WriteFloat( eyeFocusRate );
	savefile->WriteFloat( headFocusRate );
	savefile->WriteInt( focusAlignTime );

	savefile->WriteJoint( flashJointWorld );
	savefile->WriteInt( muzzleFlashEnd );

	savefile->WriteJoint( focusJoint );
	savefile->WriteJoint( orientationJoint );
	savefile->WriteJoint( flyTiltJoint );

	savefile->WriteBool( GetPhysics() == static_cast<const idPhysics*>( &physicsObj ) );

	savefile->WriteInt( funcEmitters.Num() );
	for( int i = 0; i < funcEmitters.Num(); i++ )
	{
		funcEmitter_t* emitter = funcEmitters.GetIndex( i );
		savefile->WriteString( emitter->name );
		savefile->WriteJoint( emitter->joint );
		savefile->WriteObject( emitter->particle );
	}

	harvestEnt.Save( savefile );
}

/*
=====================
idAI::Restore
=====================
*/
void idAI::Restore( idRestoreGame* savefile )
{
	bool		restorePhysics;
	int			i;
	int			num;
	idBounds	bounds;

	savefile->ReadInt( travelFlags );
	move.Restore( savefile );
	savedMove.Restore( savefile );
	savefile->ReadFloat( kickForce );
	savefile->ReadBool( ignore_obstacles );
	savefile->ReadFloat( blockedRadius );
	savefile->ReadInt( blockedMoveTime );
	savefile->ReadInt( blockedAttackTime );

	savefile->ReadFloat( ideal_yaw );
	savefile->ReadFloat( current_yaw );
	savefile->ReadFloat( turnRate );
	savefile->ReadFloat( turnVel );
	savefile->ReadFloat( anim_turn_yaw );
	savefile->ReadFloat( anim_turn_amount );
	savefile->ReadFloat( anim_turn_angles );

	savefile->ReadStaticObject( physicsObj );

	savefile->ReadFloat( fly_speed );
	savefile->ReadFloat( fly_bob_strength );
	savefile->ReadFloat( fly_bob_vert );
	savefile->ReadFloat( fly_bob_horz );
	savefile->ReadInt( fly_offset );
	savefile->ReadFloat( fly_seek_scale );
	savefile->ReadFloat( fly_roll_scale );
	savefile->ReadFloat( fly_roll_max );
	savefile->ReadFloat( fly_roll );
	savefile->ReadFloat( fly_pitch_scale );
	savefile->ReadFloat( fly_pitch_max );
	savefile->ReadFloat( fly_pitch );

	savefile->ReadBool( allowMove );
	savefile->ReadBool( allowHiddenMovement );
	savefile->ReadBool( disableGravity );
	savefile->ReadBool( af_push_moveables );

	savefile->ReadBool( lastHitCheckResult );
	savefile->ReadInt( lastHitCheckTime );
	savefile->ReadInt( lastAttackTime );
	savefile->ReadFloat( melee_range );
	savefile->ReadFloat( projectile_height_to_distance_ratio );

	savefile->ReadInt( num );
	missileLaunchOffset.SetGranularity( 1 );
	missileLaunchOffset.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		savefile->ReadVec3( missileLaunchOffset[ i ] );
	}

	idStr projectileName;
	savefile->ReadString( projectileName );
	if( projectileName.Length() )
	{
		projectileDef = gameLocal.FindEntityDefDict( projectileName );
	}
	else
	{
		projectileDef = NULL;
	}
	savefile->ReadFloat( projectileRadius );
	savefile->ReadFloat( projectileSpeed );
	savefile->ReadVec3( projectileVelocity );
	savefile->ReadVec3( projectileGravity );
	projectile.Restore( savefile );
	savefile->ReadString( attack );

	savefile->ReadSoundShader( chat_snd );
	savefile->ReadInt( chat_min );
	savefile->ReadInt( chat_max );
	savefile->ReadInt( chat_time );
	savefile->ReadInt( i );
	talk_state = static_cast<talkState_t>( i );
	talkTarget.Restore( savefile );

	savefile->ReadInt( num_cinematics );
	savefile->ReadInt( current_cinematic );

	savefile->ReadBool( allowJointMod );
	focusEntity.Restore( savefile );
	savefile->ReadVec3( currentFocusPos );
	savefile->ReadInt( focusTime );
	savefile->ReadInt( alignHeadTime );
	savefile->ReadInt( forceAlignHeadTime );
	savefile->ReadAngles( eyeAng );
	savefile->ReadAngles( lookAng );
	savefile->ReadAngles( destLookAng );
	savefile->ReadAngles( lookMin );
	savefile->ReadAngles( lookMax );

	savefile->ReadInt( num );
	lookJoints.SetGranularity( 1 );
	lookJoints.SetNum( num );
	lookJointAngles.SetGranularity( 1 );
	lookJointAngles.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		savefile->ReadJoint( lookJoints[ i ] );
		savefile->ReadAngles( lookJointAngles[ i ] );
	}

	savefile->ReadInt( num );
	particles.SetNum( num );
	for( i = 0; i < particles.Num(); i++ )
	{
		savefile->ReadParticle( particles[i].particle );
		savefile->ReadInt( particles[i].time );
		savefile->ReadJoint( particles[i].joint );
	}
	savefile->ReadBool( restartParticles );
	savefile->ReadBool( useBoneAxis );

	enemy.Restore( savefile );
	savefile->ReadVec3( lastVisibleEnemyPos );
	savefile->ReadVec3( lastVisibleEnemyEyeOffset );
	savefile->ReadVec3( lastVisibleReachableEnemyPos );
	savefile->ReadVec3( lastReachableEnemyPos );

	savefile->ReadBool( wakeOnFlashlight );

	savefile->ReadAngles( eyeMin );
	savefile->ReadAngles( eyeMax );

	savefile->ReadFloat( eyeVerticalOffset );
	savefile->ReadFloat( eyeHorizontalOffset );
	savefile->ReadFloat( eyeFocusRate );
	savefile->ReadFloat( headFocusRate );
	savefile->ReadInt( focusAlignTime );

	savefile->ReadJoint( flashJointWorld );
	savefile->ReadInt( muzzleFlashEnd );

	savefile->ReadJoint( focusJoint );
	savefile->ReadJoint( orientationJoint );
	savefile->ReadJoint( flyTiltJoint );

	savefile->ReadBool( restorePhysics );

	// Set the AAS if the character has the correct gravity vector
	idVec3 gravity = spawnArgs.GetVector( "gravityDir", "0 0 -1" );
	gravity *= g_gravity.GetFloat();
	if( gravity == gameLocal.GetGravity() )
	{
		SetAAS();
	}

	SetCombatModel();
	LinkCombat();

	InitMuzzleFlash();

	// Link the script variables back to the scriptobject
	LinkScriptVariables();

	if( restorePhysics )
	{
		RestorePhysics( &physicsObj );
	}
	SetCollisionGroup();	//puncho - ai-avoidance (WP-A3): the group is derived, not saved
	ReadSquadRole();		//puncho - ai-avoidance (WP-A7): so is the role; the squad table was re-read in LoadMap
	ReadCombatLevers();		//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §C): and so are fire_near_friends and the accuracy scale


	//Clean up the emitters
	for( int i = 0; i < funcEmitters.Num(); i++ )
	{
		funcEmitter_t* emitter = funcEmitters.GetIndex( i );
		if( emitter->particle )
		{
			//Destroy the emitters
			emitter->particle->PostEventMS( &EV_Remove, 0 );
		}
	}
	funcEmitters.Clear();

	int emitterCount;
	savefile->ReadInt( emitterCount );
	for( int i = 0; i < emitterCount; i++ )
	{
		funcEmitter_t newEmitter;
		memset( &newEmitter, 0, sizeof( newEmitter ) );

		idStr name;
		savefile->ReadString( name );

		strcpy( newEmitter.name, name.c_str() );

		savefile->ReadJoint( newEmitter.joint );
		savefile->ReadObject( reinterpret_cast<idClass*&>( newEmitter.particle ) );

		funcEmitters.Set( newEmitter.name, newEmitter );
	}

	harvestEnt.Restore( savefile );
	//if(harvestEnt.GetEntity()) {
	//	harvestEnt.GetEntity()->SetParent(this);
	//}

}

/*
=====================
idAI::Spawn
=====================
*/
void idAI::Spawn()
{
	if( worldStore.IsActive() && g_corpses.GetBool() && spawnArgs.GetInt( "persist_lifetime", "-1" ) != 0 )	// HAND: tested in place
	{
		spawnArgs.SetFloat( "burnaway", 0.0f );
	}

	const char*			jointname;
	const idKeyValue*	kv;
	idStr				jointName;
	idAngles			jointScale;
	jointHandle_t		joint;
	idVec3				local_dir;
	bool				talks;

	if( !g_monsters.GetBool() )
	{
		//puncho - E-R7-1: the events the base classes' Spawn posted (idEntity: EV_Hide for "hide", EV_SpawnBind,
		// EV_FindTargets, EV_UpdateCameraTarget) would be served before the remove, on an AI whose physics were never
		// set up (idAI::Hide wrote through the missing clip model at the first ServiceEvents of MapPopulate); the
		// remove is all that is left to do
		idEvent::CancelEvents( this );
		PostEventMS( &EV_Remove, 0 );
		return;
	}

	//puncho - P2b.2.5c: AI_SCHEMA's keyed rows (AI.h), read where team was, after the g_monsters early return
	AI_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	ReadSquadRole();	//puncho - ai-avoidance (WP-A6/A7): the role from the def and the ai_squad marker

	//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B): the test mask of canHitEnemyFromAnim, boxes
	// by default, non-zero the stock mesh test; the launch aims against meshes either way
	//puncho - ai-combat (plans/ai-combat/07-REVIEW-c8.md m3): ReadCombatLevers is the one read; a GetBool here read "0.5" as false, the lever as true
	ReadCombatLevers();	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §C): the ai_squad marker's fire_near_friends, when the marker sets it, wins over the def key; the accuracy scale likewise
	//puncho end

	spawnArgs.GetBool( "talks",					"0",		talks );	// HAND: a local
	if( spawnArgs.GetString( "npc_name", NULL ) != NULL )	// HAND: tested in place
	{
		if( talks )
		{
			talk_state = TALK_OK;
		}
		else
		{
			talk_state = TALK_BUSY;
		}
	}
	else
	{
		talk_state = TALK_NEVER;
	}

	current_cinematic = 0;

	LinkScriptVariables();

	fl.takedamage		= !spawnArgs.GetBool( "noDamage" );	// HAND: fl bitfield
	enemy				= NULL;
	allowMove			= true;
	allowHiddenMovement = false;

	animator.RemoveOriginOffset( true );

	// create combat collision hull for exact collision detection
	SetCombatModel();

	lookMin	= spawnArgs.GetAngles( "look_min", "-80 -75 0" );	// HAND: idAngles has no schema read
	lookMax	= spawnArgs.GetAngles( "look_max", "80 75 0" );	// HAND: idAngles has no schema read

	lookJoints.SetGranularity( 1 );
	lookJointAngles.SetGranularity( 1 );
	kv = spawnArgs.MatchPrefix( "look_joint", NULL );	// HAND: prefix
	while( kv )
	{
		jointName = kv->GetKey();

		// RB: TrenchBroom interop use look_joint.<name> instead so we can build this up using the FGD files
		if( !jointName.StripLeadingOnce( "look_joint " ) )
		{
			jointName.StripLeadingOnce( "look_joint." );
		}
		// RB end

		joint = animator.GetJointHandle( jointName );
		if( joint == INVALID_JOINT )
		{
			gameLocal.Warning( "Unknown look_joint '%s' on entity %s", jointName.c_str(), name.c_str() );
		}
		else
		{
			jointScale = spawnArgs.GetAngles( kv->GetKey(), "0 0 0" );
			jointScale.roll = 0.0f;

			// if no scale on any component, then don't bother adding it.  this may be done to
			// zero out rotation from an inherited entitydef.
			if( jointScale != ang_zero )
			{
				lookJoints.Append( joint );
				lookJointAngles.Append( jointScale );
			}
		}
		kv = spawnArgs.MatchPrefix( "look_joint", kv );	// HAND: prefix
	}

	// calculate joint positions on attack frames so we can do proper "can hit" tests
	CalculateAttackOffsets();

	eyeMin				= spawnArgs.GetAngles( "eye_turn_min", "-10 -30 0" );	// HAND: idAngles has no schema read
	eyeMax				= spawnArgs.GetAngles( "eye_turn_max", "10 30 0" );	// HAND: idAngles has no schema read
	focusAlignTime		= SEC2MS( spawnArgs.GetFloat( "focus_align_time", "1" ) );	// HAND: derived: SEC2MS

	flashJointWorld = animator.GetJointHandle( "flash" );

	if( head.GetEntity() )
	{
		idAnimator* headAnimator = head.GetEntity()->GetAnimator();

		jointname = spawnArgs.GetString( "bone_focus" );	// HAND: a local
		if( *jointname )
		{
			focusJoint = headAnimator->GetJointHandle( jointname );
			if( focusJoint == INVALID_JOINT )
			{
				gameLocal.Warning( "Joint '%s' not found on head on '%s'", jointname, name.c_str() );
			}
		}
	}
	else
	{
		jointname = spawnArgs.GetString( "bone_focus" );	// HAND: a local
		if( *jointname )
		{
			focusJoint = animator.GetJointHandle( jointname );
			if( focusJoint == INVALID_JOINT )
			{
				gameLocal.Warning( "Joint '%s' not found on '%s'", jointname, name.c_str() );
			}
		}
	}

	jointname = spawnArgs.GetString( "bone_orientation" );	// HAND: a local
	if( *jointname )
	{
		orientationJoint = animator.GetJointHandle( jointname );
		if( orientationJoint == INVALID_JOINT )
		{
			gameLocal.Warning( "Joint '%s' not found on '%s'", jointname, name.c_str() );
		}
	}

	jointname = spawnArgs.GetString( "bone_flytilt" );	// HAND: a local
	if( *jointname )
	{
		flyTiltJoint = animator.GetJointHandle( jointname );
		if( flyTiltJoint == INVALID_JOINT )
		{
			gameLocal.Warning( "Joint '%s' not found on '%s'", jointname, name.c_str() );
		}
	}

	InitMuzzleFlash();

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetMass( spawnArgs.GetFloat( "mass", "100" ) );	// HAND: an argument

	if( spawnArgs.GetBool( "big_monster" ) )	// HAND: tested in place
	{
		physicsObj.SetContents( 0 );
		physicsObj.SetClipMask( MASK_MONSTERSOLID & ~CONTENTS_BODY );
	}
	else
	{
		if( use_combat_bbox )
		{
			physicsObj.SetContents( CONTENTS_BODY | CONTENTS_SOLID );
		}
		else
		{
			physicsObj.SetContents( CONTENTS_BODY );
		}
		physicsObj.SetClipMask( MASK_MONSTERSOLID );
	}
	SetCollisionGroup();	//puncho - ai-avoidance (WP-A3)

	// move up to make sure the monster is at least an epsilon above the floor
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() + idVec3( 0, 0, CM_CLIP_EPSILON ) );

	if( num_cinematics )
	{
		physicsObj.SetGravity( vec3_origin );
	}
	else
	{
		idVec3 gravity = spawnArgs.GetVector( "gravityDir", "0 0 -1" );	// HAND: a local
		gravity *= g_gravity.GetFloat();
		physicsObj.SetGravity( gravity );
	}

	SetPhysics( &physicsObj );

	physicsObj.GetGravityAxis().ProjectVector( viewAxis[ 0 ], local_dir );
	current_yaw		= local_dir.ToYaw();
	ideal_yaw		= idMath::AngleNormalize180( current_yaw );

	move.blockTime = 0;

	SetAAS();

	projectile		= NULL;
	projectileDef	= NULL;
	projectileClipModel	= NULL;
	idStr projectileName;
	if( spawnArgs.GetString( "def_projectile", "", projectileName ) && projectileName.Length() )	// HAND: a local
	{
		projectileDef = gameLocal.FindEntityDefDict( projectileName );
		CreateProjectile( vec3_origin, viewAxis[ 0 ] );
		projectileRadius	= projectile.GetEntity()->GetPhysics()->GetClipModel()->GetBounds().GetRadius();
		projectileVelocity	= idProjectile::GetVelocity( projectileDef );
		projectileGravity	= idProjectile::GetGravity( projectileDef );
		projectileSpeed		= projectileVelocity.Length();
		delete projectile.GetEntity();
		projectile = NULL;
	}

	particles.Clear();
	restartParticles = true;
	SpawnParticles( "smokeParticleSystem" );

	if( num_cinematics || spawnArgs.GetBool( "hide" ) || spawnArgs.GetBool( "teleport" ) || spawnArgs.GetBool( "trigger_anim" ) )	// HAND: tested in place
	{
		fl.takedamage = false;
		physicsObj.SetContents( 0 );
		physicsObj.GetClipModel()->Unlink();
		Hide();
	}
	else
	{
		// play a looping ambient sound if we have one
		StartSound( "snd_ambient", SND_CHANNEL_AMBIENT, 0, false, NULL );
	}

	if( health <= 0 )
	{
		gameLocal.Warning( "entity '%s' doesn't have health set", name.c_str() );
		health = 1;
	}

	// set up monster chatter
	SetChatSound();

	BecomeActive( TH_THINK );

	if( af_push_moveables )
	{
		af.SetupPose( this, gameLocal.time );
		af.GetPhysics()->EnableClip();
	}

	// init the move variables
	StopMove( MOVE_STATUS_DONE );
}


void idAI::Gib( const idVec3& dir, const char* damageDefName )
{
	if( harvestEnt.GetEntity() )
	{
		//Let the harvest ent know that we gibbed
		harvestEnt.GetEntity()->Gib();
	}
	idActor::Gib( dir, damageDefName );
}

/*
===================
idAI::InitMuzzleFlash
===================
*/
void idAI::InitMuzzleFlash()
{
	const char*			shader;
	idVec3				flashColor;

	spawnArgs.GetString( "mtr_flashShader", "muzzleflash", &shader );
	spawnArgs.GetVector( "flashColor", "0 0 0", flashColor );
	float flashRadius = spawnArgs.GetFloat( "flashRadius" );
	flashTime = SEC2MS( spawnArgs.GetFloat( "flashTime", "0.25" ) );

	memset( &worldMuzzleFlash, 0, sizeof( worldMuzzleFlash ) );

	worldMuzzleFlash.pointLight = true;
	worldMuzzleFlash.shader = declManager->FindMaterial( shader, false );
	worldMuzzleFlash.shaderParms[ SHADERPARM_RED ] = flashColor[0];
	worldMuzzleFlash.shaderParms[ SHADERPARM_GREEN ] = flashColor[1];
	worldMuzzleFlash.shaderParms[ SHADERPARM_BLUE ] = flashColor[2];
	worldMuzzleFlash.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
	worldMuzzleFlash.shaderParms[ SHADERPARM_TIMESCALE ] = 1.0f;
	worldMuzzleFlash.lightRadius[0] = flashRadius;
	worldMuzzleFlash.lightRadius[1]	= flashRadius;
	worldMuzzleFlash.lightRadius[2]	= flashRadius;
	if( flashRadius > 0.0f )
	{
		Game_ConfigureDynamicOmniEmitter( worldMuzzleFlash );
	}
	worldMuzzleFlash.dynamicShadowFlags |= RL_DYNSHADOW_TRANSIENT;

	worldMuzzleFlashHandle = -1;
}

/*
===================
idAI::List_f
===================
*/
void idAI::List_f( const idCmdArgs& args )
{
	int		e;
	idAI*	check;
	int		count;
	const char* statename;

	count = 0;

	gameLocal.Printf( "%-4s  %-20s %s\n", " Num", "EntityDef", "Name" );
	gameLocal.Printf( "------------------------------------------------\n" );
	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		check = static_cast<idAI*>( gameLocal.entities[ e ] );
		if( !check || !check->IsType( idAI::Type ) )
		{
			continue;
		}

		if( check->state )
		{
			statename = check->state->Name();
		}
		else
		{
			statename = "NULL state";
		}

		gameLocal.Printf( "%4i: %-20s %-20s %s  move: %d\n", e, check->GetEntityDefName(), check->name.c_str(), statename, check->allowMove );
		count++;
	}

	gameLocal.Printf( "...%d monsters\n", count );
}

/*
================
idAI::DormantBegin

called when entity becomes dormant
================
*/
void idAI::DormantBegin()
{
	// since dormant happens on a timer, we wont get to update particles to
	// hidden through the think loop, but we need to hide them though.
	if( particles.Num() )
	{
		for( int i = 0; i < particles.Num(); i++ )
		{
			particles[i].time = 0;
		}
	}

	if( enemyNode.InList() )
	{
		// remove ourselves from the enemy's enemylist
		enemyNode.Remove();
	}
	idActor::DormantBegin();
}

/*
================
idAI::DormantEnd

called when entity wakes from being dormant
================
*/
void idAI::DormantEnd()
{
	if( enemy.GetEntity() && !enemyNode.InList() )
	{
		// let our enemy know we're back on the trail
		enemyNode.AddToEnd( enemy.GetEntity()->enemyList );
	}

	if( particles.Num() )
	{
		for( int i = 0; i < particles.Num(); i++ )
		{
			particles[i].time = gameLocal.time;
		}
	}

	idActor::DormantEnd();
}

/*
=====================
idAI::Think
=====================
*/
idCVar ai_think( "ai_think", "1", CVAR_BOOL, "for testing.." );
void idAI::Think()
{
	// if we are completely closed off from the player, don't do anything at all
	if( gameLocal.entityHot.dormancyCheckedFor != entityNumber && CheckDormant() )	//puncho - P2b.2.2b-i: unless RunEntityThink's lifted test ran it
	{
		return;
	}

	if( !ai_think.GetBool() )
	{
		return;
	}

	//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §2.1, §2.2): the Minions::Think envelope. The Optick
	// bar is RAII; the accumulator is an explicit microsecond pair read together with the before and after
	// copies of the tic block below, so lastThinkStats is this AI's own share (an RAII timer would close
	// after the after-copy and every per-AI figure would read 0). One cvar read per think.
	PROFILE_STATIC_DESC( descThink, "Minions::Think", ::Optick::Category::AI );
	const bool profileThink = ai_profile.GetInteger() != 0;
	idOptionalGpuProfileScope thinkEvent( profileThink ? descThink : NULL, NULL );
	aiTicStats_t statsBefore;		// written and read only under profileThink
	uint64 usThinkStart = 0;
	if( profileThink )
	{
		// the copy goes before the increment: a store into the block right before copying it would stall
		// on store forwarding, and thinks must read 1 in the per-AI delta
		statsBefore = gameLocal.aiStats;
		usThinkStart = Sys_Microseconds();
	}
	//puncho end

	//puncho start - P2b.2.6: the four phases in today's order, the pain flags cleared after the move as stock; under
	// ai_thinkPhases the phase block runs them instead, each over every member before the next
	ThinkSense( gameLocal.previousTime, gameLocal.time );
	ThinkDecide( gameLocal.previousTime, gameLocal.time, false );
	ThinkMove( gameLocal.previousTime, gameLocal.time, false );
	ThinkPresent( gameLocal.previousTime, gameLocal.time );
	//puncho end

	//puncho start - ai-harness: this AI's share of the tic by difference, and the worst AI of the tic by usThink;
	// both only with the timers on, since the g_aiStats 3 list ranks by usThink
	if( profileThink )
	{
		gameLocal.aiStats.usThink += ( int )( Sys_Microseconds() - usThinkStart );
		compile_time_assert( sizeof( aiTicStats_t ) % sizeof( int ) == 0 );
		const int* after = ( const int* )&gameLocal.aiStats;
		const int* before = ( const int* )&statsBefore;
		int* delta = ( int* )&lastThinkStats;
		for( int i = 0; i < ( int )( sizeof( aiTicStats_t ) / sizeof( int ) ); i++ )
		{
			delta[i] = after[i] - before[i];
		}
		if( lastThinkStats.usThink > gameLocal.aiHudStats.worst.usThink )
		{
			gameLocal.aiHudStats.worst = lastThinkStats;
			idStr::Copynz( gameLocal.aiHudStats.worstName, name.c_str(), sizeof( gameLocal.aiHudStats.worstName ) );
		}
	}
	//puncho end
}

//puncho start - P2b.2.6 (plans/map-graph/stages/S2b-2-entity-tables.md §8, K10): Think's four phases
/*
=====================
idAI::ThinkSense

Choose the branch for this tic, clear the enemy and view state, and perceive before the script runs.
=====================
*/
void idAI::ThinkSense( int previousTime, int time )
{
	//puncho start - ai-harness: the think and follower census, inside Think's or the phase block's envelope
	gameLocal.aiStats.thinks++;
	if( minionRole == MINION_ROLE_FOLLOWER )
	{
		gameLocal.aiStats.roleFollowers++;	// ai-avoidance (WP-A7): for the overlay row
	}
	//puncho end

	if( !( GetThinkFlags() & TH_THINK ) )
	{
		thinkBranch = ( GetThinkFlags() & TH_PHYSICS ) ? AI_THINK_PHYSICS : AI_THINK_NONE;
		return;
	}

	// clear out the enemy when he dies or is hidden
	idActor* enemyEnt = enemy.GetEntity();
	if( enemyEnt )
	{
		if( enemyEnt->health <= 0 )
		{
			EnemyDead();
		}
	}
	else if( move.moveType != MOVETYPE_DEAD )
	{
		gameLocal.aiStats.noEnemy++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): a live thinking monster with no enemy; nothing added on the enemy path
	}

	current_yaw += deltaViewAngles.yaw;
	ideal_yaw = idMath::AngleNormalize180( ideal_yaw + deltaViewAngles.yaw );
	deltaViewAngles.Zero();
	viewAxis = idAngles( 0, current_yaw, 0 ).ToMat3();

	if( num_cinematics )
	{
		thinkBranch = AI_THINK_CINEMATIC;
		return;
	}
	else if( !allowHiddenMovement && IsHidden() )
	{
		// hidden monsters
		thinkBranch = AI_THINK_HIDDEN;
		return;
	}
	else
	{
		// clear the ik before we do anything else so the skeleton doesn't get updated twice
		walkIK.ClearJointMods();

		switch( move.moveType )
		{
			case MOVETYPE_DEAD :
				thinkBranch = AI_THINK_DEAD;
				return;

			case MOVETYPE_FLY :
				thinkBranch = AI_THINK_FLY;
				break;

			case MOVETYPE_STATIC :
				thinkBranch = AI_THINK_STATIC;
				break;

			case MOVETYPE_ANIM :
				thinkBranch = AI_THINK_ANIM;
				break;

			case MOVETYPE_SLIDE :
				thinkBranch = AI_THINK_SLIDE;
				break;

			default:
				thinkBranch = AI_THINK_OTHER;
				return;
		}
	}

	//puncho start - ai-harness: Minions::Decide::Perceive, braced here and not at the function top because
	// Event_LocateEnemy also calls UpdateEnemyPosition from script, inside Decide::Script (00-PLAN.md §2.1)
	{
		PROFILE_STATIC_DESC( descPerceive, "Minions::Decide::Perceive", ::Optick::Category::AI );
		idAIProfileScope scopePerceive( gameLocal.aiStats.usPerceive, descPerceive );
		UpdateEnemyPosition();
	}
	//puncho end
}

/*
=====================
idAI::ThinkDecide

Run the chosen branch's script; the phase block clears this member's pain before the next member decides.
=====================
*/
void idAI::ThinkDecide( int previousTime, int time, bool phased )
{
	switch( thinkBranch )
	{
		case AI_THINK_HIDDEN :
		case AI_THINK_DEAD :
		case AI_THINK_FLY :
		case AI_THINK_STATIC :
		case AI_THINK_ANIM :
		case AI_THINK_SLIDE :
			UpdateAIScript();
			break;

		default:
			break;	// none, physics, cinematic, other: no script
	}

	//puncho start - P2b.2.6 (F19): in the phase block this member's pain flags are cleared right after its own script, so
	// damage a later member's decide or any move deals waits for its next script; Think clears them after the move
	if( phased && thinkBranch >= AI_THINK_CINEMATIC )
	{
		AI_PAIN = false;
		AI_SPECIAL_DAMAGE = 0;
		AI_PUSHED = false;
	}
	//puncho end
}

/*
=====================
idAI::ThinkMove

Move the chosen branch, then push moveables; a phased monster killed after sense moves as the dead do.
=====================
*/
void idAI::ThinkMove( int previousTime, int time, bool phased )
{
	int branch = thinkBranch;
	//puncho - P2b.2.6: in the phase block a monster another member killed after its sense phase moves as the dead do
	if( phased && branch > AI_THINK_DEAD && move.moveType == MOVETYPE_DEAD )
	{
		branch = AI_THINK_DEAD;
	}
	switch( branch )
	{
		case AI_THINK_PHYSICS :
			//puncho start - ai-harness: Minions::Move::Physics, so the Anim::Controllers reached through RunPhysics stays inside usMovePhysics (00-PLAN.md §2.1, D2)
			{
				PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
				idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
				RunPhysics();
			}
			//puncho end
			break;

		case AI_THINK_CINEMATIC :
			if( !IsHidden() && torsoAnim.AnimDone( 0 ) )
			{
				PlayCinematic();
			}
			//puncho start - ai-harness: Minions::Move::Physics, so the Anim::Controllers reached through RunPhysics stays inside usMovePhysics (00-PLAN.md §2.1, D2)
			{
				PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
				idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
				RunPhysics();
			}
			//puncho end
			break;

		case AI_THINK_DEAD :
			// dead monsters
			DeadMove();
			break;

		case AI_THINK_FLY :
			// flying monsters
			FlyMove();
			PlayChatter();
			CheckBlink();
			break;

		case AI_THINK_STATIC :
			// static monsters
			StaticMove();
			PlayChatter();
			CheckBlink();
			break;

		case AI_THINK_ANIM :
			// animation based movement
			AnimMove();
			PlayChatter();
			CheckBlink();
			break;

		case AI_THINK_SLIDE :
			// velocity based movement
			SlideMove();
			PlayChatter();
			CheckBlink();
			break;

		default:
			break;	// none, hidden, other
	}
	if( !phased && thinkBranch >= AI_THINK_CINEMATIC )
	{
		// clear pain flag so that we recieve any damage between now and the next time we run the script
		AI_PAIN = false;
		AI_SPECIAL_DAMAGE = 0;
		AI_PUSHED = false;
	}

	if( af_push_moveables )
	{
		PushWithAF();
	}
}

/*
=====================
idAI::ThinkPresent

Service hidden animation, update effects and presentation, and draw the health display.
=====================
*/
void idAI::ThinkPresent( int previousTime, int time )
{
	if( fl.hidden && allowHiddenMovement )
	{
		// UpdateAnimation won't call frame commands when hidden, so call them here when we allow hidden movement
		animator.ServiceAnims( previousTime, time );
	}
	/*	this still draws in retail builds.. not sure why.. don't care at this point.
		if ( !aas && developer.GetBool() && !fl.hidden && !num_cinematics ) {
			gameRenderWorld->DrawText( "No AAS", physicsObj.GetAbsBounds().GetCenter(), 0.1f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1, 1 );
		}
	*/

	UpdateMuzzleFlash();
	//puncho start - ai-harness: Anim::Update, braced because idAnimatedEntity::UpdateAnimation is shared (00-PLAN.md §2.1)
	{
		PROFILE_STATIC_DESC( descAnimUpdate, "Anim::Update", ::Optick::Category::Animation );
		idAIProfileScope scopeAnimUpdate( gameLocal.aiStats.usAnimUpdate, descAnimUpdate );
		UpdateAnimation();
	}
	//puncho end
	UpdateParticles();
	Present();
	UpdateDamageEffects();
	LinkCombat();

	if( ai_showHealth.GetBool() )
	{
		idVec3 aboveHead( 0, 0, 20 );
		gameRenderWorld->DrawText( va( "%d", ( int )health ), this->GetEyePosition() + aboveHead, 0.5f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3() );
	}
}
//puncho end

/***********************************************************************

	AI script state management

***********************************************************************/

/*
=====================
idAI::LinkScriptVariables
=====================
*/
void idAI::LinkScriptVariables()
{
	AI_TALK.LinkTo(	scriptObject, "AI_TALK" );
	AI_DAMAGE.LinkTo(	scriptObject, "AI_DAMAGE" );
	AI_PAIN.LinkTo(	scriptObject, "AI_PAIN" );
	AI_SPECIAL_DAMAGE.LinkTo(	scriptObject, "AI_SPECIAL_DAMAGE" );
	AI_DEAD.LinkTo(	scriptObject, "AI_DEAD" );
	AI_ENEMY_VISIBLE.LinkTo(	scriptObject, "AI_ENEMY_VISIBLE" );
	AI_ENEMY_IN_FOV.LinkTo(	scriptObject, "AI_ENEMY_IN_FOV" );
	AI_ENEMY_DEAD.LinkTo(	scriptObject, "AI_ENEMY_DEAD" );
	AI_MOVE_DONE.LinkTo(	scriptObject, "AI_MOVE_DONE" );
	AI_ONGROUND.LinkTo(	scriptObject, "AI_ONGROUND" );
	AI_ACTIVATED.LinkTo(	scriptObject, "AI_ACTIVATED" );
	AI_FORWARD.LinkTo(	scriptObject, "AI_FORWARD" );
	AI_JUMP.LinkTo(	scriptObject, "AI_JUMP" );
	AI_BLOCKED.LinkTo(	scriptObject, "AI_BLOCKED" );
	AI_DEST_UNREACHABLE.LinkTo( scriptObject, "AI_DEST_UNREACHABLE" );
	AI_HIT_ENEMY.LinkTo(	scriptObject, "AI_HIT_ENEMY" );
	AI_OBSTACLE_IN_PATH.LinkTo(	scriptObject, "AI_OBSTACLE_IN_PATH" );
	AI_PUSHED.LinkTo(	scriptObject, "AI_PUSHED" );
}

/*
=====================
idAI::UpdateAIScript
=====================
*/
void idAI::UpdateAIScript()
{
	//puncho start - ai-harness: Minions::Decide::Script, the state thread and the anim-state threads (00-PLAN.md §2.1, U1)
	PROFILE_STATIC_DESC( descScript, "Minions::Decide::Script", ::Optick::Category::Script );
	idAIProfileScope scopeScript( gameLocal.aiStats.usScript, descScript );
	//puncho end

	UpdateScript();

	// clear the hit enemy flag so we catch the next time we hit someone
	AI_HIT_ENEMY = false;

	if( allowHiddenMovement || !IsHidden() )
	{
		// update the animstate if we're not hidden
		UpdateAnimState();
	}
}

/***********************************************************************

	navigation

***********************************************************************/

/*
============
idAI::KickObstacles
============
*/
void idAI::KickObstacles( const idVec3& dir, float force, idEntity* alwaysKick )
{
	int i, numListedClipModels;
	idBounds clipBounds;
	idEntity* obEnt;
	idClipModel* clipModel;
	int clipmask;
	idVec3 org;
	idVec3 forceVec;
	idVec3 delta;
	idVec2 perpendicular;

	org = physicsObj.GetOrigin();

	// find all possible obstacles
	clipBounds = physicsObj.GetAbsBounds();
	clipBounds.TranslateSelf( dir * 32.0f );
	clipBounds.ExpandSelf( 8.0f );
	clipBounds.AddPoint( org );
	clipmask = physicsObj.GetClipMask();
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idAI::KickObstacles" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	numListedClipModels = gameLocal.clip.ClipModelsTouchingBounds( clipBounds, clipmask, clipModelList, MAX_GENTITIES );
	scratch.Trim( clipModelList, numListedClipModels );
	//puncho end
	for( i = 0; i < numListedClipModels; i++ )
	{
		clipModel = clipModelList[i];
		obEnt = clipModel->GetEntity();
		if( obEnt == alwaysKick )
		{
			// we'll kick this one outside the loop
			continue;
		}

		if( !clipModel->IsTraceModel() )
		{
			continue;
		}

		if( obEnt->IsType( idMoveable::Type ) && obEnt->GetPhysics()->IsPushable() )
		{
			delta = obEnt->GetPhysics()->GetOrigin() - org;
			delta.NormalizeFast();
			perpendicular.x = -delta.y;
			perpendicular.y = delta.x;
			delta.z += 0.5f;
			delta.ToVec2() += perpendicular * gameLocal.random.CRandomFloat() * 0.5f;
			forceVec = delta * force * obEnt->GetPhysics()->GetMass();
			obEnt->ApplyImpulse( this, 0, obEnt->GetPhysics()->GetOrigin(), forceVec );
		}
	}

	if( alwaysKick )
	{
		delta = alwaysKick->GetPhysics()->GetOrigin() - org;
		delta.NormalizeFast();
		perpendicular.x = -delta.y;
		perpendicular.y = delta.x;
		delta.z += 0.5f;
		delta.ToVec2() += perpendicular * gameLocal.random.CRandomFloat() * 0.5f;
		forceVec = delta * force * alwaysKick->GetPhysics()->GetMass();
		alwaysKick->ApplyImpulse( this, 0, alwaysKick->GetPhysics()->GetOrigin(), forceVec );
	}
}

/*
============
ValidForBounds
============
*/
bool ValidForBounds( const idAASSettings* settings, const idBounds& bounds )
{
	int i;

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < settings->boundingBoxes[0][0][i] )
		{
			return false;
		}
		if( bounds[1][i] > settings->boundingBoxes[0][1][i] )
		{
			return false;
		}
	}
	return true;
}

/*
=====================
idAI::SetAAS
=====================
*/
void idAI::SetAAS()
{
	idStr use_aas;

	spawnArgs.GetString( "use_aas", NULL, use_aas );
	aas = gameLocal.GetAAS( use_aas );
	if( aas )
	{
		const idAASSettings* settings = aas->GetSettings();
		if( settings )
		{
			if( !ValidForBounds( settings, physicsObj.GetBounds() ) )
			{
				gameLocal.Error( "%s cannot use use_aas %s\n", name.c_str(), use_aas.c_str() );
			}
			float height = settings->maxStepHeight;
			physicsObj.SetMaxStepHeight( height );
			return;
		}
		else
		{
			aas = NULL;
		}
	}
	gameLocal.Printf( "WARNING: %s has no AAS file\n", name.c_str() );
}

/*
=====================
idAI::DrawRoute
=====================
*/
void idAI::DrawRoute() const
{
	if( aas && move.toAreaNum && move.moveCommand != MOVE_NONE && move.moveCommand != MOVE_WANDER && move.moveCommand != MOVE_FACE_ENEMY && move.moveCommand != MOVE_FACE_ENTITY && move.moveCommand != MOVE_TO_POSITION_DIRECT )
	{
		if( move.moveType == MOVETYPE_FLY )
		{
			aas->ShowFlyPath( physicsObj.GetOrigin(), move.toAreaNum, move.moveDest );
		}
		else
		{
			aas->ShowWalkPath( physicsObj.GetOrigin(), move.toAreaNum, move.moveDest );
		}
	}
}

/*
=====================
idAI::ReachedPos
=====================
*/
bool idAI::ReachedPos( const idVec3& pos, const moveCommand_t moveCommand ) const
{
	if( move.moveType == MOVETYPE_SLIDE )
	{
		idBounds bnds( idVec3( -4, -4.0f, -8.0f ), idVec3( 4.0f, 4.0f, 64.0f ) );
		bnds.TranslateSelf( physicsObj.GetOrigin() );
		if( bnds.ContainsPoint( pos ) )
		{
			return true;
		}
	}
	else
	{
		if( ( moveCommand == MOVE_TO_ENEMY ) || ( moveCommand == MOVE_TO_ENTITY ) )
		{
			if( physicsObj.GetAbsBounds().IntersectsBounds( idBounds( pos ).Expand( 8.0f ) ) )
			{
				return true;
			}
		}
		else
		{
			idBounds bnds( idVec3( -16.0, -16.0f, -8.0f ), idVec3( 16.0, 16.0f, 64.0f ) );
			bnds.TranslateSelf( physicsObj.GetOrigin() );
			if( bnds.ContainsPoint( pos ) )
			{
				return true;
			}
		}
	}
	return false;
}

/*
=====================
idAI::PointReachableAreaNum
=====================
*/
int idAI::PointReachableAreaNum( const idVec3& pos, const float boundsScale ) const
{
	int areaNum;
	idVec3 size;
	idBounds bounds;

	if( !aas )
	{
		return 0;
	}

	size = aas->GetSettings()->boundingBoxes[0][1] * boundsScale;
	bounds[0] = -size;
	size.z = 32.0f;
	bounds[1] = size;

	if( move.moveType == MOVETYPE_FLY )
	{
		areaNum = aas->PointReachableAreaNum( pos, bounds, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY );
	}
	else
	{
		areaNum = aas->PointReachableAreaNum( pos, bounds, AREA_REACHABLE_WALK );
	}

	return areaNum;
}

/*
=====================
idAI::PathToGoal
=====================
*/
bool idAI::PathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const
{
	//puncho start - ai-harness: Path::Requests at the choke point, wherever it is called from (00-PLAN.md §2.1, D3);
	// pathFailed counts every false return, the three early outs included
	PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
	idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
	gameLocal.aiStats.pathRequests++;
	//puncho end

	idVec3 org;
	idVec3 goal;

	if( !aas )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	org = origin;
	aas->PushPointIntoAreaNum( areaNum, org );
	if( !areaNum )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	goal = goalOrigin;
	aas->PushPointIntoAreaNum( goalAreaNum, goal );
	if( !goalAreaNum )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	//puncho start - ai-harness: the result is kept in a local so the failure can be counted
	bool found;
	if( move.moveType == MOVETYPE_FLY )
	{
		found = aas->FlyPathToGoal( path, areaNum, org, goalAreaNum, goal, travelFlags );
	}
	else
	{
		found = aas->WalkPathToGoal( path, areaNum, org, goalAreaNum, goal, travelFlags );
	}
	if( !found )
	{
		gameLocal.aiStats.pathFailed++;
	}
	return found;
	//puncho end
}

/*
=====================
idAI::HasPathToGoal

PathToGoal's answer for the callers that do not read the path, which is all of them but GetMovePos: the path's points,
tested every 8 units, were most of what a monster's path asks cost
=====================
*/
bool idAI::HasPathToGoal( int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const
{
	bool found;
	{
		PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
		idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
		gameLocal.aiStats.pathRequests++;

		found = aas != NULL && areaNum != 0 && goalAreaNum != 0 &&
				aas->HasPathToGoal( areaNum, origin, goalAreaNum, goalOrigin, travelFlags, move.moveType == MOVETYPE_FLY );
		if( !found )
		{
			gameLocal.aiStats.pathFailed++;
		}
	}
	if( ai_verifyAsks.GetBool() )
	{
		aasPath_t path;
		const bool oldFound = PathToGoal( path, areaNum, origin, goalAreaNum, goalOrigin );
		AI_VerifyAsk( AI_VERIFY_PATH, oldFound == found, va( "%s: area %d to %d, travel flags %x", name.c_str(), areaNum, goalAreaNum, travelFlags ) );
		return oldFound;
	}
	return found;
}

/*
=====================
AI_VerifyAsk

ai_verifyAsks: counts one ask that was answered both ways and prints the first 20 differences of its kind; every 5 seconds
of game time one line with the counts
=====================
*/
void AI_VerifyAsk( aiVerify_t kind, bool same, const char* who )
{
	static const char* const kinds[NUM_AI_VERIFY] = { "path", "area", "enemy position", "shot" };
	static int asks[NUM_AI_VERIFY];
	static int differences[NUM_AI_VERIFY];
	static int lastPrint;

	asks[kind]++;
	if( !same && ++differences[kind] <= 20 )
	{
		gameLocal.Warning( "ai_verifyAsks: %s answered differently: %s", kinds[kind], who );
	}
	if( gameLocal.framenum < lastPrint || gameLocal.framenum >= lastPrint + 300 )
	{
		lastPrint = gameLocal.framenum;
		gameLocal.Printf( "ai_verifyAsks: asks and differences: path %d, %d; area %d, %d; enemy position %d, %d; shot %d, %d\n",
						  asks[0], differences[0], asks[1], differences[1], asks[2], differences[2], asks[3], differences[3] );
	}
}

/*
=====================
idAI::TravelDistance

Returns the approximate travel distance from one position to the goal, or if no AAS, the straight line distance.

This is feakin' slow, so it's not good to do it too many times per frame.  It also is slower the further you
are from the goal, so try to break the goals up into shorter distances.
=====================
*/
float idAI::TravelDistance( const idVec3& start, const idVec3& end ) const
{
	int			fromArea;
	int			toArea;
	float		dist;
	idVec2		delta;
	aasPath_t	path;

	if( !aas )
	{
		// no aas, so just take the straight line distance
		delta = end.ToVec2() - start.ToVec2();
		dist = delta.LengthFast();

		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorBlue, start, end, 1, false );
			gameRenderWorld->DrawText( va( "%d", ( int )dist ), ( start + end ) * 0.5f, 0.1f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3() );
		}

		return dist;
	}

	fromArea = PointReachableAreaNum( start );
	toArea = PointReachableAreaNum( end );

	if( !fromArea || !toArea )
	{
		// can't seem to get there
		return -1;
	}

	if( fromArea == toArea )
	{
		// same area, so just take the straight line distance
		delta = end.ToVec2() - start.ToVec2();
		dist = delta.LengthFast();

		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorBlue, start, end, 1, false );
			gameRenderWorld->DrawText( va( "%d", ( int )dist ), ( start + end ) * 0.5f, 0.1f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3() );
		}

		return dist;
	}

	idReachability* reach;
	int travelTime;
	//puncho start - ai-harness: the direct route query is a Path::Requests leaf, braced at the call (00-PLAN.md §2.1)
	bool routed;
	{
		PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
		idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
		routed = aas->RouteToGoalArea( fromArea, start, toArea, travelFlags, travelTime, &reach );
	}
	if( !routed )
	{
		return -1;
	}
	//puncho end

	if( ai_debugMove.GetBool() )
	{
		if( move.moveType == MOVETYPE_FLY )
		{
			aas->ShowFlyPath( start, toArea, end );
		}
		else
		{
			aas->ShowWalkPath( start, toArea, end );
		}
	}

	return travelTime;
}

/*
=====================
idAI::StopMove
=====================
*/
void idAI::StopMove( moveStatus_t status )
{
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	move.moveCommand	= MOVE_NONE;
	move.moveStatus		= status;
	move.toAreaNum		= 0;
	move.goalEntity		= NULL;
	move.moveDest		= physicsObj.GetOrigin();
	AI_DEST_UNREACHABLE	= false;
	AI_OBSTACLE_IN_PATH = false;
	AI_BLOCKED			= false;
	move.startTime		= gameLocal.time;
	move.duration		= 0;
	move.range			= 0.0f;
	move.speed			= 0.0f;
	move.anim			= 0;
	move.moveDir.Zero();
	move.lastMoveOrigin.Zero();
	move.lastMoveTime	= gameLocal.time;
}

/*
=====================
idAI::FaceEnemy

Continually face the enemy's last known position.  MoveDone is always true in this case.
=====================
*/
bool idAI::FaceEnemy()
{
	idActor* enemyEnt = enemy.GetEntity();
	if( !enemyEnt )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	TurnToward( lastVisibleEnemyPos );
	move.goalEntity		= enemyEnt;
	move.moveDest		= physicsObj.GetOrigin();
	move.moveCommand	= MOVE_FACE_ENEMY;
	move.moveStatus		= MOVE_STATUS_WAITING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	AI_DEST_UNREACHABLE = false;

	return true;
}

/*
=====================
idAI::FaceEntity

Continually face the entity position.  MoveDone is always true in this case.
=====================
*/
bool idAI::FaceEntity( idEntity* ent )
{
	if( !ent )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	idVec3 entityOrg = ent->GetPhysics()->GetOrigin();
	TurnToward( entityOrg );
	move.goalEntity		= ent;
	move.moveDest		= physicsObj.GetOrigin();
	move.moveCommand	= MOVE_FACE_ENTITY;
	move.moveStatus		= MOVE_STATUS_WAITING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	AI_DEST_UNREACHABLE = false;

	return true;
}

/*
=====================
idAI::DirectMoveToPosition
=====================
*/
bool idAI::DirectMoveToPosition( const idVec3& pos )
{
	if( ReachedPos( pos, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= pos;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_TO_POSITION_DIRECT;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	if( move.moveType == MOVETYPE_FLY )
	{
		idVec3 dir = pos - physicsObj.GetOrigin();
		dir.Normalize();
		dir *= fly_speed;
		physicsObj.SetLinearVelocity( dir );
	}

	return true;
}

/*
=====================
idAI::MoveToEnemyHeight
=====================
*/
bool idAI::MoveToEnemyHeight()
{
	idActor*	enemyEnt = enemy.GetEntity();

	if( !enemyEnt || ( move.moveType != MOVETYPE_FLY ) )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	move.moveDest.z		= lastVisibleEnemyPos.z + enemyEnt->EyeOffset().z + fly_offset;
	move.goalEntity		= enemyEnt;
	move.moveCommand	= MOVE_TO_ENEMYHEIGHT;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= false;

	return true;
}

/*
=====================
idAI::MoveToEnemy
=====================
*/
bool idAI::MoveToEnemy()
{
	int			areaNum;
	idActor*		enemyEnt = enemy.GetEntity();

	if( !enemyEnt )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	if( ReachedPos( lastVisibleReachableEnemyPos, MOVE_TO_ENEMY ) )
	{
		if( !ReachedPos( lastVisibleEnemyPos, MOVE_TO_ENEMY ) || !AI_ENEMY_VISIBLE )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	idVec3 pos = lastVisibleReachableEnemyPos;

	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNum( pos );
		aas->PushPointIntoAreaNum( move.toAreaNum, pos );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !HasPathToGoal( areaNum, physicsObj.GetOrigin(), move.toAreaNum, pos ) )
		{
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum )
	{
		// if only trying to update the enemy position
		if( move.moveCommand == MOVE_TO_ENEMY )
		{
			if( !aas )
			{
				// keep the move destination up to date for wandering
				move.moveDest = pos;
			}
			return false;
		}

		if( !NewWanderDir( pos ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( move.moveCommand != MOVE_TO_ENEMY )
	{
		move.moveCommand	= MOVE_TO_ENEMY;
		move.startTime		= gameLocal.time;
	}

	move.moveDest		= pos;
	move.goalEntity		= enemyEnt;
	move.speed			= fly_speed;
	move.moveStatus		= MOVE_STATUS_MOVING;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToEntity
=====================
*/
bool idAI::MoveToEntity( idEntity* ent )
{
	int			areaNum;
	idVec3		pos;

	if( !ent )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	pos = ent->GetPhysics()->GetOrigin();
	if( ( move.moveType != MOVETYPE_FLY ) && ( ( move.moveCommand != MOVE_TO_ENTITY ) || ( move.goalEntityOrigin != pos ) ) )
	{
		ent->GetFloorPos( 64.0f, pos );
	}

	if( ReachedPos( pos, MOVE_TO_ENTITY ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNum( pos );
		aas->PushPointIntoAreaNum( move.toAreaNum, pos );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !HasPathToGoal( areaNum, physicsObj.GetOrigin(), move.toAreaNum, pos ) )
		{
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum )
	{
		// if only trying to update the entity position
		if( move.moveCommand == MOVE_TO_ENTITY )
		{
			if( !aas )
			{
				// keep the move destination up to date for wandering
				move.moveDest = pos;
			}
			return false;
		}

		if( !NewWanderDir( pos ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( ( move.moveCommand != MOVE_TO_ENTITY ) || ( move.goalEntity.GetEntity() != ent ) )
	{
		move.startTime		= gameLocal.time;
		move.goalEntity		= ent;
		move.moveCommand	= MOVE_TO_ENTITY;
	}

	move.moveDest			= pos;
	move.goalEntityOrigin	= ent->GetPhysics()->GetOrigin();
	move.moveStatus			= MOVE_STATUS_MOVING;
	move.speed				= fly_speed;
	AI_MOVE_DONE			= false;
	AI_DEST_UNREACHABLE		= false;
	AI_FORWARD				= true;

	return true;
}

/*
=====================
idAI::MoveOutOfRange
=====================
*/
bool idAI::MoveOutOfRange( idEntity* ent, float range )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		goal;
	idBounds		bounds;
	idVec3			pos;

	if( !aas || !ent )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster is getting close to as an obstacle
	obstacle.absBounds = ent->GetPhysics()->GetAbsBounds();

	if( ent == enemy.GetEntity() )
	{
		pos = lastVisibleEnemyPos;
	}
	else
	{
		pos = ent->GetPhysics()->GetOrigin();
	}

	idAASFindAreaOutOfRange findGoal( pos, range );
	if( !aas->FindNearestGoal( goal, areaNum, org, pos, travelFlags, &obstacle, 1, findGoal ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	if( ReachedPos( goal.origin, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= goal.origin;
	move.toAreaNum		= goal.areaNum;
	move.goalEntity		= ent;
	move.moveCommand	= MOVE_OUT_OF_RANGE;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.range			= range;
	move.speed			= fly_speed;
	move.startTime		= gameLocal.time;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToAttackPosition
=====================
*/
bool idAI::MoveToAttackPosition( idEntity* ent, int attack_anim )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		goal;
	idBounds		bounds;
	idVec3			pos;

	if( !aas || !ent )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster is getting close to as an obstacle
	obstacle.absBounds = ent->GetPhysics()->GetAbsBounds();

	if( ent == enemy.GetEntity() )
	{
		pos = lastVisibleEnemyPos;
	}
	else
	{
		pos = ent->GetPhysics()->GetOrigin();
	}

	gameLocal.aiStats.attackPosSearches++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one FindNearestGoal per call from here
	idAASFindAttackPosition findGoal( this, physicsObj.GetGravityAxis(), ent, pos, missileLaunchOffset[ attack_anim ] );
	if( !aas->FindNearestGoal( goal, areaNum, org, pos, travelFlags, &obstacle, 1, findGoal ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveDest		= goal.origin;
	move.toAreaNum		= goal.areaNum;
	move.goalEntity		= ent;
	move.moveCommand	= MOVE_TO_ATTACK_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.speed			= fly_speed;
	move.startTime		= gameLocal.time;
	move.anim			= attack_anim;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToPosition
=====================
*/
bool idAI::MoveToPosition( const idVec3& pos )
{
	idVec3		org;
	int			areaNum;

	if( ReachedPos( pos, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	org = pos;
	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNum( org );
		aas->PushPointIntoAreaNum( move.toAreaNum, org );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !HasPathToGoal( areaNum, physicsObj.GetOrigin(), move.toAreaNum, org ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum && !NewWanderDir( org ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveDest		= org;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_TO_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToCover
=====================
*/
bool idAI::MoveToCover( idEntity* entity, const idVec3& hideFromPos )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		hideGoal;
	idBounds		bounds;

	if( !aas || !entity )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster tries to hide from as an obstacle
	obstacle.absBounds = entity->GetPhysics()->GetAbsBounds();

	gameLocal.aiStats.coverSearches++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one FindNearestGoal per call from here
	idAASFindCover findCover( hideFromPos );
	if( !aas->FindNearestGoal( hideGoal, areaNum, org, hideFromPos, travelFlags, &obstacle, 1, findCover ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	if( ReachedPos( hideGoal.origin, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= hideGoal.origin;
	move.toAreaNum		= hideGoal.areaNum;
	move.goalEntity		= entity;
	move.moveCommand	= MOVE_TO_COVER;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::SlideToPosition
=====================
*/
bool idAI::SlideToPosition( const idVec3& pos, float time )
{
	StopMove( MOVE_STATUS_DONE );

	move.moveDest		= pos;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_SLIDE_TO_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.duration		= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( time ) );
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= false;

	if( move.duration > 0 )
	{
		move.moveDir = ( pos - physicsObj.GetOrigin() ) / MS2SEC( move.duration );
		if( move.moveType != MOVETYPE_FLY )
		{
			move.moveDir.z = 0.0f;
		}
		move.speed = move.moveDir.LengthFast();
	}

	return true;
}

/*
=====================
idAI::WanderAround
=====================
*/
bool idAI::WanderAround()
{
	StopMove( MOVE_STATUS_DONE );

	move.moveDest = physicsObj.GetOrigin() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 256.0f;
	if( !NewWanderDir( move.moveDest ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveCommand	= MOVE_WANDER;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveDone
=====================
*/
bool idAI::MoveDone() const
{
	return ( move.moveCommand == MOVE_NONE );
}

/*
================
idAI::StepDirection
================
*/
bool idAI::StepDirection( float dir )
{
	predictedPath_t path;
	idVec3 org;

	move.wanderYaw = dir;
	move.moveDir = idAngles( 0, move.wanderYaw, 0 ).ToForward();

	org = physicsObj.GetOrigin();

	idAI::PredictPath( this, aas, org, move.moveDir * 48.0f, 1000, 1000, ( move.moveType == MOVETYPE_FLY ) ? SE_BLOCKED : ( SE_ENTER_OBSTACLE | SE_BLOCKED | SE_ENTER_LEDGE_AREA ), path );

	if( path.blockingEntity && ( ( move.moveCommand == MOVE_TO_ENEMY ) || ( move.moveCommand == MOVE_TO_ENTITY ) ) && ( path.blockingEntity == move.goalEntity.GetEntity() ) )
	{
		// don't report being blocked if we ran into our goal entity
		return true;
	}

	if( ( move.moveType == MOVETYPE_FLY ) && ( path.endEvent == SE_BLOCKED ) )
	{
		float z;

		move.moveDir = path.endVelocity * 1.0f / 48.0f;

		// trace down to the floor and see if we can go forward
		idAI::PredictPath( this, aas, org, idVec3( 0.0f, 0.0f, -1024.0f ), 1000, 1000, SE_BLOCKED, path );

		idVec3 floorPos = path.endPos;
		idAI::PredictPath( this, aas, floorPos, move.moveDir * 48.0f, 1000, 1000, SE_BLOCKED, path );
		if( !path.endEvent )
		{
			move.moveDir.z = -1.0f;
			return true;
		}

		// trace up to see if we can go over something and go forward
		idAI::PredictPath( this, aas, org, idVec3( 0.0f, 0.0f, 256.0f ), 1000, 1000, SE_BLOCKED, path );

		idVec3 ceilingPos = path.endPos;

		for( z = org.z; z <= ceilingPos.z + 64.0f; z += 64.0f )
		{
			idVec3 start;
			if( z <= ceilingPos.z )
			{
				start.x = org.x;
				start.y = org.y;
				start.z = z;
			}
			else
			{
				start = ceilingPos;
			}
			idAI::PredictPath( this, aas, start, move.moveDir * 48.0f, 1000, 1000, SE_BLOCKED, path );
			if( !path.endEvent )
			{
				move.moveDir.z = 1.0f;
				return true;
			}
		}
		return false;
	}

	return ( path.endEvent == 0 );
}

/*
================
idAI::NewWanderDir
================
*/
bool idAI::NewWanderDir( const idVec3& dest )
{
	float	deltax, deltay;
	float	d[ 3 ];
	float	tdir, olddir, turnaround;

	move.nextWanderTime = gameLocal.time + ( gameLocal.random.RandomFloat() * 500 + 500 );

	olddir = idMath::AngleNormalize360( ( int )( current_yaw / 45 ) * 45 );
	turnaround = idMath::AngleNormalize360( olddir - 180 );

	idVec3 org = physicsObj.GetOrigin();
	deltax = dest.x - org.x;
	deltay = dest.y - org.y;
	if( deltax > 10 )
	{
		d[ 1 ] = 0;
	}
	else if( deltax < -10 )
	{
		d[ 1 ] = 180;
	}
	else
	{
		d[ 1 ] = DI_NODIR;
	}

	if( deltay < -10 )
	{
		d[ 2 ] = 270;
	}
	else if( deltay > 10 )
	{
		d[ 2 ] = 90;
	}
	else
	{
		d[ 2 ] = DI_NODIR;
	}

	// try direct route
	if( d[ 1 ] != DI_NODIR && d[ 2 ] != DI_NODIR )
	{
		if( d[ 1 ] == 0 )
		{
			tdir = d[ 2 ] == 90 ? 45 : 315;
		}
		else
		{
			tdir = d[ 2 ] == 90 ? 135 : 215;
		}

		if( tdir != turnaround && StepDirection( tdir ) )
		{
			return true;
		}
	}

	// try other directions
	if( ( gameLocal.random.RandomInt() & 1 ) || idMath::Fabs( deltay ) > idMath::Fabs( deltax ) )
	{
		tdir = d[ 1 ];
		d[ 1 ] = d[ 2 ];
		d[ 2 ] = tdir;
	}

	if( d[ 1 ] != DI_NODIR && d[ 1 ] != turnaround && StepDirection( d[1] ) )
	{
		return true;
	}

	if( d[ 2 ] != DI_NODIR && d[ 2 ] != turnaround	&& StepDirection( d[ 2 ] ) )
	{
		return true;
	}

	// there is no direct path to the player, so pick another direction
	if( olddir != DI_NODIR && StepDirection( olddir ) )
	{
		return true;
	}

	// randomly determine direction of search
	if( gameLocal.random.RandomInt() & 1 )
	{
		for( tdir = 0; tdir <= 315; tdir += 45 )
		{
			if( tdir != turnaround && StepDirection( tdir ) )
			{
				return true;
			}
		}
	}
	else
	{
		for( tdir = 315; tdir >= 0; tdir -= 45 )
		{
			if( tdir != turnaround && StepDirection( tdir ) )
			{
				return true;
			}
		}
	}

	if( turnaround != DI_NODIR && StepDirection( turnaround ) )
	{
		return true;
	}

	// can't move
	StopMove( MOVE_STATUS_DEST_UNREACHABLE );
	return false;
}

/*
=====================
idAI::GetMovePos
=====================
*/
bool idAI::GetMovePos( idVec3& seekPos )
{
	//puncho start - ai-harness: Minions::Move::Path, the per-think routing; contains Path::Requests (00-PLAN.md §2.1)
	PROFILE_STATIC_DESC( descMovePath, "Minions::Move::Path", ::Optick::Category::Navigation );
	idAIProfileScope scopeMovePath( gameLocal.aiStats.usMovePath, descMovePath );
	//puncho end

	int			areaNum;
	aasPath_t	path;
	bool		result;
	idVec3		org;

	org = physicsObj.GetOrigin();
	seekPos = org;

	switch( move.moveCommand )
	{
		case MOVE_NONE :
			seekPos = move.moveDest;
			return false;
			break;

		case MOVE_FACE_ENEMY :
		case MOVE_FACE_ENTITY :
			seekPos = move.moveDest;
			return false;
			break;

		case MOVE_TO_POSITION_DIRECT :
			seekPos = move.moveDest;
			if( ReachedPos( move.moveDest, move.moveCommand ) )
			{
				StopMove( MOVE_STATUS_DONE );
			}
			return false;
			break;

		case MOVE_SLIDE_TO_POSITION :
			seekPos = org;
			return false;
			break;
	}

	if( move.moveCommand == MOVE_TO_ENTITY )
	{
		MoveToEntity( move.goalEntity.GetEntity() );
	}

	move.moveStatus = MOVE_STATUS_MOVING;
	result = false;
	flowOnField = false;	//puncho - ai-avoidance (WP-A6): never stale from an earlier tic when the field branch below is not reached
	if( gameLocal.time > move.blockTime )
	{
		if( move.moveCommand == MOVE_WANDER )
		{
			move.moveDest = org + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 256.0f;
		}
		else
		{
			if( ReachedPos( move.moveDest, move.moveCommand ) )
			{
				StopMove( MOVE_STATUS_DONE );
				seekPos	= org;
				return false;
			}
		}

		if( aas && move.toAreaNum )
		{
			areaNum	= PointReachableAreaNum( org );
			//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.5, WP-A6): a follower reads its area's exit from the
			// goal's flow field instead of string-pulling and planning; the goal's own area, a stuck promotion and a cell
			// without a walk exit take the stock path below
			flowAreaNum = areaNum;
			if( FlowFollower() && areaNum != move.toAreaNum && gameLocal.framenum >= flowPromotedUntil )
			{
				int exitAreaNum;
				const idBounds& bounds = physicsObj.GetBounds();
				const float radius = Max( Max( -bounds[0].x, bounds[1].x ), Max( -bounds[0].y, bounds[1].y ) );
				if( aas->FlowFieldExit( areaNum, org, radius, move.toAreaNum, travelFlags, seekPos, exitAreaNum ) )
				{
					flowOnField = true;
					result = true;
					move.nextWanderTime = 0;
					gameLocal.aiStats.flowSteps++;
				}
			}
			if( flowOnField )
			{
				// steered by the field
			}
			else if( PathToGoal( path, areaNum, org, move.toAreaNum, move.moveDest ) )
			//puncho end
			{
				seekPos = path.moveGoal;
				result = true;
				move.nextWanderTime = 0;
			}
			else
			{
				AI_DEST_UNREACHABLE = true;
			}
		}
	}

	if( !result )
	{
		// wander around
		if( ( gameLocal.time > move.nextWanderTime ) || !StepDirection( move.wanderYaw ) )
		{
			result = NewWanderDir( move.moveDest );
			if( !result )
			{
				StopMove( MOVE_STATUS_DEST_UNREACHABLE );
				AI_DEST_UNREACHABLE = true;
				seekPos	= org;
				return false;
			}
		}
		else
		{
			result = true;
		}

		seekPos = org + move.moveDir * 2048.0f;
		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorYellow, org, seekPos, 1, true );
		}
	}
	else
	{
		AI_DEST_UNREACHABLE = false;
	}

	if( result && ( ai_debugMove.GetBool() ) )
	{
		gameRenderWorld->DebugLine( colorCyan, physicsObj.GetOrigin(), seekPos );
	}

	return result;
}

/*
=====================
idAI::EntityCanSeePos
=====================
*/
bool idAI::EntityCanSeePos( idActor* actor, const idVec3& actorOrigin, const idVec3& pos )
{
	idVec3 eye, point;
	trace_t results;
	pvsHandle_t handle;

	handle = gameLocal.pvs.SetupCurrentPVS( actor->GetPVSAreas(), actor->GetNumPVSAreas() );

	if( !gameLocal.pvs.InCurrentPVS( handle, GetPVSAreas(), GetNumPVSAreas() ) )
	{
		gameLocal.pvs.FreeCurrentPVS( handle );
		return false;
	}

	gameLocal.pvs.FreeCurrentPVS( handle );

	eye = actorOrigin + actor->EyeOffset();

	point = pos;
	point[2] += 1.0f;

	physicsObj.DisableClip();

	gameLocal.clip.TracePoint( results, eye, point, MASK_SOLID, actor );
	if( results.fraction >= 1.0f || ( gameLocal.GetTraceEntity( results ) == this ) )
	{
		physicsObj.EnableClip();
		return true;
	}

	const idBounds& bounds = physicsObj.GetBounds();
	point[2] += bounds[1][2] - bounds[0][2];

	gameLocal.clip.TracePoint( results, eye, point, MASK_SOLID, actor );
	physicsObj.EnableClip();
	if( results.fraction >= 1.0f || ( gameLocal.GetTraceEntity( results ) == this ) )
	{
		return true;
	}
	return false;
}

/*
=====================
idAI::BlockedFailSafe
=====================
*/
void idAI::BlockedFailSafe()
{
	if( !ai_blockedFailSafe.GetBool() || blockedRadius < 0.0f )
	{
		return;
	}
	if( !physicsObj.OnGround() || enemy.GetEntity() == NULL ||
			( physicsObj.GetOrigin() - move.lastMoveOrigin ).LengthSqr() > Square( blockedRadius ) )
	{
		move.lastMoveOrigin = physicsObj.GetOrigin();
		move.lastMoveTime = gameLocal.time;
	}
	if( move.lastMoveTime < gameLocal.time - blockedMoveTime )
	{
		if( lastAttackTime < gameLocal.time - blockedAttackTime )
		{
			AI_BLOCKED = true;
			move.lastMoveTime = gameLocal.time;
		}
	}
}

/***********************************************************************

	turning

***********************************************************************/

/*
=====================
idAI::Turn
=====================
*/
void idAI::Turn()
{
	float diff;
	float diff2;
	float turnAmount;
	animFlags_t animflags;

	if( !turnRate )
	{
		return;
	}

	// check if the animator has marker this anim as non-turning
	if( !legsAnim.Disabled() && !legsAnim.AnimDone( 0 ) )
	{
		animflags = legsAnim.GetAnimFlags();
	}
	else
	{
		animflags = torsoAnim.GetAnimFlags();
	}
	if( animflags.ai_no_turn )
	{
		return;
	}

	if( anim_turn_angles && animflags.anim_turn )
	{
		idMat3 rotateAxis;

		// set the blend between no turn and full turn
		float frac = anim_turn_amount / anim_turn_angles;
		animator.CurrentAnim( ANIMCHANNEL_LEGS )->SetSyncedAnimWeight( 0, 1.0f - frac );
		animator.CurrentAnim( ANIMCHANNEL_LEGS )->SetSyncedAnimWeight( 1, frac );
		animator.CurrentAnim( ANIMCHANNEL_TORSO )->SetSyncedAnimWeight( 0, 1.0f - frac );
		animator.CurrentAnim( ANIMCHANNEL_TORSO )->SetSyncedAnimWeight( 1, frac );

		// get the total rotation from the start of the anim
		animator.GetDeltaRotation( 0, gameLocal.time, rotateAxis );
		current_yaw = idMath::AngleNormalize180( anim_turn_yaw + rotateAxis[ 0 ].ToYaw() );
	}
	else
	{
		diff = idMath::AngleNormalize180( ideal_yaw - current_yaw );
		turnVel += AI_TURN_SCALE * diff * MS2SEC( gameLocal.time - gameLocal.previousTime );
		if( turnVel > turnRate )
		{
			turnVel = turnRate;
		}
		else if( turnVel < -turnRate )
		{
			turnVel = -turnRate;
		}
		turnAmount = turnVel * MS2SEC( gameLocal.time - gameLocal.previousTime );
		if( ( diff >= 0.0f ) && ( turnAmount >= diff ) )
		{
			turnVel = diff / MS2SEC( gameLocal.time - gameLocal.previousTime );
			turnAmount = diff;
		}
		else if( ( diff <= 0.0f ) && ( turnAmount <= diff ) )
		{
			turnVel = diff / MS2SEC( gameLocal.time - gameLocal.previousTime );
			turnAmount = diff;
		}
		current_yaw += turnAmount;
		current_yaw = idMath::AngleNormalize180( current_yaw );
		diff2 = idMath::AngleNormalize180( ideal_yaw - current_yaw );
		if( idMath::Fabs( diff2 ) < 0.1f )
		{
			current_yaw = ideal_yaw;
		}
	}

	viewAxis = idAngles( 0, current_yaw, 0 ).ToMat3();

	if( ai_debugMove.GetBool() )
	{
		const idVec3& org = physicsObj.GetOrigin();
		gameRenderWorld->DebugLine( colorRed, org, org + idAngles( 0, ideal_yaw, 0 ).ToForward() * 64, 1 );
		gameRenderWorld->DebugLine( colorGreen, org, org + idAngles( 0, current_yaw, 0 ).ToForward() * 48, 1 );
		gameRenderWorld->DebugLine( colorYellow, org, org + idAngles( 0, current_yaw + turnVel, 0 ).ToForward() * 32, 1 );
	}
}

/*
=====================
idAI::FacingIdeal
=====================
*/
bool idAI::FacingIdeal()
{
	float diff;

	if( !turnRate )
	{
		return true;
	}

	diff = idMath::AngleNormalize180( current_yaw - ideal_yaw );
	if( idMath::Fabs( diff ) < 0.01f )
	{
		// force it to be exact
		current_yaw = ideal_yaw;
		return true;
	}

	return false;
}

/*
=====================
idAI::TurnToward
=====================
*/
bool idAI::TurnToward( float yaw )
{
	ideal_yaw = idMath::AngleNormalize180( yaw );
	bool result = FacingIdeal();
	return result;
}

/*
=====================
idAI::TurnToward
=====================
*/
bool idAI::TurnToward( const idVec3& pos )
{
	idVec3 dir;
	idVec3 local_dir;
	float lengthSqr;

	dir = pos - physicsObj.GetOrigin();
	physicsObj.GetGravityAxis().ProjectVector( dir, local_dir );
	local_dir.z = 0.0f;
	lengthSqr = local_dir.LengthSqr();
	if( lengthSqr > Square( 2.0f ) || ( lengthSqr > Square( 0.1f ) && enemy.GetEntity() == NULL ) )
	{
		ideal_yaw = idMath::AngleNormalize180( local_dir.ToYaw() );
	}

	bool result = FacingIdeal();
	return result;
}

/***********************************************************************

	Movement

***********************************************************************/

/*
================
idAI::ApplyImpulse
================
*/
void idAI::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	// FIXME: Jim take a look at this and see if this is a reasonable thing to do
	// instead of a spawnArg flag.. Sabaoth is the only slide monster ( and should be the only one for D3 )
	// and we don't want him taking physics impulses as it can knock him off the path
	if( move.moveType != MOVETYPE_STATIC && move.moveType != MOVETYPE_SLIDE )
	{
		idActor::ApplyImpulse( ent, id, point, impulse );
	}
}

/*
=====================
idAI::GetMoveDelta
=====================
*/
void idAI::GetMoveDelta( const idMat3& oldaxis, const idMat3& axis, idVec3& delta )
{
	idVec3 oldModelOrigin;
	idVec3 modelOrigin;

	animator.GetDelta( gameLocal.previousTime, gameLocal.time, delta );
	delta = axis * delta;

	if( modelOffset != vec3_zero )
	{
		// the pivot of the monster's model is around its origin, and not around the bounding
		// box's origin, so we have to compensate for this when the model is offset so that
		// the monster still appears to rotate around it's origin.
		oldModelOrigin = modelOffset * oldaxis;
		modelOrigin = modelOffset * axis;
		delta += oldModelOrigin - modelOrigin;
	}

	delta *= physicsObj.GetGravityAxis();
}

//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md)
/*
=====================
idAI::UpdateAvoidTier

  WP-A1: this tic's tier against every player (co-op counts): CLOSE within 256 flat of a living player, SEEN in the
  merged player PVS within 1024, UNSEEN otherwise. Computed once per tic however many readers ask; the band layer's
  per-tic front (AIF_Front) replaces the test when it lands. Valid during entity thinking, when the merged PVS is set up.
=====================
*/
void idAI::UpdateAvoidTier()
{
	if( avoidTierTic == gameLocal.framenum )
	{
		return;
	}
	avoidTierTic = gameLocal.framenum;

	// flat distance to the nearest living player
	float bestDistSqr = idMath::INFINITUM;
	const idVec3& origin = physicsObj.GetOrigin();
	for( int i = 0; i < gameLocal.numClients; i++ )
	{
		const idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idPlayer::Type ) || ent->health <= 0 )
		{
			continue;
		}
		idVec3 delta = ent->GetPhysics()->GetOrigin() - origin;
		delta.z = 0.0f;
		const float distSqr = delta.LengthSqr();
		if( distSqr < bestDistSqr )
		{
			bestDistSqr = distSqr;
		}
	}
	if( bestDistSqr < Square( ai_avoidTierClose.GetFloat() ) )
	{
		avoidTier = AVOID_TIER_CLOSE;
	}
	else if( bestDistSqr < Square( ai_avoidTierSeen.GetFloat() ) && gameLocal.InPlayerPVS( this ) )
	{
		avoidTier = AVOID_TIER_SEEN;
	}
	else
	{
		avoidTier = AVOID_TIER_UNSEEN;
	}
}

/*
=====================
idAI::GetAvoidTier
=====================
*/
int idAI::GetAvoidTier()
{
	UpdateAvoidTier();
	return avoidTier;
}

/*
=====================
idAI::AvoidPeriod

  How many tics the last avoidance plan stays good for: ai_avoidPeriod, or with ai_avoidTiers the period of this tic's
  tier. 1 is the stock behaviour, a plan every tic.
=====================
*/
int idAI::AvoidPeriod()
{
	if( !ai_avoidTiers.GetBool() )
	{
		return ai_avoidPeriod.GetInteger();
	}
	UpdateAvoidTier();
	if( avoidTier == AVOID_TIER_CLOSE )
	{
		return ai_avoidPeriodClose.GetInteger();
	}
	if( avoidTier == AVOID_TIER_SEEN )
	{
		return ai_avoidPeriodSeen.GetInteger();
	}
	return ai_avoidPeriodUnseen.GetInteger();
}

//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md §3.4)
/*
=====================
idAI::CanHitRetryMs

  The decision clock's interval for this tic (plans/ai-combat/07-DESIGN-c8-levers.md §A): ai_canHitRetryMs, times 2 when
  SEEN and 4 when UNSEEN with ai_attackTierScale. Read by the clock in canHitEnemyFromAnim and by AssignShooterTokens,
  which gives no token to a monster the clock would still refuse (plans/ai-combat/08-PLAN-shooter-tokens.md); 0 never
  gates
=====================
*/
int idAI::CanHitRetryMs()
{
	int retry = ai_canHitRetryMs.GetInteger();
	if( retry > 0 && ai_attackTierScale.GetBool() )
	{
		const int tier = GetAvoidTier();
		if( tier == AVOID_TIER_SEEN )
		{
			retry *= 2;
		}
		else if( tier == AVOID_TIER_UNSEEN )
		{
			retry *= 4;
		}
	}
	return retry;
}
//puncho end

/*
=====================
idAI::SetCollisionGroup

  WP-A3 (plans/ai-avoidance/00-PLAN.md §3.2): with ai_collisionGroup the movement clip model and the combat model carry
  the team as their collision group (team + 1, so 0 stays "none"), and this monster's sweeps and plans skip every
  friendly monster. Players carry no group (plan Q1 default), so monsters still collide with and avoid them. Derived
  from the team, never saved: set at spawn and after restore.
=====================
*/
void idAI::SetCollisionGroup()
{
	const short group = ai_collisionGroup.GetBool() ? ( short )( team + 1 ) : 0;
	physicsObj.GetClipModel()->SetGroup( group );
	if( combatModel != NULL )
	{
		combatModel->SetGroup( group );
	}
}
//puncho end

//puncho start - P0: keys only, no precomputed path and no changes to a walker's state.
struct avoidPlanKey_t
{
	const idAAS*			navigation;
	const idAASSettings*	settings;
	idVec3				origin, goalPos, velocity, gravity, gravityNormal;
	idBounds			bounds, absBounds;
	int					enemyEntityNum, enemySpawnId, moveStartTime, spawnId, clipMask, ownGroup;
};

struct avoidStatsSlot_t
{
	avoidPlanKey_t	key;
	idVec3			lastGoal;
	int				lastGoalSpawnId, lastGoalPlanTic;
	uint32			enrolledEpoch, plannedEpoch;
	bool			goalValid;
};

static avoidStatsSlot_t* avoidStatsSlots;
static uint32 avoidStatsEpoch;
static int avoidStatsLastTic;

void idAI::BuildAvoidanceKey( avoidPlanKey_t& key, const idVec3& goalPos ) const
{
	key.navigation = aas;
	key.settings = aas != NULL ? aas->GetSettings() : NULL;
	key.origin = physicsObj.GetOrigin();
	key.goalPos = goalPos;
	key.velocity = physicsObj.GetLinearVelocity();
	key.gravity = physicsObj.GetGravity();
	key.gravityNormal = physicsObj.GetGravityNormal();
	key.bounds = physicsObj.GetBounds();
	key.absBounds = physicsObj.GetAbsBounds();
	const idActor* enemyEnt = enemy.GetEntity();
	key.enemyEntityNum = enemyEnt != NULL ? enemyEnt->entityNumber : -1;
	key.enemySpawnId = enemyEnt != NULL ? gameLocal.GetSpawnId( enemyEnt ) : 0;
	key.moveStartTime = move.startTime;
	key.spawnId = gameLocal.GetSpawnId( this );
	key.clipMask = physicsObj.GetClipMask();
	key.ownGroup = physicsObj.GetClipModel()->GetGroup();
}

void idAI::CaptureAvoidanceStats( bool reset )
{
	if( avoidStatsSlots == NULL )
	{
		avoidStatsSlots = ( avoidStatsSlot_t* )Mem_ClearedAlloc( MAX_GENTITIES * sizeof( avoidStatsSlot_t ), TAG_GAME );
	}
	else if( reset || gameLocal.framenum <= avoidStatsLastTic || avoidStatsEpoch == 0xffffffffU )
	{
		// Re-enabling, restarting a map or wrapping the epoch cannot reuse an old goal or enrolment.
		memset( avoidStatsSlots, 0, MAX_GENTITIES * sizeof( avoidStatsSlot_t ) );
		avoidStatsEpoch = 0;
	}
	avoidStatsEpoch++;
	avoidStatsLastTic = gameLocal.framenum;
	if( !ai_think.GetBool() )
	{
		return;
	}
	const bool tiers = ai_avoidTiers.GetBool();
	const int periodDefault = ai_avoidPeriod.GetInteger();
	const int periods[] = { ai_avoidPeriodClose.GetInteger(), ai_avoidPeriodSeen.GetInteger(), ai_avoidPeriodUnseen.GetInteger() };
	const bool allGroups = g_timeentities.GetFloat() != 0.0f || gameLocal.inCinematic;
	const bool cinematicOnly = g_cinematic.GetBool() && gameLocal.inCinematic;
	for( idEntity* ent = gameLocal.activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		// Group 2 has its own unconditional pass, including during a cinematic.
		if( ( !allGroups && ent->GetTimeGroup() != TIME_GROUP1 && ent->GetTimeGroup() != TIME_GROUP2 ) ||
			( cinematicOnly && !ent->IsCinematic() && ent->GetTimeGroup() != TIME_GROUP2 ) || !ent->IsType( idAI::Type ) )
		{
			continue;
		}
		const idAI* ai = static_cast<const idAI*>( ent );
		// Read-only gates from Think, GetMovePos and AnimMove. moveStatus is not a gate:
		// GetMovePos resets it to MOVING, including when the preceding plan was blocked.
		const moveCommand_t command = ai->move.moveCommand;
		if( !( ai->GetThinkFlags() & TH_THINK ) || ai->num_cinematics || ( !ai->allowHiddenMovement && ai->IsHidden() ) ||
			command < NUM_NONMOVING_COMMANDS || command == MOVE_TO_POSITION_DIRECT ||
			command == MOVE_SLIDE_TO_POSITION || command == MOVE_WANDER )
		{
			continue;
		}
		if( ai->move.moveType != MOVETYPE_ANIM || ai->ignore_obstacles || ai->EffectiveAvoidClass() == AVOID_CLASS_OFF ||
			ai->move.startTime != ai->avoidMoveStart )
		{
			continue;
		}
		// A blocked-time move may still plan through the wandering fallback. Only test arrival when
		// GetMovePos would. Group 2 can first think in the ordinary pass, then again at fast time.
		const bool fastThink = ai->GetTimeGroup() == TIME_GROUP2 && ( !allGroups || ( cinematicOnly && !ai->IsCinematic() ) );
		const int thinkTime = fastThink ? gameLocal.GetTimeGroupTime( 1 ) : gameLocal.time;
		if( thinkTime > ai->move.blockTime )
		{
			if( command == MOVE_TO_ENTITY )
			{
				const idEntity* goal = ai->move.goalEntity.GetEntity();
				if( goal == NULL )
				{
					continue;
				}
				const idVec3& goalOrigin = goal->GetPhysics()->GetOrigin();
				// A changed target needs GetFloorPos/routing, which must not run during enrollment.
				if( goalOrigin == ai->move.goalEntityOrigin && ai->ReachedPos( goalOrigin, MOVE_TO_ENTITY ) )
				{
					continue;
				}
			}
			else if( ai->ReachedPos( ai->move.moveDest, command ) )
			{
				continue;
			}
		}
		// CheckDormant, UpdateEnemyPosition/UpdateAIScript, routing/wandering and FlowFieldExit
		// write state or caches. Their current-tic outcomes stay out of this prediction.
		// The previous think's cached tier is a prediction. Never call AvoidPeriod/UpdateAvoidTier/PVS here.
		const int tier = ai->avoidTier == AVOID_TIER_CLOSE ? 0 : ( ai->avoidTier == AVOID_TIER_SEEN ? 1 : 2 );
		const int period = tiers ? periods[tier] : periodDefault;
		if( period > 1 && ai->avoidPlanTic >= 0 && !ai->avoidBlocked &&
			gameLocal.framenum - ai->avoidPlanTic < period && ( ( gameLocal.framenum + ai->entityNumber ) % period ) != 0 )
		{
			continue;
		}
		avoidStatsSlot_t& slot = avoidStatsSlots[ai->entityNumber];
		ai->BuildAvoidanceKey( slot.key, slot.lastGoal );
		slot.goalValid = ai->avoidPlanTic >= 0 && slot.lastGoalPlanTic == ai->avoidPlanTic && slot.lastGoalSpawnId == slot.key.spawnId;
		slot.enrolledEpoch = avoidStatsEpoch;
		gameLocal.aiStats.avoidEnrolled++;
	}
}

void idAI::RecordAvoidanceStats( const idVec3& goalPos )
{
	// Script calls before the census reset are outside this sample (including the first enabled tic).
	if( avoidStatsSlots == NULL || avoidStatsLastTic != gameLocal.framenum || move.moveType != MOVETYPE_ANIM )
	{
		return;
	}
	avoidStatsSlot_t& slot = avoidStatsSlots[entityNumber];
	const int spawnId = gameLocal.GetSpawnId( this );
	if( slot.plannedEpoch == avoidStatsEpoch && slot.lastGoalSpawnId == spawnId )
	{
		// Count walkers, not repeated script queries. Retain the final goal for the next tic.
		slot.lastGoal = goalPos;
		return;
	}
	slot.plannedEpoch = avoidStatsEpoch;
	gameLocal.aiStats.avoidDue++;
	avoidPlanKey_t live;
	BuildAvoidanceKey( live, goalPos );
	if( slot.enrolledEpoch != avoidStatsEpoch || slot.key.spawnId != live.spawnId )
	{
		gameLocal.aiStats.avoidUnenrolled++;
	}
	else
	{
		const avoidPlanKey_t& key = slot.key;
		const bool equal = slot.goalValid && key.origin == live.origin && key.goalPos == live.goalPos &&
			key.velocity == live.velocity && key.gravity == live.gravity && key.gravityNormal == live.gravityNormal &&
			key.bounds == live.bounds && key.absBounds == live.absBounds && key.enemyEntityNum == live.enemyEntityNum &&
			key.enemySpawnId == live.enemySpawnId && key.moveStartTime == live.moveStartTime && key.spawnId == live.spawnId &&
			key.clipMask == live.clipMask && key.ownGroup == live.ownGroup && key.navigation == live.navigation && key.settings == live.settings;
		if( equal )
		{
			gameLocal.aiStats.avoidHits++;
		}
		else
		{
			gameLocal.aiStats.avoidMisses++;
		}
		// Retire this prediction, including before any reuse of its entity slot.
		slot.enrolledEpoch = 0;
	}
	slot.lastGoal = goalPos;
	slot.lastGoalSpawnId = live.spawnId;
	slot.lastGoalPlanTic = gameLocal.framenum;
}

void idAI::FreeAvoidanceStats()
{
	Mem_Free( avoidStatsSlots );
	avoidStatsSlots = NULL;
	avoidStatsEpoch = 0;
	avoidStatsLastTic = 0;
}
//puncho end

/*
=====================
idAI::CheckObstacleAvoidance
=====================
*/
void idAI::CheckObstacleAvoidance( const idVec3& goalPos, idVec3& newPos )
{
	//puncho start - ai-harness: Minions::Move::Avoid; the obstacle allocator is counted, never called from here (00-PLAN.md §2.1)
	PROFILE_STATIC_DESC( descMoveAvoid, "Minions::Move::Avoid", ::Optick::Category::Navigation );
	idAIProfileScope scopeMoveAvoid( gameLocal.aiStats.usMoveAvoid, descMoveAvoid );
	//puncho end

	idEntity*		obstacle;
	obstaclePath_t	path;
	idVec3			dir;
	float			dist;
	bool			foundPath;

	if( ignore_obstacles || EffectiveAvoidClass() == AVOID_CLASS_OFF )	//puncho - ai-avoidance (WP-A7): avoid "off" is ignore_obstacles
	{
		newPos = goalPos;
		move.obstacle = NULL;
		return;
	}

	const idVec3& origin = physicsObj.GetOrigin();

	//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md): a walker plans every AvoidPeriod() tics, phase
	// entityNumber, and at once on a new order or when the last plan or the physics step after it reported blocked.
	// Between plans the last answer is reused: the goal itself when that plan went straight to it (what a plan finds
	// while nothing blocks), otherwise the detour direction. Flyers plan every tic: their seek point also sets the speed.
	const int period = ( move.moveType == MOVETYPE_ANIM ) ? AvoidPeriod() : 1;
	if( period > 1 && avoidPlanTic >= 0 && !avoidBlocked && avoidMoveStart == move.startTime
			&& gameLocal.framenum - avoidPlanTic < period && ( ( gameLocal.framenum + entityNumber ) % period ) != 0 )
	{
		gameLocal.aiStats.avoidSkipped++;
		// WP-A1: the held plan holds its status too (GetMovePos reset it to MOVING this tic), so check_blocked sees what
		// the plan tic saw; the tics on which that differs from MOVING are counted
		AI_OBSTACLE_IN_PATH = avoidHeldInPath;
		move.moveStatus = avoidHeldStatus;
		move.obstacle = avoidHeldObstacle.GetEntity();
		if( avoidHeldStatus != MOVE_STATUS_MOVING )
		{
			gameLocal.aiStats.avoidHeld++;
		}
		if( avoidDetour )
		{
			newPos = origin + avoidDir * 64.0f;
		}
		else
		{
			newPos = goalPos;
		}
		return;
	}
	//puncho end

	//puncho - P0: one captured-flag test per actual plan; sampling never computes a path
	if( gameLocal.concurrencyStats )
	{
		RecordAvoidanceStats( goalPos );
	}

	obstacle = NULL;
	AI_OBSTACLE_IN_PATH = false;
	gameLocal.aiStats.obstacleQueries++;	//puncho - ai-harness

	//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.4, WP-A4): a walker plans against the point at most
	// ai_avoidHorizon ahead on its line to goalPos: the heading it steers is the same, the search box is no longer up to
	// 2 560 units long. Flyers and sliders keep the full point, which also sets their speed
	idVec3 seekPos = goalPos;
	const float horizon = ai_avoidHorizon.GetFloat();
	if( horizon > 0.0f && move.moveType == MOVETYPE_ANIM )
	{
		dir = goalPos - origin;
		dist = dir.Normalize();
		if( dist > horizon )
		{
			seekPos = origin + dir * horizon;
		}
	}
	//puncho end
	foundPath = FindPathAroundObstacles( &physicsObj, aas, enemy.GetEntity(), origin, seekPos, path );
	if( ai_showObstacleAvoidance.GetBool() )
	{
		gameRenderWorld->DebugLine( colorBlue, goalPos + idVec3( 1.0f, 1.0f, 0.0f ), goalPos + idVec3( 1.0f, 1.0f, 64.0f ), 1 );
		gameRenderWorld->DebugLine( foundPath ? colorYellow : colorRed, path.seekPos, path.seekPos + idVec3( 0.0f, 0.0f, 64.0f ), 1 );
	}

	if( !foundPath )
	{
		// couldn't get around obstacles
		if( path.firstObstacle )
		{
			AI_OBSTACLE_IN_PATH = true;
			if( physicsObj.GetAbsBounds().Expand( 2.0f ).IntersectsBounds( path.firstObstacle->GetPhysics()->GetAbsBounds() ) )
			{
				obstacle = path.firstObstacle;
			}
		}
		else if( path.startPosObstacle )
		{
			AI_OBSTACLE_IN_PATH = true;
			if( physicsObj.GetAbsBounds().Expand( 2.0f ).IntersectsBounds( path.startPosObstacle->GetPhysics()->GetAbsBounds() ) )
			{
				obstacle = path.startPosObstacle;
			}
		}
		else
		{
			// Blocked by wall
			move.moveStatus = MOVE_STATUS_BLOCKED_BY_WALL;
		}
#if 0
	}
	else if( path.startPosObstacle )
	{
		// check if we're past where the our origin was pushed out of the obstacle
		dir = goalPos - origin;
		dir.Normalize();
		dist = ( path.seekPos - origin ) * dir;
		if( dist < 1.0f )
		{
			AI_OBSTACLE_IN_PATH = true;
			obstacle = path.startPosObstacle;
		}
#endif
	}
	else if( path.seekPosObstacle )
	{
		// if the AI is very close to the path.seekPos already and path.seekPosObstacle != NULL
		// then we want to push the path.seekPosObstacle entity out of the way
		AI_OBSTACLE_IN_PATH = true;

		// check if we're past where the goalPos was pushed out of the obstacle
		dir = goalPos - origin;
		dir.Normalize();
		dist = ( path.seekPos - origin ) * dir;
		if( dist < 1.0f )
		{
			obstacle = path.seekPosObstacle;
		}
	}

	// if we had an obstacle, set our move status based on the type, and kick it out of the way if it's a moveable
	if( obstacle )
	{
		if( obstacle->IsType( idActor::Type ) )
		{
			// monsters aren't kickable
			if( obstacle == enemy.GetEntity() )
			{
				move.moveStatus = MOVE_STATUS_BLOCKED_BY_ENEMY;
			}
			else
			{
				move.moveStatus = MOVE_STATUS_BLOCKED_BY_MONSTER;
			}
		}
		else
		{
			// try kicking the object out of the way
			move.moveStatus = MOVE_STATUS_BLOCKED_BY_OBJECT;
		}
		newPos = obstacle->GetPhysics()->GetOrigin();
		//newPos = path.seekPos;
		move.obstacle = obstacle;
	}
	else
	{
		newPos = path.seekPos;
		move.obstacle = NULL;
	}

	//puncho start - ai-avoidance: remember this plan for the tics AvoidPeriod() skips; a blocked plan is counted and, by
	// ai_avoidBlockedReplan, forces the next tic to plan again (the four BLOCKED_BY_* values close moveStatus_t, AI.h)
	avoidPlanTic = gameLocal.framenum;
	avoidMoveStart = move.startTime;
	const bool planBlocked = ( move.moveStatus >= MOVE_STATUS_BLOCKED_BY_WALL );
	if( planBlocked )
	{
		gameLocal.aiStats.avoidBlocked++;
	}
	const int blockedReplan = ai_avoidBlockedReplan.GetInteger();
	avoidBlocked = planBlocked && ( blockedReplan == 0 || ( blockedReplan == 1 && !avoidPlanWasBlocked ) );
	avoidPlanWasBlocked = planBlocked;
	avoidDir = newPos - origin;
	avoidDir.z = 0.0f;
	const float detourLen = avoidDir.Normalize();
	avoidDetour = ( detourLen > 1.0f ) && ( ( newPos.ToVec2() - seekPos.ToVec2() ).LengthSqr() > Square( 1.0f ) );
	avoidHeldStatus = move.moveStatus;
	avoidHeldObstacle = move.obstacle.GetEntity();
	avoidHeldInPath = AI_OBSTACLE_IN_PATH;
	//puncho end
}

/*
=====================
idAI::DeadMove
=====================
*/
void idAI::DeadMove()
{
	//puncho start - ai-harness: Minions::Move (00-PLAN.md §2.1); moveTics counts the calls with a moving command
	PROFILE_STATIC_DESC( descMove, "Minions::Move", ::Optick::Category::GameLogic );
	idAIProfileScope scopeMove( gameLocal.aiStats.usMove, descMove );
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		gameLocal.aiStats.moveTics++;
	}
	//puncho end

	idVec3				delta;
	monsterMoveResult_t	moveResult;

	idVec3 org = physicsObj.GetOrigin();

	GetMoveDelta( viewAxis, viewAxis, delta );
	physicsObj.SetDelta( delta );

	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysics();
	}
	//puncho end

	moveResult = physicsObj.GetMoveResult();
	AI_ONGROUND = physicsObj.OnGround();
}

/*
=====================
idAI::AnimMove
=====================
*/
void idAI::AnimMove()
{
	//puncho start - ai-harness: Minions::Move (00-PLAN.md §2.1); moveTics counts the calls with a moving command
	PROFILE_STATIC_DESC( descMove, "Minions::Move", ::Optick::Category::GameLogic );
	idAIProfileScope scopeMove( gameLocal.aiStats.usMove, descMove );
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		gameLocal.aiStats.moveTics++;
	}
	//puncho end

	idVec3				goalPos;
	idVec3				delta;
	idVec3				goalDelta;
	float				goalDist;
	monsterMoveResult_t	moveResult;
	idVec3				newDest;

	idVec3 oldorigin = physicsObj.GetOrigin();
	idMat3 oldaxis = viewAxis;

	AI_BLOCKED = false;
	//puncho start - ai-avoidance (WP-A5): this tic's separation, set by Separation() below when the grid has neighbours
	sepDeltaScale = 1.0f;
	sepCorrection.Zero();
	//puncho end

	if( move.moveCommand < NUM_NONMOVING_COMMANDS )
	{
		move.lastMoveOrigin.Zero();
		move.lastMoveTime = gameLocal.time;
	}

	move.obstacle = NULL;
	if( ( move.moveCommand == MOVE_FACE_ENEMY ) && enemy.GetEntity() )
	{
		TurnToward( lastVisibleEnemyPos );
		goalPos = oldorigin;
	}
	else if( ( move.moveCommand == MOVE_FACE_ENTITY ) && move.goalEntity.GetEntity() )
	{
		TurnToward( move.goalEntity.GetEntity()->GetPhysics()->GetOrigin() );
		goalPos = oldorigin;
	}
	else if( GetMovePos( goalPos ) )
	{
		if( move.moveCommand != MOVE_WANDER )
		{
			//puncho start - ai-avoidance (WP-A6): on the field the heading is the exit direction bent by the area's walls and
			// by the separation; no plan, no tree. Otherwise the stock plan, then the separation (WP-A5)
			if( flowOnField )
			{
				newDest = goalPos;
				WallRepulsion( newDest );
				AI_OBSTACLE_IN_PATH = false;
			}
			else
			{
				CheckObstacleAvoidance( goalPos, newDest );
			}
			Separation( newDest );
			//puncho end
			TurnToward( newDest );
		}
		else
		{
			TurnToward( goalPos );
		}
	}

	Turn();

	if( move.moveCommand == MOVE_SLIDE_TO_POSITION )
	{
		if( gameLocal.time < move.startTime + move.duration )
		{
			goalPos = move.moveDest - move.moveDir * MS2SEC( move.startTime + move.duration - gameLocal.time );
			delta = goalPos - oldorigin;
			delta.z = 0.0f;
		}
		else
		{
			delta = move.moveDest - oldorigin;
			delta.z = 0.0f;
			StopMove( MOVE_STATUS_DONE );
		}
	}
	else if( allowMove )
	{
		GetMoveDelta( oldaxis, viewAxis, delta );
		//puncho start - ai-avoidance (WP-A5, plan D4): a push against the heading slows the step; the overlap correction
		// rides the delta so StepMove clips it against the world like any move. The origin is never set here
		delta *= sepDeltaScale;
		delta += sepCorrection;
		//puncho end
	}
	else
	{
		delta.Zero();
	}

	if( move.moveCommand == MOVE_TO_POSITION )
	{
		goalDelta = move.moveDest - oldorigin;
		goalDist = goalDelta.LengthFast();
		if( goalDist < delta.LengthFast() )
		{
			delta = goalDelta;
		}
	}

	physicsObj.UseFlyMove( false );
	physicsObj.SetDelta( delta );
	physicsObj.ForceDeltaMove( disableGravity );

	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysics();
	}
	//puncho end

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugLine( colorCyan, oldorigin, physicsObj.GetOrigin(), 5000 );
	}

	moveResult = physicsObj.GetMoveResult();
	//puncho start - ai-avoidance (WP-A6, plan §3.6): a follower that asked for a step and gained under 0.5 units for 3 tics
	// running is promoted to the stock path and planner for one avoidance period, then returns to the field. Set here at the
	// end of tic f and first read by GetMovePos at f + 1, so the bound is f + 1 + P: off the field for the P tics f + 1 .. f + P
	// (audit M3: without the 1 it was P - 1 tics, none at the stock period 1)
	if( flowOnField )
	{
		// also under half the step asked for: a slow walker, or any walker in slow motion, asks for less than 0.5 units
		const float movedSqr = ( physicsObj.GetOrigin() - oldorigin ).LengthSqr();
		if( delta.LengthSqr() > 0.0f && movedSqr < Square( 0.5f ) && movedSqr < 0.25f * delta.LengthSqr() )
		{
			if( ++flowStuckTics >= 3 )
			{
				flowStuckTics = 0;
				flowPromotedUntil = gameLocal.framenum + 1 + AvoidPeriod();
				gameLocal.aiStats.flowPromoted++;
			}
		}
		else
		{
			flowStuckTics = 0;
		}
	}
	//puncho end
	//puncho start - ai-avoidance: what a blocked step does to the next plan (ai_avoidBlockedReplan): 0 plans again next tic
	// whatever the period says, 1 only when the step before was free, 2 leaves the period alone
	const bool stepBlocked = ( moveResult == MM_BLOCKED );
	const int blockedReplan = ai_avoidBlockedReplan.GetInteger();
	if( stepBlocked && ( blockedReplan == 0 || ( blockedReplan == 1 && !avoidStepWasBlocked ) ) )
	{
		avoidBlocked = true;
	}
	avoidStepWasBlocked = stepBlocked;
	//puncho end
	if( !af_push_moveables && attack.Length() && TestMelee() )
	{
		DirectDamage( attack, enemy.GetEntity() );
	}
	else
	{
		idEntity* blockEnt = physicsObj.GetSlideMoveEntity();
		if( blockEnt != NULL && blockEnt->IsType( idMoveable::Type ) && blockEnt->GetPhysics()->IsPushable() )
		{
			KickObstacles( viewAxis[ 0 ], kickForce, blockEnt );
		}
	}

	BlockedFailSafe();

	AI_ONGROUND = physicsObj.OnGround();

	idVec3 org = physicsObj.GetOrigin();
	if( oldorigin != org )
	{
		TouchTriggers();
	}

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), org, 1 );
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), move.moveDest, 1 );
		gameRenderWorld->DebugLine( colorYellow, org + EyeOffset(), org + EyeOffset() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 16.0f, 1, true );
		DrawRoute();
	}
}

/*
=====================
Seek
=====================
*/
idVec3 Seek( idVec3& vel, const idVec3& org, const idVec3& goal, float prediction )
{
	idVec3 predictedPos;
	idVec3 goalDelta;
	idVec3 seekVel;

	// predict our position
	predictedPos = org + vel * prediction;
	goalDelta = goal - predictedPos;
	seekVel = goalDelta * MS2SEC( gameLocal.time - gameLocal.previousTime );

	return seekVel;
}

/*
=====================
idAI::SlideMove
=====================
*/
void idAI::SlideMove()
{
	//puncho start - ai-harness: Minions::Move (00-PLAN.md §2.1); moveTics counts the calls with a moving command
	PROFILE_STATIC_DESC( descMove, "Minions::Move", ::Optick::Category::GameLogic );
	idAIProfileScope scopeMove( gameLocal.aiStats.usMove, descMove );
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		gameLocal.aiStats.moveTics++;
	}
	//puncho end

	idVec3				goalPos;
	idVec3				delta;
	idVec3				goalDelta;
	float				goalDist;
	monsterMoveResult_t	moveResult;
	idVec3				newDest;

	idVec3 oldorigin = physicsObj.GetOrigin();
	idMat3 oldaxis = viewAxis;

	AI_BLOCKED = false;

	if( move.moveCommand < NUM_NONMOVING_COMMANDS )
	{
		move.lastMoveOrigin.Zero();
		move.lastMoveTime = gameLocal.time;
	}

	move.obstacle = NULL;
	if( ( move.moveCommand == MOVE_FACE_ENEMY ) && enemy.GetEntity() )
	{
		TurnToward( lastVisibleEnemyPos );
		goalPos = move.moveDest;
	}
	else if( ( move.moveCommand == MOVE_FACE_ENTITY ) && move.goalEntity.GetEntity() )
	{
		TurnToward( move.goalEntity.GetEntity()->GetPhysics()->GetOrigin() );
		goalPos = move.moveDest;
	}
	else if( GetMovePos( goalPos ) )
	{
		CheckObstacleAvoidance( goalPos, newDest );
		TurnToward( newDest );
		goalPos = newDest;
	}

	if( move.moveCommand == MOVE_SLIDE_TO_POSITION )
	{
		if( gameLocal.time < move.startTime + move.duration )
		{
			goalPos = move.moveDest - move.moveDir * MS2SEC( move.startTime + move.duration - gameLocal.time );
		}
		else
		{
			goalPos = move.moveDest;
			StopMove( MOVE_STATUS_DONE );
		}
	}

	if( move.moveCommand == MOVE_TO_POSITION )
	{
		goalDelta = move.moveDest - oldorigin;
		goalDist = goalDelta.LengthFast();
		if( goalDist < delta.LengthFast() )
		{
			delta = goalDelta;
		}
	}

	idVec3 vel = physicsObj.GetLinearVelocity();
	float z = vel.z;
	idVec3  predictedPos = oldorigin + vel * AI_SEEK_PREDICTION;

	// seek the goal position
	goalDelta = goalPos - predictedPos;
	vel -= vel * AI_FLY_DAMPENING * MS2SEC( gameLocal.time - gameLocal.previousTime );
	vel += goalDelta * MS2SEC( gameLocal.time - gameLocal.previousTime );

	// cap our speed
	vel = vel.Truncate( fly_speed );
	vel.z = z;
	physicsObj.SetLinearVelocity( vel );
	physicsObj.UseVelocityMove( true );
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysics();
	}
	//puncho end

	if( ( move.moveCommand == MOVE_FACE_ENEMY ) && enemy.GetEntity() )
	{
		TurnToward( lastVisibleEnemyPos );
	}
	else if( ( move.moveCommand == MOVE_FACE_ENTITY ) && move.goalEntity.GetEntity() )
	{
		TurnToward( move.goalEntity.GetEntity()->GetPhysics()->GetOrigin() );
	}
	else if( move.moveCommand != MOVE_NONE )
	{
		if( vel.ToVec2().LengthSqr() > 0.1f )
		{
			TurnToward( vel.ToYaw() );
		}
	}
	Turn();

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugLine( colorCyan, oldorigin, physicsObj.GetOrigin(), 5000 );
	}

	moveResult = physicsObj.GetMoveResult();
	if( !af_push_moveables && attack.Length() && TestMelee() )
	{
		DirectDamage( attack, enemy.GetEntity() );
	}
	else
	{
		idEntity* blockEnt = physicsObj.GetSlideMoveEntity();
		if( blockEnt != NULL && blockEnt->IsType( idMoveable::Type ) && blockEnt->GetPhysics()->IsPushable() )
		{
			KickObstacles( viewAxis[ 0 ], kickForce, blockEnt );
		}
	}

	BlockedFailSafe();

	AI_ONGROUND = physicsObj.OnGround();

	idVec3 org = physicsObj.GetOrigin();
	if( oldorigin != org )
	{
		TouchTriggers();
	}

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), org, 1 );
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), move.moveDest, 1 );
		gameRenderWorld->DebugLine( colorYellow, org + EyeOffset(), org + EyeOffset() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 16.0f, 1, true );
		DrawRoute();
	}
}

/*
=====================
idAI::AdjustFlyingAngles
=====================
*/
void idAI::AdjustFlyingAngles()
{
	idVec3	vel;
	float 	speed;
	float 	roll;
	float 	pitch;

	vel = physicsObj.GetLinearVelocity();

	speed = vel.Length();
	if( speed < 5.0f )
	{
		roll = 0.0f;
		pitch = 0.0f;
	}
	else
	{
		roll = vel * viewAxis[ 1 ] * -fly_roll_scale / fly_speed;
		if( roll > fly_roll_max )
		{
			roll = fly_roll_max;
		}
		else if( roll < -fly_roll_max )
		{
			roll = -fly_roll_max;
		}

		pitch = vel * viewAxis[ 2 ] * -fly_pitch_scale / fly_speed;
		if( pitch > fly_pitch_max )
		{
			pitch = fly_pitch_max;
		}
		else if( pitch < -fly_pitch_max )
		{
			pitch = -fly_pitch_max;
		}
	}

	fly_roll = fly_roll * 0.95f + roll * 0.05f;
	fly_pitch = fly_pitch * 0.95f + pitch * 0.05f;

	if( flyTiltJoint != INVALID_JOINT )
	{
		animator.SetJointAxis( flyTiltJoint, JOINTMOD_WORLD, idAngles( fly_pitch, 0.0f, fly_roll ).ToMat3() );
	}
	else
	{
		viewAxis = idAngles( fly_pitch, current_yaw, fly_roll ).ToMat3();
	}
}

/*
=====================
idAI::AddFlyBob
=====================
*/
void idAI::AddFlyBob( idVec3& vel )
{
	idVec3	fly_bob_add;
	float	t;

	if( fly_bob_strength )
	{
		t = MS2SEC( gameLocal.time + entityNumber * 497 );
		fly_bob_add = ( viewAxis[ 1 ] * idMath::Sin16( t * fly_bob_horz ) + viewAxis[ 2 ] * idMath::Sin16( t * fly_bob_vert ) ) * fly_bob_strength;
		vel += fly_bob_add * MS2SEC( gameLocal.time - gameLocal.previousTime );
		if( ai_debugMove.GetBool() )
		{
			const idVec3& origin = physicsObj.GetOrigin();
			gameRenderWorld->DebugArrow( colorOrange, origin, origin + fly_bob_add, 0 );
		}
	}
}

/*
=====================
idAI::AdjustFlyHeight
=====================
*/
void idAI::AdjustFlyHeight( idVec3& vel, const idVec3& goalPos )
{
	const idVec3&	origin = physicsObj.GetOrigin();
	predictedPath_t path;
	idVec3			end;
	idVec3			dest;
	trace_t			trace;
	idActor*			enemyEnt;
	bool			goLower;

	// make sure we're not flying too high to get through doors
	goLower = false;
	if( origin.z > goalPos.z )
	{
		dest = goalPos;
		dest.z = origin.z + 128.0f;
		idAI::PredictPath( this, aas, goalPos, dest - origin, 1000, 1000, SE_BLOCKED, path );
		if( path.endPos.z < origin.z )
		{
			idVec3 addVel = Seek( vel, origin, path.endPos, AI_SEEK_PREDICTION );
			vel.z += addVel.z;
			goLower = true;
		}

		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugBounds( goLower ? colorRed : colorGreen, physicsObj.GetBounds(), path.endPos, 1 );
		}
	}

	if( !goLower )
	{
		// make sure we don't fly too low
		end = origin;

		enemyEnt = enemy.GetEntity();
		if( enemyEnt )
		{
			end.z = lastVisibleEnemyPos.z + lastVisibleEnemyEyeOffset.z + fly_offset;
		}
		else
		{
			// just use the default eye height for the player
			end.z = goalPos.z + DEFAULT_FLY_OFFSET + fly_offset;
		}

		gameLocal.clip.Translation( trace, origin, end, physicsObj.GetClipModel(), mat3_identity, MASK_MONSTERSOLID, this );
		vel += Seek( vel, origin, trace.endpos, AI_SEEK_PREDICTION );
	}
}

/*
=====================
idAI::FlySeekGoal
=====================
*/
void idAI::FlySeekGoal( idVec3& vel, idVec3& goalPos )
{
	idVec3 seekVel;

	// seek the goal position
	seekVel = Seek( vel, physicsObj.GetOrigin(), goalPos, AI_SEEK_PREDICTION );
	seekVel *= fly_seek_scale;
	vel += seekVel;
}

/*
=====================
idAI::AdjustFlySpeed
=====================
*/
void idAI::AdjustFlySpeed( idVec3& vel )
{
	float speed;

	// apply dampening
	vel -= vel * AI_FLY_DAMPENING * MS2SEC( gameLocal.time - gameLocal.previousTime );

	// gradually speed up/slow down to desired speed
	speed = vel.Normalize();
	speed += ( move.speed - speed ) * MS2SEC( gameLocal.time - gameLocal.previousTime );
	if( speed < 0.0f )
	{
		speed = 0.0f;
	}
	else if( move.speed && ( speed > move.speed ) )
	{
		speed = move.speed;
	}

	vel *= speed;
}

/*
=====================
idAI::FlyTurn
=====================
*/
void idAI::FlyTurn()
{
	if( move.moveCommand == MOVE_FACE_ENEMY )
	{
		TurnToward( lastVisibleEnemyPos );
	}
	else if( ( move.moveCommand == MOVE_FACE_ENTITY ) && move.goalEntity.GetEntity() )
	{
		TurnToward( move.goalEntity.GetEntity()->GetPhysics()->GetOrigin() );
	}
	else if( move.speed > 0.0f )
	{
		const idVec3& vel = physicsObj.GetLinearVelocity();
		if( vel.ToVec2().LengthSqr() > 0.1f )
		{
			TurnToward( vel.ToYaw() );
		}
	}
	Turn();
}

/*
=====================
idAI::FlyMove
=====================
*/
void idAI::FlyMove()
{
	//puncho start - ai-harness: Minions::Move (00-PLAN.md §2.1); moveTics counts the calls with a moving command
	PROFILE_STATIC_DESC( descMove, "Minions::Move", ::Optick::Category::GameLogic );
	idAIProfileScope scopeMove( gameLocal.aiStats.usMove, descMove );
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		gameLocal.aiStats.moveTics++;
	}
	//puncho end

	idVec3	goalPos;
	idVec3	oldorigin;
	idVec3	newDest;

	AI_BLOCKED = false;
	if( ( move.moveCommand != MOVE_NONE ) && ReachedPos( move.moveDest, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
	}

	if( ai_debugMove.GetBool() )
	{
		gameLocal.Printf( "%d: %s: %s, vel = %.2f, sp = %.2f, maxsp = %.2f\n", gameLocal.time, name.c_str(), moveCommandString[ move.moveCommand ], physicsObj.GetLinearVelocity().Length(), move.speed, fly_speed );
	}

	if( move.moveCommand != MOVE_TO_POSITION_DIRECT )
	{
		idVec3 vel = physicsObj.GetLinearVelocity();

		if( GetMovePos( goalPos ) )
		{
			CheckObstacleAvoidance( goalPos, newDest );
			goalPos = newDest;
		}

		if( move.speed	)
		{
			FlySeekGoal( vel, goalPos );
		}

		// add in bobbing
		AddFlyBob( vel );

		if( enemy.GetEntity() && ( move.moveCommand != MOVE_TO_POSITION ) )
		{
			AdjustFlyHeight( vel, goalPos );
		}

		AdjustFlySpeed( vel );

		physicsObj.SetLinearVelocity( vel );
	}

	// turn
	FlyTurn();

	// run the physics for this frame
	oldorigin = physicsObj.GetOrigin();
	physicsObj.UseFlyMove( true );
	physicsObj.UseVelocityMove( false );
	physicsObj.SetDelta( vec3_zero );
	physicsObj.ForceDeltaMove( disableGravity );
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysics();
	}
	//puncho end

	monsterMoveResult_t	moveResult = physicsObj.GetMoveResult();
	if( !af_push_moveables && attack.Length() && TestMelee() )
	{
		DirectDamage( attack, enemy.GetEntity() );
	}
	else
	{
		idEntity* blockEnt = physicsObj.GetSlideMoveEntity();
		if( blockEnt != NULL && blockEnt->IsType( idMoveable::Type ) && blockEnt->GetPhysics()->IsPushable() )
		{
			KickObstacles( viewAxis[ 0 ], kickForce, blockEnt );
		}
		else if( moveResult == MM_BLOCKED )
		{
			move.blockTime = gameLocal.time + 500;
			AI_BLOCKED = true;
		}
	}

	idVec3 org = physicsObj.GetOrigin();
	if( oldorigin != org )
	{
		TouchTriggers();
	}

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugLine( colorCyan, oldorigin, physicsObj.GetOrigin(), 4000 );
		gameRenderWorld->DebugBounds( colorOrange, physicsObj.GetBounds(), org, 1 );
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), move.moveDest, 1 );
		gameRenderWorld->DebugLine( colorRed, org, org + physicsObj.GetLinearVelocity(), 1, true );
		gameRenderWorld->DebugLine( colorBlue, org, goalPos, 1, true );
		gameRenderWorld->DebugLine( colorYellow, org + EyeOffset(), org + EyeOffset() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 16.0f, 1, true );
		DrawRoute();
	}
}

/*
=====================
idAI::StaticMove
=====================
*/
void idAI::StaticMove()
{
	//puncho start - ai-harness: Minions::Move (00-PLAN.md §2.1); moveTics counts the calls with a moving command
	PROFILE_STATIC_DESC( descMove, "Minions::Move", ::Optick::Category::GameLogic );
	idAIProfileScope scopeMove( gameLocal.aiStats.usMove, descMove );
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		gameLocal.aiStats.moveTics++;
	}
	//puncho end

	idActor*	enemyEnt = enemy.GetEntity();

	if( AI_DEAD )
	{
		return;
	}

	if( ( move.moveCommand == MOVE_FACE_ENEMY ) && enemyEnt )
	{
		TurnToward( lastVisibleEnemyPos );
	}
	else if( ( move.moveCommand == MOVE_FACE_ENTITY ) && move.goalEntity.GetEntity() )
	{
		TurnToward( move.goalEntity.GetEntity()->GetPhysics()->GetOrigin() );
	}
	else if( move.moveCommand != MOVE_NONE )
	{
		TurnToward( move.moveDest );
	}
	Turn();

	physicsObj.ForceDeltaMove( true ); // disable gravity
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysics();
	}
	//puncho end

	AI_ONGROUND = false;

	if( !af_push_moveables && attack.Length() && TestMelee() )
	{
		DirectDamage( attack, enemyEnt );
	}

	if( ai_debugMove.GetBool() )
	{
		const idVec3& org = physicsObj.GetOrigin();
		gameRenderWorld->DebugBounds( colorMagenta, physicsObj.GetBounds(), org, 1 );
		gameRenderWorld->DebugLine( colorBlue, org, move.moveDest, 1, true );
		gameRenderWorld->DebugLine( colorYellow, org + EyeOffset(), org + EyeOffset() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 16.0f, 1, true );
	}
}

/***********************************************************************

	Damage

***********************************************************************/

/*
=====================
idAI::ReactionTo
=====================
*/
int idAI::ReactionTo( const idEntity* ent )
{

	if( ent->fl.hidden )
	{
		// ignore hidden entities
		return ATTACK_IGNORE;
	}

	if( !ent->IsType( idActor::Type ) )
	{
		return ATTACK_IGNORE;
	}

	const idActor* actor = static_cast<const idActor*>( ent );
	if( actor->IsType( idPlayer::Type ) && static_cast<const idPlayer*>( actor )->noclip )
	{
		// ignore players in noclip mode
		return ATTACK_IGNORE;
	}

	// actors on different teams will always fight each other
	if( actor->team != team )
	{
		if( actor->fl.notarget )
		{
			// don't attack on sight when attacker is notargeted
			return ATTACK_ON_DAMAGE | ATTACK_ON_ACTIVATE;
		}
		return ATTACK_ON_SIGHT | ATTACK_ON_DAMAGE | ATTACK_ON_ACTIVATE;
	}

	// monsters will fight when attacked by lower ranked monsters.  rank 0 never fights back.
	if( rank && ( actor->rank < rank ) )
	{
		return ATTACK_ON_DAMAGE;
	}

	// don't fight back
	return ATTACK_IGNORE;
}


/*
=====================
idAI::Pain
=====================
*/
bool idAI::Pain( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	idActor*	actor;

	AI_PAIN = idActor::Pain( inflictor, attacker, damage, dir, location );
	AI_DAMAGE = true;
	if( AI_PAIN != 0 )
	{
		canHitFailTime = -1;	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §A): a monster that was just hit looks for a shot at once
		gameLocal.aiStats.painEvents++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): a pain animation interrupted the attack
	}

	// force a blink
	blink_time = 0;

	// ignore damage from self
	if( attacker != this )
	{
		if( inflictor )
		{
			AI_SPECIAL_DAMAGE = inflictor->spawnArgs.GetInt( "special_damage" );
		}
		else
		{
			AI_SPECIAL_DAMAGE = 0;
		}

		if( enemy.GetEntity() != attacker && attacker->IsType( idActor::Type ) )
		{
			actor = ( idActor* )attacker;
			if( ReactionTo( actor ) & ATTACK_ON_DAMAGE )
			{
				gameLocal.AlertAI( actor );
				SetEnemy( actor );
			}
		}
	}

	return ( AI_PAIN != 0 );
}


/*
=====================
idAI::SpawnParticles
=====================
*/
void idAI::SpawnParticles( const char* keyName )
{
	const idKeyValue* kv = spawnArgs.MatchPrefix( keyName, NULL );
	while( kv )
	{
		particleEmitter_t pe;

		idStr particleName = kv->GetValue();

		if( particleName.Length() )
		{

			idStr jointName = kv->GetValue();
			int dash = jointName.Find( '-' );
			if( dash > 0 )
			{
				particleName = particleName.Left( dash );
				jointName = jointName.Right( jointName.Length() - dash - 1 );
			}

			SpawnParticlesOnJoint( pe, particleName, jointName );
			particles.Append( pe );
		}

		kv = spawnArgs.MatchPrefix( keyName, kv );
	}
}

/*
=====================
idAI::SpawnParticlesOnJoint
=====================
*/
const idDeclParticle* idAI::SpawnParticlesOnJoint( particleEmitter_t& pe, const char* particleName, const char* jointName )
{
	idVec3 origin;
	idMat3 axis;

	if( *particleName == '\0' )
	{
		memset( &pe, 0, sizeof( pe ) );
		return pe.particle;
	}

	pe.joint = animator.GetJointHandle( jointName );
	if( pe.joint == INVALID_JOINT )
	{
		gameLocal.Warning( "Unknown particleJoint '%s' on '%s'", jointName, name.c_str() );
		pe.time = 0;
		pe.particle = NULL;
	}
	else
	{
		animator.GetJointTransform( pe.joint, gameLocal.time, origin, axis );
		origin = renderEntity.origin + origin * renderEntity.axis;

		BecomeActive( TH_UPDATEPARTICLES );
		if( !gameLocal.time )
		{
			// particles with time of 0 don't show, so set the time differently on the first frame
			pe.time = 1;
		}
		else
		{
			pe.time = gameLocal.time;
		}
		pe.particle = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, particleName ) );
		gameLocal.smokeParticles->EmitSmoke( pe.particle, pe.time, gameLocal.random.CRandomFloat(), origin, axis, GetTimeGroup() /*_D3XP*/ );
	}

	return pe.particle;
}

/*
=====================
idAI::Killed
=====================
*/
void idAI::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	idAngles ang;
	const char* modelDeath;

	// Guardian died?  grats, you get an achievement
	if( idStr::Icmp( name, "guardian_spawn" ) == 0 )
	{
		idPlayer* player = gameLocal.GetLocalPlayer();
		if( player != NULL && player->GetExpansionType() == GAME_BASE )
		{
			player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_GUARDIAN_BOSS );
		}
	}

	// make sure the monster is activated
	EndAttack();

	if( g_debugDamage.GetBool() )
	{
		gameLocal.Printf( "Damage: joint: '%s', zone '%s'\n", animator.GetJointName( ( jointHandle_t )location ),
						  GetDamageGroup( location ) );
	}

	if( inflictor )
	{
		AI_SPECIAL_DAMAGE = inflictor->spawnArgs.GetInt( "special_damage" );
	}
	else
	{
		AI_SPECIAL_DAMAGE = 0;
	}

	if( AI_DEAD )
	{
		AI_PAIN = true;
		AI_DAMAGE = true;
		return;
	}

	//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.4): once per death, past the AI_DEAD test; the kill line only with
	// the aistats: line on (g_aiStats 2), so the kill timeline comes from the engine and not from script polling
	gameLocal.aiStats.deaths++;
	if( g_aiStats.GetInteger() >= 2 )
	{
		const int attackerTeam = ( attacker != NULL && attacker->IsType( idActor::Type ) ) ? static_cast<idActor*>( attacker )->team : -1;
		gameLocal.Printf( "COMBAT_KILL %.3f %s team %d by %s team %d\n", gameLocal.time * 0.001f, name.c_str(), team,
						  ( attacker != NULL ) ? attacker->name.c_str() : "none", attackerTeam );
	}
	//puncho end

	// stop all voice sounds
	StopSound( SND_CHANNEL_VOICE, false );
	if( head.GetEntity() )
	{
		head.GetEntity()->StopSound( SND_CHANNEL_VOICE, false );
		head.GetEntity()->GetAnimator()->ClearAllAnims( gameLocal.time, 100 );
	}

	disableGravity = false;
	move.moveType = MOVETYPE_DEAD;
	af_push_moveables = false;

	physicsObj.UseFlyMove( false );
	physicsObj.ForceDeltaMove( false );

	// end our looping ambient sound
	StopSound( SND_CHANNEL_AMBIENT, false );

	if( attacker && attacker->IsType( idActor::Type ) )
	{
		gameLocal.AlertAI( ( idActor* )attacker );
	}

	// activate targets
	ActivateTargets( attacker );

	RemoveAttachments();
	RemoveProjectile();
	StopMove( MOVE_STATUS_DONE );

	ClearEnemy();
	AI_DEAD	= true;
	//puncho - P2b.1.10c, c15b: the body joins the corpse class youngest, and only joins: the caller holds the class to its
	// cap after Damage's gib test (idActor::Damage, Event_RealKill), so a body that gibs leaves it costing no corpse
	if( !IsGibbed() && gameLocal.CorpseBudgetOn() && budgetClass == BUDGET_NONE )
	{
		gameLocal.JoinEntityBudget( this, BUDGET_CORPSE );
	}

	// make monster nonsolid
	physicsObj.SetContents( 0 );
	physicsObj.GetClipModel()->Unlink();

	Unbind();

	if( StartRagdoll() )
	{
		StartSound( "snd_death", SND_CHANNEL_VOICE, 0, false, NULL );
	}

	if( spawnArgs.GetString( "model_death", "", &modelDeath ) )
	{
		// lost soul is only case that does not use a ragdoll and has a model_death so get the death sound in here
		StartSound( "snd_death", SND_CHANNEL_VOICE, 0, false, NULL );
		renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );
		SetModel( modelDeath );
		physicsObj.SetLinearVelocity( vec3_zero );
		physicsObj.PutToRest();
		physicsObj.DisableImpact();
		// No grabbing if "model_death"
		noGrab = true;
	}

	restartParticles = false;

	state = GetScriptFunction( "state_Killed" );
	SetState( state );
	SetWaitState( "" );

	const idKeyValue* kv = spawnArgs.MatchPrefix( "def_drops", NULL );
	while( kv )
	{
		idDict args;

		args.Set( "classname", kv->GetValue() );
		args.Set( "origin", physicsObj.GetOrigin().ToString() );
		gameLocal.SpawnEntityDef( args );
		kv = spawnArgs.MatchPrefix( "def_drops", kv );
	}

	if( ( attacker && attacker->IsType( idPlayer::Type ) ) && ( inflictor && !inflictor->IsType( idSoulCubeMissile::Type ) ) )
	{
		static_cast< idPlayer* >( attacker )->AddAIKill();
	}

	if( spawnArgs.GetBool( "harvest_on_death" ) )
	{
		const idDict* harvestDef = gameLocal.FindEntityDefDict( spawnArgs.GetString( "def_harvest_type" ), false );
		if( harvestDef )
		{
			idEntity* temp;
			gameLocal.SpawnEntityDef( *harvestDef, &temp, false );
			harvestEnt = static_cast<idHarvestable*>( temp );

		}

		if( harvestEnt.GetEntity() )
		{
			//Let the harvest entity set itself up
			harvestEnt.GetEntity()->Init( this );
			harvestEnt.GetEntity()->BecomeActive( TH_THINK );
		}
	}
}

/***********************************************************************

	Targeting/Combat

***********************************************************************/

/*
=====================
idAI::PlayCinematic
=====================
*/
void idAI::PlayCinematic()
{
	const char* animname;

	if( current_cinematic >= num_cinematics )
	{
		if( g_debugCinematic.GetBool() )
		{
			gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
		}
		if( !spawnArgs.GetBool( "cinematic_no_hide" ) )
		{
			Hide();
		}
		current_cinematic = 0;
		ActivateTargets( gameLocal.GetLocalPlayer() );
		fl.neverDormant = false;
		return;
	}

	Show();
	current_cinematic++;

	allowJointMod = false;
	allowEyeFocus = false;

	spawnArgs.GetString( va( "anim%d", current_cinematic ), NULL, &animname );
	if( !animname )
	{
		gameLocal.Warning( "missing 'anim%d' key on %s", current_cinematic, name.c_str() );
		return;
	}

	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' start '%s'\n", gameLocal.framenum, GetName(), animname );
	}

	headAnim.animBlendFrames = 0;
	headAnim.lastAnimBlendFrames = 0;
	headAnim.BecomeIdle();

	legsAnim.animBlendFrames = 0;
	legsAnim.lastAnimBlendFrames = 0;
	legsAnim.BecomeIdle();

	torsoAnim.animBlendFrames = 0;
	torsoAnim.lastAnimBlendFrames = 0;
	ProcessEvent( &AI_PlayAnim, ANIMCHANNEL_TORSO, animname );

	// make sure our model gets updated
	animator.ForceUpdate();

	// update the anim bounds
	UpdateAnimation();
	UpdateVisuals();
	Present();

	if( head.GetEntity() )
	{
		// since the body anim was updated, we need to run physics to update the position of the head
		RunPhysics();

		// make sure our model gets updated
		head.GetEntity()->GetAnimator()->ForceUpdate();

		// update the anim bounds
		head.GetEntity()->UpdateAnimation();
		head.GetEntity()->UpdateVisuals();
		head.GetEntity()->Present();
	}

	fl.neverDormant = true;
}

/*
=====================
idAI::Activate

Notifies the script that a monster has been activated by a trigger or flashlight
=====================
*/
float idAI::DormantRadiusScale() const
{
	return enemy.GetEntity() != NULL && enemy.GetEntity()->health > 0 ? dormantEngagedScale : 1.0f;
}

static idEntity* DormantPathSuccessor( const idEntity* node )
{
	idEntity* result = NULL;
	int firstOrdinal = INT_MAX;
	for( const idKeyValue* key = node->spawnArgs.MatchPrefix( "target" ); key != NULL; key = node->spawnArgs.MatchPrefix( "target", key ) )
	{
		const char* suffix = key->GetKey().c_str() + 6;
		int ordinal = 0;
		bool valid = true;
		for( const char* digit = suffix; *digit != '\0'; digit++ )
		{
			if( *digit < '0' || *digit > '9' || ordinal > 1000000 )
			{
				valid = false;
				break;
			}
			ordinal = ordinal * 10 + *digit - '0';
		}
		if( !valid || ordinal >= firstOrdinal )
		{
			continue;
		}
		idEntity* target = gameLocal.FindEntity( key->GetValue() );
		if( target != NULL && idStr::Cmpn( target->spawnArgs.GetString( "classname" ), "path_", 5 ) == 0 )
		{
			result = target;
			firstOrdinal = ordinal;
		}
	}
	return result;
}

// R7.6: the wake catch-up lands on at most 1 << CATCHUP_NODE_BITS distinct path nodes ( the key catchup_maxNodes, 1 to 64 )
static const int CATCHUP_NODE_BITS = 6;
static const int MAX_CATCHUP_NODES = 1 << CATCHUP_NODE_BITS;

void idAI::DormantCatchUp( int elapsedMs )
{
	const float speed = spawnArgs.GetFloat( "catchup_speed", "0" );
	if( health <= 0 || enemy.GetEntity() != NULL || speed <= 0.0f || move.moveCommand != MOVE_TO_ENTITY )
	{
		return;
	}
	int* currentPath = ( int* )scriptObject.GetVariable( "current_path", ev_entity );
	int* nextPath = ( int* )scriptObject.GetVariable( "next_path", ev_entity );
	if( currentPath == NULL || nextPath == NULL || *currentPath <= 0 || *currentPath > MAX_GENTITIES )
	{
		return;
	}
	idEntity* node = gameLocal.entities[*currentPath - 1];
	if( node == NULL || node != move.goalEntity.GetEntity() || idStr::Cmp( node->spawnArgs.GetString( "classname" ), "path_corner" ) != 0 )
	{
		return;
	}
	const int maxNodes = idMath::ClampInt( 1, MAX_CATCHUP_NODES, spawnArgs.GetInt( "catchup_maxNodes", "64" ) );
	idEntity* visited[MAX_CATCHUP_NODES];
	float arrival[MAX_CATCHUP_NODES];
	int count = 0;
	float remaining = elapsedMs * 0.001f;
	float used = 0.0f;
	idVec3 position = GetPhysics()->GetOrigin();
	idEntity* landing = NULL;
	idEntity* from = node;
	// A detected cycle consumes whole laps arithmetically, then at most one final lap.
	for( int step = 0; node != NULL && step < maxNodes * 2; step++ )
	{
		const char* type = node->spawnArgs.GetString( "classname" );
		if( idStr::Cmp( type, "path_corner" ) != 0 && idStr::Cmp( type, "path_wait" ) != 0 )
		{
			break;
		}
		const float travel = ( node->GetPhysics()->GetOrigin() - position ).Length() / speed;
		const float wait = idStr::Cmp( type, "path_wait" ) == 0 ? Max( 0.0f, node->spawnArgs.GetFloat( "wait", "0" ) ) : 0.0f;
		const float cost = travel + wait;
		if( cost > remaining )
		{
			break;
		}
		int repeated = -1;
		for( int i = 0; i < count; i++ )
		{
			if( visited[i] == node )
			{
				repeated = i;
				break;
			}
		}
		// R7.6: a node not visited before is admitted BEFORE the walk lands on it, so the walk never lands on node
		// maxNodes + 1 ( it did: this test came after the landing ). A node visited before may still close its
		// cycle when the list is full
		if( repeated < 0 && count == maxNodes )
		{
			break;
		}
		remaining -= cost;
		used += cost;
		position = node->GetPhysics()->GetOrigin();
		landing = node;
		if( repeated >= 0 )
		{
			const float cycle = used - arrival[repeated];
			if( cycle <= 0.0f )
			{
				break;
			}
			remaining -= idMath::Floor( remaining / cycle ) * cycle;
			count = 0;
		}
		visited[count] = node;
		arrival[count++] = used;
		node = DormantPathSuccessor( node );
	}
	if( landing == NULL )
	{
		return;
	}
	idEntity* successor = DormantPathSuccessor( landing );
	// monsters that share a path and wake together would land inside each other: with a body on the node this one
	// stays where it slept. Bodies only: a path node may sit in the floor
	if( gameLocal.clip.Contents( landing->GetPhysics()->GetOrigin(), physicsObj.GetClipModel(), physicsObj.GetClipModel()->GetAxis(), CONTENTS_BODY, this ) != 0 )
	{
		gameLocal.DPrintf( "catchup %s: %s is occupied\n", name.c_str(), landing->name.c_str() );
		return;
	}
	SetOrigin( landing->GetPhysics()->GetOrigin() );
	*currentPath = landing->entityNumber + 1;
	*nextPath = successor != NULL ? successor->entityNumber + 1 : 0;
	MoveToEntity( landing );
	gameLocal.aiStats.dormCatchUps++;
	gameLocal.DPrintf( "catchup %s %d %s %s\n", name.c_str(), elapsedMs, from->name.c_str(), landing->name.c_str() );
}


void idAI::Activate( idEntity* activator )
{
	idPlayer* player;

	if( AI_DEAD )
	{
		// ignore it when they're dead
		return;
	}

	// make sure he's not dormant
	dormantWakeRequested = true;
	dormantStart = 0;

	if( num_cinematics )
	{
		PlayCinematic();
	}
	else
	{
		AI_ACTIVATED = true;
		if( !activator || !activator->IsType( idPlayer::Type ) )
		{
			player = gameLocal.GetLocalPlayer();
		}
		else
		{
			player = static_cast<idPlayer*>( activator );
		}

		if( ReactionTo( player ) & ATTACK_ON_ACTIVATE )
		{
			SetEnemy( player );
		}

		// update the script in cinematics so that entities don't start anims or show themselves a frame late.
		if( IsCinematic() )
		{
			UpdateAIScript();

			// make sure our model gets updated
			animator.ForceUpdate();

			// update the anim bounds
			UpdateAnimation();
			UpdateVisuals();
			Present();

			if( head.GetEntity() )
			{
				// since the body anim was updated, we need to run physics to update the position of the head
				RunPhysics();

				// make sure our model gets updated
				head.GetEntity()->GetAnimator()->ForceUpdate();

				// update the anim bounds
				head.GetEntity()->UpdateAnimation();
				head.GetEntity()->UpdateVisuals();
				head.GetEntity()->Present();
			}
		}
	}
}

/*
=====================
idAI::EnemyDead
=====================
*/
void idAI::EnemyDead()
{
	ClearEnemy();
	AI_ENEMY_DEAD = true;
}

/*
=====================
idAI::TalkTo
=====================
*/
void idAI::TalkTo( idActor* actor )
{
	if( talk_state != TALK_OK )
	{
		return;
	}

	// Wake up monsters that are pretending to be NPC's
	if( team == 1 && actor && actor->team != team )
	{
		ProcessEvent( &EV_Activate, actor );
	}

	talkTarget = actor;
	if( actor )
	{
		AI_TALK = true;
	}
	else
	{
		AI_TALK = false;
	}
}

/*
=====================
idAI::GetEnemy
=====================
*/
idActor*	idAI::GetEnemy() const
{
	return enemy.GetEntity();
}

/*
=====================
idAI::GetTalkState
=====================
*/
talkState_t idAI::GetTalkState() const
{
	if( ( talk_state != TALK_NEVER ) && AI_DEAD )
	{
		return TALK_DEAD;
	}
	if( IsHidden() )
	{
		return TALK_NEVER;
	}
	return talk_state;
}

/*
=====================
idAI::TouchedByFlashlight
=====================
*/
void idAI::TouchedByFlashlight( idActor* flashlight_owner )
{
	if( wakeOnFlashlight )
	{
		Activate( flashlight_owner );
	}
}

/*
=====================
idAI::ClearEnemy
=====================
*/
void idAI::ClearEnemy()
{
	if( move.moveCommand == MOVE_TO_ENEMY )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
	}

	if( enemy.GetEntity() != NULL )
	{
		gameLocal.aiStats.enemyLost++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): an enemy let go: EnemyDead, the script, the monster's own death
	}
	enemyNode.Remove();
	enemy				= NULL;
	canHitFailTime		= -1;	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §A): the next enemy is tested at once
	shooterTokenGen		= -1;	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): the token belongs to the enemy's pool
	AI_ENEMY_IN_FOV		= false;
	AI_ENEMY_VISIBLE	= false;
	AI_ENEMY_DEAD		= true;

	SetChatSound();
}

/*
=====================
idAI::EnemyPositionValid
=====================
*/
bool idAI::EnemyPositionValid() const
{
	trace_t	tr;
	idVec3	muzzle;
	idMat3	axis;

	if( !enemy.GetEntity() )
	{
		return false;
	}

	if( AI_ENEMY_VISIBLE )
	{
		return true;
	}

	gameLocal.clip.TracePoint( tr, GetEyePosition(), lastVisibleEnemyPos + lastVisibleEnemyEyeOffset, MASK_OPAQUE, this );
	if( tr.fraction < 1.0f )
	{
		// can't see the area yet, so don't know if he's there or not
		return true;
	}

	return false;
}

/*
=====================
idAI::SetEnemyPosition
=====================
*/
void idAI::SetEnemyPosition( const enemyLookup_t* lookup )
{
	idActor*		enemyEnt = enemy.GetEntity();
	int			enemyAreaNum;
	int			areaNum;
	int			lastVisibleReachableEnemyAreaNum = 0;
	idVec3		pos;
	bool		onGround;

	if( !enemyEnt )
	{
		return;
	}

	lastVisibleReachableEnemyPos = lastReachableEnemyPos;
	lastVisibleEnemyEyeOffset = enemyEnt->EyeOffset();
	lastVisibleEnemyPos = enemyEnt->GetPhysics()->GetOrigin();
	if( lookup != NULL && ai_verifyAsks.GetBool() )
	{
		bool same = true;
		if( move.moveType != MOVETYPE_FLY )
		{
			onGround = enemyEnt->GetFloorPos( 64.0f, pos );
			same = pos == lookup->floorPos && ( onGround && !enemyEnt->OnLadder() ) == lookup->onGround;
		}
		same = same && ( lookup->enemyAreaNum == -1 || lookup->enemyAreaNum == PointReachableAreaNum( lookup->floorPos, 1.0f ) );
		same = same && ( lookup->areaNum == -1 || lookup->areaNum == PointReachableAreaNum( physicsObj.GetOrigin() ) );
		AI_VerifyAsk( AI_VERIFY_ENEMY, same, name.c_str() );
		lookup = same ? lookup : NULL;
	}
	if( lookup != NULL )
	{
		pos = lookup->floorPos;
		onGround = lookup->onGround;
	}
	else if( move.moveType == MOVETYPE_FLY )
	{
		pos = lastVisibleEnemyPos;
		onGround = true;
	}
	else
	{
		onGround = enemyEnt->GetFloorPos( 64.0f, pos );
		if( enemyEnt->OnLadder() )
		{
			onGround = false;
		}
	}

	if( !onGround )
	{
		if( move.moveCommand == MOVE_TO_ENEMY )
		{
			AI_DEST_UNREACHABLE = true;
		}
		return;
	}

	// when we don't have an AAS, we can't tell if an enemy is reachable or not,
	// so just assume that he is.
	if( !aas )
	{
		lastVisibleReachableEnemyPos = lastVisibleEnemyPos;
		if( move.moveCommand == MOVE_TO_ENEMY )
		{
			AI_DEST_UNREACHABLE = false;
		}
		enemyAreaNum = 0;
		areaNum = 0;
	}
	else
	{
		lastVisibleReachableEnemyAreaNum = move.toAreaNum;
		// an enemy on the ground is at its floor position
		const bool known = lookup != NULL && lookup->enemyAreaNum != -1 && lookup->floorPos == lastVisibleEnemyPos;
		enemyAreaNum = known ? lookup->enemyAreaNum : PointReachableAreaNum( lastVisibleEnemyPos, 1.0f );
		if( !enemyAreaNum )
		{
			enemyAreaNum = PointReachableAreaNum( lastReachableEnemyPos, 1.0f );
			pos = lastReachableEnemyPos;
		}
		if( !enemyAreaNum )
		{
			if( move.moveCommand == MOVE_TO_ENEMY )
			{
				AI_DEST_UNREACHABLE = true;
			}
			areaNum = 0;
		}
		else
		{
			const idVec3& org = physicsObj.GetOrigin();
			areaNum = ( lookup != NULL && lookup->areaNum != -1 ) ? lookup->areaNum : PointReachableAreaNum( org );
			if( HasPathToGoal( areaNum, org, enemyAreaNum, pos ) )
			{
				lastVisibleReachableEnemyPos = pos;
				lastVisibleReachableEnemyAreaNum = enemyAreaNum;
				if( move.moveCommand == MOVE_TO_ENEMY )
				{
					AI_DEST_UNREACHABLE = false;
				}
			}
			else if( move.moveCommand == MOVE_TO_ENEMY )
			{
				AI_DEST_UNREACHABLE = true;
			}
		}
	}

	if( move.moveCommand == MOVE_TO_ENEMY )
	{
		if( !aas )
		{
			// keep the move destination up to date for wandering
			move.moveDest = lastVisibleReachableEnemyPos;
		}
		else if( enemyAreaNum )
		{
			move.toAreaNum = lastVisibleReachableEnemyAreaNum;
			move.moveDest = lastVisibleReachableEnemyPos;
		}

		if( move.moveType == MOVETYPE_FLY )
		{
			predictedPath_t path;
			idVec3 end = move.moveDest;
			end.z += enemyEnt->EyeOffset().z + fly_offset;
			idAI::PredictPath( this, aas, move.moveDest, end - move.moveDest, 1000, 1000, SE_BLOCKED, path );
			move.moveDest = path.endPos;
			move.toAreaNum = PointReachableAreaNum( move.moveDest, 1.0f );
		}
	}
}

/*
=====================
idAI::UpdateEnemyPosition
=====================
*/
void idAI::UpdateEnemyPosition()
{
	idActor* enemyEnt = enemy.GetEntity();
	enemyLookup_t	lookup;

	lookup.enemyAreaNum = -1;
	lookup.areaNum = -1;

	if( !enemyEnt )
	{
		return;
	}

	const idVec3& org = physicsObj.GetOrigin();

	if( move.moveType == MOVETYPE_FLY )
	{
		lookup.floorPos = enemyEnt->GetPhysics()->GetOrigin();
		lookup.onGround = true;
	}
	else
	{
		lookup.onGround = enemyEnt->GetFloorPos( 64.0f, lookup.floorPos );
		if( enemyEnt->OnLadder() )
		{
			lookup.onGround = false;
		}
	}

	if( lookup.onGround )
	{
		// when we don't have an AAS, we can't tell if an enemy is reachable or not,
		// so just assume that he is.
		if( !aas )
		{
			lastReachableEnemyPos = lookup.floorPos;
		}
		else
		{
			lookup.enemyAreaNum = PointReachableAreaNum( lookup.floorPos, 1.0f );
			if( lookup.enemyAreaNum )
			{
				lookup.areaNum = PointReachableAreaNum( org );
				if( HasPathToGoal( lookup.areaNum, org, lookup.enemyAreaNum, lookup.floorPos ) )
				{
					lastReachableEnemyPos = lookup.floorPos;
				}
			}
		}
	}

	AI_ENEMY_IN_FOV		= false;
	AI_ENEMY_VISIBLE	= false;

	if( CanSee( enemyEnt, false ) )
	{
		AI_ENEMY_VISIBLE = true;
		if( CheckFOV( enemyEnt->GetPhysics()->GetOrigin() ) )
		{
			AI_ENEMY_IN_FOV = true;
		}

		SetEnemyPosition( &lookup );
	}
	else
	{
		// check if we heard any sounds in the last frame
		if( enemyEnt == gameLocal.GetAlertEntity() )
		{
			float dist = ( enemyEnt->GetPhysics()->GetOrigin() - org ).LengthSqr();
			if( dist < Square( AI_HEARING_RANGE ) )
			{
				SetEnemyPosition( &lookup );
			}
		}
	}

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugBounds( colorLtGrey, enemyEnt->GetPhysics()->GetBounds(), lastReachableEnemyPos, 1 );
		gameRenderWorld->DebugBounds( colorWhite, enemyEnt->GetPhysics()->GetBounds(), lastVisibleReachableEnemyPos, 1 );
	}
}

/*
=====================
idAI::SetEnemy
=====================
*/
void idAI::SetEnemy( idActor* newEnemy )
{
	int enemyAreaNum;

	if( AI_DEAD )
	{
		ClearEnemy();
		return;
	}

	AI_ENEMY_DEAD = false;
	if( !newEnemy )
	{
		ClearEnemy();
	}
	else if( enemy.GetEntity() != newEnemy )
	{
		gameLocal.aiStats.enemyChanges++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): a new target; the first acquisition (from none) included

		// Check to see if we should unlock the 'Turncloak' achievement
		const idActor* enemyEnt = enemy.GetEntity();
		if( enemyEnt != NULL && enemyEnt->IsType( idPlayer::Type ) && newEnemy->IsType( idAI::Type ) && newEnemy->team == this->team && ( idStr::Icmp( newEnemy->GetName(), "hazmat_dummy" ) != 0 ) )
		{
			idPlayer* player = gameLocal.GetLocalPlayer();
			if( player != NULL )
			{
				player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_TWO_DEMONS_FIGHT_EACH_OTHER );
			}
		}

		enemy = newEnemy;
		canHitFailTime = -1;	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §A): a new enemy is tested at once, not left the old one's no
		shooterTokenGen = -1;	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): the next pass ranks the new enemy's pool
		enemyNode.AddToEnd( newEnemy->enemyList );
		if( newEnemy->health <= 0 )
		{
			EnemyDead();
			return;
		}
		// let the monster know where the enemy is
		newEnemy->GetAASLocation( aas, lastReachableEnemyPos, enemyAreaNum );
		SetEnemyPosition();
		SetChatSound();

		lastReachableEnemyPos = lastVisibleEnemyPos;
		lastVisibleReachableEnemyPos = lastReachableEnemyPos;
		enemyAreaNum = PointReachableAreaNum( lastReachableEnemyPos, 1.0f );
		if( aas && enemyAreaNum )
		{
			aas->PushPointIntoAreaNum( enemyAreaNum, lastReachableEnemyPos );
			lastVisibleReachableEnemyPos = lastReachableEnemyPos;
		}
	}
}

/*
============
idAI::FirstVisiblePointOnPath
============
*/
idVec3 idAI::FirstVisiblePointOnPath( const idVec3 origin, const idVec3& target, int travelFlags ) const
{
	int i, areaNum, targetAreaNum, curAreaNum, travelTime;
	idVec3 curOrigin;
	idReachability* reach;

	if( !aas )
	{
		return origin;
	}

	areaNum = PointReachableAreaNum( origin );
	targetAreaNum = PointReachableAreaNum( target );

	if( !areaNum || !targetAreaNum )
	{
		return origin;
	}

	if( ( areaNum == targetAreaNum ) || PointVisible( origin ) )
	{
		return origin;
	}

	curAreaNum = areaNum;
	curOrigin = origin;

	for( i = 0; i < 10; i++ )
	{

		//puncho start - ai-harness: the direct route query is a Path::Requests leaf, braced at the call (00-PLAN.md §2.1)
		bool routed;
		{
			PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
			idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
			routed = aas->RouteToGoalArea( curAreaNum, curOrigin, targetAreaNum, travelFlags, travelTime, &reach );
		}
		if( !routed )
		{
			break;
		}
		//puncho end

		if( !reach )
		{
			return target;
		}

		curAreaNum = reach->toAreaNum;
		curOrigin = reach->end;

		if( PointVisible( curOrigin ) )
		{
			return curOrigin;
		}
	}

	return origin;
}

/*
===================
idAI::CalculateAttackOffsets

calculate joint positions on attack frames so we can do proper "can hit" tests
===================
*/
void idAI::CalculateAttackOffsets()
{
	const idDeclModelDef*	modelDef;
	int						num;
	int						i;
	int						frame;
	const frameCommand_t*	command;
	idMat3					axis;
	const idAnim*			anim;
	jointHandle_t			joint;

	modelDef = animator.ModelDef();
	if( !modelDef )
	{
		return;
	}
	num = modelDef->NumAnims();

	// needs to be off while getting the offsets so that we account for the distance the monster moves in the attack anim
	animator.RemoveOriginOffset( false );

	// anim number 0 is reserved for non-existant anims.  to avoid off by one issues, just allocate an extra spot for
	// launch offsets so that anim number can be used without subtracting 1.
	missileLaunchOffset.SetGranularity( 1 );
	missileLaunchOffset.SetNum( num + 1 );
	missileLaunchOffset[ 0 ].Zero();

	for( i = 1; i <= num; i++ )
	{
		missileLaunchOffset[ i ].Zero();
		anim = modelDef->GetAnim( i );
		if( anim )
		{
			frame = anim->FindFrameForFrameCommand( FC_LAUNCHMISSILE, &command );
			if( frame >= 0 )
			{
				joint = animator.GetJointHandle( command->string->c_str() );
				if( joint == INVALID_JOINT )
				{
					gameLocal.Error( "Invalid joint '%s' on 'launch_missile' frame command on frame %d of model '%s'", command->string->c_str(), frame, modelDef->GetName() );
				}
				GetJointTransformForAnim( joint, i, FRAME2MS( frame ), missileLaunchOffset[ i ], axis );
			}
		}
	}

	animator.RemoveOriginOffset( true );
}

/*
=====================
idAI::CreateProjectileClipModel
=====================
*/
void idAI::CreateProjectileClipModel() const
{
	if( projectileClipModel == NULL )
	{
		idBounds projectileBounds( vec3_origin );
		projectileBounds.ExpandSelf( projectileRadius );
		projectileClipModel	= new( TAG_MODEL ) idClipModel( idTraceModel( projectileBounds ) );
	}
}

/*
=====================
idAI::GetAimDir
=====================
*/
bool idAI::GetAimDir( const idVec3& firePos, idEntity* aimAtEnt, const idEntity* ignore, int clipMask, idVec3& aimDir ) const	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B): clipMask replaces the literal MASK_SHOT_RENDERMODEL
{
	idVec3	targetPos1;
	idVec3	targetPos2;
	idVec3	delta;
	float	max_height;
	bool	result;

	// if no aimAtEnt or projectile set
	if( !aimAtEnt || !projectileDef )
	{
		aimDir = viewAxis[ 0 ] * physicsObj.GetGravityAxis();
		return false;
	}

	if( projectileClipModel == NULL )
	{
		CreateProjectileClipModel();
	}

	if( aimAtEnt == enemy.GetEntity() )
	{
		static_cast<idActor*>( aimAtEnt )->GetAIAimTargets( lastVisibleEnemyPos, targetPos1, targetPos2 );
	}
	else if( aimAtEnt->IsType( idActor::Type ) )
	{
		static_cast<idActor*>( aimAtEnt )->GetAIAimTargets( aimAtEnt->GetPhysics()->GetOrigin(), targetPos1, targetPos2 );
	}
	else
	{
		targetPos1 = aimAtEnt->GetPhysics()->GetAbsBounds().GetCenter();
		targetPos2 = targetPos1;
	}

	if( this->team == 0 && !idStr::Cmp( aimAtEnt->GetEntityDefName(), "monster_demon_vulgar" ) )
	{
		targetPos1.z -= 28.f;
		targetPos2.z -= 12.f;
	}

	// try aiming for chest
	delta = firePos - targetPos1;
	max_height = delta.LengthFast() * projectile_height_to_distance_ratio;
	result = PredictTrajectory( firePos, targetPos1, projectileSpeed, projectileGravity, projectileClipModel, clipMask, max_height, ignore, aimAtEnt, ai_debugTrajectory.GetBool() ? 1000 : 0, aimDir );	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B)
	if( result || !aimAtEnt->IsType( idActor::Type ) )
	{
		return result;
	}

	// try aiming for head
	delta = firePos - targetPos2;
	max_height = delta.LengthFast() * projectile_height_to_distance_ratio;
	result = PredictTrajectory( firePos, targetPos2, projectileSpeed, projectileGravity, projectileClipModel, clipMask, max_height, ignore, aimAtEnt, ai_debugTrajectory.GetBool() ? 1000 : 0, aimDir );	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B)

	return result;
}

/*
=====================
idAI::BeginAttack
=====================
*/
void idAI::BeginAttack( const char* name )
{
	gameLocal.aiStats.attacksCharge++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): the leap's attackBegin (frame command or event) and Event_ChargeAttack
	attack = name;
	lastAttackTime = gameLocal.time;
}

/*
=====================
idAI::EndAttack
=====================
*/
void idAI::EndAttack()
{
	attack = "";
}

/*
=====================
idAI::CreateProjectile
=====================
*/
idProjectile* idAI::CreateProjectile( const idVec3& pos, const idVec3& dir )
{
	idEntity* ent;
	const char* clsname;

	if( !projectile.GetEntity() )
	{
		gameLocal.SpawnEntityDef( *projectileDef, &ent, false );
		if( ent == NULL )
		{
			clsname = projectileDef->GetString( "classname" );
			gameLocal.Error( "Could not spawn entityDef '%s'", clsname );
			return NULL;
		}

		if( !ent->IsType( idProjectile::Type ) )
		{
			clsname = ent->GetClassname();
			gameLocal.Error( "'%s' is not an idProjectile", clsname );
		}
		projectile = ( idProjectile* )ent;
	}

	projectile.GetEntity()->Create( this, pos, dir );

	return projectile.GetEntity();
}

/*
=====================
idAI::RemoveProjectile
=====================
*/
void idAI::RemoveProjectile()
{
	if( projectile.GetEntity() )
	{
		projectile.GetEntity()->PostEventMS( &EV_Remove, 0 );
		projectile = NULL;
	}
}

/*
=====================
idAI::LaunchProjectile
=====================
*/
idProjectile* idAI::LaunchProjectile( const char* jointname, idEntity* target, bool clampToAttackCone )
{
	idVec3				muzzle;
	idVec3				dir;
	idVec3				start;
	trace_t				tr;
	idBounds			projBounds;
	float				distance;
	const idClipModel*	projClip;
	float				attack_accuracy;
	float				attack_cone;
	float				projectile_spread;
	float				diff;
	float				angle;
	float				spin;
	idAngles			ang;
	int					num_projectiles;
	int					i;
	idMat3				axis;
	idMat3				proj_axis;
	bool				forceMuzzle;
	idVec3				tmp;
	idProjectile*		lastProjectile;

	if( !projectileDef )
	{
		gameLocal.Warning( "%s (%s) doesn't have a projectile specified", name.c_str(), GetEntityDefName() );
		return NULL;
	}
	gameLocal.aiStats.attacksMissile++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one ranged attack per launch, whatever num_projectiles says

	attack_accuracy = spawnArgs.GetFloat( "attack_accuracy", "7" );
	attack_cone = spawnArgs.GetFloat( "attack_cone", "70" );
	projectile_spread = spawnArgs.GetFloat( "projectile_spread", "0" );
	num_projectiles = spawnArgs.GetInt( "num_projectiles", "1" );
	forceMuzzle = spawnArgs.GetBool( "forceMuzzle", "0" );
	//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §C): the accuracy levers scale both spreads (in
	// degrees), the game's ai_accuracyScale times this monster's own scale (squad, def, 1: ReadCombatLevers); above 1 is
	// less accurate. Per launch, not per tic
	const float accuracyLever = ai_accuracyScale.GetFloat() * accuracyScale;
	attack_accuracy *= accuracyLever;
	projectile_spread *= accuracyLever;
	//puncho end

	GetMuzzle( jointname, muzzle, axis );

	if( !projectile.GetEntity() )
	{
		CreateProjectile( muzzle, axis[ 0 ] );
	}

	lastProjectile = projectile.GetEntity();

	if( target != NULL )
	{
		tmp = target->GetPhysics()->GetAbsBounds().GetCenter() - muzzle;
		tmp.Normalize();
		axis = tmp.ToMat3();
	}
	else
	{
		axis = viewAxis;
	}

	// rotate it because the cone points up by default
	tmp = axis[2];
	axis[2] = axis[0];
	axis[0] = -tmp;

	proj_axis = axis;

	if( !forceMuzzle )  	// _D3XP
	{
		// make sure the projectile starts inside the monster bounding box
		const idBounds& ownerBounds = physicsObj.GetAbsBounds();
		projClip = lastProjectile->GetPhysics()->GetClipModel();
		projBounds = projClip->GetBounds().Rotate( axis );

		// check if the owner bounds is bigger than the projectile bounds
		if( ( ( ownerBounds[1][0] - ownerBounds[0][0] ) > ( projBounds[1][0] - projBounds[0][0] ) ) &&
				( ( ownerBounds[1][1] - ownerBounds[0][1] ) > ( projBounds[1][1] - projBounds[0][1] ) ) &&
				( ( ownerBounds[1][2] - ownerBounds[0][2] ) > ( projBounds[1][2] - projBounds[0][2] ) ) )
		{
			if( ( ownerBounds - projBounds ).RayIntersection( muzzle, viewAxis[ 0 ], distance ) )
			{
				start = muzzle + distance * viewAxis[ 0 ];
			}
			else
			{
				start = ownerBounds.GetCenter();
			}
		}
		else
		{
			// projectile bounds bigger than the owner bounds, so just start it from the center
			start = ownerBounds.GetCenter();
		}

		gameLocal.clip.Translation( tr, start, muzzle, projClip, axis, MASK_SHOT_RENDERMODEL, this );
		muzzle = tr.endpos;
	}

	// set aiming direction
	GetAimDir( muzzle, target, this, MASK_SHOT_RENDERMODEL, dir );	//puncho - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §B): the launch aims against meshes, as stock
	ang = dir.ToAngles();

	// adjust his aim so it's not perfect.  uses sine based movement so the tracers appear less random in their spread.
	float t = MS2SEC( gameLocal.time + entityNumber * 497 );
	ang.pitch += idMath::Sin16( t * 5.1 ) * attack_accuracy;
	ang.yaw	+= idMath::Sin16( t * 6.7 ) * attack_accuracy;

	if( clampToAttackCone )
	{
		// clamp the attack direction to be within monster's attack cone so he doesn't do
		// things like throw the missile backwards if you're behind him
		diff = idMath::AngleDelta( ang.yaw, current_yaw );
		if( diff > attack_cone )
		{
			ang.yaw = current_yaw + attack_cone;
		}
		else if( diff < -attack_cone )
		{
			ang.yaw = current_yaw - attack_cone;
		}
	}

	axis = ang.ToMat3();

	float spreadRad = DEG2RAD( projectile_spread );
	for( i = 0; i < num_projectiles; i++ )
	{
		// spread the projectiles out
		angle = idMath::Sin( spreadRad * gameLocal.random.RandomFloat() );
		spin = ( float )DEG2RAD( 360.0f ) * gameLocal.random.RandomFloat();
		dir = axis[ 0 ] + axis[ 2 ] * ( angle * idMath::Sin( spin ) ) - axis[ 1 ] * ( angle * idMath::Cos( spin ) );
		dir.Normalize();

		// launch the projectile
		if( !projectile.GetEntity() )
		{
			CreateProjectile( muzzle, dir );
		}
		lastProjectile = projectile.GetEntity();
		lastProjectile->Launch( muzzle, dir, vec3_origin );
		projectile = NULL;
	}

	TriggerWeaponEffects( muzzle );

	lastAttackTime = gameLocal.time;

	return lastProjectile;
}

/*
================
idAI::DamageFeedback

callback function for when another entity received damage from this entity.  damage can be adjusted and returned to the caller.

FIXME: This gets called when we call idPlayer::CalcDamagePoints from idAI::AttackMelee, which then checks for a saving throw,
possibly forcing a miss.  This is harmless behavior ATM, but is not intuitive.
================
*/
void idAI::DamageFeedback( idEntity* victim, idEntity* inflictor, int& damage )
{
	if( ( victim == this ) && inflictor->IsType( idProjectile::Type ) )
	{
		// monsters only get half damage from their own projectiles
		damage = ( damage + 1 ) / 2;  // round up so we don't do 0 damage

	}
	else if( victim == enemy.GetEntity() )
	{
		AI_HIT_ENEMY = true;
	}
}

/*
=====================
idAI::DirectDamage

Causes direct damage to an entity

kickDir is specified in the monster's coordinate system, and gives the direction
that the view kick and knockback should go
=====================
*/
void idAI::DirectDamage( const char* meleeDefName, idEntity* ent )
{
	const idDict* meleeDef;
	const char* p;
	const idSoundShader* shader;

	meleeDef = gameLocal.FindEntityDefDict( meleeDefName, false );
	if( meleeDef == NULL )
	{
		gameLocal.Error( "Unknown damage def '%s' on '%s'", meleeDefName, name.c_str() );
		return;
	}

	if( !ent->fl.takedamage )
	{
		const idSoundShader* shader = declManager->FindSound( meleeDef->GetString( "snd_miss" ) );
		StartSoundShader( shader, SND_CHANNEL_DAMAGE, 0, false, NULL );
		return;
	}

	//
	// do the damage
	//
	p = meleeDef->GetString( "snd_hit" );
	if( p != NULL && *p != '\0' )
	{
		shader = declManager->FindSound( p );
		StartSoundShader( shader, SND_CHANNEL_DAMAGE, 0, false, NULL );
	}

	idVec3	kickDir;
	meleeDef->GetVector( "kickDir", "0 0 0", kickDir );

	idVec3	globalKickDir;
	globalKickDir = ( viewAxis * physicsObj.GetGravityAxis() ) * kickDir;

	ent->Damage( this, this, globalKickDir, meleeDefName, 1.0f, INVALID_JOINT );

	// end the attack if we're a multiframe attack
	EndAttack();
}

/*
=====================
idAI::TestMelee
=====================
*/
bool idAI::TestMelee() const
{
	trace_t trace;
	idActor* enemyEnt = enemy.GetEntity();

	if( !enemyEnt || !melee_range )
	{
		return false;
	}

	//FIXME: make work with gravity vector
	idVec3 org = physicsObj.GetOrigin();
	const idBounds& myBounds = physicsObj.GetBounds();
	idBounds bounds;

	// expand the bounds out by our melee range
	bounds[0][0] = -melee_range;
	bounds[0][1] = -melee_range;
	bounds[0][2] = myBounds[0][2] - 4.0f;
	bounds[1][0] = melee_range;
	bounds[1][1] = melee_range;
	bounds[1][2] = myBounds[1][2] + 4.0f;
	bounds.TranslateSelf( org );

	idVec3 enemyOrg = enemyEnt->GetPhysics()->GetOrigin();
	idBounds enemyBounds = enemyEnt->GetPhysics()->GetBounds();
	enemyBounds.TranslateSelf( enemyOrg );

	if( ai_debugMove.GetBool() )
	{
		gameRenderWorld->DebugBounds( colorYellow, bounds, vec3_zero, 1 );
	}

	if( !bounds.IntersectsBounds( enemyBounds ) )
	{
		return false;
	}

	idVec3 start = GetEyePosition();
	idVec3 end = enemyEnt->GetEyePosition();

	gameLocal.clip.TracePoint( trace, start, end, MASK_SHOT_BOUNDINGBOX, this );
	if( ( trace.fraction == 1.0f ) || ( gameLocal.GetTraceEntity( trace ) == enemyEnt ) )
	{
		return true;
	}

	return false;
}

/*
=====================
idAI::AttackMelee

jointname allows the endpoint to be exactly specified in the model,
as for the commando tentacle.  If not specified, it will be set to
the facing direction + melee_range.

kickDir is specified in the monster's coordinate system, and gives the direction
that the view kick and knockback should go
=====================
*/
bool idAI::AttackMelee( const char* meleeDefName )
{
	const idDict* meleeDef;
	idActor* enemyEnt = enemy.GetEntity();
	const char* p;
	const idSoundShader* shader;

	gameLocal.aiStats.attacksMelee++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): every swing (the melee frame command), hit or miss
	meleeDef = gameLocal.FindEntityDefDict( meleeDefName, false );
	if( meleeDef == NULL )
	{
		gameLocal.Error( "Unknown melee '%s'", meleeDefName );
		return false;
	}

	if( enemyEnt == NULL )
	{
		p = meleeDef->GetString( "snd_miss" );
		if( p != NULL && *p != '\0' )
		{
			shader = declManager->FindSound( p );
			StartSoundShader( shader, SND_CHANNEL_DAMAGE, 0, false, NULL );
		}
		return false;
	}

	// check for the "saving throw" automatic melee miss on lethal blow
	// stupid place for this.
	bool forceMiss = false;
	if( enemyEnt->IsType( idPlayer::Type ) && g_skill.GetInteger() < 2 )
	{
		int	damage, armor;
		idPlayer* player = static_cast<idPlayer*>( enemyEnt );
		player->CalcDamagePoints( this, this, meleeDef, 1.0f, INVALID_JOINT, &damage, &armor );

		if( enemyEnt->health <= damage )
		{
			int	t = gameLocal.time - player->lastSavingThrowTime;
			if( t > SAVING_THROW_TIME )
			{
				player->lastSavingThrowTime = gameLocal.time;
				t = 0;
			}
			if( t < 1000 )
			{
				gameLocal.Printf( "Saving throw.\n" );
				forceMiss = true;
			}
		}
	}

	// make sure the trace can actually hit the enemy
	if( forceMiss || !TestMelee() )
	{
		// missed
		p = meleeDef->GetString( "snd_miss" );
		if( p != NULL && *p != '\0' )
		{
			shader = declManager->FindSound( p );
			StartSoundShader( shader, SND_CHANNEL_DAMAGE, 0, false, NULL );
		}
		return false;
	}

	//
	// do the damage
	//
	p = meleeDef->GetString( "snd_hit" );
	if( p != NULL && *p != '\0' )
	{
		shader = declManager->FindSound( p );
		StartSoundShader( shader, SND_CHANNEL_DAMAGE, 0, false, NULL );
	}

	idVec3	kickDir;
	meleeDef->GetVector( "kickDir", "0 0 0", kickDir );

	idVec3	globalKickDir;
	globalKickDir = ( viewAxis * physicsObj.GetGravityAxis() ) * kickDir;

	enemyEnt->Damage( this, this, globalKickDir, meleeDefName, 1.0f, INVALID_JOINT );

	lastAttackTime = gameLocal.time;

	return true;
}

/*
================
idAI::PushWithAF
================
*/
void idAI::PushWithAF()
{
	int i, j;
	idEntity* ent;
	idVec3 vel;
	int num_pushed;

	num_pushed = 0;
	af.ChangePose( this, gameLocal.time );
	//puncho start - MP-A4 (K26a), P1-m9: the lists are in the scratch arena. EntitiesTouchingAF puts the touch list in this
	// scope, cut to its results; pushed_ents holds each touched entity once at most, so it takes num entries, not
	// MAX_GENTITIES held through the Damage below
	idScratchScope scratch( "idAI::PushWithAF" );
	afTouch_t* touchList;
	int num = af.EntitiesTouchingAF( scratch, touchList );
	idEntity** pushed_ents = scratch.Alloc< idEntity* >( num );
	//puncho end
	for( i = 0; i < num; i++ )
	{
		if( touchList[ i ].touchedEnt->IsType( idProjectile::Type ) )
		{
			// skip projectiles
			continue;
		}

		// make sure we havent pushed this entity already.  this avoids causing double damage
		for( j = 0; j < num_pushed; j++ )
		{
			if( pushed_ents[ j ] == touchList[ i ].touchedEnt )
			{
				break;
			}
		}
		if( j >= num_pushed )
		{
			ent = touchList[ i ].touchedEnt;
			pushed_ents[num_pushed++] = ent;
			vel = ent->GetPhysics()->GetAbsBounds().GetCenter() - touchList[ i ].touchedByBody->GetWorldOrigin();
			vel.Normalize();
			if( attack.Length() && ent->IsType( idActor::Type ) )
			{
				ent->Damage( this, this, vel, attack, 1.0f, INVALID_JOINT );
			}
			else
			{
				ent->GetPhysics()->SetLinearVelocity( 100.0f * vel, touchList[ i ].touchedClipModel->GetId() );
			}
		}
	}
}

/***********************************************************************

	Misc

***********************************************************************/

/*
================
idAI::GetMuzzle
================
*/
void idAI::GetMuzzle( const char* jointname, idVec3& muzzle, idMat3& axis )
{
	jointHandle_t joint;

	if( !jointname || !jointname[ 0 ] )
	{
		muzzle = physicsObj.GetOrigin() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 14;
		muzzle -= physicsObj.GetGravityNormal() * physicsObj.GetBounds()[ 1 ].z * 0.5f;
		axis = viewAxis * physicsObj.GetGravityAxis();
	}
	else
	{
		joint = animator.GetJointHandle( jointname );
		if( joint == INVALID_JOINT )
		{
			gameLocal.Error( "Unknown joint '%s' on %s", jointname, GetEntityDefName() );
		}
		GetJointWorldTransform( joint, gameLocal.time, muzzle, axis );
	}
}

/*
================
idAI::TriggerWeaponEffects
================
*/
void idAI::TriggerWeaponEffects( const idVec3& muzzle )
{
	idVec3 org = muzzle;
	idMat3 axis = viewAxis * physicsObj.GetGravityAxis();

	if( !g_muzzleFlash.GetBool() )
	{
		return;
	}

	// muzzle flash
	// offset the shader parms so muzzle flashes show up
	renderEntity.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
	renderEntity.shaderParms[ SHADERPARM_DIVERSITY ] = gameLocal.random.CRandomFloat();

	if( flashJointWorld != INVALID_JOINT )
	{
		GetJointWorldTransform( flashJointWorld, gameLocal.time, org, axis );

		if( worldMuzzleFlash.lightRadius.x > 0.0f )
		{
			worldMuzzleFlash.origin = org;
			worldMuzzleFlash.axis = axis;
			worldMuzzleFlash.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
			worldMuzzleFlash.dynamicShadowFlags |= RL_DYNSHADOW_TRANSIENT;
			if( worldMuzzleFlashHandle != - 1 )
			{
				gameRenderWorld->UpdateLightDef( worldMuzzleFlashHandle, &worldMuzzleFlash );
			}
			else
			{
				worldMuzzleFlashHandle = gameRenderWorld->AddLightDef( &worldMuzzleFlash );
			}
			muzzleFlashEnd = gameLocal.time + flashTime;
			UpdateVisuals();
		}
	}
}

/*
================
idAI::UpdateMuzzleFlash
================
*/
void idAI::UpdateMuzzleFlash()
{
	if( worldMuzzleFlashHandle != -1 )
	{
		if( gameLocal.time >= muzzleFlashEnd )
		{
			gameRenderWorld->FreeLightDef( worldMuzzleFlashHandle );
			worldMuzzleFlashHandle = -1;
		}
		else
		{
			idVec3 muzzle;
			animator.GetJointTransform( flashJointWorld, gameLocal.time, muzzle, worldMuzzleFlash.axis );
			animator.GetJointTransform( flashJointWorld, gameLocal.time, muzzle, worldMuzzleFlash.axis );
			muzzle = physicsObj.GetOrigin() + ( muzzle + modelOffset ) * viewAxis * physicsObj.GetGravityAxis();
			worldMuzzleFlash.origin = muzzle;
			gameRenderWorld->UpdateLightDef( worldMuzzleFlashHandle, &worldMuzzleFlash );
		}
	}
}

/*
================
idAI::Hide
================
*/
void idAI::Hide()
{
	idActor::Hide();
	if( physicsObj.GetClipModel() == NULL )
	{
		return;	//puncho - E-R7-1: an AI whose Spawn returned early under g_monsters 0 has no physics; a world record (ApplyRecordVisibility, before the map's events) or a script can still hide it
	}
	fl.takedamage = false;
	physicsObj.SetContents( 0 );
	physicsObj.GetClipModel()->Unlink();
	StopSound( SND_CHANNEL_AMBIENT, false );
	SetChatSound();

	AI_ENEMY_IN_FOV		= false;
	AI_ENEMY_VISIBLE	= false;
	StopMove( MOVE_STATUS_DONE );
}

/*
================
idAI::Show
================
*/
void idAI::Show()
{
	idActor::Show();
	if( physicsObj.GetClipModel() == NULL )
	{
		return;	//puncho - E-R7-1: an AI whose Spawn returned early under g_monsters 0 has no physics; a world record (ApplyRecordVisibility, before the map's events) or a script can still show it
	}
	if( spawnArgs.GetBool( "big_monster" ) )
	{
		physicsObj.SetContents( 0 );
	}
	else if( use_combat_bbox )
	{
		physicsObj.SetContents( CONTENTS_BODY | CONTENTS_SOLID );
	}
	else
	{
		physicsObj.SetContents( CONTENTS_BODY );
	}
	physicsObj.GetClipModel()->Link( gameLocal.clip );
	fl.takedamage = !spawnArgs.GetBool( "noDamage" );
	SetChatSound();
	StartSound( "snd_ambient", SND_CHANNEL_AMBIENT, 0, false, NULL );
}

/*
=====================
idAI::SetChatSound
=====================
*/
void idAI::SetChatSound()
{
	const char* snd;

	if( IsHidden() )
	{
		snd = NULL;
	}
	else if( enemy.GetEntity() )
	{
		snd = spawnArgs.GetString( "snd_chatter_combat", NULL );
		chat_min = SEC2MS( spawnArgs.GetFloat( "chatter_combat_min", "5" ) );
		chat_max = SEC2MS( spawnArgs.GetFloat( "chatter_combat_max", "10" ) );
	}
	else if( !spawnArgs.GetBool( "no_idle_chatter" ) )
	{
		snd = spawnArgs.GetString( "snd_chatter", NULL );
		chat_min = SEC2MS( spawnArgs.GetFloat( "chatter_min", "5" ) );
		chat_max = SEC2MS( spawnArgs.GetFloat( "chatter_max", "10" ) );
	}
	else
	{
		snd = NULL;
	}

	if( snd != NULL && *snd != '\0' )
	{
		chat_snd = declManager->FindSound( snd );

		// set the next chat time
		chat_time = gameLocal.time + chat_min + gameLocal.random.RandomFloat() * ( chat_max - chat_min );
	}
	else
	{
		chat_snd = NULL;
	}
}

/*
================
idAI::CanPlayChatterSounds

Used for playing chatter sounds on monsters.
================
*/
bool idAI::CanPlayChatterSounds() const
{
	if( AI_DEAD )
	{
		return false;
	}

	if( IsHidden() )
	{
		return false;
	}

	if( enemy.GetEntity() )
	{
		return true;
	}

	if( spawnArgs.GetBool( "no_idle_chatter" ) )
	{
		return false;
	}

	return true;
}

/*
=====================
idAI::PlayChatter
=====================
*/
void idAI::PlayChatter()
{
	// check if it's time to play a chat sound
	if( AI_DEAD || !chat_snd || ( chat_time > gameLocal.time ) )
	{
		return;
	}

	StartSoundShader( chat_snd, SND_CHANNEL_VOICE, 0, false, NULL );

	// set the next chat time
	chat_time = gameLocal.time + chat_min + gameLocal.random.RandomFloat() * ( chat_max - chat_min );
}

/*
=====================
idAI::UpdateParticles
=====================
*/
void idAI::UpdateParticles()
{
	if( ( GetThinkFlags() & TH_UPDATEPARTICLES ) && !IsHidden() )
	{
		idVec3 realVector;
		idMat3 realAxis;

		int particlesAlive = 0;
		for( int i = 0; i < particles.Num(); i++ )
		{
			// Smoke particles on AI characters will always be "slow", even when held by grabber
			SetTimeState ts( TIME_GROUP1 );
			if( particles[i].particle && particles[i].time )
			{
				particlesAlive++;
				if( af.IsActive() )
				{
					realAxis = mat3_identity;
					realVector = GetPhysics()->GetOrigin();
				}
				else
				{
					animator.GetJointTransform( particles[i].joint, gameLocal.time, realVector, realAxis );
					realAxis *= renderEntity.axis;
					realVector = physicsObj.GetOrigin() + ( realVector + modelOffset ) * ( viewAxis * physicsObj.GetGravityAxis() );
				}

				if( !gameLocal.smokeParticles->EmitSmoke( particles[i].particle, particles[i].time, gameLocal.random.CRandomFloat(), realVector, realAxis, GetTimeGroup() /*_D3XP*/ ) )
				{
					if( restartParticles )
					{
						particles[i].time = gameLocal.time;
					}
					else
					{
						particles[i].time = 0;
						particlesAlive--;
					}
				}
			}
		}
		if( particlesAlive == 0 )
		{
			BecomeInactive( TH_UPDATEPARTICLES );
		}
	}
}

/*
=====================
idAI::TriggerParticles
=====================
*/
void idAI::TriggerParticles( const char* jointName )
{
	jointHandle_t jointNum;

	jointNum = animator.GetJointHandle( jointName );
	for( int i = 0; i < particles.Num(); i++ )
	{
		if( particles[i].joint == jointNum )
		{
			particles[i].time = gameLocal.time;
			BecomeActive( TH_UPDATEPARTICLES );
		}
	}
}

void idAI::TriggerFX( const char* joint, const char* fx )
{

	if( !strcmp( joint, "origin" ) )
	{
		idEntityFx::StartFx( fx, NULL, NULL, this, true );
	}
	else
	{
		idVec3	joint_origin;
		idMat3	joint_axis;
		jointHandle_t jointNum;
		jointNum = animator.GetJointHandle( joint );

		if( jointNum == INVALID_JOINT )
		{
			gameLocal.Warning( "Unknown fx joint '%s' on entity %s", joint, name.c_str() );
			return;
		}

		GetJointWorldTransform( jointNum, gameLocal.time, joint_origin, joint_axis );
		idEntityFx::StartFx( fx, &joint_origin, &joint_axis, this, true );
	}
}

idEntity* idAI::StartEmitter( const char* name, const char* joint, const char* particle )
{

	idEntity* existing = GetEmitter( name );
	if( existing )
	{
		return existing;
	}

	jointHandle_t jointNum;
	jointNum = animator.GetJointHandle( joint );

	idVec3 offset;
	idMat3 axis;

	GetJointWorldTransform( jointNum, gameLocal.time, offset, axis );

	/*animator.GetJointTransform( jointNum, gameLocal.time, offset, axis );
	offset = GetPhysics()->GetOrigin() + offset * GetPhysics()->GetAxis();
	axis = axis * GetPhysics()->GetAxis();*/



	idDict args;

	const idDeclEntityDef* emitterDef = gameLocal.FindEntityDef( "func_emitter", false );
	args = emitterDef->dict;
	args.Set( "model", particle );
	args.Set( "origin", offset.ToString() );
	args.SetBool( "start_off", true );

	idEntity* ent;
	gameLocal.SpawnEntityDef( args, &ent, false );

	ent->GetPhysics()->SetOrigin( offset );
	//ent->GetPhysics()->SetAxis(axis);

	// align z-axis of model with the direction
	/*idVec3		tmp;
	axis = (viewAxis[ 0 ] * physicsObj.GetGravityAxis()).ToMat3();
	tmp = axis[2];
	axis[2] = axis[0];
	axis[0] = -tmp;

	ent->GetPhysics()->SetAxis(axis);*/

	axis = physicsObj.GetGravityAxis();
	ent->GetPhysics()->SetAxis( axis );


	ent->GetPhysics()->GetClipModel()->SetOwner( this );


	//Keep a reference to the emitter so we can track it
	funcEmitter_t newEmitter;
	strcpy( newEmitter.name, name );
	newEmitter.particle = ( idFuncEmitter* )ent;
	newEmitter.joint = jointNum;
	funcEmitters.Set( newEmitter.name, newEmitter );

	//Bind it to the joint and make it active
	newEmitter.particle->BindToJoint( this, jointNum, true );
	newEmitter.particle->BecomeActive( TH_THINK );
	newEmitter.particle->Show();
	newEmitter.particle->PostEventMS( &EV_Activate, 0, this );
	return newEmitter.particle;
}

idEntity* idAI::GetEmitter( const char* name )
{
	funcEmitter_t* emitter;
	funcEmitters.Get( name, &emitter );
	if( emitter )
	{
		return emitter->particle;
	}
	return NULL;
}

void idAI::StopEmitter( const char* name )
{
	funcEmitter_t* emitter;
	funcEmitters.Get( name, &emitter );
	if( emitter )
	{
		emitter->particle->Unbind();
		emitter->particle->PostEventMS( &EV_Remove, 0 );
		funcEmitters.Remove( name );
	}
}



/***********************************************************************

	Head & torso aiming

***********************************************************************/

/*
================
idAI::UpdateAnimationControllers
================
*/
bool idAI::UpdateAnimationControllers()
{
	//puncho start - ai-harness: Anim::Controllers, the per-tic skeleton build and the IK sweeps, reached from
	// inside RunPhysics so it is also inside Minions::Move::Physics (00-PLAN.md §2.1, D2)
	PROFILE_STATIC_DESC( descAnimCtl, "Anim::Controllers", ::Optick::Category::Animation );
	idAIProfileScope scopeAnimCtl( gameLocal.aiStats.usAnimCtl, descAnimCtl );
	//puncho end

	idVec3		local;
	idVec3		focusPos;
	idQuat		jawQuat;
	idVec3		left;
	idVec3 		dir;
	idVec3 		orientationJointPos;
	idVec3 		localDir;
	idAngles 	newLookAng;
	idAngles	diff;
	idMat3		mat;
	idMat3		axis;
	idMat3		orientationJointAxis;
	idAFAttachment*	headEnt = head.GetEntity();
	idVec3		eyepos;
	idVec3		pos;
	int			i;
	idAngles	jointAng;
	float		orientationJointYaw;

	if( AI_DEAD )
	{
		return idActor::UpdateAnimationControllers();
	}

	if( orientationJoint == INVALID_JOINT )
	{
		orientationJointAxis = viewAxis;
		orientationJointPos = physicsObj.GetOrigin();
		orientationJointYaw = current_yaw;
	}
	else
	{
		GetJointWorldTransform( orientationJoint, gameLocal.time, orientationJointPos, orientationJointAxis );
		orientationJointYaw = orientationJointAxis[ 2 ].ToYaw();
		orientationJointAxis = idAngles( 0.0f, orientationJointYaw, 0.0f ).ToMat3();
	}

	if( focusJoint != INVALID_JOINT )
	{
		if( headEnt )
		{
			headEnt->GetJointWorldTransform( focusJoint, gameLocal.time, eyepos, axis );
		}
		else
		{
			GetJointWorldTransform( focusJoint, gameLocal.time, eyepos, axis );
		}
		eyeOffset.z = eyepos.z - physicsObj.GetOrigin().z;
		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorRed, eyepos, eyepos + orientationJointAxis[ 0 ] * 32.0f, 1 );
		}
	}
	else
	{
		eyepos = GetEyePosition();
	}

	if( headEnt )
	{
		CopyJointsFromBodyToHead();
	}

	// Update the IK after we've gotten all the joint positions we need, but before we set any joint positions.
	// Getting the joint positions causes the joints to be updated.  The IK gets joint positions itself (which
	// are already up to date because of getting the joints in this function) and then sets their positions, which
	// forces the heirarchy to be updated again next time we get a joint or present the model.  If IK is enabled,
	// or if we have a separate head, we end up transforming the joints twice per frame.  Characters with no
	// head entity and no ik will only transform their joints once.  Set g_debuganim to the current entity number
	// in order to see how many times an entity transforms the joints per frame.
	idActor::UpdateAnimationControllers();

	idEntity* focusEnt = focusEntity.GetEntity();
	if( !allowJointMod || !allowEyeFocus || ( gameLocal.time >= focusTime ) )
	{
		focusPos = GetEyePosition() + orientationJointAxis[ 0 ] * 512.0f;
	}
	else if( focusEnt == NULL )
	{
		// keep looking at last position until focusTime is up
		focusPos = currentFocusPos;
	}
	else if( focusEnt == enemy.GetEntity() )
	{
		focusPos = lastVisibleEnemyPos + lastVisibleEnemyEyeOffset - eyeVerticalOffset * enemy.GetEntity()->GetPhysics()->GetGravityNormal();
	}
	else if( focusEnt->IsType( idActor::Type ) )
	{
		focusPos = static_cast<idActor*>( focusEnt )->GetEyePosition() - eyeVerticalOffset * focusEnt->GetPhysics()->GetGravityNormal();
	}
	else
	{
		focusPos = focusEnt->GetPhysics()->GetOrigin();
	}

	currentFocusPos = currentFocusPos + ( focusPos - currentFocusPos ) * eyeFocusRate;

	// determine yaw from origin instead of from focus joint since joint may be offset, which can cause us to bounce between two angles
	dir = focusPos - orientationJointPos;
	newLookAng.yaw = idMath::AngleNormalize180( dir.ToYaw() - orientationJointYaw );
	newLookAng.roll = 0.0f;
	newLookAng.pitch = 0.0f;

#if 0
	gameRenderWorld->DebugLine( colorRed, orientationJointPos, focusPos, 1 );
	gameRenderWorld->DebugLine( colorYellow, orientationJointPos, orientationJointPos + orientationJointAxis[ 0 ] * 32.0f, 1 );
	gameRenderWorld->DebugLine( colorGreen, orientationJointPos, orientationJointPos + newLookAng.ToForward() * 48.0f, 1 );
#endif

	// determine pitch from joint position
	dir = focusPos - eyepos;
	dir.NormalizeFast();
	orientationJointAxis.ProjectVector( dir, localDir );
	newLookAng.pitch = -idMath::AngleNormalize180( localDir.ToPitch() );
	newLookAng.roll	= 0.0f;

	diff = newLookAng - lookAng;

	if( eyeAng != diff )
	{
		eyeAng = diff;
		eyeAng.Clamp( eyeMin, eyeMax );
		idAngles angDelta = diff - eyeAng;
		if( !angDelta.Compare( ang_zero, 0.1f ) )
		{
			alignHeadTime = gameLocal.time;
		}
		else
		{
			alignHeadTime = gameLocal.time + ( 0.5f + 0.5f * gameLocal.random.RandomFloat() ) * focusAlignTime;
		}
	}

	if( idMath::Fabs( newLookAng.yaw ) < 0.1f )
	{
		alignHeadTime = gameLocal.time;
	}

	if( ( gameLocal.time >= alignHeadTime ) || ( gameLocal.time < forceAlignHeadTime ) )
	{
		alignHeadTime = gameLocal.time + ( 0.5f + 0.5f * gameLocal.random.RandomFloat() ) * focusAlignTime;
		destLookAng = newLookAng;
		destLookAng.Clamp( lookMin, lookMax );
	}

	diff = destLookAng - lookAng;
	if( ( lookMin.pitch == -180.0f ) && ( lookMax.pitch == 180.0f ) )
	{
		if( ( diff.pitch > 180.0f ) || ( diff.pitch <= -180.0f ) )
		{
			diff.pitch = 360.0f - diff.pitch;
		}
	}
	if( ( lookMin.yaw == -180.0f ) && ( lookMax.yaw == 180.0f ) )
	{
		if( diff.yaw > 180.0f )
		{
			diff.yaw -= 360.0f;
		}
		else if( diff.yaw <= -180.0f )
		{
			diff.yaw += 360.0f;
		}
	}
	lookAng = lookAng + diff * headFocusRate;
	lookAng.Normalize180();

	jointAng.roll = 0.0f;
	for( i = 0; i < lookJoints.Num(); i++ )
	{
		jointAng.pitch	= lookAng.pitch * lookJointAngles[ i ].pitch;
		jointAng.yaw	= lookAng.yaw * lookJointAngles[ i ].yaw;
		animator.SetJointAxis( lookJoints[ i ], JOINTMOD_WORLD, jointAng.ToMat3() );
	}

	if( move.moveType == MOVETYPE_FLY )
	{
		// lean into turns
		AdjustFlyingAngles();
	}

	if( headEnt )
	{
		idAnimator* headAnimator = headEnt->GetAnimator();

		if( allowEyeFocus )
		{
			idMat3 eyeAxis = ( lookAng + eyeAng ).ToMat3();
			idMat3 headTranspose = headEnt->GetPhysics()->GetAxis().Transpose();
			axis =  eyeAxis * orientationJointAxis;
			left = axis[ 1 ] * eyeHorizontalOffset;
			eyepos -= headEnt->GetPhysics()->GetOrigin();
			headAnimator->SetJointPos( leftEyeJoint, JOINTMOD_WORLD_OVERRIDE, eyepos + ( axis[ 0 ] * 64.0f + left ) * headTranspose );
			headAnimator->SetJointPos( rightEyeJoint, JOINTMOD_WORLD_OVERRIDE, eyepos + ( axis[ 0 ] * 64.0f - left ) * headTranspose );
		}
		else
		{
			headAnimator->ClearJoint( leftEyeJoint );
			headAnimator->ClearJoint( rightEyeJoint );
		}
	}
	else
	{
		if( allowEyeFocus )
		{
			idMat3 eyeAxis = ( lookAng + eyeAng ).ToMat3();
			axis =  eyeAxis * orientationJointAxis;
			left = axis[ 1 ] * eyeHorizontalOffset;
			eyepos += axis[ 0 ] * 64.0f - physicsObj.GetOrigin();
			animator.SetJointPos( leftEyeJoint, JOINTMOD_WORLD_OVERRIDE, eyepos + left );
			animator.SetJointPos( rightEyeJoint, JOINTMOD_WORLD_OVERRIDE, eyepos - left );
		}
		else
		{
			animator.ClearJoint( leftEyeJoint );
			animator.ClearJoint( rightEyeJoint );
		}
	}

	return true;
}

/***********************************************************************

idCombatNode

***********************************************************************/

const idEventDef EV_CombatNode_MarkUsed( "markUsed" );

CLASS_DECLARATION( idEntity, idCombatNode )
EVENT( EV_CombatNode_MarkUsed,				idCombatNode::Event_MarkUsed )
EVENT( EV_Activate,							idCombatNode::Event_Activate )
END_CLASS

CLASS_SCHEMA_KEYS( idCombatNode, COMBAT_NODE_SCHEMA )	//puncho - P2b.2.5c: the FGD's rows and the row checks (Schema.h)

/*
=====================
idCombatNode::idCombatNode
=====================
*/
idCombatNode::idCombatNode()
{
	min_dist = 0.0f;
	max_dist = 0.0f;
	cone_dist = 0.0f;
	min_height = 0.0f;
	max_height = 0.0f;
	cone_left.Zero();
	cone_right.Zero();
	offset.Zero();
	disabled = false;
}

/*
=====================
idCombatNode::Save
=====================
*/
void idCombatNode::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( min_dist );
	savefile->WriteFloat( max_dist );
	savefile->WriteFloat( cone_dist );
	savefile->WriteFloat( min_height );
	savefile->WriteFloat( max_height );
	savefile->WriteVec3( cone_left );
	savefile->WriteVec3( cone_right );
	savefile->WriteVec3( offset );
	savefile->WriteBool( disabled );
}

/*
=====================
idCombatNode::Restore
=====================
*/
void idCombatNode::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( min_dist );
	savefile->ReadFloat( max_dist );
	savefile->ReadFloat( cone_dist );
	savefile->ReadFloat( min_height );
	savefile->ReadFloat( max_height );
	savefile->ReadVec3( cone_left );
	savefile->ReadVec3( cone_right );
	savefile->ReadVec3( offset );
	savefile->ReadBool( disabled );
}

/*
=====================
idCombatNode::Spawn
=====================
*/
void idCombatNode::Spawn()
{
	float fov;
	float yaw;
	float height;

	COMBAT_NODE_SCHEMA( SCHEMA_SPAWN, ( *this ) )	//puncho - P2b.2.5c: the keyed rows (AI.h), read where min_dist was
	height = spawnArgs.GetFloat( "height" );	// HAND: a local
	fov = spawnArgs.GetFloat( "fov", "60" );	// HAND: a local

	const idVec3& org = GetPhysics()->GetOrigin() + offset;
	min_height = org.z - height * 0.5f;
	max_height = min_height + height;

	const idMat3& axis = GetPhysics()->GetAxis();
	yaw = axis[ 0 ].ToYaw();

	idAngles leftang( 0.0f, yaw + fov * 0.5f - 90.0f, 0.0f );
	cone_left = leftang.ToForward();

	idAngles rightang( 0.0f, yaw - fov * 0.5f + 90.0f, 0.0f );
	cone_right = rightang.ToForward();
}

/*
=====================
idCombatNode::IsDisabled
=====================
*/
bool idCombatNode::IsDisabled() const
{
	return disabled;
}

/*
=====================
idCombatNode::DrawDebugInfo
=====================
*/
void idCombatNode::DrawDebugInfo()
{
	idEntity*		ent;
	idCombatNode*	node;
	idPlayer*		player = gameLocal.GetLocalPlayer();
	idVec4			color;
	idBounds		bounds( idVec3( -16, -16, 0 ), idVec3( 16, 16, 0 ) );

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( !ent->IsType( idCombatNode::Type ) )
		{
			continue;
		}

		node = static_cast<idCombatNode*>( ent );
		if( node->disabled )
		{
			color = colorMdGrey;
		}
		else if( player != NULL && node->EntityInView( player, player->GetPhysics()->GetOrigin() ) )
		{
			color = colorYellow;
		}
		else
		{
			color = colorRed;
		}

		idVec3 leftDir( -node->cone_left.y, node->cone_left.x, 0.0f );
		idVec3 rightDir( node->cone_right.y, -node->cone_right.x, 0.0f );
		idVec3 org = node->GetPhysics()->GetOrigin() + node->offset;

		bounds[ 1 ].z = node->max_height;

		leftDir.NormalizeFast();
		rightDir.NormalizeFast();

		const idMat3& axis = node->GetPhysics()->GetAxis();
		float cone_dot = node->cone_right * axis[ 1 ];
		if( idMath::Fabs( cone_dot ) > 0.1 )
		{
			float cone_dist = node->max_dist / cone_dot;
			idVec3 pos1 = org + leftDir * node->min_dist;
			idVec3 pos2 = org + leftDir * cone_dist;
			idVec3 pos3 = org + rightDir * node->min_dist;
			idVec3 pos4 = org + rightDir * cone_dist;

			gameRenderWorld->DebugLine( color, node->GetPhysics()->GetOrigin(), ( pos1 + pos3 ) * 0.5f, 1 );
			gameRenderWorld->DebugLine( color, pos1, pos2, 1 );
			gameRenderWorld->DebugLine( color, pos1, pos3, 1 );
			gameRenderWorld->DebugLine( color, pos3, pos4, 1 );
			gameRenderWorld->DebugLine( color, pos2, pos4, 1 );
			gameRenderWorld->DebugBounds( color, bounds, org, 1 );
		}
	}
}

/*
=====================
idCombatNode::EntityInView
=====================
*/
bool idCombatNode::EntityInView( idActor* actor, const idVec3& pos )
{
	if( !actor || ( actor->health <= 0 ) )
	{
		return false;
	}

	const idBounds& bounds = actor->GetPhysics()->GetBounds();
	if( ( pos.z + bounds[ 1 ].z < min_height ) || ( pos.z + bounds[ 0 ].z >= max_height ) )
	{
		return false;
	}

	const idVec3& org = GetPhysics()->GetOrigin() + offset;
	const idMat3& axis = GetPhysics()->GetAxis();
	idVec3 dir = pos - org;
	float  dist = dir * axis[ 0 ];

	if( ( dist < min_dist ) || ( dist > max_dist ) )
	{
		return false;
	}

	float left_dot = dir * cone_left;
	if( left_dot < 0.0f )
	{
		return false;
	}

	float right_dot = dir * cone_right;
	if( right_dot < 0.0f )
	{
		return false;
	}

	return true;
}

/*
=====================
idCombatNode::Event_Activate
=====================
*/
void idCombatNode::Event_Activate( idEntity* activator )
{
	disabled = !disabled;
}

/*
=====================
idCombatNode::Event_MarkUsed
=====================
*/
void idCombatNode::Event_MarkUsed()
{
	if( spawnArgs.GetBool( "use_once" ) )
	{
		disabled = true;
	}
}

void idAI::Event_PersistCorpse()
{
	if( !common->IsClient() && worldStore.IsActive() && g_corpses.GetBool() && health <= 0 && spawnArgs.GetInt( "persist_lifetime", "-1" ) != 0 )
	{
		if( IsGibbed() )
		{
			worldStore.AddRemains();
		}
		else
		{
			idDict args;
			args.Set( "classname", "corpse" );
			idEntity* ent = NULL;
			if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL )
			{
				idCorpse* corpse = static_cast<idCorpse*>( ent );
				if( corpse->Capture( this ) )
				{
					worldStore.ReplaceMapEntity( this, corpse );
					//puncho - P2b.1.3: a created AI's corpse keeps its identity, its death the created time; the time
					// means nothing without an identity, so a map AI's corpse takes neither
					if( worldCreatedId != 0 )
					{
						corpse->worldCreatedId = worldCreatedId;
						corpse->worldCreatedTime = corpse->DeathTime();
					}
				}
				else
				{
					gameLocal.Warning( "Could not preserve corpse %s", name.c_str() );
					delete corpse;
				}
			}
		}
	}
	PostEventMS( &EV_Remove, 0 );
}

//puncho - P2.4 (bug review 2026-10-28): the corpse settle interval Event_StopThinking starts ends in its own event, not
// in the script's remove(), so an AI raised inside the interval is not deleted by a remove nothing cancelled. A raised
// (live) AI ignores it; remove() from a script still removes, alive or dead.
void idAI::Event_SettleCorpse()
{
	if( health > 0 )
	{
		return;
	}
	Event_PersistCorpse();
}

//puncho start - P2b.1.2: idAI's map record section (AI_SCHEMA): the store's corpse rule. An AI that died in play
// never comes back as an AI with health <= 0: it records as the corpse it leaves, or as REMOVED when it leaves none
// (corpses off, gibbed, persist_lifetime 0). A departure can precede the settle event, so the pose is taken from the AI
// itself (idCorpse::WriteActorPose), at the origin the AI stands at.
// The parent is still called after SetRemoved, as every override calls it first; a removed entry keeps no section.
void idAI::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	if( health <= 0 && ( !g_corpses.GetBool() || gibbed || spawnArgs.GetInt( "persist_lifetime", "-1" ) == 0 ) )
	{
		rec.SetRemoved();
	}
	else if( health <= 0 )
	{
		rec.SetCorpse( GetPhysics()->GetOrigin() );
	}
	idActor::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_AI, RECORD_VERSION_AI );
	AI_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	AI_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

// A section holding Corpse replaces the AI: the store builds the idCorpse from the same entry (idCorpse::ApplyRecord
// reads this section) and frees the AI after the record has applied.
recordApply_t idAI::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t result = idActor::ApplyRecord( rec, frame );
	if( result != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_AI ) )
	{
		return result;
	}
	return rec.Has( RF_Corpse ) ? RECORD_REPLACED : RECORD_INVALID;
}

// The pose is the corpse's, its leading origin left to Pose; a pose that cannot be taken (more than 20 AF bodies, an
// anim name past 63 bytes) records the AI as REMOVED, as no corpse could be built from it.
void idAI::WriteRecordCorpse( idRecordOut& rec ) const
{
	if( rec.IsRemoved() )
	{
		return;
	}
	idFile_Memory pose;
	// WriteActorPose only reads the actor; its accessors are not const
	if( !idCorpse::WriteActorPose( const_cast<idAI*>( this ), pose ) )
	{
		rec.SetRemoved();
		return;
	}
	idCorpse::WriteRecordPayload( rec, ( const byte* )pose.GetDataPtr(), pose.Length() );
}
//puncho end
