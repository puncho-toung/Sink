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
#include "../physics/Physics_SJWorld.h"

static int s_aiFluidSpawnId[MAX_GENTITIES] = {};
static int s_aiLastFluidHazardTic[MAX_GENTITIES] = {};

void SJ_ResetAIFluidDamageTimestamps()
{
	for( int i = 0; i < MAX_GENTITIES; ++i )
	{
		s_aiFluidSpawnId[i] = -1;
		s_aiLastFluidHazardTic[i] = -1;
	}
}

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
	memset( static_cast<void*>( areaMemo ), 0, sizeof( areaMemo ) );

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
	blockedDetourUntil	= 0;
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
	fluidSubmergedSinceMs = -1;
	lastFluidDmgMs		= 0;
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
	memset( &lodClock, 0, sizeof( lodClock ) );	// MP-E1
	lodClock.lastSeenTic = -1;
	lodStepFromTime = -1;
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
	savefile->WriteInt( fluidSubmergedSinceMs );
	savefile->WriteInt( lastFluidDmgMs );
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

	memset( static_cast<void*>( areaMemo ), 0, sizeof( areaMemo ) );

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

	ResetLodClock( !fl.isDormant );

	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		savefile->ReadInt( fluidSubmergedSinceMs );
		savefile->ReadInt( lastFluidDmgMs );
	}
	else
	{
		fluidSubmergedSinceMs = -1;
		lastFluidDmgMs = 0;
	}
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

	ResetLodClock( !fl.isDormant );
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
	// keep active dead ragdolls from going dormant mid-fall
	if( health <= 0 && IsActiveAF() && GetPhysics() != NULL && !GetPhysics()->IsAtRest() )
	{
		fl.neverDormant = true;
		fl.isDormant = false;
		dormantStart = 0;
		return;
	}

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
	int thinkFromTime = gameLocal.previousTime;
	if( gameLocal.entityHot.lodOn )
	{
		if( lodClock.initialized && lodClock.awake && lodClock.lastRunTime < gameLocal.previousTime )
		{
			const int minFrom = Min( gameLocal.previousTime, gameLocal.time - 250 );
			thinkFromTime = idMath::ClampInt( minFrom, gameLocal.previousTime, lodClock.lastRunTime );
		}
		// PHASE_EVENT_LATE_WHOLE / cinematic / g_timeentities whole-think keeps the LOD clock aligned with gameLocal.time
		lodClock.lastRunTime = gameLocal.time;
		lodClock.lastRunTic = gameLocal.framenum;
		lodClock.lastSeenTic = gameLocal.framenum;
		lodClock.initialized = true;
		lodClock.awake = true;
		lodClock.urgentNextTic = false;
		lodClock.tier = 0;
		if( entityNumber >= 0 && entityNumber < ENTITYNUM_NONE )
		{
			gameLocal.entityHot.SetAITierAndSkip( entityNumber, 0, false );
		}
	}
	ThinkSense( thinkFromTime, gameLocal.time );
	ThinkDecide( thinkFromTime, gameLocal.time, false );
	ThinkMove( thinkFromTime, gameLocal.time, false );
	ThinkPresent( thinkFromTime, gameLocal.time );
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
		const idVec3 prevVisPos = lastVisibleEnemyPos;
		const idVec3 prevVisEye = lastVisibleEnemyEyeOffset;
		const idVec3 prevVisReachPos = lastVisibleReachableEnemyPos;
		UpdateEnemyPosition();
		idActor* visEnemy = enemy.GetEntity();
		if( visEnemy != NULL && AI_ENEMY_VISIBLE && SJ_FluidHasAnyActiveOrWetState() &&
			SJ_FluidLineOccludedBySmoke( GetEyePosition(), visEnemy->GetEyePosition(), 32.0f ) )
		{
			AI_ENEMY_VISIBLE = false;
			AI_ENEMY_IN_FOV = false;
			lastVisibleEnemyPos = prevVisPos;
			lastVisibleEnemyEyeOffset = prevVisEye;
			lastVisibleReachableEnemyPos = prevVisReachPos;
		}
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
	const int prevLodFrom = lodStepFromTime;
	const int effFrom = ( previousTime < time ) ? Max( previousTime, time - 250 ) : gameLocal.previousTime;
	lodStepFromTime = effFrom;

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
				RunPhysicsRange( effFrom, time );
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
				RunPhysicsRange( effFrom, time );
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

	// keep active dead ragdolls awake while falling, and restore dormancy once settled
	if( health <= 0 && IsActiveAF() && GetPhysics() != NULL )
	{
		if( !GetPhysics()->IsAtRest() )
		{
			fl.neverDormant = true;
		}
		else if( !num_cinematics )
		{
			fl.neverDormant = spawnArgs.GetBool( "neverDormant", "0" );
		}
	}

	lodStepFromTime = prevLodFrom;
}

/*
=====================
idAI::ThinkFluidHazards

SJ4-B: Monster fluid hazard DPS, drowning, PBR coating & trapped-walker shallow escape.
Invoked from ThinkPresent so both ai_lod "1" phased and ai_lod "0" unphased AI run it once per think cycle.
=====================
*/
void idAI::ThinkFluidHazards( int fromTime, int toTime )
{
	( void )fromTime;
	( void )toTime;
	if( health <= 0 || AI_DEAD || fl.hidden || !SJ_FluidHasAnyActiveOrWetState() || common->IsClient() ||
		entityNumber < 0 || entityNumber >= MAX_GENTITIES )
	{
		return;
	}

	const int curSpawnId = gameLocal.GetSpawnId( this );
	int& lastMs = lastFluidDmgMs;
	int& subSinceMs = fluidSubmergedSinceMs;
	if( s_aiFluidSpawnId[entityNumber] != curSpawnId )
	{
		s_aiLastFluidHazardTic[entityNumber] = -1;
		s_aiFluidSpawnId[entityNumber] = curSpawnId;
	}
	if( s_aiLastFluidHazardTic[entityNumber] == gameLocal.framenum )
	{
		return;
	}
	s_aiLastFluidHazardTic[entityNumber] = gameLocal.framenum;

	if( lastMs > gameLocal.time )
	{
		lastMs = 0;
	}
	if( subSinceMs > gameLocal.time )
	{
		subSinceMs = -1;
	}
	if( lastMs != 0 && ( gameLocal.time - lastMs ) < 250 )
	{
		return;
	}

	const idVec3 org = physicsObj.GetOrigin();
	sjFluidSample_t feetSample;
	sjFluidSample_t eyeSample;
	if( !SJ_FluidSamplePoint( org + idVec3( 0.0f, 0.0f, 1.0f ), feetSample ) )
	{
		sjFluidSample_t colSample;
		const idBounds feetBounds( org - idVec3( 2.0f, 2.0f, 1.0f ), org + idVec3( 2.0f, 2.0f, 9.0f ) );
		if( SJ_FluidSampleColumnBounds( feetBounds, colSample ) && colSample.floorZ > org.z + 1.0f && org.z >= colSample.floorZ - 8.0f )
		{
			feetSample = colSample;
		}
	}
	SJ_FluidSamplePoint( GetEyePosition(), eyeSample );

	const bool feetSubmerged = feetSample.hasSpan &&
							   feetSample.totalLiquidDepth >= 0.5f &&
							   feetSample.surfaceZ > org.z + 0.5f &&
							   org.z >= feetSample.crustTopZ - 8.0f;
	const float effFeetSubmersion = feetSubmerged
		? Max( feetSample.submersionDepth, feetSample.surfaceZ - org.z )
		: 0.0f;

	sjFluidSample_t coatSample = ( effFeetSubmersion > 0.0f || feetSample.isBurning ) ? feetSample : eyeSample;
	if( effFeetSubmersion > 0.0f )
	{
		coatSample.submersionDepth = Max( coatSample.submersionDepth, effFeetSubmersion );
	}
	SJ_FluidApplyEntityCoat( this, coatSample, gameLocal.time );

	const float h = Max( 32.0f, physicsObj.GetBounds()[1].z - physicsObj.GetBounds()[0].z );
	const sjFluidElement_t feetElem = ( feetSample.elementAtPoint != SJ_ELEM_NONE )
		? feetSample.elementAtPoint
		: ( ( feetSample.dominantElement != SJ_ELEM_NONE ) ? feetSample.dominantElement : feetSample.topElement );
	const sjFluidElement_t hazardElem = ( feetElem == SJ_ELEM_SLIME || feetElem == SJ_ELEM_LAVA )
		? feetElem
		: ( ( eyeSample.elementAtPoint == SJ_ELEM_SLIME || eyeSample.elementAtPoint == SJ_ELEM_LAVA ) ? eyeSample.elementAtPoint : SJ_ELEM_NONE );

	float dps = 0.0f;
	if( hazardElem == SJ_ELEM_SLIME || hazardElem == SJ_ELEM_LAVA )
	{
		const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( hazardElem );
		if( effFeetSubmersion >= 0.75f * h || eyeSample.submersionDepth > 2.0f )
		{
			dps += spec.dpsHead;
		}
		else if( effFeetSubmersion >= 0.45f * h )
		{
			dps += spec.dpsWaist;
		}
		else if( effFeetSubmersion > 0.0f )
		{
			dps += spec.dpsFeet;
		}
	}
	if( feetSample.isBurning || eyeSample.isBurning )
	{
		dps += 18.0f;
	}
	if( feetSample.isScaldingSteam || eyeSample.isScaldingSteam )
	{
		dps += Min( 12.0f, Max( feetSample.scaldDps, eyeSample.scaldDps ) );
	}
	if( feetSample.toxicDensity >= 0.35f || eyeSample.toxicDensity >= 0.35f )
	{
		dps += 6.0f;
	}
	if( feetSample.isElectricShocked || eyeSample.isElectricShocked )
	{
		dps += 25.0f;
	}

	const bool eyeSubmerged = ( eyeSample.submersionDepth > 2.0f );
	const bool eyeInThickGas = ( !eyeSubmerged && ( eyeSample.smokeDensity >= 0.5f || eyeSample.toxicDensity >= 0.5f ) );
	if( eyeSubmerged || eyeInThickGas )
	{
		if( subSinceMs < 0 )
		{
			subSinceMs = gameLocal.time;
		}
		float drownMs = 20000.0f;
		if( eyeSubmerged )
		{
			const sjFluidElement_t eyeElem = ( eyeSample.elementAtPoint != SJ_ELEM_NONE )
				? eyeSample.elementAtPoint
				: ( ( eyeSample.topElement != SJ_ELEM_NONE ) ? eyeSample.topElement : SJ_ELEM_WATER );
			drownMs = Max( 1000.0f, SJ_FluidGetElementSpec( eyeElem ).drownSec * 1000.0f );
		}
		else if( eyeSample.toxicDensity >= 0.5f )
		{
			drownMs = 12000.0f;
		}
		if( float( gameLocal.time - subSinceMs ) >= drownMs )
		{
			dps += 15.0f;
		}
	}
	else
	{
		subSinceMs = -1;
	}

	if( dps > 0.0f )
	{
		const char* hazardDmgDef = "damage_fluidHazard";
		const idDict* dmgDef = gameLocal.FindEntityDefDict( hazardDmgDef, false );
		if( dmgDef == NULL )
		{
			hazardDmgDef = "damage_noair";
			dmgDef = gameLocal.FindEntityDefDict( hazardDmgDef, false );
		}
		if( dmgDef == NULL )
		{
			hazardDmgDef = "damage_generic";
			dmgDef = gameLocal.FindEntityDefDict( hazardDmgDef, false );
		}
		const float baseDmg = ( dmgDef != NULL ) ? Max( 1.0f, dmgDef->GetFloat( "damage", "1" ) ) : 1.0f;
		const float intervalSec = ( lastMs > 0 ) ? idMath::ClampFloat( 0.1f, 2.0f, MS2SEC( gameLocal.time - lastMs ) ) : 0.25f;
		const float dmgScale = ( dps * intervalSec ) / baseDmg;
		if( dmgScale > 0.0f )
		{
			Damage( NULL, NULL, vec3_origin, hazardDmgDef, dmgScale, INVALID_JOINT );
		}
		lastMs = gameLocal.time;
	}

	// Trapped-walker shallow escape
	if( aas != NULL && health > 0 && !AI_DEAD && move.moveType != MOVETYPE_FLY )
	{
		const float depthLimit = Min( 36.0f, 0.5f * h );
		const bool inHazard = feetSample.isBurning ||
							  ( effFeetSubmersion > 0.0f && ( feetSample.dominantElement == SJ_ELEM_LAVA || feetSample.dominantElement == SJ_ELEM_SLIME ) ) ||
							  effFeetSubmersion > depthLimit;
		const bool canReroute = ( move.moveCommand == MOVE_NONE ||
								  move.moveStatus == MOVE_STATUS_DEST_UNREACHABLE ||
								  move.moveStatus == MOVE_STATUS_DEST_NOT_FOUND ||
								  AI_DEST_UNREACHABLE );
		if( inHazard && canReroute )
		{
			auto scoreSample = []( const sjFluidSample_t& s ) -> float
			{
				float sc = s.submersionDepth;
				if( s.isBurning ) sc += 500.0f;
				if( s.dominantElement == SJ_ELEM_LAVA ) sc += 400.0f;
				if( s.dominantElement == SJ_ELEM_SLIME ) sc += 200.0f;
				return sc;
			};
			const float curScore = scoreSample( feetSample );
			float bestScore = curScore;
			idVec3 bestPos = org;
			bool foundEscape = false;
			const idBounds& aasBounds = physicsObj.GetBounds();
			for( int k = 0; k < 8; ++k )
			{
				const float ang = float( k ) * ( idMath::PI * 0.25f );
				float sSin = 0.0f, sCos = 0.0f;
				idMath::SinCos( ang, sSin, sCos );
				const idVec3 probe = org + idVec3( sCos * 64.0f, sSin * 64.0f, 4.0f );
				if( aas->PointReachableAreaNum( probe, aasBounds, AREA_REACHABLE_WALK ) <= 0 )
				{
					continue;
				}
				sjFluidSample_t ps;
				SJ_FluidSamplePoint( probe, ps );
				const float sc = scoreSample( ps );
				if( sc + 1.0f < bestScore )
				{
					trace_t tr;
					gameLocal.clip.TracePoint( tr, org + idVec3( 0.0f, 0.0f, 24.0f ), probe + idVec3( 0.0f, 0.0f, 24.0f ), MASK_MONSTERSOLID, this );
					if( tr.fraction >= 0.95f )
					{
						bestScore = sc;
						bestPos = probe - idVec3( 0.0f, 0.0f, 4.0f );
						foundEscape = true;
					}
				}
			}
			if( foundEscape )
			{
				MoveToPosition( bestPos );
			}
		}
	}

	lastMs = gameLocal.time;
}

/*
=====================
idAI::ThinkPresent

Service hidden animation, update effects and presentation, and draw the health display.
=====================
*/
void idAI::ThinkPresent( int previousTime, int time )
{
	ThinkFluidHazards( previousTime, time );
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
		UpdateAnimationRange( previousTime, time );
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

/*
=====================
idAI::ResetLodClock
=====================
*/
void idAI::ResetLodClock( bool isAwake )
{
	lodClock.lastRunTime = gameLocal.previousTime;
	lodClock.lastRunTic = gameLocal.framenum;
	lodClock.lastSeenTic = -1;
	lodClock.initialized = false;
	lodClock.awake = isAwake;
	lodClock.urgentNextTic = true;
	lodClock.tier = 0;
	lodStepFromTime = -1;
}

/*
=====================
idAI::MarkLodUrgent
=====================
*/
void idAI::MarkLodUrgent()
{
	lodClock.urgentNextTic = true;
	if( gameLocal.entityHot.lodOn && entityNumber >= 0 && entityNumber < ENTITYNUM_NONE )
	{
		gameLocal.entityHot.SetAITierAndSkip( entityNumber, 0, false );
	}
}

/*
=====================
idAI::ActivatePhysics
=====================
*/
void idAI::ActivatePhysics( idEntity* ent )
{
	idActor::ActivatePhysics( ent );
	if( health <= 0 && IsActiveAF() && GetPhysics() != NULL && !GetPhysics()->IsAtRest() )
	{
		fl.neverDormant = true;
	}
	MarkLodUrgent();
}

/*
=====================
idAI::IsLodUrgent
=====================
*/
bool idAI::IsLodUrgent( int curTime ) const
{
	if( ( AI_PAIN.IsLinked() && AI_PAIN != 0 ) ||
			( AI_DAMAGE.IsLinked() && AI_DAMAGE != 0 ) ||
			( AI_PUSHED.IsLinked() && AI_PUSHED != 0 ) ||
			physicsObj.GetPushedLinearVelocity() != vec3_origin )
	{
		return true;
	}
	if( health <= 0 || move.moveType == MOVETYPE_DEAD )
	{
		return true;
	}
	if( num_cinematics > 0 || IsCinematic() )
	{
		return true;
	}
	if( AI_ONGROUND.IsLinked() && AI_ONGROUND == 0 )
	{
		return true;
	}
	if( !physicsObj.IsAtRest() )
	{
		if( physicsObj.HasInvalidatedGroundEntity() )
		{
			return true;
		}
		const idEntity* groundEnt = physicsObj.GetGroundEntity();
		if( groundEnt != NULL && groundEnt != gameLocal.world )
		{
			const idPhysics* groundPhys = groundEnt->GetPhysics();
			if( groundPhys == NULL || groundPhys->GetContents() == 0 ||
				( groundPhys->GetClipModel() != NULL && !groundPhys->GetClipModel()->IsLinked() ) )
			{
				return true;
			}
		}
	}
	if( SJ_RigidBackendActive() )
	{
		const idEntity* groundEnt = physicsObj.GetGroundEntity();
		if( groundEnt != NULL && groundEnt->GetPhysics() != NULL &&
			groundEnt->GetPhysics()->IsType( idPhysics_RigidBody::Type ) &&
			static_cast< const idPhysics_RigidBody* >( groundEnt->GetPhysics() )->UsesSunkJolt() )
		{
			bool asleep = false;
			if( !SJ_QueryEntityAsleep( groundEnt, asleep ) || !asleep )
			{
				return true;
			}
		}
	}
	if( lodClock.urgentNextTic )
	{
		return true;
	}
	const idEntity* master = GetTeamMaster();
	if( master != NULL )
	{
		if( master != this )
		{
			return true;
		}
		for( const idEntity* part = GetNextTeamEntity(); part != NULL; part = part->GetNextTeamEntity() )
		{
			if( part->GetBindMaster() != this || part->GetBindJoint() == INVALID_JOINT || part->IsType( idActor::Type ) )
			{
				return true;
			}
			const idPhysics* partPhys = part->GetPhysics();
			if( partPhys != NULL && !partPhys->IsType( idPhysics_Static::Type ) && !partPhys->IsType( idPhysics_StaticMulti::Type ) )
			{
				return true;
			}
		}
	}
	if( lodClock.initialized && ( curTime - lodClock.lastRunTime ) >= ai_lodForceRunMs.GetInteger() )
	{
		return true;
	}
	return false;
}

/*
=====================
idAI::FlushLodSleepInterval
=====================
*/
void idAI::FlushLodSleepInterval( int sleepTime )
{
	if( lodClock.initialized && lodClock.awake && lodClock.lastRunTime < sleepTime )
	{
		if( ( GetThinkFlags() & TH_ANIMATE ) && animator.ModelHandle() && ( !fl.hidden || allowHiddenMovement ) )
		{
			animator.ServiceAnims( lodClock.lastRunTime, sleepTime );
		}
		lodClock.lastRunTime = sleepTime;
		lodClock.lastRunTic = gameLocal.framenum;
	}
	lodClock.lastSeenTic = -1;
	lodClock.awake = false;
}

/*
=====================
idAI::EstimateLodWorkUnits
=====================
*/
int idAI::EstimateLodWorkUnits() const
{
	if( move.moveType == MOVETYPE_DEAD || !( GetThinkFlags() & TH_THINK ) )
	{
		return 8;
	}
	if( move.moveCommand >= NUM_NONMOVING_COMMANDS )
	{
		return 40;
	}
	if( enemy.GetEntity() != NULL )
	{
		return 24;
	}
	return 16;
}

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
	MarkLodUrgent();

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

idCVar g_corpseSettleMaxMs( "g_corpseSettleMaxMs", "5500", CVAR_GAME | CVAR_INTEGER, "maximum ms to wait for an active ragdoll to settle before freezing into a static idCorpse" );
extern const idEventDef AI_SettleCorpse;

void idAI::Event_PersistCorpse()
{
	const bool canDefer = !IsHidden() && !fl.isDormant && ( GetThinkFlags() & TH_PHYSICS ) != 0 && !gameLocal.inCinematic;
	if( !common->IsClient() && canDefer && health <= 0 && !IsGibbed() && IsActiveAF() && GetPhysics() != NULL && !GetPhysics()->IsAtRest() )
	{
		const float maxSec = MS2SEC( Max( 1000, g_corpseSettleMaxMs.GetInteger() ) );
		const bool notBurnedAway = ( renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] == 0.0f ||
									 gameLocal.time < SEC2MS( renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] ) + 2500 );
		if( af.GetActiveSeconds() < maxSec && notBurnedAway )
		{
			CancelEvents( &EV_SafeRemove );
			PostEventMS( &EV_SafeRemove, 250 );
			return;
		}
	}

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
	const bool canDefer = !IsHidden() && !fl.isDormant && ( GetThinkFlags() & TH_PHYSICS ) != 0 && !gameLocal.inCinematic;
	if( !common->IsClient() && canDefer && !IsGibbed() && IsActiveAF() && GetPhysics() != NULL && !GetPhysics()->IsAtRest() )
	{
		const float maxSec = MS2SEC( Max( 1000, g_corpseSettleMaxMs.GetInteger() ) );
		const bool notBurnedAway = ( renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] == 0.0f ||
									 gameLocal.time < SEC2MS( renderEntity.shaderParms[ SHADERPARM_TIME_OF_DEATH ] ) + 2500 );
		if( af.GetActiveSeconds() < maxSec && notBurnedAway )
		{
			CancelEvents( &AI_SettleCorpse );
			PostEventMS( &AI_SettleCorpse, 250 );
			return;
		}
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
