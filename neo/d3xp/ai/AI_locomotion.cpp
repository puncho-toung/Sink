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
	TurnInterval( gameLocal.time - gameLocal.previousTime );
}

/*
=====================
idAI::TurnInterval
=====================
*/
void idAI::TurnInterval( int deltaTimeMs )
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
		animator.ForceUpdate();

		// get the total rotation from the start of the anim
		animator.GetDeltaRotation( 0, gameLocal.time, rotateAxis );
		current_yaw = idMath::AngleNormalize180( anim_turn_yaw + rotateAxis[ 0 ].ToYaw() );
	}
	else
	{
		const float dtSec = ( deltaTimeMs > 0 ) ? MS2SEC( Min( 250, deltaTimeMs ) ) : 0.0f;
		if( dtSec > 0.0f )
		{
			diff = idMath::AngleNormalize180( ideal_yaw - current_yaw );
			turnVel += AI_TURN_SCALE * diff * dtSec;
			if( turnVel > turnRate )
			{
				turnVel = turnRate;
			}
			else if( turnVel < -turnRate )
			{
				turnVel = -turnRate;
			}
			turnAmount = turnVel * dtSec;
			if( ( diff >= 0.0f ) && ( turnAmount >= diff ) )
			{
				turnVel = diff / dtSec;
				turnAmount = diff;
			}
			else if( ( diff <= 0.0f ) && ( turnAmount <= diff ) )
			{
				turnVel = diff / dtSec;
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
		MarkLodUrgent();
	}
}

/*
================
idAI::ApplyLiveWeaponImpulse
================
*/
void idAI::ApplyLiveWeaponImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	if( !IsActiveAF() && move.moveType != MOVETYPE_STATIC && move.moveType != MOVETYPE_SLIDE )
	{
		// Apply directly to active monster physics without banking stale velocity into the dormant AF.
		idEntity::ApplyImpulse( ent, id, point, impulse );
		MarkLodUrgent();
	}
}

/*
=====================
idAI::GetMoveDelta
=====================
*/
void idAI::GetMoveDelta( const idMat3& oldaxis, const idMat3& axis, idVec3& delta )
{
	GetMoveDeltaRange( oldaxis, axis, delta, gameLocal.previousTime, gameLocal.time );
}

/*
=====================
idAI::GetMoveDeltaRange
=====================
*/
void idAI::GetMoveDeltaRange( const idMat3& oldaxis, const idMat3& axis, idVec3& delta, int fromTime, int toTime )
{
	idVec3 oldModelOrigin;
	idVec3 modelOrigin;

	animator.GetDelta( fromTime, toTime, delta );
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
			if( path.firstObstacle == gameLocal.world )
			{
				const idVec2 org2D = physicsObj.GetOrigin().ToVec2();
				if( path.hasFirstObstacleBounds &&
						org2D.x >= path.firstObstacleBounds[0].x - 2.0f && org2D.x <= path.firstObstacleBounds[1].x + 2.0f &&
						org2D.y >= path.firstObstacleBounds[0].y - 2.0f && org2D.y <= path.firstObstacleBounds[1].y + 2.0f )
				{
					obstacle = path.firstObstacle;
				}
			}
			else if( physicsObj.GetAbsBounds().Expand( 2.0f ).IntersectsBounds( path.firstObstacle->GetPhysics()->GetAbsBounds() ) )
			{
				obstacle = path.firstObstacle;
			}
		}
		else if( path.startPosObstacle )
		{
			AI_OBSTACLE_IN_PATH = true;
			if( path.startPosObstacle == gameLocal.world )
			{
				const idVec2 org2D = physicsObj.GetOrigin().ToVec2();
				if( path.hasStartPosObstacleBounds &&
						org2D.x >= path.startPosObstacleBounds[0].x - 2.0f && org2D.x <= path.startPosObstacleBounds[1].x + 2.0f &&
						org2D.y >= path.startPosObstacleBounds[0].y - 2.0f && org2D.y <= path.startPosObstacleBounds[1].y + 2.0f )
				{
					obstacle = path.startPosObstacle;
				}
			}
			else if( physicsObj.GetAbsBounds().Expand( 2.0f ).IntersectsBounds( path.startPosObstacle->GetPhysics()->GetAbsBounds() ) )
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
			newPos = obstacle->GetPhysics()->GetOrigin();
			move.obstacle = obstacle;
		}
		else if( obstacle->IsType( idMoveable::Type ) )
		{
			// try kicking the object out of the way
			move.moveStatus = MOVE_STATUS_BLOCKED_BY_OBJECT;
			newPos = obstacle->GetPhysics()->GetOrigin();
			move.obstacle = obstacle;
		}
		else
		{
			// WP-AD5: immovable static props act like walls — never steer into their origin to kick them
			move.moveStatus = MOVE_STATUS_BLOCKED_BY_WALL;
			newPos = path.seekPos;
			move.obstacle = NULL;
		}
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;

	GetMoveDeltaRange( viewAxis, viewAxis, delta, moveFrom, gameLocal.time );
	physicsObj.SetDelta( delta );

	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysicsRange( moveFrom, gameLocal.time );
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
			//puncho start - ai-avoidance (WP-A6, WP-AD5): on the field the heading is the exit direction bent by the area's
			// walls, nearby props and separation; no plan, no tree unless BlockedFailSafe forced a detour. Otherwise the stock
			// plan, then the separation (WP-A5)
			const bool forceDetour = ( ai_blockedFailSafeNoEnemy.GetBool() && gameLocal.time < blockedDetourUntil );
			if( flowOnField && !forceDetour )
			{
				newDest = goalPos;
				WallRepulsion( newDest );
				PropRepulsion( newDest );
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

	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int moveStepMs = gameLocal.time - moveFrom;

	TurnInterval( moveStepMs );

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
		GetMoveDeltaRange( oldaxis, viewAxis, delta, moveFrom, gameLocal.time );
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
		RunPhysicsRange( moveFrom, gameLocal.time );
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
		if( delta.LengthSqr() > 0.0f && ( physicsObj.GetOrigin() - oldorigin ).LengthSqr() < Square( 0.5f ) )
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
static idVec3 SeekInterval( idVec3& vel, const idVec3& org, const idVec3& goal, float prediction, float dtSec )
{
	idVec3 predictedPos;
	idVec3 goalDelta;
	idVec3 seekVel;

	// predict our position
	predictedPos = org + vel * prediction;
	goalDelta = goal - predictedPos;
	seekVel = goalDelta * dtSec;

	return seekVel;
}

idVec3 Seek( idVec3& vel, const idVec3& org, const idVec3& goal, float prediction )
{
	return SeekInterval( vel, org, goal, prediction, MS2SEC( gameLocal.time - gameLocal.previousTime ) );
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

	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int moveStepMs = gameLocal.time - moveFrom;
	const int rawStep = gameLocal.time - moveFrom;
	const float dtSec = ( rawStep > 0 ) ? MS2SEC( Min( 250, rawStep ) ) : 0.0f;

	idVec3 vel = physicsObj.GetLinearVelocity();
	float z = vel.z;
	idVec3  predictedPos = oldorigin + vel * AI_SEEK_PREDICTION;

	// seek the goal position
	goalDelta = goalPos - predictedPos;
	vel -= vel * AI_FLY_DAMPENING * dtSec;
	vel += goalDelta * dtSec;

	// cap our speed
	vel = vel.Truncate( fly_speed );
	vel.z = z;
	physicsObj.SetLinearVelocity( vel );
	physicsObj.UseVelocityMove( true );
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysicsRange( moveFrom, gameLocal.time );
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
	TurnInterval( moveStepMs );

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
		const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
		const int rawStep = gameLocal.time - moveFrom;
		const float dtSec = ( rawStep > 0 ) ? MS2SEC( Min( 250, rawStep ) ) : 0.0f;
		t = MS2SEC( gameLocal.time + entityNumber * 497 );
		fly_bob_add = ( viewAxis[ 1 ] * idMath::Sin16( t * fly_bob_horz ) + viewAxis[ 2 ] * idMath::Sin16( t * fly_bob_vert ) ) * fly_bob_strength;
		vel += fly_bob_add * dtSec;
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
	const int		moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int		rawStep = gameLocal.time - moveFrom;
	const float		dtSec = ( rawStep > 0 ) ? MS2SEC( Min( 250, rawStep ) ) : 0.0f;

	// make sure we're not flying too high to get through doors
	goLower = false;
	if( origin.z > goalPos.z )
	{
		dest = goalPos;
		dest.z = origin.z + 128.0f;
		idAI::PredictPath( this, aas, goalPos, dest - origin, 1000, 1000, SE_BLOCKED, path );
		if( path.endPos.z < origin.z )
		{
			idVec3 addVel = SeekInterval( vel, origin, path.endPos, AI_SEEK_PREDICTION, dtSec );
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
		vel += SeekInterval( vel, origin, trace.endpos, AI_SEEK_PREDICTION, dtSec );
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int rawStep = gameLocal.time - moveFrom;
	const float dtSec = ( rawStep > 0 ) ? MS2SEC( Min( 250, rawStep ) ) : 0.0f;

	// seek the goal position
	seekVel = SeekInterval( vel, physicsObj.GetOrigin(), goalPos, AI_SEEK_PREDICTION, dtSec );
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int rawStep = gameLocal.time - moveFrom;
	const float dtSec = ( rawStep > 0 ) ? MS2SEC( Min( 250, rawStep ) ) : 0.0f;

	// apply dampening
	vel -= vel * AI_FLY_DAMPENING * dtSec;

	// gradually speed up/slow down to desired speed
	speed = vel.Normalize();
	speed += ( move.speed - speed ) * dtSec;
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int moveStepMs = gameLocal.time - moveFrom;
	TurnInterval( moveStepMs );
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	oldorigin = physicsObj.GetOrigin();
	physicsObj.UseFlyMove( true );
	physicsObj.UseVelocityMove( false );
	physicsObj.SetDelta( vec3_zero );
	physicsObj.ForceDeltaMove( disableGravity );
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysicsRange( moveFrom, gameLocal.time );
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
	const int moveFrom = ( lodStepFromTime >= 0 ) ? lodStepFromTime : gameLocal.previousTime;
	const int moveStepMs = gameLocal.time - moveFrom;
	TurnInterval( moveStepMs );

	physicsObj.ForceDeltaMove( true ); // disable gravity
	//puncho start - ai-harness: Minions::Move::Physics, braced because idEntity::RunPhysics is shared; contains Anim::Controllers (00-PLAN.md §2.1, D2)
	{
		PROFILE_STATIC_DESC( descPhysics, "Minions::Move::Physics", ::Optick::Category::Physics );
		idAIProfileScope scopePhysics( gameLocal.aiStats.usMovePhysics, descPhysics );
		RunPhysicsRange( moveFrom, gameLocal.time );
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
