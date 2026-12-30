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

struct sjFailedEscapeRecord_t
{
	int entityNum;
	idVec3 origin;
	uint64 overlapHash;
};

idList<sjPushTouchRecord_t> sjPushTouches;
idList<sjStandingSupportRecord_t> sjStandingSupports;
idList<sjFailedEscapeRecord_t> sjFailedEscapes;
bool sjPlayerRideBlocked[MAX_CLIENTS];
bool sjPlayerPushIntercepted = false;

uint64 SJ_HashOverlapClips( const idList<idClipModel*>& clips )
{
	uint64 h = 14695981039346656037ULL;
	auto mix = [&h]( uint64 v )
	{
		h ^= v;
		h *= 1099511628211ULL;
	};
	for( int i = 0; i < clips.Num(); ++i )
	{
		const idClipModel* cm = clips[i];
		if( cm == NULL ) continue;
		const idEntity* e = cm->GetEntity();
		mix( uint64( e ? e->entityNumber : -1 ) );
		const idVec3& o = cm->GetOrigin();
		mix( uint64( uint32( idMath::Ftoi( o.x * 16.0f ) ) ) );
		mix( uint64( uint32( idMath::Ftoi( o.y * 16.0f ) ) ) );
		mix( uint64( uint32( idMath::Ftoi( o.z * 16.0f ) ) ) );
		const idMat3& a = cm->GetAxis();
		mix( uint64( uint32( idMath::Ftoi( a[0].x * 1024.0f ) ) ) );
		mix( uint64( uint32( idMath::Ftoi( a[1].y * 1024.0f ) ) ) );
		mix( uint64( uint32( idMath::Ftoi( a[2].z * 1024.0f ) ) ) );
	}
	return h;
}
}

void SJ_ResetPlayerBridgeState()
{
	sjPushTouches.Clear();
	sjStandingSupports.Clear();
	sjFailedEscapes.Clear();
	memset( sjPlayerRideBlocked, 0, sizeof( sjPlayerRideBlocked ) );
	sjPlayerPushIntercepted = false;
}

bool SJ_WasPlayerRideBlockedLastTick( int clientNum )
{
	return ( clientNum >= 0 && clientNum < MAX_CLIENTS ) ? sjPlayerRideBlocked[clientNum] : false;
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
	const idVec3 fallbackPt = ( check != NULL && check->GetPhysics() != NULL ) ? check->GetPhysics()->GetAbsBounds().GetCenter() : vec3_zero;
	return SJ_InterceptPlayerPush( pusher, check, pushMove, vec3_zero, fallbackPt, outMass );
}

bool SJ_InterceptPlayerPush( idEntity* pusher, idEntity* check, const idVec3& pushMove, const idVec3& hitNormal, const idVec3& hitPoint, float& outMass )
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

	// FS1-13: project -hitNormal horizontally (falling back to horizontal pushMove on startsolid zero normal; skip pure floor/ceiling).
	const idVec3 gNorm = pusherPhys->GetGravityNormal();
	idVec3 pushDir = -hitNormal;
	if( gNorm.LengthSqr() > 0.25f )
	{
		pushDir -= ( pushDir * gNorm ) * gNorm;
	}
	if( pushDir.Normalize() <= 0.1f )
	{
		if( gNorm.LengthSqr() > 0.25f && idMath::Fabs( hitNormal * gNorm ) >= 0.95f )
		{
			return false;
		}
		pushDir = pushMove;
		if( gNorm.LengthSqr() > 0.25f )
		{
			pushDir -= ( pushDir * gNorm ) * gNorm;
		}
		if( pushDir.Normalize() <= 1.0e-5f )
		{
			return false;
		}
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
	const float walkerSpeed = Max( 0.0f, pusherPhys->GetLinearVelocity() * pushDir );
	const float moveSpeed = Max( 0.0f, ( pushMove * pushDir ) / dt );
	const float desiredSpeed = Max( walkerSpeed, moveSpeed );
	if( desiredSpeed <= 1.0e-3f )
	{
		return false;
	}

	const float mWalker = Max( 100.0f, pusherPhys->GetMass() );
	const float strengthMod = SJ_GetPlayerStrengthMod();
	const float gPush = Max( 200.0f, pusherPhys->GetGravity().Length() ); // FS1-10: zero-G-safe gravity scale
	const float maxForce = 0.8f * gPush * mWalker * strengthMod;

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
	const bool hitPointValid = ( hitPoint != vec3_zero ) && !propBounds.IsCleared() &&
		( hitPoint - propCenter ).LengthSqr() <= Max( 4096.0f, ( propBounds[1] - propBounds[0] ).LengthSqr() * 2.0f );
	const idVec3 validHitPt = hitPointValid ? hitPoint : propCenter;
	// NM-12: 60% off-center lever point for natural doorway/corner pivoting without wild spin.
	idVec3 bargePoint = propCenter + ( validHitPt - propCenter ) * 0.60f;
	const float walkerMidZ = pusherPhys->GetAbsBounds().GetCenter().z;
	bargePoint.z = idMath::ClampFloat( propBounds[0].z, propBounds[1].z, 0.5f * ( propCenter.z + walkerMidZ ) );

	if( firstTouch )
	{
		const float propSpeed = checkPhys->GetLinearVelocity() * pushDir;
		const float relSpeed = idMath::ClampFloat( 0.0f, 400.0f, desiredSpeed - propSpeed );
		const float reducedMass = ( mWalker * mProp ) / ( mWalker + mProp );
		const float maxBarge = maxForce * 0.06f; // NM-12: tick-rate-invariant impulse ceiling
		const float bargeMag = Min( 1.10f * reducedMass * relSpeed, maxBarge );
		bargeImpulse = pushDir * bargeMag;
	}

	sjActorPush_t push = {};
	push.actorSerial = actorSerial;
	push.rigidSerial = rigidSerial;
	for( int i = 0; i < 3; ++i )
	{
		push.dir[i] = pushDir[i];
		push.bargeImpulse[i] = bargeImpulse[i];
		push.bargePoint[i] = bargePoint[i];
		push.pushPoint[i] = bargePoint[i];
	}
	push.desiredSpeed = desiredSpeed;
	push.maxForce = maxForce;
	push.hasPushPoint = true;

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
	bool supportAsleep = false;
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
		if( !shouldWake )
		{
			bool qAsleep = false;
			if( SJ_QueryEntityAsleep( support, qAsleep ) )
			{
				supportAsleep = qAsleep;
			}
		}
		rec.supportSpawnId = curSupport;
		rec.actorEntityNum = actor->entityNumber;
		rec.supportEntityNum = support->entityNumber;
		// NM-10: only advance lastGroundOrigin anchor when waking or support is awake so 120 Hz / crouch-walk accumulates >= 1 u.
		if( shouldWake || !supportAsleep )
		{
			rec.lastGroundOrigin = curOrigin;
		}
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
	if( !shouldWake && supportAsleep )
	{
		return;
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
		sjPlayerRideBlocked[i] = ( tr.fraction < 1.0f );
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
	SJ_PostStepPlayerBridgeWithContacts( NULL, 0 );
}

void SJ_PostStepPlayerBridgeWithContacts( const sjContactedActor_t* contactedActors, int numContacted )
{
	if( !SJ_RigidBackendActive() )
	{
		return;
	}

	static const float kEscapeDistances[] = { 0.0625f, 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 12.0f, 16.0f };
	static const idVec3 kEscapeDirs[] =
	{
		idVec3( 1.0f, 0.0f, 0.0f ),
		idVec3( -1.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 1.0f, 0.0f ),
		idVec3( 0.0f, -1.0f, 0.0f ),
		idVec3( 0.70710678f, 0.70710678f, 0.0f ),
		idVec3( -0.70710678f, 0.70710678f, 0.0f ),
		idVec3( 0.70710678f, -0.70710678f, 0.0f ),
		idVec3( -0.70710678f, -0.70710678f, 0.0f ),
		idVec3( 0.0f, 0.0f, 1.0f ),
		idVec3( 0.70710678f, 0.0f, 0.70710678f ),
		idVec3( -0.70710678f, 0.0f, 0.70710678f ),
		idVec3( 0.0f, 0.70710678f, 0.70710678f ),
		idVec3( 0.0f, -0.70710678f, 0.70710678f )
	};

	auto clearFailedCache = []( int entNum )
	{
		for( int f = sjFailedEscapes.Num() - 1; f >= 0; --f )
		{
			if( sjFailedEscapes[f].entityNum == entNum )
			{
				sjFailedEscapes.RemoveIndexFast( f );
			}
		}
	};

	auto depenetrateActor = [&]( idEntity* ent, const idVec3& rawPushOutNormal )
	{
		if( ent == NULL || !ent->IsType( idActor::Type ) || ent->health <= 0 || ent->GetBindMaster() != NULL )
		{
			return;
		}
		if( ent->IsType( idPlayer::Type ) )
		{
			const idPlayer* player = static_cast<const idPlayer*>( ent );
			if( player->noclip || player->spectating )
			{
				return;
			}
		}
		idPhysics* phys = ent->GetPhysics();
		if( phys == NULL || !phys->IsType( idPhysics_Actor::Type ) )
		{
			return;
		}
		idPhysics_Actor* actorPhys = static_cast<idPhysics_Actor*>( phys );
		idClipModel* clipModel = actorPhys->GetClipModel();
		if( clipModel == NULL || !clipModel->IsLinked() || !clipModel->IsEnabled() )
		{
			return;
		}

		const int mask = actorPhys->GetClipMask();
		const idVec3 origin = actorPhys->GetOrigin();
		const idMat3 axis = clipModel->GetAxis();
		if( ( gameLocal.clip.Contents( origin, clipModel, axis, mask, ent ) & mask ) == 0 )
		{
			clearFailedCache( ent->entityNumber );
			return;
		}

		// Gather only the UsesSunkJolt() rigid clip(s) overlapping the actor's hull at origin.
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
			if( cmEnt == NULL || cmEnt == ent )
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
			clearFailedCache( ent->entityNumber );
			return;
		}

		// FS1-23: skip repeating the escape candidate search if actor & overlapping SJ rigids haven't moved since last failure.
		const uint64 overlapHash = SJ_HashOverlapClips( overlappingSJClips );
		for( int f = 0; f < sjFailedEscapes.Num(); ++f )
		{
			if( sjFailedEscapes[f].entityNum == ent->entityNumber )
			{
				if( sjFailedEscapes[f].overlapHash == overlapHash &&
					sjFailedEscapes[f].origin.Compare( origin, 1.0e-4f ) )
				{
					return;
				}
				break;
			}
		}

		auto tryCandidate = [&]( const idVec3& cand ) -> bool
		{
			if( gameLocal.clip.Contents( cand, clipModel, axis, mask, ent ) != 0 )
			{
				return false;
			}
			for( int o = 0; o < overlappingSJClips.Num(); ++o )
			{
				overlappingSJClips[o]->Disable();
			}
			trace_t sweepTr;
			gameLocal.clip.Translation( sweepTr, origin, cand, clipModel, axis, mask, ent );
			for( int o = 0; o < overlappingSJClips.Num(); ++o )
			{
				overlappingSJClips[o]->Enable();
			}
			if( sweepTr.fraction < 1.0f )
			{
				return false;
			}
			if( gameLocal.clip.Contents( cand, clipModel, axis, mask, ent ) != 0 )
			{
				return false;
			}
			actorPhys->SetOrigin( cand );
			ent->UpdateVisuals();
			clearFailedCache( ent->entityNumber );
			return true;
		};

		// FS1-16: probe sub-unit micro-steps along the contact normal first (and its horizontal projection).
		idVec3 pushDir = rawPushOutNormal;
		if( pushDir.Normalize() > 1.0e-4f )
		{
			idVec3 horizDir = pushDir;
			const idVec3 gNorm = actorPhys->GetGravityNormal();
			if( gNorm.LengthSqr() > 0.25f )
			{
				horizDir -= ( horizDir * gNorm ) * gNorm;
			}
			const bool hasHoriz = ( horizDir.Normalize() > 0.1f && !horizDir.Compare( pushDir, 0.05f ) );
			for( size_t d = 0; d < sizeof( kEscapeDistances ) / sizeof( kEscapeDistances[0] ); ++d )
			{
				const float dist = kEscapeDistances[d];
				if( tryCandidate( origin + pushDir * dist ) )
				{
					return;
				}
				if( hasHoriz && tryCandidate( origin + horizDir * dist ) )
				{
					return;
				}
			}
		}

		// Fallback to full direction grid (allow -Z only when airborne).
		const bool allowDown = !actorPhys->HasGroundContacts();
		for( size_t d = 0; d < sizeof( kEscapeDistances ) / sizeof( kEscapeDistances[0] ); ++d )
		{
			const float dist = kEscapeDistances[d];
			for( size_t k = 0; k < sizeof( kEscapeDirs ) / sizeof( kEscapeDirs[0] ); ++k )
			{
				if( tryCandidate( origin + kEscapeDirs[k] * dist ) )
				{
					return;
				}
			}
			if( allowDown && tryCandidate( origin + idVec3( 0.0f, 0.0f, -dist ) ) )
			{
				return;
			}
		}

		// Record failed escape state to avoid repeating 100+ clip probes every tick while wedged.
		for( int f = 0; f < sjFailedEscapes.Num(); ++f )
		{
			if( sjFailedEscapes[f].entityNum == ent->entityNumber )
			{
				sjFailedEscapes[f].origin = origin;
				sjFailedEscapes[f].overlapHash = overlapHash;
				return;
			}
		}
		sjFailedEscapeRecord_t rec;
		rec.entityNum = ent->entityNumber;
		rec.origin = origin;
		rec.overlapHash = overlapHash;
		sjFailedEscapes.Append( rec );
	};

	const int maxClients = Min( gameLocal.numClients, MAX_CLIENTS );
	for( int i = 0; i < maxClients; ++i )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idPlayer::Type ) )
		{
			continue;
		}
		idVec3 pushOut = vec3_zero;
		for( int c = 0; c < numContacted; ++c )
		{
			if( contactedActors[c].entityNum == i )
			{
				pushOut = contactedActors[c].pushOutNormal;
				break;
			}
		}
		depenetrateActor( ent, pushOut );
	}

	// FS1-16: also depenetrate contacted non-player live AI actors (zero cost for non-contacted AI).
	for( int c = 0; c < numContacted; ++c )
	{
		const int entNum = contactedActors[c].entityNum;
		if( entNum < maxClients || entNum >= ENTITYNUM_WORLD )
		{
			continue;
		}
		idEntity* ent = gameLocal.entities[entNum];
		if( ent != NULL && ent->IsType( idActor::Type ) && !ent->IsType( idPlayer::Type ) )
		{
			depenetrateActor( ent, contactedActors[c].pushOutNormal );
		}
	}
}
