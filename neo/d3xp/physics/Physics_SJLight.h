#ifndef PHYSICS_SJLIGHT_H
#define PHYSICS_SJLIGHT_H

class idEntity;
class idPhysics_RigidBody;
class idSaveGame;
class idRestoreGame;

// M4-B: Fast swept idClip light-debris stepper (outside Jolt, zero Jolt solver cost).
bool SJ_LightDebrisActive();
bool SJ_StepLightRigidBody( idEntity* owner, idPhysics_RigidBody* body, int timeStepMSec, bool callCollide );
bool SJ_CheckLightRigidSupport( idPhysics_RigidBody* body );
bool SJ_LightRigidHasNonWorldSupport( const idPhysics_RigidBody* body );
void SJ_ReleaseLightRigidBody( const idPhysics_RigidBody* body );
void SJ_ClearLightDebris();
void SJ_SaveLightDebris( idSaveGame* savefile );
void SJ_ReadLightDebrisSave( idRestoreGame* savefile );
void SJ_FinishLightDebrisRestore();

#endif
