#ifndef PHYSICS_SJPLAYER_H
#define PHYSICS_SJPLAYER_H

#include "Physics_SJWorld.h"

// Internal game-side bridge helpers between Physics_SJColliders and Physics_SJPlayer.
// All public SJ2 entry points are declared in the frozen Physics_SJWorld.h contract.
unsigned SJ_GetActiveWorldGeneration();
bool SJ_LookupEntitySerial( const idEntity* ent, uint64& outSerial );
bool SJ_LookupRigidSerial( const idEntity* ent, uint64& outSerial );
void SJ_NotifyActorActionQueued();
unsigned SJ_GetRigidClockTick( const idEntity* ent );
unsigned SJ_GetRigidClockTickForGroup( bool slowClock );

void SJ_ResetPlayerBridgeState();
float SJ_GetPlayerStrengthMod();
void SJ_ClearPlayerPushIntercepted();
bool SJ_ConsumePlayerPushIntercepted();
void SJ_RefreshSkippedAIStandingWeights();
bool SJ_WasPlayerRideBlockedLastTick( int clientNum );

struct sjContactedActor_t
{
	int		entityNum;
	idVec3	pushOutNormal;
};
void SJ_PostStepPlayerBridgeWithContacts( const sjContactedActor_t* contactedActors, int numContacted );

#endif
