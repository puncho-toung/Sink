#ifndef PHYSICS_SJPROJECTILE_H
#define PHYSICS_SJPROJECTILE_H

class idProjectile;
class idPhysics_RigidBody;

// M4-C: Exact-arc per-surface multi-bounce idClip projectile stepper.
bool SJ_ProjectileActive();
bool SJ_ShouldUseBouncingProjectile( const idProjectile* proj, const idPhysics_RigidBody* body );
bool SJ_StepBouncingProjectile( idProjectile* proj, idPhysics_RigidBody* body, int timeStepMSec );

#endif
