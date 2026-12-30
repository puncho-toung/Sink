#ifndef PHYSICS_SJWORLD_H
#define PHYSICS_SJWORLD_H

class idEntity;
class idClipModel;
class idPhysics_RigidBody;
class idSaveGame;
class idRestoreGame;
class idMoveable;
class idVec3;
class idMat3;

struct sjGameSleepEvent_t
{
	unsigned spawnId;
	bool asleep;
};

struct sjStepTiming_t
{
	double		stepUs;
	double		relinkUs;
	unsigned	awake;
	unsigned	relinked;
	unsigned	rigids;
	unsigned	totalBodies;
	unsigned	maxBodies;
};

// Latched only for a fresh authoritative game. Map construction, restart
// and legacy restoration must not advance the simulation clock.
void SJ_SelectRigidBackend();
bool SJ_RigidBackendActive();
bool SJ_PrepareRigid( idPhysics_RigidBody& body );
bool SJ_PrepareDestructRigid( idEntity* ent, idPhysics_RigidBody& body, float mass, const idVec3& comLocal, const idMat3& inertiaLocal );
void SJ_BeginRigidTick( float timeScale );
bool SJ_RigidHeld( const idEntity& entity );
void SJ_RunRigidTick();
void SJ_ClaimAFImpact( idClipModel* af, idEntity* ent );

void SJ_SaveGame( idSaveGame* savefile );
void SJ_ReadSaveBlob( idRestoreGame* savefile );
void SJ_FinishRestore();
bool SJ_SavedBlobHasProxyForEntity( const idEntity* ent );

bool SJ_QueryEntityAsleep( const idEntity* ent, bool& asleep );
int SJ_DrainSleepEvents( sjGameSleepEvent_t* out, int maxOut, uint64& outTotalDropped );
void SJ_ClearSleepEvents();
uint64 SJ_GetGameSleepEventsDropped();
void SJ_TestAdvanceGameSleepEventsDropped( uint64 delta );

void SJ_ResetPlayerBridgeState();
bool SJ_InterceptPlayerPush( idEntity* pusher, idEntity* check, const idVec3& pushMove, float& outMass );
bool SJ_InterceptPlayerPush( idEntity* pusher, idEntity* check, const idVec3& pushMove, const idVec3& hitNormal, const idVec3& hitPoint, float& outMass );
void SJ_QueueActorStandingWeight( idEntity* actor, idEntity* support, const idVec3& contactPoint, const idVec3& weightForce, bool wakeSupport );
bool SJ_SetEntityCarryDrive( idEntity* ent, const idVec3& targetPos, const idMat3& targetAxis, float carrierMass, float strengthMod );
bool SJ_SetEntityCarryDrive( idEntity* ent, const idVec3& targetPos, const idMat3& targetAxis, float carrierMass, float strengthMod, const idVec3& carrierVel );
void SJ_ClearEntityCarryDrive( idEntity* ent );
bool SJ_CanLiftEntity( const idEntity* ent, float carrierMass, float strengthMod );
bool SJ_IsEntityCarried( const idEntity* ent );
void SJ_NotifyPropMovedForActors( idEntity* prop, const idVec3& oldOrigin, const idMat3& oldAxis, const idVec3& newOrigin, const idMat3& newAxis );
void SJ_PostStepPlayerBridge();
void SJ_PlayDissipatedImpactSound( idMoveable* moveable, float dissipatedEnergyLbU2S2, int& nextSoundTime );

void SJ_StartClips( unsigned generation, int mask );
void SJ_ClearClips();
void SJ_FlushClips();
void SJ_InvalidateClipGeometry( idClipModel* clip );
void SJ_EntityClipsChanged( idEntity* entity, bool removing = false );
unsigned SJ_GetCurrentMapGeneration();
void SJ_CommitPublishedRagdollPoses( unsigned generation );
void SJ_DispatchPublishedRagdollImpacts( unsigned generation );
void SJ_PublishRagdolls( unsigned generation );
void SJ_SetRagdollsHeld( unsigned generation, bool holdSlowGroup );
void SJ_DestroyAllRagdolls();
void SJ_RelinkRagdollClip( idClipModel* clip, idEntity* ent, int id, const idVec3& origin, const idMat3& axis );
void SJ_ClipStats();
void SJ_GetLastStepTiming( sjStepTiming_t& out );
void SJ_RegisterClipCommands();
void SJ_InitWorld();
void SJ_ShutdownWorld();
void SJ_RegisterWorldCommands();

#endif
