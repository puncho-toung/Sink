#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "Physics_WeaponImpulse.h"
#include <cmath>

extern idCVar sj_weaponPushScale;
idCVar sj_weaponKineticPushScale( "sj_weaponKineticPushScale", "0.08", CVAR_GAME | CVAR_FLOAT, "scale converting unauthored projectile kinetic collision impulse into unified weapon push units" );

namespace
{

bool IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

float LookupWeaponImpulseFloat( const idDict* primary, const idDict* secondary, const char* key, float defaultVal, bool* outFound = NULL )
{
	const idKeyValue* kv = ( primary != NULL ) ? primary->FindKey( key ) : NULL;
	const idDict* src = primary;
	if( kv == NULL && secondary != NULL )
	{
		kv = secondary->FindKey( key );
		src = secondary;
	}
	if( outFound != NULL )
	{
		*outFound = ( kv != NULL );
	}
	if( kv == NULL || src == NULL )
	{
		return defaultVal;
	}
	const float val = src->GetFloat( key, "0" );
	if( !std::isfinite( val ) )
	{
		return defaultVal;
	}
	return val;
}

float LookupSingleScale( const idDict* dict )
{
	if( dict == NULL || dict->FindKey( "push_scale" ) == NULL )
	{
		return 1.0f;
	}
	const float val = dict->GetFloat( "push_scale", "1" );
	if( !std::isfinite( val ) )
	{
		return 1.0f;
	}
	return ( val > 0.0f ) ? val : 0.0f;
}

float ComputeEffectiveSourceScale( const idDict* primary, const idDict* secondary, float extraSourceScale )
{
	const float cvarScale = sj_weaponPushScale.GetFloat();
	const float P0 = ( std::isfinite( cvarScale ) && cvarScale > 0.0f ) ? cvarScale : 0.0f;
	const float P1 = ( std::isfinite( extraSourceScale ) && extraSourceScale > 0.0f ) ? extraSourceScale : 0.0f;
	const float P2 = LookupSingleScale( primary ) * LookupSingleScale( secondary );
	const float P = P0 * P1 * P2;
	return ( std::isfinite( P ) && P > 0.0f ) ? P : 0.0f;
}

} // anonymous namespace

bool SJ_ComputeClippedRigidImpulse( idEntity* target, idEntity* inflictor, int clipModelId, const idVec3& point, const idVec3& rawImpulse, float maxLinDeltaV, float maxAngDeltaW, idVec3& outPoint, idVec3& outImpulse )
{
	if( target == NULL || target->GetPhysics() == NULL || !IsFiniteVec3( point ) || !IsFiniteVec3( rawImpulse ) )
	{
		return false;
	}
	idPhysics* phys = target->GetPhysics();
	const float rawMag = rawImpulse.Length();
	if( !std::isfinite( rawMag ) || rawMag <= 1.0e-5f )
	{
		return false;
	}

	const float mass = phys->GetMass();
	if( !std::isfinite( mass ) || mass <= 1.0e-5f )
	{
		return false;
	}

	const idVec3 dir = rawImpulse * ( 1.0f / rawMag );
	float mag = rawMag;
	if( std::isfinite( maxLinDeltaV ) && maxLinDeltaV > 0.0f )
	{
		const idVec3 curVel = phys->GetLinearVelocity();
		const float curProj = IsFiniteVec3( curVel ) ? Max( 0.0f, curVel * dir ) : 0.0f;
		const float linHeadroom = Max( 0.0f, maxLinDeltaV - curProj );
		const float maxImp = linHeadroom * mass;
		if( !std::isfinite( maxImp ) || maxImp <= 1.0e-5f )
		{
			return false;
		}
		if( mag > maxImp )
		{
			mag = maxImp;
		}
	}
	if( !std::isfinite( mag ) || mag <= 1.0e-5f )
	{
		return false;
	}

	outImpulse = dir * mag;
	outPoint = point;
	if( std::isfinite( maxAngDeltaW ) && maxAngDeltaW > 0.0f )
	{
		impactInfo_t info;
		memset( &info, 0, sizeof( info ) );
		target->GetImpactInfo( inflictor, clipModelId, outPoint, &info );
		const idVec3 comWorld = outPoint - info.position;
		idMat3 invInertia = info.invInertiaTensor;
		if( phys->IsType( idPhysics_RigidBody::Type ) )
		{
			invInertia = static_cast<const idPhysics_RigidBody*>( phys )->GetWorldInverseInertiaTensorUnheld();
		}
		const idVec3 deltaW = invInertia * info.position.Cross( outImpulse );
		const float angSpeed = deltaW.Length();
		if( std::isfinite( angSpeed ) && angSpeed > 1.0e-5f )
		{
			const idVec3 angDir = deltaW * ( 1.0f / angSpeed );
			const idVec3 curAngVel = phys->GetAngularVelocity();
			const float curAngProj = IsFiniteVec3( curAngVel ) ? Max( 0.0f, curAngVel * angDir ) : 0.0f;
			const float angHeadroom = Max( 0.0f, maxAngDeltaW - curAngProj );
			if( angSpeed > angHeadroom )
			{
				outPoint = comWorld + info.position * ( angHeadroom / angSpeed );
			}
		}
		else if( !std::isfinite( angSpeed ) )
		{
			outPoint = IsFiniteVec3( comWorld ) ? comWorld : phys->GetOrigin();
		}
	}
	return true;
}

void SJ_ResolveDirectWeaponImpulse( const idDict* primaryDict, const idDict* secondaryDict, float extraSourceScale, weaponImpulseParams_t& out )
{
	bool foundPush = false;
	const float rawPush = LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push", 0.0f, &foundPush );
	bool foundLiveScale = false;
	const float rawLiveScale = LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_live_scale", 0.0f, &foundLiveScale );

	out.hasAuthoredPush = foundPush;
	out.hasAuthoredLiveScale = foundLiveScale;
	out.push = ( foundPush && rawPush > 0.0f ) ? rawPush : 0.0f;
	out.sourceScale = ComputeEffectiveSourceScale( primaryDict, secondaryDict, extraSourceScale );
	out.upBias = idMath::ClampFloat( 0.0f, 0.95f, LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_up_bias", 0.0f ) );
	out.ragdollScale = Max( 0.0f, LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_ragdoll_scale", 1.0f ) );
	out.spread = idMath::ClampFloat( 0.0f, 1.0f, LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_spread", 0.5f ) );
	out.maxDeltaV = Max( 0.0f, LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_max_vel", 600.0f ) );
	out.maxDeltaW = Max( 0.0f, LookupWeaponImpulseFloat( primaryDict, secondaryDict, "push_max_ang_vel", 20.0f ) );
	out.liveActorScale = Max( 0.0f, rawLiveScale );
	out.isExplosion = false;
}

void SJ_ResolveMeleeWeaponImpulse( const idDict* meleeDict, const idDict* weaponDict, float extraSourceScale, weaponImpulseParams_t& out )
{
	bool foundPush = false;
	const float rawPush = LookupWeaponImpulseFloat( meleeDict, weaponDict, "push", 0.0f, &foundPush );
	bool foundLiveScale = false;
	const float rawLiveScale = LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_live_scale", 1.0f, &foundLiveScale );

	out.hasAuthoredPush = foundPush;
	out.hasAuthoredLiveScale = foundLiveScale;
	out.push = ( foundPush && rawPush > 0.0f ) ? rawPush : 0.0f;
	out.sourceScale = ComputeEffectiveSourceScale( meleeDict, weaponDict, extraSourceScale );
	out.upBias = idMath::ClampFloat( 0.0f, 0.95f, LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_up_bias", 0.15f ) );
	out.ragdollScale = Max( 0.0f, LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_ragdoll_scale", 1.0f ) );
	out.spread = idMath::ClampFloat( 0.0f, 1.0f, LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_spread", 0.5f ) );
	out.maxDeltaV = Max( 0.0f, LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_max_vel", 600.0f ) );
	out.maxDeltaW = Max( 0.0f, LookupWeaponImpulseFloat( meleeDict, weaponDict, "push_max_ang_vel", 20.0f ) );
	out.liveActorScale = Max( 0.0f, rawLiveScale );
	out.isExplosion = false;
}

void SJ_ResolveSplashWeaponImpulse( const idDict* damageDict, float effectivePush, float extraSourceScale, weaponImpulseParams_t& out )
{
	bool foundLiveScale = false;
	const float rawLiveScale = LookupWeaponImpulseFloat( damageDict, NULL, "push_live_scale", 1.0f, &foundLiveScale );

	out.hasAuthoredPush = true;
	out.hasAuthoredLiveScale = foundLiveScale;
	out.push = ( std::isfinite( effectivePush ) && effectivePush > 0.0f ) ? effectivePush : 0.0f;
	out.sourceScale = ComputeEffectiveSourceScale( damageDict, NULL, extraSourceScale );
	out.upBias = idMath::ClampFloat( 0.0f, 0.95f, LookupWeaponImpulseFloat( damageDict, NULL, "push_up_bias", 0.45f ) );
	out.ragdollScale = Max( 0.0f, LookupWeaponImpulseFloat( damageDict, NULL, "push_ragdoll_scale", 1.0f ) );
	out.spread = idMath::ClampFloat( 0.0f, 1.0f, LookupWeaponImpulseFloat( damageDict, NULL, "push_spread", 0.85f ) );
	out.maxDeltaV = Max( 0.0f, LookupWeaponImpulseFloat( damageDict, NULL, "push_max_vel", 600.0f ) );
	out.maxDeltaW = Max( 0.0f, LookupWeaponImpulseFloat( damageDict, NULL, "push_max_ang_vel", 20.0f ) );
	out.liveActorScale = Max( 0.0f, rawLiveScale );
	out.isExplosion = true;
}

void SJ_ApplyWeaponImpulse( idEntity* target, idEntity* inflictor, int clipModelId, const idVec3& point, const idVec3& rawDir, const weaponImpulseParams_t& params, float extraFalloff )
{
	if( common->IsClient() || target == NULL || target == gameLocal.world )
	{
		return;
	}
	if( !std::isfinite( params.push ) || params.push <= 0.0f ||
		!std::isfinite( params.sourceScale ) || params.sourceScale <= 0.0f ||
		!std::isfinite( extraFalloff ) || extraFalloff <= 0.0f ||
		!IsFiniteVec3( point ) || !IsFiniteVec3( rawDir ) )
	{
		return;
	}

	// Unwrap head/limb attachments onto their parent body + attach joint.
	if( target->IsType( idAFAttachment::Type ) )
	{
		idAFAttachment* attach = static_cast<idAFAttachment*>( target );
		idEntity* body = attach->GetBody();
		if( body == NULL )
		{
			return;
		}
		clipModelId = JOINT_HANDLE_TO_CLIPMODEL_ID( attach->GetAttachJoint() );
		target = body;
	}

	// Never push projectiles; players use native "knockback" in idPlayer::Damage for explosions (RadiusPush).
	if( target->IsType( idProjectile::Type ) || ( target->IsType( idPlayer::Type ) && params.isExplosion ) )
	{
		return;
	}

	// Compute 3D unit impulse direction with upward lift bias (preserves downward angles for overhead explosions).
	idVec3 dir = rawDir;
	const float upBias = idMath::ClampFloat( 0.0f, 0.95f, std::isfinite( params.upBias ) ? params.upBias : 0.0f );
	const float dirLen0 = dir.Normalize();
	if( !std::isfinite( dirLen0 ) || dirLen0 <= 1.0e-5f )
	{
		dir.Set( 0.0f, 0.0f, 1.0f );
	}
	if( upBias > 0.0f )
	{
		const float loftWeight = params.isExplosion ? idMath::ClampFloat( 0.0f, 1.0f, ( dir.z + 0.35f ) / 0.50f ) : 1.0f;
		if( loftWeight > 0.0f )
		{
			dir += idVec3( 0.0f, 0.0f, upBias * loftWeight );
			const float dirLen1 = dir.Normalize();
			if( !std::isfinite( dirLen1 ) || dirLen1 <= 1.0e-5f )
			{
				dir.Set( 0.0f, 0.0f, 1.0f );
			}
		}
	}

	const float P = params.sourceScale;
	const float rawMag = params.push * P * extraFalloff;
	if( !std::isfinite( rawMag ) || rawMag <= 1.0e-5f )
	{
		return;
	}

	// 1. Active articulated figures / ragdolls (honors gibbed & noImpact/idCorpse; allows hanging AFs).
	if( target->IsType( idAFEntity_Base::Type ) && static_cast<idAFEntity_Base*>( target )->IsActiveAF() )
	{
		if( target->IsType( idAFEntity_Gibbable::Type ) && static_cast<idAFEntity_Gibbable*>( target )->IsGibbed() )
		{
			return;
		}
		idAFEntity_Base* afEnt = static_cast<idAFEntity_Base*>( target );
		if( !afEnt->IsImpactEnabledAF() )
		{
			return;
		}
		const float ragdollScale = ( std::isfinite( params.ragdollScale ) && params.ragdollScale > 0.0f ) ? params.ragdollScale : 0.0f;
		const float ragdollMag = rawMag * ragdollScale;
		if( !std::isfinite( ragdollMag ) || ragdollMag <= 1.0e-5f )
		{
			return;
		}
		const float spread = idMath::ClampFloat( 0.0f, 1.0f, std::isfinite( params.spread ) ? params.spread : 0.5f );
		const float maxLin = ( std::isfinite( params.maxDeltaV ) && params.maxDeltaV > 0.0f ) ? ( params.maxDeltaV * P ) : 0.0f;
		const float maxAng = ( std::isfinite( params.maxDeltaW ) && params.maxDeltaW > 0.0f ) ? ( params.maxDeltaW * P ) : 0.0f;
		afEnt->ApplyWeaponImpulse( inflictor, clipModelId, point, dir, ragdollMag, spread, maxLin, maxAng );
		return;
	}

	idPhysics* phys = target->GetPhysics();

	// 2. Rigid bodies (both sunkJolt and native moveables, cameras, future destructibles & fluid containers).
	if( phys != NULL && phys->IsType( idPhysics_RigidBody::Type ) )
	{
		const float maxLin = ( std::isfinite( params.maxDeltaV ) && params.maxDeltaV > 0.0f ) ? ( params.maxDeltaV * P ) : 0.0f;
		const float maxAng = ( std::isfinite( params.maxDeltaW ) && params.maxDeltaW > 0.0f ) ? ( params.maxDeltaW * P ) : 0.0f;
		idVec3 clippedPt, clippedImp;
		if( SJ_ComputeClippedRigidImpulse( target, inflictor, clipModelId, point, dir * rawMag, maxLin, maxAng, clippedPt, clippedImp ) )
		{
			target->ApplyImpulse( inflictor, clipModelId, clippedPt, clippedImp );
		}
		return;
	}

	// 2b. Live players on non-explosion hits (direct, kinetic, melee): apply directional mass-headroom clamp.
	if( target->IsType( idPlayer::Type ) )
	{
		if( phys == NULL )
		{
			return;
		}
		const float mPlayer = phys->GetMass();
		if( !std::isfinite( mPlayer ) || mPlayer <= 1.0e-5f )
		{
			return;
		}
		const float maxLin = ( std::isfinite( params.maxDeltaV ) && params.maxDeltaV > 0.0f ) ? Min( params.maxDeltaV * P, 10000.0f ) : 10000.0f;
		const idVec3 curVel = phys->GetLinearVelocity();
		const float curProj = IsFiniteVec3( curVel ) ? Max( 0.0f, curVel * dir ) : 0.0f;
		const float headroom = Max( 0.0f, maxLin - curProj );
		const float clampedMag = Min( rawMag, headroom * mPlayer );
		if( !std::isfinite( clampedMag ) || clampedMag <= 1.0e-5f )
		{
			return;
		}
		target->ApplyImpulse( inflictor, clipModelId, point, dir * clampedMag );
		return;
	}

	// 3. Surviving live AI monsters (!IsActiveAF): gated by liveActorScale (0 on direct shots -> grounded feel,
	// except unauthored MOVETYPE_FLY AI which default to 1.0 to preserve flying knockback).
	if( target->IsType( idAI::Type ) )
	{
		if( phys == NULL )
		{
			return;
		}
		idAI* ai = static_cast<idAI*>( target );
		float liveScale = ( std::isfinite( params.liveActorScale ) && params.liveActorScale > 0.0f ) ? params.liveActorScale : 0.0f;
		if( !params.hasAuthoredLiveScale && ai->GetMoveStateForDigest().moveType == MOVETYPE_FLY )
		{
			liveScale = 1.0f;
		}
		const float liveMag = rawMag * liveScale;
		if( !std::isfinite( liveMag ) || liveMag <= 1.0e-5f )
		{
			return;
		}
		const float mMonster = phys->GetMass();
		if( !std::isfinite( mMonster ) || mMonster <= 1.0e-5f )
		{
			return;
		}
		const float maxLin = ( std::isfinite( params.maxDeltaV ) && params.maxDeltaV > 0.0f ) ? Min( params.maxDeltaV * P, 10000.0f ) : 10000.0f;
		const idVec3 curVel = phys->GetLinearVelocity();
		const float curProj = IsFiniteVec3( curVel ) ? Max( 0.0f, curVel * dir ) : 0.0f;
		const float headroom = Max( 0.0f, maxLin - curProj );
		const float clampedMag = Min( liveMag, headroom * mMonster );
		if( !std::isfinite( clampedMag ) || clampedMag <= 1.0e-5f )
		{
			return;
		}
		idVec3 applyPt = point;
		const idVec3 com = phys->GetAbsBounds().GetCenter();
		const idVec3 r = applyPt - com;
		const float rLen = r.Length();
		if( !std::isfinite( rLen ) )
		{
			applyPt = com;
		}
		else if( rLen > 4096.0f )
		{
			applyPt = com + r * ( 4096.0f / rLen );
		}
		ai->ApplyLiveWeaponImpulse( inflictor, clipModelId, applyPt, dir * clampedMag );
		return;
	}

	// 4. Generic / breakable targets (idBrittleFracture, doors, custom entities).
	target->ApplyImpulse( inflictor, clipModelId, point, dir * rawMag );
}

void SJ_ApplyKineticProjectileImpulse( idEntity* target, idProjectile* proj, int clipModelId, const idVec3& point, const idVec3& rawImpulse )
{
	if( common->IsClient() || target == NULL || target == gameLocal.world || proj == NULL ||
		!IsFiniteVec3( point ) || !IsFiniteVec3( rawImpulse ) )
	{
		return;
	}
	const float kinScale = sj_weaponKineticPushScale.GetFloat();
	if( !std::isfinite( kinScale ) || kinScale <= 0.0f )
	{
		return;
	}
	const float rawMag = rawImpulse.Length();
	if( !std::isfinite( rawMag ) || rawMag <= 1.0e-5f )
	{
		return;
	}
	const idVec3 dir = rawImpulse * ( 1.0f / rawMag );
	const char* damageDefName = proj->spawnArgs.GetString( "def_damage" );
	const idDict* directDmgDict = ( damageDefName[0] != '\0' ) ? gameLocal.FindEntityDefDict( damageDefName, false ) : NULL;
	const float extraPower = ( proj->GetDamagePower() > 0.0f ) ? proj->GetDamagePower() : 1.0f;

	weaponImpulseParams_t params;
	SJ_ResolveDirectWeaponImpulse( &proj->spawnArgs, directDmgDict, extraPower, params );
	params.push = rawMag * kinScale;
	params.hasAuthoredPush = false;
	SJ_ApplyWeaponImpulse( target, proj, clipModelId, point, dir, params );
}
