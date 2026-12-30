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

#ifndef __GAME_DESTRUCTIBLE_H__
#define __GAME_DESTRUCTIBLE_H__

/*
===============================================================================

	SJ4-A Breakable Containment Entities (idFuncDestruct & idDestructPiece)

===============================================================================
*/

#include "../renderer/DestructCooker.h"
#include "../sunkjolt/SJ_Collider.h"
#include "FluidAperture.h"

void						SJ_RegisterDestructEntityDefs();
void						SJ_CaptureDestructBrushes( idMapFile* mapFile );
void						SJ_ClearCapturedDestructBrushes();
const destructObject_t*		SJ_FindCapturedDestructObject( const char* entityName, uint64_t expectedSourceHash64 = 0ull );

/*
===============================================================================

	idDestructPiece - Detached >= light_volume_u3 Jolt dynamic rigid chunk

===============================================================================
*/

class idDestructPiece : public idMoveable
{
public:
	CLASS_PROTOTYPE( idDestructPiece );

	idDestructPiece();
	virtual					~idDestructPiece();

	void					Spawn();
	void					SpawnPiece();

	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	bool					InitFromPiece(
								idEntity* parent,
								const destructObject_t& obj,
								int pieceId,
								const idVec3& worldOrigin,
								const idMat3& worldAxis,
								const idVec3& linearVel,
								const idVec3& angularVel,
								float decayPerSec );

	virtual void			Think() override;
	virtual void			Killed( idEntity* inflictor, idEntity* attackerEnt, int damage, const idVec3& dir, int location ) override;
	virtual bool			CanCrossTransition() const override { return false; }

	int						GetPieceIndex() const { return pieceIndex; }

private:
	struct pieceSavedSurf_t
	{
		idStr				materialName;
		idList<idDrawVert>	verts;
		idList<triIndex_t>	indexes;
	};

	idEntityPtr<idEntity>	parentDestruct;
	int						pieceIndex;
	float					chunkDecay;
	float					decayAccumulator;
	int						lastThinkTimeMs;
	bool					initializedFromPiece;
	idRenderModel*			ownedRenderModel;
	idBounds				pieceLocalBounds;
	idList<pieceSavedSurf_t> pieceSurfs;

	void					FreeOwnedModel();
	bool					RebuildRenderModelFromPieceSurfs();
	bool					BuildPieceRenderModel( const destructObject_t& obj, int pieceId );
	void					InitPhysicsDefaults();
};

/*
===============================================================================

	idFuncDestruct - Multi-piece compound breakable wall / containment vessel

===============================================================================
*/

struct sjDestructLightShard_t
{
	int						pieceId = -1;
	int						droppedTimeMs = -1;
	bool					solidCleared = false;
	idClipModel*			clipModel = NULL;
	idPhysics_RigidBody		physicsObj;
	idVec3					comLocal = vec3_origin;
	int						clipId = 10000;
};

class idFuncDestruct : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncDestruct );

	idFuncDestruct();
	virtual					~idFuncDestruct();

	void					Spawn();

	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	virtual void			Think() override;
	virtual void			Present() override;
	virtual void			Hide() override;
	virtual void			Show() override;

	virtual void			Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir, const char* damageDefName, const float damageScale, const int location ) override;
	virtual bool			Collide( const trace_t& collision, const idVec3& velocity ) override;
	virtual bool			DeduplicateSplashImpulse() const override { return false; }
	virtual void			ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse ) override;
	virtual void			AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force ) override;

	bool					IsDynamicVessel() const { return dynamicVessel; }
	void					GetAttachedMask( uint64_t& outLo, uint64_t& outHi ) const;
	int						GetPieceCount() const;
	const destructObject_t*	GetDestructObject() const { return activeObj; }
	bool					BuildCompoundParts( unsigned mapGeneration, idList<sjCompoundPart_t>& outParts, const char*& outError ) const;
	bool					TraceAttachedPieces( trace_t& results, const idVec3& start, const idVec3& end, int contentMask ) const;

	int						FindShardIndex( const idPhysics_RigidBody* body ) const;
	bool					OwnsLightShardClip( const idClipModel* clip ) const;
	idPhysics_RigidBody*	GetDroppedShardPhysics( int index ) const;
	const idList<uint32_t>&	GetPieceApertures() const { return pieceApertures; }
	uint32_t				GetPieceAperture( int pieceId ) const;
	bool					AllPiecesAttached() const { return GetPieceCount() > 0 && CountAttachedPieces() == GetPieceCount(); }
	bool					HasFluidApertures() const { return pieceApertures.Num() > 0; }
	bool					IsOpenTop() const { return spawnArgs.GetBool( "open_top", "0" ); }
	int64_t					GetSealedVolumeQ() const { return sealedVolumeQ; }

private:
	destructObject_t		localCookedObj;
	const destructObject_t*	activeObj;
	bool					usesOwnedCookedObj;

	idPhysics_StaticMulti	staticPhysics;
	idPhysics_RigidBody		rigidPhysics;
	bool					dynamicVessel;
	bool					requireSupport;
	bool					removeOnBreak;
	int						fluidElement;
	int64_t					sealedVolumeQ;
	int64_t					perPieceBaseQ;
	int						perPieceRemQ;

	uint64_t				attachedMask[2];
	int						structuralHealth;
	idList<int>				pieceHealth;
	idList<uint32_t>		pieceApertures;
	idList<sjDestructLightShard_t*>	lightShards;
	bool					restoringLightShard;
	bool					steppingFallbackShards;
	int						nextShardClipToken;
	int						lastImpulsePiece;
	idVec3					lastImpulsePoint;
	int						lastImpulseTime;

	idRenderModel*			ownedRenderModel;
	bool					wallModelDirty;
	bool					wallDefNeedsUpdate;
	idBounds				visualBounds;
	idList<const idMaterial*> rangeMaterials;
	const idMaterial*		defaultCutMaterial;

	renderEntity_t			shardRenderEntity;
	qhandle_t				shardModelDefHandle;
	idRenderModel*			shardRenderModel;
	idBounds				shardRenderBounds;
	mutable int				lastShardRenderUpdate;
	mutable bool			shardVisualsChanged;
	bool					shardBoundsDirty;

	float					vesselMass;
	idVec3					vesselComLocal;
	idMat3					vesselInertiaLocal;

	void					FreeOwnedModel();
	void					FreeShardModelDef();
	void					ClearLightShards();
	void					RemoveLightShard( int shardIdx );

	bool					IsPieceAttached( int pieceId ) const;
	void					ClearPieceAttached( int pieceId );
	void					SetAttachedBit( uint64_t mask[2], int pieceId ) const;
	void					ClearAttachedBit( uint64_t mask[2], int pieceId ) const;
	bool					TestAttachedBit( const uint64_t mask[2], int pieceId ) const;
	int						CountAttachedPieces() const;

	void					CacheRangeMaterials();
	void					ComputeVesselMassProperties();
	void					UpdateRigidVesselMassProperties( bool resetVelocity );
	void					UpdateRigidVesselClipBoundsAndMass( bool resetVelocity );
	void					SetupCollisionShapes();
	void					SetupFluidApertures();
	void					SyncFluidApertureTransforms();

	int						RaycastAttachedPieces( const idVec3& rayStart, const idVec3& rayEnd, idVec3* outHitPoint = NULL ) const;
	int						ResolveHitPiece( const idVec3& worldPoint, int location ) const;
	idVec3					PieceWorldCOM( int pieceId ) const;
	idBounds				PieceWorldBounds( int pieceId ) const;
	void					ReleasePieces( const uint64_t releaseMask[2], const idVec3& hitPoint, const idVec3& breakDir, float impulseMag, bool forceAllLightShards );
	void					SpawnLightShard( int pieceId, const idVec3& linVel, const idVec3& angVel );
	void					WakeTouchingRigidProps( const idBounds& releaseWorldBounds ) const;
	void					RebuildWallRenderModel();
	void					UpdateShardRenderBounds();
	void					PresentShards();
	bool					UpdateShardRenderEntity( renderEntity_s* renderEntityArg, const renderView_t* renderView ) const;
	static bool				ShardModelCallback( renderEntity_s* renderEntityArg, const renderView_t* renderView );
	void					ActivateForShardsOrRestore();
};

bool						Destruct_BuildPieceTraceModel( const destructObject_t& obj, int pieceId, bool centeredAtCom, idTraceModel& outTrm );

#endif /* !__GAME_DESTRUCTIBLE_H__ */
