#ifndef PHYSICS_WEAPONIMPULSE_H
#define PHYSICS_WEAPONIMPULSE_H

class idEntity;
class idProjectile;
class idDict;
class idVec3;

struct weaponImpulseParams_t
{
	bool	hasAuthoredPush;	// true if "push" key was explicitly present; on projectiles "push" "0" disables extra push (preserving kinetic fallback for retail mp.def), while "push_scale" "0" disables all impulse
	bool	hasAuthoredLiveScale;	// true if "push_live_scale" key was explicitly present
	float	push;				// base impulse in lb*u/s (<= 0 disables authored push)
	float	sourceScale;		// P = sj_weaponPushScale * weapon/powerup scale (>= 0)
	float	upBias;				// [0..0.95] upward lift bias
	float	ragdollScale;		// >= 0 multiplier on active AF ragdolls
	float	spread;				// [0..1] mass-weighted whole-ragdoll share vs hit-limb share
	float	maxDeltaV;			// >= 0 u/s per-hit/cumulative directional linear velocity cap (multiplied by P; 0 = uncapped)
	float	maxDeltaW;			// >= 0 rad/s per-hit/cumulative directional angular velocity cap (multiplied by P; 0 = uncapped)
	float	liveActorScale;		// >= 0 multiplier on surviving live idAI (!IsActiveAF)
	bool	isExplosion;		// true for RadiusPush blasts
};

void SJ_ResolveDirectWeaponImpulse( const idDict* primaryDict, const idDict* secondaryDict, float extraSourceScale, weaponImpulseParams_t& out );
void SJ_ResolveMeleeWeaponImpulse( const idDict* meleeDict, const idDict* weaponDict, float extraSourceScale, weaponImpulseParams_t& out );
void SJ_ResolveSplashWeaponImpulse( const idDict* damageDict, float effectivePush, float extraSourceScale, weaponImpulseParams_t& out );

bool SJ_ComputeClippedRigidImpulse( idEntity* target, idEntity* inflictor, int clipModelId, const idVec3& point, const idVec3& rawImpulse, float maxLinDeltaV, float maxAngDeltaW, idVec3& outPoint, idVec3& outImpulse );
void SJ_ApplyWeaponImpulse( idEntity* target, idEntity* inflictor, int clipModelId, const idVec3& point, const idVec3& rawDir, const weaponImpulseParams_t& params, float extraFalloff = 1.0f );
void SJ_ApplyKineticProjectileImpulse( idEntity* target, idProjectile* proj, int clipModelId, const idVec3& point, const idVec3& rawImpulse );

#endif
