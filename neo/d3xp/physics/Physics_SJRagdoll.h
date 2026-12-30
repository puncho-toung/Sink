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

===========================================================================
*/

#ifndef __PHYSICS_SJRAGDOLL_H__
#define __PHYSICS_SJRAGDOLL_H__

#include "Physics_Base.h"

class idAnimator;
class idDeclAF;
class idPhysics_AF;
struct sjRagdollPublished_t;

extern idCVar sj_ragdolls;
extern idCVar sj_maxActiveRagdolls;
extern idCVar sj_ragdollToneTime;
extern idCVar sj_ragdollJointDamping;
extern idCVar sj_ragdollSettleTime;

/*
===================================================================================

	sunkJolt Jolt Ragdoll physics bridge (Phase R1)

===================================================================================
*/

class idPhysics_SJRagdoll : public idPhysics_Base
{
public:
	CLASS_PROTOTYPE( idPhysics_SJRagdoll );

	static const int		MAX_PARTS = 32;

	idPhysics_SJRagdoll();
	~idPhysics_SJRagdoll();

	static bool				IsEligible( const idEntity* ent, const idDeclAF* file, const idPhysics_AF& afPhys, bool hasBindConstraints, bool ignoreBudget = false, bool ignoreCvar = false );
	static bool				HasAnyAwake( unsigned generation );
	static bool				HasAnyFastGroupAwake( unsigned generation );
	static bool				WakeSleepingInFluid( unsigned generation, const idBounds& changedFluidBounds );
	static unsigned			GetActiveCount();

	bool					InitFromAF( idEntity* ent, const idDeclAF* file, const idPhysics_AF& afPhys, idAnimator* animator, int modifiedAnim,
										bool startSleeping = false, int savedRestStartTime = -1, float savedActiveTime = 0.0f, bool savedNoImpact = false );
	void					Shutdown();

	int						GetNumBodies() const { return numParts; }
	unsigned				GetHandle() const { return ragdollHandle; }
	unsigned				GetMapGeneration() const { return mapGeneration; }
	idEntity*				GetSelf() const { return self; }
	uint32_t				GetPoseSerial() const { return poseSerial; }
	void					SyncHeldState( bool shouldHold );

	void					EnableImpact();
	void					DisableImpact();
	bool					IsImpactEnabled() const;
	float					GetActiveTime() const { return activeTime; }

	void					ApplyDistributedWeaponImpulse( const int hitBodyId, const idVec3& point, const idVec3& dir,
														   const float mag, const float spread, const float maxDeltaV, const float maxDeltaW );
	void					SyncToAFPhysics( idPhysics_AF& dst ) const;
	void					ApplyPublishedPose( const sjRagdollPublished_t& pub );
	void					DetachJoltHandle();

public: // idPhysics_Base overrides
	idClipModel*			GetClipModel( int id = 0 ) const;
	int						GetNumClipModels() const;

	void					SetMass( float mass, int id = -1 );
	float					GetMass( int id = -1 ) const;

	void					SetContents( int contents, int id = -1 );
	int						GetContents( int id = -1 ) const;

	void					SetClipMask( int mask, int id = -1 );
	int						GetClipMask( int id = -1 ) const;

	const idBounds&			GetBounds( int id = -1 ) const;
	const idBounds&			GetAbsBounds( int id = -1 ) const;

	bool					Evaluate( int timeStepMSec, int endTimeMSec );
	void					UpdateTime( int endTimeMSec );
	int						GetTime() const;

	void					GetImpactInfo( const int id, const idVec3& point, impactInfo_t* info ) const;
	void					ApplyImpulse( const int id, const idVec3& point, const idVec3& impulse );
	void					AddForce( const int id, const idVec3& point, const idVec3& force );
	void					Activate();
	void					PutToRest();
	bool					IsAtRest() const;
	int						GetRestStartTime() const;
	bool					IsPushable() const;

	void					SaveState();
	void					RestoreState();

	void					SetOrigin( const idVec3& newOrigin, int id = -1 );
	void					SetAxis( const idMat3& newAxis, int id = -1 );

	void					Translate( const idVec3& translation, int id = -1 );
	void					Rotate( const idRotation& rotation, int id = -1 );

	const idVec3&			GetOrigin( int id = 0 ) const;
	const idMat3&			GetAxis( int id = 0 ) const;

	void					SetLinearVelocity( const idVec3& newLinearVelocity, int id = 0 );
	void					SetAngularVelocity( const idVec3& newAngularVelocity, int id = 0 );

	const idVec3&			GetLinearVelocity( int id = 0 ) const;
	const idVec3&			GetAngularVelocity( int id = 0 ) const;

	void					SetGravity( const idVec3& newGravity );

	void					ClipTranslation( trace_t& results, const idVec3& translation, const idClipModel* model ) const;
	void					ClipRotation( trace_t& results, const idRotation& rotation, const idClipModel* model ) const;
	int						ClipContents( const idClipModel* model ) const;

	void					DisableClip();
	void					EnableClip();

	void					UnlinkClip();
	void					LinkClip();

	void					WriteToSnapshot( idBitMsg& msg ) const;
	void					ReadFromSnapshot( const idBitMsg& msg );

private:
	void					PushPoseToJolt( bool wake );
	void					SyncMasksToJolt();
	void					SyncImpactStateToJolt();
	void					RegisterLive();
	void					UnregisterLive();

	idPhysics_AF*			backingAFPhysics;		// non-owning; idAF owns both physicsObj & sjPhysics and destroys sjPhysics first

	unsigned				mapGeneration;
	unsigned				ragdollHandle;
	int						numParts;
	bool					atRest;
	int						restStartTime;
	float					activeTime;
	bool					noImpact;
	bool					clipEnabled;
	bool					dirtyForSave;
	bool					held;
	float					gravityFactor;
	uint32_t				poseSerial;
	float					totalMass;

	idClipModel*			clipModels[MAX_PARTS];
	idVec3					origins[MAX_PARTS];
	idMat3					axes[MAX_PARTS];
	idVec3					linearVels[MAX_PARTS];
	idVec3					angularVels[MAX_PARTS];
	float					masses[MAX_PARTS];
	int						contents[MAX_PARTS];
	int						partClipMasks[MAX_PARTS];

	mutable idBounds		cachedRelBounds;
	mutable idBounds		cachedAbsBounds;

	// SaveState/RestoreState snapshot for idPush rollback (FS3-3)
	bool					hasSavedState;
	uint32_t				savedPoseSerial;
	bool					savedAtRest;
	int						savedRestStartTime;
	float					savedActiveTime;
	idVec3					savedOrigins[MAX_PARTS];
	idMat3					savedAxes[MAX_PARTS];
	idVec3					savedLinearVels[MAX_PARTS];
	idVec3					savedAngularVels[MAX_PARTS];
};

#endif /* !__PHYSICS_SJRAGDOLL_H__ */
