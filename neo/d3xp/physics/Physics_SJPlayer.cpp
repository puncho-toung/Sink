#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "../../sunkjolt/SJ_Collider.h"
#include "Physics_SJPlayer.h"

static idCVar sj_playerStrengthMod( "sj_playerStrengthMod", "1.0", CVAR_GAME | CVAR_FLOAT,
	"player push and carry strength multiplier for sunkJolt" );

namespace
{
struct sjPushTouchRecord_t
{
	unsigned pusherSpawnId;
	unsigned checkSpawnId;
	unsigned lastTick;
	bool slowClock;
};

struct sjStandingSupportRecord_t
{
	unsigned actorSpawnId;
	unsigned supportSpawnId;
	int actorEntityNum;
	int supportEntityNum;
	idVec3 lastGroundOrigin;
	idVec3 lastContactPoint;
	idVec3 lastWeightForce;
	unsigned lastTick;
	bool slowClock;
	bool isAI;
};

idList<sjPushTouchRecord_t> sjPushTouches;
idList<sjStandingSupportRecord_t> sjStandingSupports;
bool sjPlayerPushIntercepted = false;
}

void SJ_ResetPlayerBridgeState()
{
	sjPushTouches.Clear();
	sjStandingSupports.Clear();
	sjPlayerPushIntercepted = false;
}

void SJ_ClearPlayerPushIntercepted()
{
	sjPlayerPushIntercepted = false;
}

bool SJ_ConsumePlayerPushIntercepted()
{
	const bool wasIntercepted = sjPlayerPushIntercepted;
	sjPlayerPushIntercepted = false;
	return wasIntercepted;
}

float SJ_GetPlayerStrengthMod()
{
	return Max( 0.0f, sj_playerStrengthMod.GetFloat() );
}

bool SJ_InterceptPlayerPush( idEntity* pusher, idEntity* check, const idVec3& pushMove, float& outMass )
{
	outMass = 0.0f;
	if( !SJ_RigidBackendActive() || pusher == NULL || check == NULL )
	{
		return false;
	}
	idPhysics* pusherPhys = pusher->GetPhysics();
	idPhysics* checkPhys = check->GetPhysics();
	if( pusherPhys == NULL || checkPhys == NULL || !checkPhys->IsType( idPhysics_RigidBody::Type ) )
	{
		return false;
	}
	if( !static_cast<idPhysics_RigidBody*>( checkPhys )->UsesSunkJolt() || !checkPhys->IsPushable() )
	{
		return false;
	}

	const unsigned generation = SJ_GetActiveWorldGeneration();
	uint64 rigidSerial = 0;
	if( generation == 0 || !SJ_LookupRigidSerial( check, rigidSerial ) )
	{
		return false;
	}
	const unsigned pusherSpawnId = unsigned( gameLocal.GetSpawnId( pusher ) );
	const unsigned checkSpawnId = unsigned( gameLocal.GetSpawnId( check ) );
	if( pusherSpawnId == 0 || checkSpawnId == 0 )
	{
		return false;
	}
	uint64 actorSerial = 0;
	SJ_LookupEntitySerial( pusher, actorSerial );

	idVec3 pushDir = pushMove;
	const float moveLen = pushDir.Normalize();
	if( moveLen <= 1.0e-5f )
	{
		return false;
	}

	const float mProp = Max( 1.0f, checkPhys->GetMass() );

	// On an ungranted slowmo tick for a TIME_GROUP1 rigid, intercept the push cleanly so
	// native physics does not teleport the frozen prop, but do not consume firstTouch or
	// enqueue redundant actions until the next granted step executes.
	if( SJ_RigidHeld( *check ) )
	{
		outMass = mProp;
		sjPlayerPushIntercepted = true;
		return true;
	}

	const float hz = Max( 1.0f, float( com_engineHz_latched ) );
	const float dt = 1.0f / hz;
	const float desiredSpeed = moveLen / dt;
	const float mWalker = Max( 100.0f, pusherPhys->GetMass() );
	const float strengthMod = SJ_GetPlayerStrengthMod();
	const float maxForce = 0.8f * 1066.0f * mWalker * strengthMod;

	const bool checkSlowClock = ( check->GetTimeGroup() == TIME_GROUP1 );
	const unsigned curTick = SJ_GetRigidClockTickForGroup( checkSlowClock );
	bool firstTouch = true;
	int foundIdx = -1;
	for( int i = sjPushTouches.Num() - 1; i >= 0; --i )
	{
		const unsigned recCurTick = SJ_GetRigidClockTickForGroup( sjPushTouches[i].slowClock );
		if( recCurTick < sjPushTouches[i].lastTick || ( recCurTick - sjPushTouches[i].lastTick ) > 1u )
		{
			sjPushTouches.RemoveIndexFast( i );
			if( foundIdx == sjPushTouches.Num() )
			{
				foundIdx = i;
			}
			continue;
		}
		if( sjPushTouches[i].pusherSpawnId == pusherSpawnId &&
			sjPushTouches[i].checkSpawnId == checkSpawnId )
		{
			foundIdx = i;
			firstTouch = false;
		}
	}

	// Already submitted a push for this (pusher, rigid) pair during this granted step.
	if( foundIdx >= 0 && sjPushTouches[foundIdx].slowClock == checkSlowClock && sjPushTouches[foundIdx].lastTick == curTick )
	{
		outMass = mProp;
		sjPlayerPushIntercepted = true;
		return true;
	}

	idVec3 bargeImpulse = vec3_zero;
	const idBounds propBounds = checkPhys->GetAbsBounds();
	const idVec3 propCenter = propBounds.GetCenter();
	idVec3 bargePoint = propCenter;
	if( firstTouch )
	{
		const float reducedMass = ( mWalker * mProp ) / ( mWalker + mProp );
		const float clampedSpeed = Min( desiredSpeed, 400.0f );
		const float maxBarge = maxForce * dt * 2.0f;
		const float bargeMag = Min( reducedMass * clampedSpeed, maxBarge );
		bargeImpulse = pushDir * bargeMag;

		// Apply barge at walker torso height clamped inside the prop's vertical bounds near COM.
		const float walkerMidZ = pusherPhys->GetAbsBounds().GetCenter().z;
		bargePoint.z = idMath::ClampFloat( propBounds[0].z, propBounds[1].z, 0.5f * ( propCenter.z + walkerMidZ ) );
	}

	sjActorPush_t push = {};
	push.actorSerial = actorSerial;
	push.rigidSerial = rigidSerial;
	for( int i = 0; i < 3; ++i )
	{
		push.dir[i] = pushDir[i];
		push.bargeImpulse[i] = bargeImpulse[i];
		push.bargePoint[i] = bargePoint[i];
	}
	push.desiredSpeed = desiredSpeed;
	push.maxForce = maxForce;

	if( !SJ_QueueActorPush( generation, push ) )
	{
		return false;
	}

	if( foundIdx >= 0 )
	{
		sjPushTouches[foundIdx].lastTick = curTick;
		sjPushTouches[foundIdx].slowClock = checkSlowClock;
	}
	else
	{
		sjPushTouchRecord_t rec;
		rec.pusherSpawnId = pusherSpawnId;
		rec.checkSpawnId = checkSpawnId;
		rec.lastTick = curTick;
		rec.slowClock = checkSlowClock;
		sjPushTouches.Append( rec );
	}

	SJ_NotifyActorActionQueued();
	outMass = mProp;
	sjPlayerPushIntercepted = true;
	return true;
}

void SJ_QueueActorStandingWeight( idEntity* actor, idEntity* support, const idVec3& contactPoint, const idVec3& weightForce, bool wakeSupport )
{
	if( !SJ_RigidBackendActive() || actor == NULL || support == NULL )
	{
		return;
	}
	if( SJ_RigidHeld( *support ) )
	{
		return;
	}
	const unsigned generation = SJ_GetActiveWorldGeneration();
	uint64 rigidSerial = 0;
	if( generation == 0 || !SJ_LookupRigidSerial( support, rigidSerial ) )
	{
		return;
	}

	if( actor->entityNumber < 0 || actor->entityNumber >= ENTITYNUM_WORLD ||
		gameLocal.entities[actor->entityNumber] != actor ||
		support->entityNumber < 0 || support->entityNumber >= ENTITYNUM_WORLD ||
		gameLocal.entities[support->entityNumber] != support )
	{
		return;
	}
	const unsigned actorSpawnId = unsigned( gameLocal.GetSpawnId( actor ) );
	const unsigned curSupport = unsigned( gameLocal.GetSpawnId( support ) );
	if( actorSpawnId == 0 || curSupport == 0 )
	{
		return;
	}
	const bool supportSlowClock = ( support->GetTimeGroup() == TIME_GROUP1 );
	const unsigned curTick = SJ_GetRigidClockTickForGroup( supportSlowClock );
	const idVec3 curOrigin = actor->GetPhysics() ? actor->GetPhysics()->GetOrigin() : contactPoint;

	int foundIdx = -1;
	for( int i = sjStandingSupports.Num() - 1; i >= 0; --i )
	{
		const unsigned recCurTick = SJ_GetRigidClockTickForGroup( sjStandingSupports[i].slowClock );
		if( recCurTick < sjStandingSupports[i].lastTick || ( recCurTick - sjStandingSupports[i].lastTick ) > 2u )
		{
			sjStandingSupports.RemoveIndexFast( i );
			if( foundIdx == sjStandingSupports.Num() )
			{
				foundIdx = i;
			}
			continue;
		}
		if( sjStandingSupports[i].actorSpawnId == actorSpawnId )
		{
			foundIdx = i;
		}
	}

	bool shouldWake = wakeSupport;
	if( foundIdx >= 0 )
	{
		sjStandingSupportRecord_t& rec = sjStandingSupports[foundIdx];
		// Avoid duplicate weight submission within the same tick unless explicitly escalating wakeSupport.
		if( rec.slowClock == supportSlowClock && rec.lastTick == curTick && rec.supportSpawnId == curSupport && !wakeSupport )
		{
			return;
		}
		const unsigned recCurTick = SJ_GetRigidClockTickForGroup( rec.slowClock );
		if( rec.supportSpawnId != curSupport || rec.slowClock != supportSlowClock || ( recCurTick - rec.lastTick ) > 1u )
		{
			shouldWake = true;
		}
		else if( ( curOrigin - rec.lastGroundOrigin ).LengthSqr() >= 1.0f )
		{
			shouldWake = true;
		}
		rec.supportSpawnId = curSupport;
		rec.actorEntityNum = actor->entityNumber;
		rec.supportEntityNum = support->entityNumber;
		rec.lastGroundOrigin = curOrigin;
		rec.lastContactPoint = contactPoint;
		rec.lastWeightForce = weightForce;
		rec.lastTick = curTick;
		rec.slowClock = supportSlowClock;
		rec.isAI = actor->IsType( idAI::Type );
	}
	else
	{
		shouldWake = true;
		sjStandingSupportRecord_t rec;
		rec.actorSpawnId = actorSpawnId;
		rec.supportSpawnId = curSupport;
		rec.actorEntityNum = actor->entityNumber;
		rec.supportEntityNum = support->entityNumber;
		rec.lastGroundOrigin = curOrigin;
		rec.lastContactPoint = contactPoint;
		rec.lastWeightForce = weightForce;
		rec.lastTick = curTick;
		rec.slowClock = supportSlowClock;
		rec.isAI = actor->IsType( idAI::Type );
		sjStandingSupports.Append( rec );
	}

	// Preserve idle-sleep short-circuit when standing still on an already-sleeping support.
	if( !shouldWake )
	{
		bool asleep = false;
		if( SJ_QueryEntityAsleep( support, asleep ) && asleep )
		{
			return;
		}
	}

	sjActorWeight_t weight = {};
	weight.rigidSerial = rigidSerial;
	for( int i = 0; i < 3; ++i )
	{
		weight.point[i] = contactPoint[i];
		weight.force[i] = weightForce[i];
	}
	weight.wakeSupport = shouldWake;

	if( SJ_QueueActorWeight( generation, weight ) )
	{
		SJ_NotifyActorActionQueued();
	}
}

void SJ_RefreshSkippedAIStandingWeights()
{
	if( !SJ_RigidBackendActive() || !gameLocal.entityHot.lodOn || sjStandingSupports.Num() == 0 )
	{
		return;
	}
	const unsigned generation = SJ_GetActiveWorldGeneration();
	if( generation == 0 )
	{
		return;
	}

	const int slowTime = gameLocal.slow.time;
	for( int i = sjStandingSupports.Num() - 1; i >= 0; --i )
	{
		sjStandingSupportRecord_t& rec = sjStandingSupports[i];
		if( !rec.isAI )
		{
			continue;
		}
		if( rec.actorEntityNum < 0 || rec.actorEntityNum >= ENTITYNUM_WORLD ||
			rec.supportEntityNum < 0 || rec.supportEntityNum >= ENTITYNUM_WORLD )
		{
			sjStandingSupports.RemoveIndexFast( i );
			continue;
		}
		idEntity* actor = gameLocal.entities[rec.actorEntityNum];
		idEntity* support = gameLocal.entities[rec.supportEntityNum];
		if( actor == NULL || unsigned( gameLocal.GetSpawnId( actor ) ) != rec.actorSpawnId ||
			!actor->IsType( idAI::Type ) || actor->health <= 0 ||
			support == NULL || unsigned( gameLocal.GetSpawnId( support ) ) != rec.supportSpawnId )
		{
			sjStandingSupports.RemoveIndexFast( i );
			continue;
		}
		idPhysics* actorPhys = actor->GetPhysics();
		if( actorPhys == NULL || !actorPhys->IsType( idPhysics_Actor::Type ) ||
			static_cast<idPhysics_Actor*>( actorPhys )->GetGroundEntity() != support )
		{
			sjStandingSupports.RemoveIndexFast( i );
			continue;
		}
		if( actor->fl.isDormant )
		{
			continue;
		}

		const idAI* ai = static_cast<const idAI*>( actor );
		const bool aiIdleAdmitted = ( ai->lodClock.lastRunTime == slowTime ) &&
			( actorPhys->IsAtRest() || ( actor->GetThinkFlags() & TH_PHYSICS ) == 0 );
		const bool aiNeedsRefresh = gameLocal.entityHot.lodOn &&
			ai->GetTimeGroup() == TIME_GROUP1 &&
			ai->lodClock.initialized &&
			ai->lodClock.awake &&
			( ai->lodClock.lastRunTime < slowTime || aiIdleAdmitted );
		if( !aiNeedsRefresh )
		{
			continue;
		}
		if( SJ_RigidHeld( *support ) )
		{
			continue;
		}

		uint64 rigidSerial = 0;
		if( !SJ_LookupRigidSerial( support, rigidSerial ) )
		{
			sjStandingSupports.RemoveIndexFast( i );
			continue;
		}

		const bool supportSlowClock = ( support->GetTimeGroup() == TIME_GROUP1 );
		const unsigned curTick = SJ_GetRigidClockTickForGroup( supportSlowClock );
		if( rec.slowClock == supportSlowClock && rec.lastTick == curTick )
		{
			continue;
		}

		rec.slowClock = supportSlowClock;
		rec.lastTick = curTick;

		bool asleep = false;
		if( SJ_QueryEntityAsleep( support, asleep ) && asleep )
		{
			continue;
		}

		sjActorWeight_t weight = {};
		weight.rigidSerial = rigidSerial;
		for( int axis = 0; axis < 3; ++axis )
		{
			weight.point[axis] = rec.lastContactPoint[axis];
			weight.force[axis] = rec.lastWeightForce[axis];
		}
		weight.wakeSupport = false;

		if( SJ_QueueActorWeight( generation, weight ) )
		{
			SJ_NotifyActorActionQueued();
		}
	}
}

void SJ_NotifyPropMovedForActors( idEntity* prop, const idVec3& oldOrigin, const idMat3& oldAxis, const idVec3& newOrigin, const idMat3& newAxis )
{
	if( !SJ_RigidBackendActive() || prop == NULL )
	{
		return;
	}
	idPhysics* propPhys = prop->GetPhysics();
	if( propPhys == NULL )
	{
		return;
	}

	const idMat3 oldAxisT = oldAxis.Transpose();
	const int maxClients = Min( gameLocal.numClients, MAX_CLIENTS );
	for( int i = 0; i < maxClients; ++i )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idPlayer::Type ) || ent->health <= 0 || ent->GetBindMaster() != NULL )
		{
			continue;
		}
		idPlayer* player = static_cast<idPlayer*>( ent );
		if( player->noclip || player->spectating )
		{
			continue;
		}
		idPhysics* phys = player->GetPhysics();
		if( phys == NULL || !phys->IsType( idPhysics_Player::Type ) )
		{
			continue;
		}
		idPhysics_Player* playerPhys = static_cast<idPhysics_Player*>( phys );
		if( playerPhys->GetGroundEntity() != prop )
		{
			continue;
		}

		const idVec3 playerOrigin = playerPhys->GetOrigin();
		const idVec3 localPt = ( playerOrigin - oldOrigin ) * oldAxisT;
		const idVec3 newPt = newOrigin + localPt * newAxis;
		const idVec3 delta = newPt - playerOrigin;
		const float deltaLenSqr = delta.LengthSqr();
		if( deltaLenSqr <= 1.0e-8f || deltaLenSqr >= 256.0f * 256.0f )
		{
			continue;
		}

		idClipModel* playerClip = playerPhys->GetClipModel();
		if( playerClip == NULL )
		{
			continue;
		}

		// Disable the supporting prop while sweeping the player hull so upward motion does not
		// self-block at fraction 0 while ceilings/walls/playerclip still stop the ride safely.
		const bool propWasClipEnabled = ( propPhys->GetClipModel() != NULL ) ? propPhys->GetClipModel()->IsEnabled() : false;
		propPhys->DisableClip();
		trace_t tr;
		gameLocal.clip.Translation( tr, playerOrigin, playerOrigin + delta, playerClip, playerClip->GetAxis(), playerPhys->GetClipMask(), player );
		if( propWasClipEnabled )
		{
			propPhys->EnableClip();
		}
		const idVec3 targetPos = tr.endpos;

		if( ( targetPos - playerOrigin ).LengthSqr() > 1.0e-8f )
		{
			playerPhys->SetOrigin( targetPos );
			player->UpdateVisuals();
		}
	}

	if( ( newOrigin - oldOrigin ).LengthSqr() > 1.0e-8f || !newAxis.Compare( oldAxis, 1.0e-5f ) )
	{
		if( prop->entityNumber < 0 || prop->entityNumber >= ENTITYNUM_WORLD ||
			gameLocal.entities[prop->entityNumber] != prop )
		{
			return;
		}
		const unsigned propSpawnId = unsigned( gameLocal.GetSpawnId( prop ) );
		if( propSpawnId != 0 )
		{
			for( int i = 0; i < sjStandingSupports.Num(); ++i )
			{
				const sjStandingSupportRecord_t& rec = sjStandingSupports[i];
				if( !rec.isAI || rec.supportSpawnId != propSpawnId )
				{
					continue;
				}
				if( rec.actorEntityNum < 0 || rec.actorEntityNum >= ENTITYNUM_WORLD )
				{
					continue;
				}
				idEntity* actor = gameLocal.entities[rec.actorEntityNum];
				if( actor == NULL || unsigned( gameLocal.GetSpawnId( actor ) ) != rec.actorSpawnId ||
					!actor->IsType( idAI::Type ) || actor->health <= 0 || actor->fl.isDormant )
				{
					continue;
				}
				idPhysics* actorPhys = actor->GetPhysics();
				if( actorPhys == NULL || !actorPhys->IsType( idPhysics_Actor::Type ) ||
					static_cast<idPhysics_Actor*>( actorPhys )->GetGroundEntity() != prop )
				{
					continue;
				}
				static_cast<idAI*>( actor )->MarkLodUrgent();
			}
		}
	}
}

void SJ_PostStepPlayerBridge()
{
	if( !SJ_RigidBackendActive() )
	{
		return;
	}

	static const float kEscapeDistances[] = { 1.0f, 2.0f, 4.0f, 8.0f, 12.0f, 16.0f };
	static const idVec3 kEscapeDirs[] =
	{
		idVec3( 0.0f, 0.0f, 1.0f ),
		idVec3( 1.0f, 0.0f, 0.0f ),
		idVec3( -1.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 1.0f, 0.0f ),
		idVec3( 0.0f, -1.0f, 0.0f ),
		idVec3( 0.70710678f, 0.70710678f, 0.0f ),
		idVec3( -0.70710678f, 0.70710678f, 0.0f ),
		idVec3( 0.70710678f, -0.70710678f, 0.0f ),
		idVec3( -0.70710678f, -0.70710678f, 0.0f ),
		idVec3( 0.70710678f, 0.0f, 0.70710678f ),
		idVec3( -0.70710678f, 0.0f, 0.70710678f ),
		idVec3( 0.0f, 0.70710678f, 0.70710678f ),
		idVec3( 0.0f, -0.70710678f, 0.70710678f )
	};

	const int maxClients = Min( gameLocal.numClients, MAX_CLIENTS );
	for( int i = 0; i < maxClients; ++i )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idPlayer::Type ) || ent->health <= 0 || ent->GetBindMaster() != NULL )
		{
			continue;
		}
		idPlayer* player = static_cast<idPlayer*>( ent );
		if( player->noclip || player->spectating )
		{
			continue;
		}
		idPhysics* phys = player->GetPhysics();
		if( phys == NULL || !phys->IsType( idPhysics_Player::Type ) )
		{
			continue;
		}
		idPhysics_Player* playerPhys = static_cast<idPhysics_Player*>( phys );
		idClipModel* clipModel = playerPhys->GetClipModel();
		if( clipModel == NULL || !clipModel->IsLinked() || !clipModel->IsEnabled() )
		{
			continue;
		}

		const int mask = playerPhys->GetClipMask();
		const idVec3 origin = playerPhys->GetOrigin();
		const idMat3 axis = clipModel->GetAxis();
		if( ( gameLocal.clip.Contents( origin, clipModel, axis, mask, player ) & mask ) == 0 )
		{
			continue;
		}

		// Gather only the UsesSunkJolt() rigid clip(s) overlapping the player's hull at origin.
		idScratchScope scratch( "SJ_PostStepPlayerBridge" );
		idClipModel** touchingClips = scratch.Alloc<idClipModel*>( MAX_GENTITIES );
		const int numTouching = gameLocal.clip.ClipModelsTouchingBounds( clipModel->GetAbsBounds(), mask, touchingClips, MAX_GENTITIES );
		scratch.Trim( touchingClips, numTouching );

		idList<idClipModel*> overlappingSJClips;
		for( int t = 0; t < numTouching; ++t )
		{
			idClipModel* cm = touchingClips[t];
			if( cm == NULL || cm == clipModel || !cm->IsEnabled() )
			{
				continue;
			}
			idEntity* cmEnt = cm->GetEntity();
			if( cmEnt == NULL || cmEnt == player )
			{
				continue;
			}
			idPhysics* cmPhys = cmEnt->GetPhysics();
			if( cmPhys == NULL || !cmPhys->IsType( idPhysics_RigidBody::Type ) ||
				!static_cast<idPhysics_RigidBody*>( cmPhys )->UsesSunkJolt() )
			{
				continue;
			}
			if( gameLocal.clip.ContentsModel( origin, clipModel, axis, -1, cm->Handle(), cm->GetOrigin(), cm->GetAxis() ) != 0 )
			{
				overlappingSJClips.Append( cm );
			}
		}

		if( overlappingSJClips.Num() == 0 )
		{
			continue;
		}

		bool escaped = false;
		for( size_t d = 0; d < sizeof( kEscapeDistances ) / sizeof( kEscapeDistances[0] ) && !escaped; ++d )
		{
			const float dist = kEscapeDistances[d];
			for( size_t k = 0; k < sizeof( kEscapeDirs ) / sizeof( kEscapeDirs[0] ); ++k )
			{
				const idVec3 cand = origin + kEscapeDirs[k] * dist;
				// Candidate must be completely clear of all clips (including overlapping SJ rigids and playerclip).
				if( gameLocal.clip.Contents( cand, clipModel, axis, mask, player ) != 0 )
				{
					continue;
				}
				// Temporarily disable ONLY the overlapping SJ rigid clips and sweep the full player hull
				// from origin to cand so depenetration can never cross a door, railing, static prop, or playerclip.
				for( int o = 0; o < overlappingSJClips.Num(); ++o )
				{
					overlappingSJClips[o]->Disable();
				}
				trace_t sweepTr;
				gameLocal.clip.Translation( sweepTr, origin, cand, clipModel, axis, mask, player );
				for( int o = 0; o < overlappingSJClips.Num(); ++o )
				{
					overlappingSJClips[o]->Enable();
				}
				if( sweepTr.fraction < 1.0f )
				{
					continue;
				}
				if( gameLocal.clip.Contents( cand, clipModel, axis, mask, player ) != 0 )
				{
					continue;
				}

				playerPhys->SetOrigin( cand );
				player->UpdateVisuals();
				escaped = true;
				break;
			}
		}
	}
}
