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
	MarkLodUrgent();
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
	MarkLodUrgent();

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
void idAI::SetEnemyPosition()
{
	idActor*		enemyEnt = enemy.GetEntity();
	int			enemyAreaNum;
	int			areaNum;
	int			lastVisibleReachableEnemyAreaNum = 0;
	aasPath_t	path;
	idVec3		pos;
	bool		onGround;

	if( !enemyEnt )
	{
		return;
	}

	lastVisibleReachableEnemyPos = lastReachableEnemyPos;
	lastVisibleEnemyEyeOffset = enemyEnt->EyeOffset();
	lastVisibleEnemyPos = enemyEnt->GetPhysics()->GetOrigin();
	if( move.moveType == MOVETYPE_FLY )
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
		enemyAreaNum = PointReachableAreaNumForEntity( enemyEnt, lastVisibleEnemyPos, 1.0f );
		if( !enemyAreaNum )
		{
			enemyAreaNum = PointReachableAreaNumForEntity( enemyEnt, lastReachableEnemyPos, 1.0f );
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
			areaNum = PointReachableAreaNum( org );
			if( PathToGoal( path, areaNum, org, enemyAreaNum, pos ) )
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
			move.toAreaNum = PointReachableAreaNumForEntity( enemyEnt, move.moveDest, 1.0f );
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
	int				enemyAreaNum;
	int				areaNum;
	aasPath_t		path;
	predictedPath_t predictedPath;
	idVec3			enemyPos;
	bool			onGround;

	if( !enemyEnt )
	{
		return;
	}

	const idVec3& org = physicsObj.GetOrigin();

	if( move.moveType == MOVETYPE_FLY )
	{
		enemyPos = enemyEnt->GetPhysics()->GetOrigin();
		onGround = true;
	}
	else
	{
		onGround = enemyEnt->GetFloorPos( 64.0f, enemyPos );
		if( enemyEnt->OnLadder() )
		{
			onGround = false;
		}
	}

	if( onGround )
	{
		// when we don't have an AAS, we can't tell if an enemy is reachable or not,
		// so just assume that he is.
		if( !aas )
		{
			enemyAreaNum = 0;
			lastReachableEnemyPos = enemyPos;
		}
		else
		{
			enemyAreaNum = PointReachableAreaNumForEntity( enemyEnt, enemyPos, 1.0f );
			if( enemyAreaNum )
			{
				areaNum = PointReachableAreaNum( org );
				if( PathToGoal( path, areaNum, org, enemyAreaNum, enemyPos ) )
				{
					lastReachableEnemyPos = enemyPos;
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

		SetEnemyPosition();
	}
	else
	{
		// check if we heard any sounds in the last frame
		if( enemyEnt == gameLocal.GetAlertEntity() )
		{
			float dist = ( enemyEnt->GetPhysics()->GetOrigin() - org ).LengthSqr();
			if( dist < Square( AI_HEARING_RANGE ) )
			{
				SetEnemyPosition();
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
	else
	{
		MarkLodUrgent();
		if( enemy.GetEntity() != newEnemy )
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
			enemyAreaNum = PointReachableAreaNumForEntity( newEnemy, lastReachableEnemyPos, 1.0f );
			if( aas && enemyAreaNum )
			{
				aas->PushPointIntoAreaNum( enemyAreaNum, lastReachableEnemyPos );
				lastVisibleReachableEnemyPos = lastReachableEnemyPos;
			}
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
	uint32 reachId = AAS_REACH_NONE;
	aasReachInfo_t reachInfo;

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
			routed = aas->RouteToGoalAreaId( curAreaNum, curOrigin, targetAreaNum, travelFlags, travelTime, reachId );
		}
		if( !routed )
		{
			break;
		}
		//puncho end

		if( reachId == AAS_REACH_NONE || !aas->GetReachabilityInfo( reachId, reachInfo ) )
		{
			return target;
		}

		curAreaNum = reachInfo.toAreaNum;
		curOrigin = reachInfo.end;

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
			// WP-RR8 (T1.2): keep at least 16 ms visual persistence at 120-360+ Hz
			const int effectiveFlashMs = ( flashTime > 0 && flashTime < 16 ) ? 16 : flashTime;
			muzzleFlashEnd = gameLocal.time + effectiveFlashMs;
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
